#include "ntp_server.h"

#include "esphome/core/log.h"
#include "esphome/core/time.h"

#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <sys/time.h>

namespace esphome::ntp_server {

static const char *const TAG = "ntp_server";

static constexpr size_t NTP_PACKET_SIZE = 48;
/// Seconds from the NTP epoch (1900) to the Unix epoch (1970).
static constexpr uint32_t NTP_UNIX_OFFSET = 2208988800UL;
static constexpr uint8_t MODE_CLIENT = 3;
static constexpr uint8_t MODE_SERVER = 4;
static constexpr uint8_t LEAP_NONE = 0;
/// log2 of the clock's resolution in seconds: about 1 ms.
static constexpr int8_t PRECISION = -10;
/// Root dispersion right after a pulse-edge sync: the edge is good to microseconds.
static constexpr uint64_t PPS_ACCURACY_US = 1000;
/// How fast the dispersion grows after a sync, as NTP assumes for a free-running clock (15 ppm).
static constexpr uint64_t DRIFT_PPM = 15;
static constexpr uint64_t MAX_DISPERSION_US = 16000000;
/// Requests handled per loop() call at most, so a flood cannot starve other components.
static constexpr int MAX_REQUESTS_PER_LOOP = 4;
/// Two samples at least this far apart give the local oscillator's frequency error.
static constexpr uint64_t FREQ_BASELINE_US = 1024ULL * 1000000;
/// A sample further than this from the running clock is a step.
static constexpr int64_t STEP_US = 100000;
/// Sentences in a row that must agree on a step before it is taken: a single one may just be late.
static constexpr uint8_t STEP_CONFIRM = 3;
/// A measured frequency error beyond this is a measurement fault, not the oscillator.
static constexpr double MAX_FREQ = 500e-6;
/// The pulse and the sentence must agree on the start of the second within this, else the pulse
/// belongs to another second (the sentence came more than a second after its pulse).
static constexpr int64_t PPS_MATCH_US = 500000;
/// A pulse counts when it comes 1 s after the previous one, give or take this.
static constexpr int32_t PPS_TOLERANCE_US = 1000;
/// Pulses in a row, each followed by its sentence, before the pulse is trusted.
static constexpr uint8_t PPS_STREAK_NEEDED = 3;
/// Sentences per block when measuring the sentence delay after the pulse.
static constexpr uint8_t DELAY_BLOCK = 64;

static void put_u32(uint8_t *p, uint32_t value) {
  p[0] = value >> 24;
  p[1] = value >> 16;
  p[2] = value >> 8;
  p[3] = value;
}

/// NTP timestamp: 32 bits of seconds since 1900, 32 bits of fraction.
static void put_timestamp(uint8_t *p, int64_t unix_us) {
  int64_t seconds = unix_us / 1000000;
  int64_t micros = unix_us % 1000000;
  if (micros < 0) {
    micros += 1000000;
    seconds -= 1;
  }
  put_u32(p, static_cast<uint32_t>(seconds) + NTP_UNIX_OFFSET);
  put_u32(p + 4, static_cast<uint32_t>((static_cast<uint64_t>(micros) << 32) / 1000000));
}

void NTPServer::set_reference_id(const char *id) {
  memset(this->reference_id_, 0, sizeof(this->reference_id_));
  memcpy(this->reference_id_, id, std::min(strlen(id), sizeof(this->reference_id_)));
}

void NTPServer::synced_(bool pps) {
  this->last_sync_ms_ = millis();
  this->last_sync_utc_us_ = this->utc_now_us_();
  if (!this->in_sync_) {
#ifdef USE_NTP_SERVER_GPS
    ESP_LOGI(TAG, "In sync (%s), serving stratum %u", pps ? "pulse" : "sentences", this->stratum_);
#else
    ESP_LOGI(TAG, "In sync, serving stratum %u", this->stratum_);
#endif
  } else if (pps && !this->last_sync_pps_) {
    ESP_LOGI(TAG, "Pulse locked");
  } else if (!pps && this->last_sync_pps_) {
    ESP_LOGW(TAG, "Pulse lost, following the sentences alone");
  }
  this->last_sync_pps_ = pps;
  this->in_sync_ = true;
}

#ifdef USE_NTP_SERVER_TIME
void NTPServer::set_time(time::RealTimeClock *clock) {
  this->clock_ = clock;
  // Registered here rather than in setup(): components set up earlier already run while setup()
  // waits for WiFi, and the first sync would otherwise be missed until the next one.
  clock->add_on_time_sync_callback([this]() { this->synced_(false); });
}
#endif

int64_t NTPServer::utc_now_us_() {
#ifdef USE_NTP_SERVER_GPS
  uint64_t mono = this->mono_us_();
  int64_t elapsed = static_cast<int64_t>(mono - this->k_mono_);
  return static_cast<int64_t>(mono) + this->k_us_ + static_cast<int64_t>(this->freq_ * static_cast<double>(elapsed));
#else
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  return static_cast<int64_t>(tv.tv_sec) * 1000000 + tv.tv_usec + this->offset_us_;
#endif
}

#ifdef USE_NTP_SERVER_GPS
uint64_t NTPServer::mono_us_() {
  uint32_t now = micros();
  if (now < this->mono_last_)
    this->mono_high_ += 1ULL << 32;
  this->mono_last_ = now;
  return this->mono_high_ | now;
}

void NTPServer::on_update(const gps::GPSData &data) {
  // ESPHome takes time and date only from RMC sentences with a fix (status A).
  if (!data.is_updated(gps::GPS_FIELD_TIME) || !data.is_updated(gps::GPS_FIELD_DATE) || data.year < 2025)
    return;
  uint64_t arrival = this->mono_us_();
  ESPTime t{};
  t.year = data.year;
  t.month = data.month;
  t.day_of_month = data.day;
  t.hour = data.hour;
  t.minute = data.minute;
  t.second = data.second;
  t.recalc_timestamp_utc(false);
  // Whole seconds: at the default 1 Hz the module names the second its pulse starts.
  int64_t utc_us = static_cast<int64_t>(t.timestamp) * 1000000;

#ifdef USE_NTP_SERVER_PPS
  int32_t delay = this->measured_delay_us_ >= 0 ? this->measured_delay_us_ : this->offset_us_;
#else
  int32_t delay = this->offset_us_;
#endif
  // Where the sentence alone puts the start of its second.
  uint64_t start = arrival - static_cast<uint64_t>(delay);

#ifdef USE_NTP_SERVER_PPS
  if (this->pps_pin_ != nullptr) {
    uint32_t count, edge;
    do {
      count = this->pps_count_;
      edge = this->pps_edge_us_;
    } while (count != this->pps_count_);
    // The pulse marks the start of the second the following sentence names.
    uint32_t edge_age = static_cast<uint32_t>(arrival) - edge;
    bool periodic = count - this->pps_prev_count_ == 1 &&
                    std::abs(static_cast<int32_t>(edge - this->pps_prev_edge_us_) - 1000000) <= PPS_TOLERANCE_US;
    if (periodic && edge_age < 1000000) {
      if (this->pps_streak_ < UINT8_MAX)
        this->pps_streak_++;
    } else {
      this->pps_streak_ = 0;
    }
    this->pps_prev_count_ = count;
    this->pps_prev_edge_us_ = edge;
    uint64_t edge_mono = arrival - edge_age;
    if (this->pps_streak_ >= PPS_STREAK_NEEDED &&
        std::llabs(static_cast<int64_t>(start) - static_cast<int64_t>(edge_mono)) > PPS_MATCH_US) {
      ESP_LOGW(TAG, "Pulse and sentence disagree on the second by %" PRId64 " ms; check offset",
               (static_cast<int64_t>(start) - static_cast<int64_t>(edge_mono)) / 1000);
      this->pps_streak_ = 0;
    }
    if (this->pps_streak_ >= PPS_STREAK_NEEDED) {
      int32_t edge_delay = static_cast<int32_t>(edge_age);
      this->delay_block_min_us_ = std::min(this->delay_block_min_us_, edge_delay);
      if (++this->delay_block_count_ >= DELAY_BLOCK) {
        if (this->measured_delay_us_ < 0)
          ESP_LOGI(TAG, "Sentences arrive %" PRId32 " ms after the pulse", this->delay_block_min_us_ / 1000);
        this->measured_delay_us_ = this->delay_block_min_us_;
        this->delay_block_min_us_ = INT32_MAX;
        this->delay_block_count_ = 0;
      }
      // Start the sentence-only window afresh for when the pulse goes.
      this->sentence_count_ = 0;
      this->sentence_next_ = 0;
      this->sentence_jumps_ = 0;
      this->apply_(utc_us - static_cast<int64_t>(edge_mono), edge_mono, true);
      return;
    }
  }
#endif

  // Without a pulse: the second started when the sentence arrived, minus its delay.
  int64_t k = utc_us - static_cast<int64_t>(start);
  if (this->have_k_ && std::llabs(k - this->predict_k_(start)) > STEP_US) {
    // One sentence may just be late (busy loop); a jump that persists is real.
    if (++this->sentence_jumps_ < STEP_CONFIRM)
      return;
    this->sentence_count_ = 0;
    this->sentence_next_ = 0;
  }
  this->sentence_jumps_ = 0;
  this->sentence_k_[this->sentence_next_] = k;
  this->sentence_next_ = (this->sentence_next_ + 1) % SENTENCE_WINDOW;
  if (this->sentence_count_ < SENTENCE_WINDOW)
    this->sentence_count_++;
  int64_t best = INT64_MIN;
  for (uint8_t i = 0; i < this->sentence_count_; i++)
    best = std::max(best, this->sentence_k_[i]);
  this->apply_(best, start, false);
}

int64_t NTPServer::predict_k_(uint64_t mono) const {
  int64_t since_last = static_cast<int64_t>(mono - this->k_mono_);
  return this->k_us_ + static_cast<int64_t>(this->freq_ * static_cast<double>(since_last));
}

void NTPServer::apply_(int64_t k, uint64_t mono, bool pps) {
  bool step = this->have_k_ && std::llabs(k - this->predict_k_(mono)) > STEP_US;
  if (step)
    ESP_LOGW(TAG, "Clock off by %" PRId64 " ms, stepping", (k - this->predict_k_(mono)) / 1000);
  // Measure the frequency only between samples of one kind: the sentence delay is not exact.
  if (!this->have_anchor_ || step || pps != this->anchor_pps_) {
    this->have_anchor_ = true;
    this->anchor_pps_ = pps;
    this->anchor_k_ = k;
    this->anchor_mono_ = mono;
  } else if (mono - this->anchor_mono_ >= FREQ_BASELINE_US) {
    double freq = static_cast<double>(k - this->anchor_k_) / static_cast<double>(mono - this->anchor_mono_);
    if (std::abs(freq) <= MAX_FREQ) {
      this->freq_ = freq;
      ESP_LOGD(TAG, "Local clock runs %.2f ppm %s", std::abs(freq) * 1e6, freq > 0 ? "slow" : "fast");
    } else {
      ESP_LOGW(TAG, "Ignoring a measured frequency error of %.0f ppm", freq * 1e6);
    }
    this->anchor_k_ = k;
    this->anchor_mono_ = mono;
  }
  this->k_us_ = k;
  this->k_mono_ = mono;
  this->have_k_ = true;
  this->synced_(pps);
}
#endif

#ifdef USE_NTP_SERVER_PPS
void IRAM_ATTR NTPServer::pps_isr_(NTPServer *self) {
  self->pps_edge_us_ = micros();
  self->pps_count_ = self->pps_count_ + 1;
}
#endif

void NTPServer::setup() {
#ifdef USE_NTP_SERVER_PPS
  if (this->pps_pin_ != nullptr) {
    this->pps_pin_->setup();
    this->pps_pin_->attach_interrupt(NTPServer::pps_isr_, this, gpio::INTERRUPT_RISING_EDGE);
  }
#endif

  // IPv4 only: raw lwIP (ESP8266) can have IPv6 enabled without IPv6 sockets.
  this->socket_ = socket::socket_udp_loop_monitored(AF_INET, IPPROTO_IP);
  if (this->socket_ == nullptr) {
    ESP_LOGE(TAG, "Could not create socket");
    this->mark_failed();
    return;
  }
  this->socket_->setblocking(false);
  struct sockaddr_storage address;
  socklen_t address_len =
      socket::set_sockaddr(reinterpret_cast<struct sockaddr *>(&address), sizeof(address), "0.0.0.0", this->port_);
  if (address_len == 0) {
    ESP_LOGE(TAG, "Could not build the listen address");
  } else if (this->socket_->bind(reinterpret_cast<struct sockaddr *>(&address), address_len) != 0) {
    ESP_LOGE(TAG, "Could not listen on UDP port %u: errno %d", this->port_, errno);
  } else {
    return;
  }
  this->socket_ = nullptr;
  this->mark_failed();
}

void NTPServer::loop() {
#ifdef USE_NTP_SERVER_GPS
  this->mono_us_();  // keep the 64-bit counter's wrap tracking current
#endif
  if (this->in_sync_ && millis() - this->last_sync_ms_ >= this->max_sync_age_ms_) {
    this->in_sync_ = false;
    ESP_LOGW(TAG, "No sync for %" PRIu32 " s, not answering until the next one", this->max_sync_age_ms_ / 1000);
  }
  if (this->socket_ == nullptr)
    return;

  // Only the first 48 bytes matter; a longer request (extension fields, MAC) is cut to fit.
  uint8_t request[NTP_PACKET_SIZE];
  struct sockaddr_storage source;
  for (int i = 0; i < MAX_REQUESTS_PER_LOOP && this->socket_->ready(); i++) {
    socklen_t source_len = sizeof(source);
    ssize_t len = this->socket_->recvfrom(request, sizeof(request), reinterpret_cast<struct sockaddr *>(&source),
                                          &source_len);
    if (len < 0)
      break;
    int64_t received = this->utc_now_us_();
    this->answer_(request, len, reinterpret_cast<struct sockaddr *>(&source), source_len, received);
  }
}

void NTPServer::answer_(const uint8_t *request, size_t len, const struct sockaddr *source, socklen_t source_len,
                        int64_t received_us) {
  if (len < NTP_PACKET_SIZE)
    return;
  uint8_t version = (request[0] >> 3) & 0x07;
  uint8_t mode = request[0] & 0x07;
  // Answer clients only: never reply to server or broadcast packets.
  if (mode != MODE_CLIENT || version < 1 || version > 4)
    return;
  if (source->sa_family == AF_INET) {
    const auto *from = reinterpret_cast<const struct sockaddr_in *>(source);
    if (from->sin_port == 0 || from->sin_addr.s_addr == 0 || from->sin_addr.s_addr == 0xFFFFFFFF)
      return;
  }
  // Out of sync: stay silent. Some SNTP clients ignore the "not synchronized" marks
  // (leap indicator 3, stratum 16) and would take whatever time the reply carries.
  if (!this->in_sync_) {
    ESP_LOGV(TAG, "Not in sync, request ignored");
    return;
  }

  uint8_t reply[NTP_PACKET_SIZE] = {};
  reply[0] = (LEAP_NONE << 6) | (version << 3) | MODE_SERVER;
  reply[1] = this->stratum_;
  reply[2] = request[2];  // poll interval: echo the client's
  reply[3] = static_cast<uint8_t>(PRECISION);
  // Root delay (4-7) stays 0: the reference clock is attached directly.
  // in_sync_ means the last sync is at most max_sync_age (30 days) old: no millis() wrap.
  uint64_t age_us = static_cast<uint64_t>(millis() - this->last_sync_ms_) * 1000;
  uint64_t base_us = this->last_sync_pps_ ? PPS_ACCURACY_US : static_cast<uint64_t>(this->accuracy_ms_) * 1000;
  uint64_t dispersion_us = std::min(base_us + age_us * DRIFT_PPM / 1000000, MAX_DISPERSION_US);
  put_u32(reply + 8, static_cast<uint32_t>((dispersion_us << 16) / 1000000));  // NTP short format, 16.16 s
  // Above stratum 1 the reference ID would have to be the upstream server's address: leave it 0.
  if (this->stratum_ == 1)
    memcpy(reply + 12, this->reference_id_, sizeof(this->reference_id_));
  put_timestamp(reply + 16, this->last_sync_utc_us_);
  memcpy(reply + 24, request + 40, 8);  // originate: the client's transmit timestamp
  put_timestamp(reply + 32, received_us);
  put_timestamp(reply + 40, this->utc_now_us_());

  if (this->socket_->sendto(reply, sizeof(reply), 0, source, source_len) < 0) {
    ESP_LOGV(TAG, "Could not send reply: errno %d", errno);
    return;
  }
  ESP_LOGV(TAG, "Answered a request, stratum %u", reply[1]);
}

void NTPServer::dump_config() {
  ESP_LOGCONFIG(TAG,
                "NTP server:\n"
                "  Port: %u\n"
                "  Stratum when in sync: %u\n"
                "  Reference ID: %.4s\n"
                "  Max sync age: %" PRIu32 " s\n"
                "  Offset: %" PRId32 " ms\n"
                "  Accuracy without pulse: %" PRIu32 " ms",
                this->port_, this->stratum_, reinterpret_cast<const char *>(this->reference_id_),
                this->max_sync_age_ms_ / 1000, this->offset_us_ / 1000, this->accuracy_ms_);
#ifdef USE_NTP_SERVER_GPS
  ESP_LOGCONFIG(TAG, "  Source: GPS sentences");
#endif
#ifdef USE_NTP_SERVER_PPS
  LOG_PIN("  Pulse pin: ", this->pps_pin_);
#endif
#ifdef USE_NTP_SERVER_TIME
  ESP_LOGCONFIG(TAG, "  Source: time component");
#endif
  if (this->is_failed())
    ESP_LOGE(TAG, "  Not listening");
}

}  // namespace esphome::ntp_server

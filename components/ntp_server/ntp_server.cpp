#include "ntp_server.h"

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cstring>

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
/// How far the clock may be off right after a sync (NMEA time has no sub-second edge without PPS).
static constexpr uint64_t BASE_DISPERSION_US = 100000;
/// How fast the dispersion grows after a sync, as NTP assumes for a free-running clock (15 ppm).
static constexpr uint64_t DRIFT_PPM = 15;
static constexpr uint64_t MAX_DISPERSION_US = 16000000;
/// Requests handled per loop() call at most, so a flood cannot starve other components.
static constexpr int MAX_REQUESTS_PER_LOOP = 4;

static void put_u32(uint8_t *p, uint32_t value) {
  p[0] = value >> 24;
  p[1] = value >> 16;
  p[2] = value >> 8;
  p[3] = value;
}

/// NTP timestamp: 32 bits of seconds since 1900, 32 bits of fraction.
static void put_timestamp(uint8_t *p, const struct timeval &tv) {
  put_u32(p, static_cast<uint32_t>(tv.tv_sec) + NTP_UNIX_OFFSET);
  put_u32(p + 4, static_cast<uint32_t>((static_cast<uint64_t>(tv.tv_usec) << 32) / 1000000));
}

void NTPServer::set_reference_id(const char *id) {
  memset(this->reference_id_, 0, sizeof(this->reference_id_));
  memcpy(this->reference_id_, id, std::min(strlen(id), sizeof(this->reference_id_)));
}

void NTPServer::set_time(time::RealTimeClock *clock) {
  this->clock_ = clock;
  // Registered here rather than in setup(): components set up earlier (GPS) already run while
  // setup() waits for WiFi, and the first sync would otherwise be missed until the next one.
  clock->add_on_time_sync_callback([this]() { this->on_sync_(); });
}

void NTPServer::on_sync_() {
  this->last_sync_ms_ = millis();
  gettimeofday(&this->last_sync_time_, nullptr);
  if (!this->in_sync_) {
    ESP_LOGI(TAG, "Time source in sync, serving stratum %u", this->stratum_);
  }
  this->in_sync_ = true;
}

void NTPServer::setup() {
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
  if (this->in_sync_ && millis() - this->last_sync_ms_ >= this->max_sync_age_ms_) {
    this->in_sync_ = false;
    ESP_LOGW(TAG, "No time sync for %" PRIu32 " s, not answering until the next one", this->max_sync_age_ms_ / 1000);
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
    struct timeval received = this->now_();
    this->answer_(request, len, reinterpret_cast<struct sockaddr *>(&source), source_len, received);
  }
}

void NTPServer::answer_(const uint8_t *request, size_t len, const struct sockaddr *source, socklen_t source_len,
                        const struct timeval &received) {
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
  uint64_t dispersion_us = std::min(BASE_DISPERSION_US + age_us * DRIFT_PPM / 1000000, MAX_DISPERSION_US);
  put_u32(reply + 8, static_cast<uint32_t>((dispersion_us << 16) / 1000000));  // NTP short format, 16.16 s
  // Above stratum 1 the reference ID would have to be the upstream server's address: leave it 0.
  if (this->stratum_ == 1)
    memcpy(reply + 12, this->reference_id_, sizeof(this->reference_id_));
  put_timestamp(reply + 16, this->with_offset_(this->last_sync_time_));
  memcpy(reply + 24, request + 40, 8);  // originate: the client's transmit timestamp
  put_timestamp(reply + 32, received);
  put_timestamp(reply + 40, this->now_());

  if (this->socket_->sendto(reply, sizeof(reply), 0, source, source_len) < 0) {
    ESP_LOGV(TAG, "Could not send reply: errno %d", errno);
    return;
  }
  ESP_LOGV(TAG, "Answered a request, stratum %u", reply[1]);
}

struct timeval NTPServer::with_offset_(struct timeval tv) const {
  int64_t us = static_cast<int64_t>(tv.tv_sec) * 1000000 + tv.tv_usec + this->offset_us_;
  tv.tv_sec = us / 1000000;
  tv.tv_usec = us % 1000000;
  return tv;
}

struct timeval NTPServer::now_() const {
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  return this->with_offset_(tv);
}

void NTPServer::dump_config() {
  ESP_LOGCONFIG(TAG,
                "NTP server:\n"
                "  Port: %u\n"
                "  Stratum when in sync: %u\n"
                "  Reference ID: %.4s\n"
                "  Max sync age: %" PRIu32 " s\n"
                "  Offset: %" PRId32 " ms",
                this->port_, this->stratum_, reinterpret_cast<const char *>(this->reference_id_),
                this->max_sync_age_ms_ / 1000, this->offset_us_ / 1000);
  if (this->is_failed())
    ESP_LOGE(TAG, "  Not listening");
}

}  // namespace esphome::ntp_server

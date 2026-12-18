#pragma once

#include "esphome/components/socket/socket.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/hal.h"

#ifdef USE_NTP_SERVER_GPS
#include "esphome/components/gps/gps.h"
#endif
#ifdef USE_NTP_SERVER_PPS
#include "esphome/core/gpio.h"
#endif
#ifdef USE_NTP_SERVER_TIME
#include "esphome/components/time/real_time_clock.h"
#endif

#include <cstdint>
#include <memory>

namespace esphome::ntp_server {

/// Answers NTP (RFC 5905) client requests.
///
/// With a GPS module (USE_NTP_SERVER_GPS) it keeps its own clock: every valid RMC sentence ties a
/// UTC second to the local microsecond counter, at the pulse (PPS) edge when one is wired, else at
/// the sentence's arrival minus its delay. Between sentences, and for a while without a fix, the
/// clock runs on with the measured frequency error of the local oscillator.
///
/// With any other time component (USE_NTP_SERVER_TIME) it serves the device clock that the
/// component keeps.
class NTPServer : public Component
#ifdef USE_NTP_SERVER_GPS
    ,
                  public gps::GPSListener
#endif
{
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

#ifdef USE_NTP_SERVER_GPS
  void on_update(const gps::GPSData &data) override;
#endif
#ifdef USE_NTP_SERVER_PPS
  void set_pps_pin(InternalGPIOPin *pin) { this->pps_pin_ = pin; }
#endif
#ifdef USE_NTP_SERVER_TIME
  void set_time(time::RealTimeClock *clock);
#endif
  void set_port(uint16_t port) { this->port_ = port; }
  void set_stratum(uint8_t stratum) { this->stratum_ = stratum; }
  void set_reference_id(const char *id);
  void set_max_sync_age(uint32_t ms) { this->max_sync_age_ms_ = ms; }
  void set_offset_us(int32_t offset_us) { this->offset_us_ = offset_us; }
  void set_accuracy_ms(uint32_t accuracy_ms) { this->accuracy_ms_ = accuracy_ms; }

 protected:
  /// The served time now, in microseconds since 1970.
  int64_t utc_now_us_();
  void answer_(const uint8_t *request, size_t len, const struct sockaddr *source, socklen_t source_len,
               int64_t received_us);
  /// Record a sync: the served time is good from now on.
  void synced_(bool pps);

  std::unique_ptr<socket::UDPSocket> socket_;
  uint16_t port_{123};
  uint8_t stratum_{1};
  uint8_t reference_id_[4]{};
  uint32_t max_sync_age_ms_{3600000};
  int32_t offset_us_{0};
  uint32_t accuracy_ms_{1000};

  /// The last sync is younger than max_sync_age_ms_: answer requests.
  bool in_sync_{false};
  /// The last sync came from a pulse edge.
  bool last_sync_pps_{false};
  uint32_t last_sync_ms_{0};
  int64_t last_sync_utc_us_{0};

#ifdef USE_NTP_SERVER_GPS
  /// The local microsecond counter, extended to 64 bits. Called at least every 71 minutes (loop()).
  uint64_t mono_us_();
  /// k that the running clock gives at local time mono.
  int64_t predict_k_(uint64_t mono) const;
  /// Take a sample: UTC = mono + k at local time mono.
  void apply_(int64_t k, uint64_t mono, bool pps);

  uint32_t mono_last_{0};
  uint64_t mono_high_{0};

  bool have_k_{false};
  int64_t k_us_{0};
  uint64_t k_mono_{0};
  /// How much faster UTC runs than the local counter (e.g. 19e-6 for a counter 19 ppm slow).
  double freq_{0};
  bool have_anchor_{false};
  bool anchor_pps_{false};
  int64_t anchor_k_{0};
  uint64_t anchor_mono_{0};

  /// Sentence-only samples: k of the last few seconds. A sentence can only arrive late, never
  /// early, so the largest k is the one least delayed.
  static constexpr uint8_t SENTENCE_WINDOW = 16;
  int64_t sentence_k_[SENTENCE_WINDOW]{};
  uint8_t sentence_count_{0};
  uint8_t sentence_next_{0};
  /// Sentences in a row that disagreed with the running clock by more than a step.
  uint8_t sentence_jumps_{0};
#endif

#ifdef USE_NTP_SERVER_PPS
  static void pps_isr_(NTPServer *self);

  InternalGPIOPin *pps_pin_{nullptr};
  volatile uint32_t pps_edge_us_{0};
  volatile uint32_t pps_count_{0};
  uint32_t pps_prev_edge_us_{0};
  uint32_t pps_prev_count_{0};
  /// Consecutive sentences that each followed exactly one pulse, a second after the last one.
  uint8_t pps_streak_{0};
  /// Sentence delay after the pulse: smallest of the current block, and of the last complete one.
  int32_t delay_block_min_us_{INT32_MAX};
  uint8_t delay_block_count_{0};
  int32_t measured_delay_us_{-1};
#endif

#ifdef USE_NTP_SERVER_TIME
  time::RealTimeClock *clock_{nullptr};
#endif
};

}  // namespace esphome::ntp_server

#pragma once

#include "esphome/components/socket/socket.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/core/component.h"

#include <cstdint>
#include <memory>
#include <sys/time.h>

namespace esphome::ntp_server {

/// Answers NTP (RFC 5905) client requests from the device's clock, which a time component
/// (for example `time: platform: gps`) keeps in sync.
class NTPServer : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  void set_time(time::RealTimeClock *clock);
  void set_port(uint16_t port) { this->port_ = port; }
  void set_stratum(uint8_t stratum) { this->stratum_ = stratum; }
  void set_reference_id(const char *id);
  void set_max_sync_age(uint32_t ms) { this->max_sync_age_ms_ = ms; }
  void set_offset_us(int32_t offset_us) { this->offset_us_ = offset_us; }
  void set_accuracy_ms(uint32_t accuracy_ms) { this->accuracy_ms_ = accuracy_ms; }

 protected:
  void on_sync_();
  /// A time plus the configured offset.
  struct timeval with_offset_(struct timeval tv) const;
  /// The current time plus the configured offset.
  struct timeval now_() const;
  void answer_(const uint8_t *request, size_t len, const struct sockaddr *source, socklen_t source_len,
               const struct timeval &received);

  time::RealTimeClock *clock_{nullptr};
  std::unique_ptr<socket::UDPSocket> socket_;
  uint16_t port_{123};
  uint8_t stratum_{1};
  uint8_t reference_id_[4]{};
  uint32_t max_sync_age_ms_{3600000};
  int32_t offset_us_{0};
  uint32_t accuracy_ms_{1000};

  /// The last sync is younger than max_sync_age_ms_: answer requests.
  bool in_sync_{false};
  uint32_t last_sync_ms_{0};
  struct timeval last_sync_time_ {};
};

}  // namespace esphome::ntp_server

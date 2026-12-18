# ESPHome NTP Server

Adds NTP capabilities to the ESPHome platform.

## Basic Usage

Host an NTP server from an ESP device. Works with any time source in the ESPHome ecosystem, on ESP8266 and ESP32
(Arduino or ESP-IDF).

Example using GPS time source:

```yaml
uart:
  baud_rate: 9600
  rx_pin: 16
  tx_pin: 17
gps:

ntp_server:

time:
  - platform: gps
    id: gps_time

external_components:
  source:
    type: git
    url: https://github.com/sbuchweitz/ESPHome-NTP-Server
  refresh: 30s
  components: [ ntp_server ]
```

### Options

| Option | Default | Meaning |
|---|---|---|
| `time_id` | the only `time` | The time component whose syncs the server trusts. |
| `port` | `123` | UDP port to answer on. |
| `stratum` | `1` | Stratum to report: 1 for a reference clock such as GPS. If `time_id` is SNTP or Home Assistant, use the upstream's stratum + 1. |
| `reference_id` | `GPS` | 1 to 4 ASCII characters reported as the reference, at stratum 1 only (above it the field is left empty). |
| `max_sync_age` | `1h` | Without a sync for this long the server stops answering, so clients move to other servers (1 s to 30 days). |
| `accuracy` | `1s` | How far the served time may be off right after a sync, sent as root dispersion. ESPHome steps the clock only when it is more than a second off, so 1 s is honest for GPS NMEA time. Clients weigh servers by it: a smaller value than the truth makes them prefer this server over better ones. |
| `offset` | `0ms` | Added to every timestamp served (0 to 2 s). NMEA time arrives some hundred milliseconds after the second it names, so the clock runs that much late; measure it against a good NTP server and put it here. |

### How it answers

- Timestamps carry fractions of a second; receive and transmit times are taken separately. The receive time is
  read when the main loop picks the request up, so a busy loop adds half its delay to the client's error.
- No reply until the time source has synced, and none once the last sync is older than `max_sync_age`: some
  SNTP clients ignore the "not synchronized" marks of a reply and would take its time anyway.
- Root dispersion starts at `accuracy` after each sync and grows by 15 ppm of the time since.
- Only client requests (mode 3, version 1 to 4, at least 48 bytes, from a unicast address and a non-zero port)
  get a reply, never larger than the request.
- Logs go through the ESPHome logger (tag `ntp_server`, each reply at VERBOSE).

## Advanced Usage

Provides more info about the inner workings of the NTP server. Publishes info including the last time provider to the NTP server, and the difference between different time sources.

Example using GPS and SNTP time sources:

```yaml
uart:
  baud_rate: 9600
  rx_pin: 16
  tx_pin: 17
gps:

time:
  - platform: gps
    id: gps_time
  - platform: sntp
    id: ext_ntp_time

ntp_server:

text_sensor:
  - platform: ntp_server_info
    time:
      name: NTP Server Info

external_components:
  source:
    type: git
    url: https://github.com/phoenixtechnam/ESPHome-NTP-Server
  refresh: 30s
  components: [ ntp_server, ntp_server_info, time ]
```

## Limitations

- `ntp_server_info` and the `time` override below come from the original project and are not tested with current
  ESPHome; `ntp_server` does not need them.

- SNTP will not show as a time source because it does not call the synchronize_epoch() function in ESPHome. It will still set the time correctly for the NTP server

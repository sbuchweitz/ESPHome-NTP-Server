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
| `stratum` | `1` | Stratum to report while in sync: 1 for a reference clock such as GPS. |
| `reference_id` | `GPS` | 1 to 4 ASCII characters reported as the reference. |
| `max_sync_age` | `1h` | Without a sync for this long the server answers "not synchronized" (stratum 16), so clients stop using it. |
| `offset` | `0ms` | Added to every timestamp served (0 to 2 s). NMEA time arrives some hundred milliseconds after the second it names, so the clock runs that much late; measure it against a good NTP server and put it here. |

### How it answers

- Timestamps carry fractions of a second; receive and transmit times are taken separately.
- Until the time source has synced, and again when the last sync is older than `max_sync_age`, replies say
  "not synchronized" (leap indicator 3, stratum 16).
- Root dispersion starts at 100 ms after each sync and grows by 15 ppm of the time since.
- Only client requests (mode 3, version 1 to 4, at least 48 bytes) get a reply, never larger than the request.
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

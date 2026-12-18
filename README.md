# ESPHome NTP Server

Adds NTP capabilities to the ESPHome platform.

## Basic Usage

Host an NTP server from an ESP device, on ESP8266 and ESP32 (Arduino or ESP-IDF).

### With a GPS module (best)

The server follows the module's time sentences itself and, if its pulse-per-second (PPS) output is wired
to a GPIO, the pulse edges. With the pulse it is good to well under a millisecond; without it, to the
sentence timing (tens of milliseconds once `offset` is right).

```yaml
uart:
  baud_rate: 9600
  rx_pin: 16
gps:
  id: gps_module

ntp_server:
  gps_id: gps_module
  pps_pin:              # optional: the module's PPS output
    number: 4
    mode:
      input: true
      pullup: true      # keeps an unwired pin quiet

external_components:
  source:
    type: git
    url: https://github.com/sbuchweitz/ESPHome-NTP-Server
  refresh: 30s
  components: [ ntp_server ]
```

### With any other time source

Serves the device clock that a `time` component keeps (SNTP, Home Assistant, GPS through ESPHome's
`time: platform: gps`). ESPHome steps that clock only when it is more than a second off, so expect about
a second.

```yaml
time:
  - platform: sntp
    id: sntp_time

ntp_server:
  time_id: sntp_time
  stratum: 3            # the upstream's stratum + 1
```

### Options

| Option | Default | Meaning |
|---|---|---|
| `gps_id` | | The GPS component to follow. Set this or `time_id`. |
| `pps_pin` | | GPIO wired to the GPS module's PPS output (rising edge at the start of each second). Needs `gps_id`. |
| `time_id` | | The time component whose clock to serve. |
| `port` | `123` | UDP port to answer on. |
| `stratum` | `1` | Stratum to report: 1 for a reference clock such as GPS, else the upstream's stratum + 1. |
| `reference_id` | `GPS` | 1 to 4 ASCII characters reported as the reference, at stratum 1 only (above it the field is left empty). |
| `max_sync_age` | `1h` | Without a sync for this long the server stops answering, so clients move to other servers (1 s to 30 days). With `gps_id` a sync is every sentence with a fix. |
| `offset` | `0ms` | With `gps_id`: how long after its second the time sentence arrives (0 to 2 s), used until the pulse has measured it. Measure it against a good NTP server: if the served time is late by X, add X. With `time_id`: added to every timestamp served. |
| `accuracy` | `100ms` with `gps_id`, `1s` with `time_id` | How far the served time may be off right after a sync when there is no pulse, sent as root dispersion. With the pulse it is 1 ms. Clients weigh servers by it: a smaller value than the truth makes them prefer this server over better ones. |

### How it answers

- With `gps_id` the server keeps its own clock on the microsecond counter, set by every sentence with a fix
  (at the pulse edge when the pulse has been regular for three seconds), and runs on with the measured
  frequency error of the ESP's oscillator when the fix is lost.
- Timestamps carry fractions of a second; receive and transmit times are taken separately. The receive time is
  read when the main loop picks the request up, so a busy loop adds half its delay to the client's error.
- No reply until the first sync, and none once the last sync is older than `max_sync_age`: some SNTP clients
  ignore the "not synchronized" marks of a reply and would take its time anyway.
- Root dispersion starts at 1 ms (pulse) or `accuracy` after each sync and grows by 15 ppm of the time since.
- Only client requests (mode 3, version 1 to 4, at least 48 bytes, from a unicast address and a non-zero port)
  get a reply, never larger than the request.
- Logs go through the ESPHome logger (tag `ntp_server`): sync and pulse changes at INFO, the measured sentence
  delay at INFO, the oscillator's frequency error at DEBUG, each reply at VERBOSE.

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

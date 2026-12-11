# ESP32 Water Leak Detector

A local water-use monitor for a barn, small farm, or other property where
someone wants flow totals, pressure readings, SD-card history, and an alert for
flow that stays above a chosen level. The device is built for an ESP32-C3
SuperMini and serves its dashboard on the local network; it is not a cloud
service or a certified safety alarm.

**Project status: partial hardware bring-up; full hardware verification is
incomplete.** The ESP32-C3 firmware has been built and uploaded. Recent
testing observed a connection to the configured Wi-Fi network, primary/backup
Wi-Fi failover (switching can take time), and access to the dashboard over the
network. These observations do not verify every feature or peripheral. The SD
module, flowmeter, and pressure sensor were not connected during recent
testing.

**Hardware safety hold:** An ESP32-C3 became excessively hot when inserted
into the breadboard. The cause has not been established. Do not power the board
in that breadboard configuration until the electrical problem is diagnosed and
resolved. This observation does not establish that either the board or the
breadboard is defective.

See the [hardware test checklist](docs/HARDWARE_TEST_CHECKLIST.md) for the
checks still needed. Host tests and limited bring-up observations are not full
hardware verification.

## Features

- Flow pulse counting, volume totals, leak alerts, and daily CSV logging:
  implemented in firmware; the flowmeter and SD module were not connected
  during recent testing, so these functions remain hardware-unverified.
- Pressure sampling and conversion for a 150 PSI, 0.5–4.5 V sensor:
  implemented in firmware; the pressure sensor was not connected during
  recent testing, so readings remain hardware-unverified.
- Local dashboard, public status/aggregate history, and token-protected daily
  CSV access: implemented; the dashboard was accessed over the network, but
  individual routes and protected SD operations have not all been verified on
  hardware.
- Wi-Fi primary/backup retry logic: connection and failover have been
  observed; switching can take time. NTP and mDNS behavior are not fully
  verified.
- The host simulator and CMake test suite exercise monitoring, simulated
  storage, and dashboard logic. They do not prove physical hardware behavior.

## Hardware

- ESP32-C3 SuperMini
- Pressure sensor: 150 PSI range, 0.5–4.5 V output, 5 V supply
- Hall-effect flowmeter
- SD card module and supported FAT-formatted card
- Pressure sensor divider: two 10 kΩ resistors and a 100 nF capacitor

The board/module electrical details and pin assignments below are proposals
from the firmware configuration and still need to be checked against the
physical hardware and its datasheets.

## Wiring

The firmware pin assignments are in [`include/config.h`](include/config.h).
They have **not** been confirmed on a physical board.

| Signal | ESP32-C3 SuperMini pin |
| --- | --- |
| Flowmeter pulse | GPIO10 (divider junction) |
| Pressure ADC | A1 / GPIO1 |
| SD SCK | GPIO4 |
| SD MISO | GPIO5 |
| SD MOSI | GPIO6 |
| SD CS | GPIO7 |

### Pressure sensor and divider

Power the pressure sensor from its specified 5 V supply and connect its ground
to ESP32 ground. Do not connect its 0.5–4.5 V output directly to A1 / GPIO1.
Use the verified 10 kΩ/10 kΩ divider and 100 nF filter capacitor:

```text
Sensor OUT (0.5–4.5 V) --[ 10 kΩ ]--+-- A1 / GPIO1 / ADC
                                     |
                           +---------+---------+
                           |                   |
                        [ 10 kΩ ]           [ 100 nF ]
                           |                   |
Sensor GND ----------------+-------------------+-- ESP32 GND
```

With equal 10 kΩ resistors, the divider ratio is **2.0**, matching the
firmware's nominal correction. The ADC node is half the sensor output:
approximately **0.25 V** at 0.5 V sensor output and **2.25 V** at 4.5 V.
The installed 100 nF capacitor filters the ADC node to ground. Firmware uses
raw ADC average **345** (the measured **251.8 mV** ADC node) as its
zero-pressure reference and preserves the sensor's 0.5–4.5 V span for the
150 PSI scale.

**ESP32-C3 GPIO pins are 3.3 V only.** Never apply 5 V to an ESP32 pin.

### Flowmeter and SD module

The firmware's flow pulse counter remains on GPIO10. The proposed flowmeter
connections and three-resistor divider are:

- Red → ESP32 5V
- Black → ESP32 GND
- Yellow → 4.7 kΩ resistor → GPIO10 junction
- GPIO10 junction → one 22 kΩ resistor → GND
- GPIO10 junction → a second 22 kΩ resistor → GND

The two 22 kΩ resistors are in parallel, giving an equivalent lower resistance
of 11 kΩ:

```text
Flowmeter red (5V)  ------------------- ESP32 5V
Flowmeter black (GND) ----------------- ESP32 GND
Flowmeter yellow --[ 4.7 kΩ ]--+------- GPIO10
                               |
                    +----------+----------+
                    |                     |
                 [ 22 kΩ ]             [ 22 kΩ ]
                    |                     |
                    +----------+----------+
                               |
                              GND
```

**Voltage check:** With a nominal 5 V high signal, this divider calculates to
`5 × 11 / (4.7 + 11) ≈ 3.50 V`, not 3.09 V. That is above the ESP32-C3's
stated 3.3 V GPIO level. Do not connect this exact divider to GPIO10 until the
divider is corrected and the measured voltage is within the GPIO's safe range.
Do not connect a 5 V signal directly to GPIO10 or add an external 3.3 V
pull-up. The firmware's existing internal `INPUT_PULLUP` setting and GPIO10
pulse-counter configuration are unchanged.

Check the SD module's supply and logic-level requirements, pin labels, and
ground before wiring it. The firmware uses SPI pins shown above and does not
automatically format a card.

## Flash partitions

`platformio.ini` selects [`partitions.csv`](partitions.csv) for the ESP32-C3
build. The layout is for a 4 MiB flash device; there is no SPIFFS partition.
Dashboard assets are compiled into firmware, settings and monitor state use
NVS, and measurement logs use the removable SD card.

| Partition | Type | Offset | Size |
| --- | --- | ---: | ---: |
| NVS | data/nvs | `0x9000` | `0x5000` |
| Firmware | app/factory | `0x10000` | `0x3E0000` (4,063,232 bytes) |
| Core dump | data/coredump | `0x3F0000` | `0x10000` |

The reserved range from `0x0` to `0x9000` contains the bootloader, partition
table, and alignment gap. Firmware updates must be performed over USB/serial.

## Fresh clone setup

1. Make a local credentials header from the example:

   ```sh
   cp include/secrets.example.h include/secrets.h
   ```

   Set the primary Wi-Fi credentials, backup password, and any local
   overrides in `include/secrets.h`. The example uses placeholder SSIDs; do
   not put real network names or passwords in tracked files. The local header
   is ignored by Git.

2. Configure ntfy leak notifications:

   - Generate a unique topic name locally:

     ```sh
     openssl rand -hex 16
     ```

   - Subscribe to that topic name in the ntfy mobile app.
   - Set the same value as `WATER_NTFY_TOPIC` in the local
     `include/secrets.h`. Leave it empty to keep notifications disabled.
   - Keep the topic name out of Git and logs. ntfy.sh topics are not
     password-protected by default; anyone who learns the topic can read or
     publish to it.

   The ESP32 publishes over certificate-verified HTTPS after Wi-Fi and system
   time are available. It sends one notification when the existing leak
   detector starts an alert; alert clear, pressure faults, and device-offline
   events do not send notifications. The configured leak threshold and
   duration are unchanged. Delivery waits up to two minutes for network and
   system time, then makes at most three publish attempts. Failed alerts are
   logged but are not persisted across a reboot.

3. Generate a storage API token and enter its output as
   `WATER_STORAGE_API_TOKEN` in `include/secrets.h`:

   ```sh
   openssl rand -hex 24
   ```

   Keep the generated value private. It is sent over plain HTTP, so it only
   reduces casual access on a trusted local network; it is not a substitute
   for encrypted transport.

## Build, test, and USB upload

The development environment is Linux Mint with VS Code and PlatformIO. Build
and test the host version with CMake and a C++17 compiler:

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The CMake native test executable passes; these are host tests, not hardware
tests. `pio test -e native` builds but currently reports zero test cases, so
use the CMake commands above to run the native test suite.

Build the ESP32-C3 firmware:

```sh
pio run -e esp32-c3-supermini
```

The firmware has already been uploaded during bring-up. Do not power the board
while it is inserted in the breadboard configuration described in the safety
hold above. Only after that electrical problem has been resolved and the
pre-power checks in the hardware checklist are complete, connect the board by
USB to upload firmware:

```sh
pio run -e esp32-c3-supermini -t upload
```

On Linux, list serial devices and open the monitor at the configured 115200
baud. Replace `/dev/ttyACM1` with the ESP32 device shown on your system:

```sh
pio device list
pio device monitor -e esp32-c3-supermini -p /dev/ttyACM1
```

### Host simulator

The native executable can generate simulated measurements and dashboard
preview files. For example:

```sh
./build/water_monitor --pulses-per-liter 330 \
  --start-utc 2026-11-30T23:58:00Z --output-dir sim-data
```

`330` pulses per liter is an uncalibrated starting value, not a confirmed
flowmeter calibration. The simulator accepts settings such as
`--constant-flow-lpm`, `--duration-seconds`, `--sample-seconds`,
`--timezone-offset-minutes`, `--minimum-pulse-width-us`,
`--leak-min-flow-lpm`, `--leak-continuous-hours`, and
`--leak-max-gap-minutes`.
It writes daily CSV files and preview assets (`status.json`, one-hour,
24-hour, and 14-day history JSON, `index.html`, and `chart.js`) in the output
directory.
The settings file is `water_settings.txt` in that directory unless
`--settings-file` is supplied. This is simulated data; it does not exercise
the SD card or sensors. The supported options are shown in the simulator
examples above; the current `--help` argument is not functional.

The simulator can verify leak notification generation without contacting
ntfy.sh or sending a phone notification:

```sh
./build/water_monitor --constant-flow-lpm 0.63 \
  --duration-seconds 10800 --sample-seconds 60 \
  --ntfy-topic simulator-topic --output-dir /tmp/water-ntfy-sim
```

With the current default leak settings, this produces one simulated ntfy
request after the sustained-flow duration; the request is printed but not sent.

## Dashboard and API

The device serves a plain-HTTP dashboard. On the local network, open the
device's IP address in a browser. The example hostname is
`http://barn-water.local/` on networks that support mDNS.

Public GET routes:

- `/` — dashboard page.
- `/chart.js` — locally compiled chart renderer.
- `/api/status` — current flow, pressure, leak, Wi-Fi profile status, SD, and
  storage status.
- `/api/history?range=1m`, `/api/history?range=1h`,
  `/api/history?range=24h`, or `/api/history?range=14d` — aggregate flow
  history (10-second buckets for the last minute, 1-minute buckets for one hour,
  5-minute buckets for 24 hours, and hourly buckets for 14 days). History
  points include average flow and the exact pulse count in each bucket.

The flow chart can be panned horizontally to inspect older points. Hover or
tap a point to see its timestamp, flow rate, and pulse count.

The dashboard refresh interval can be selected as 2 or 4 seconds; it defaults
to 2 seconds. The firmware samples every 2 seconds so new sensor readings are
available at the faster setting. Dashboard measurements are displayed to a
maximum of three decimal places.

Routes that require the `X-Storage-Token` request header:

- `GET /api/day?date=YYYY-MM-DD` — daily samples and total.
- `GET /api/export?date=YYYY-MM-DD` — export a daily CSV.
- `POST /api/import?date=YYYY-MM-DD` — import CSV in the request body.

If `WATER_STORAGE_API_TOKEN` is empty, these protected routes return HTTP 503
and report that the storage API is disabled. If a token is configured but the
header is missing or incorrect, they return HTTP 401. The dashboard has no
token-entry field. CSV imports are limited to 32 KiB, validated, and do not
replace an existing daily file.

The dashboard and aggregate history are public and read-only. There is no
settings editor. Invalid route parameters and unsupported routes are rejected.

All device HTTP routes use the same `ReliableWebServer` socket writer. It
accounts for partial writes, waits and retries on temporary no-progress writes
within a bounded interval, and logs attempted versus successfully written
bytes when a response is incomplete. The dashboard page has been accessed over
the network; this does not verify every route, large response, or disconnect
condition.

The board uses its built-in 2.4 GHz Wi-Fi. The firmware tries the configured
primary profile and then its backup, with retry/backoff logic. Primary/backup
failover has been observed, though switching can take time. The dashboard and
serial startup status report connection/profile state without exposing the
configured SSIDs or passwords.

If the firmware cannot join both configured Wi-Fi profiles after bounded
retry/backoff, it starts
a password-protected `WaterMonitor-xxxxxx` hotspot for direct dashboard
access. Its random password is printed to the serial console at 115200 baud.
Connect a phone or computer to that hotspot and open the URL printed on serial
(normally `http://192.168.4.1/`); the hotspot does not provide internet access.
SD storage and sensor hardware are not required to view the dashboard.

If the hotspot is not visible, the dashboard can be served over USB instead.
On Linux Mint, first use `pio device list` to identify the serial port. Close
the serial monitor before starting the bridge, since it also opens the serial
device. From the repository root, run:

```sh
pio device list
~/.platformio/penv/bin/python scripts/serial_dashboard_bridge.py \
  --port /dev/ttyACM1
```

Replace `/dev/ttyACM1` with the device shown on your system. Then open
`http://127.0.0.1:8000/`. The bridge binds only to this computer and reads live
status frames from the ESP32 over USB. Keep the board connected; history is
unavailable over the bridge without an SD card. The PlatformIO Python
environment must have `pyserial` installed.

**Windows (PowerShell only):** With the ESP32 connected to COM3, run:

```powershell
& "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" `
  scripts\serial_dashboard_bridge.py --port COM3
```

Then open `http://127.0.0.1:8000/`. The page reports live device readings, not
simulated water use. With no flow or pressure sensors attached, their live
readings reflect the missing hardware.

## Leak detection

The compiled defaults in `MonitorSettings` in `include/config.h` are:

- Minimum flow: **0.5 L/min**
- Continuous duration before an alert: **2 hours**
- Maximum tolerated gap: **5 minutes**

Flow must be greater than the threshold to count as a leak candidate. A gap
within the configured allowance preserves the candidate; a longer gap resets
it or ends an active alert. The defaults are starting values, not calibrated
or approved settings. They can be changed in `include/config.h`; stored NVS
settings can override defaults. There is currently no public settings editor.

Other uncalibrated values include `pulsesPerLiter` (330 by default) and the
minimum pulse width (0 microseconds, so filtering is disabled by default).
Choose these only after measuring the actual flowmeter signal and comparing
flow totals to a known volume.

The firmware samples every 2 seconds. Daily CSV logs are written to
the SD card; before network time is available, the firmware uses an uptime
log name. If the SD card is unavailable or logging falls behind, monitoring
continues but some samples may not be logged.

## Security notes and known limitations

- The dashboard uses **plain HTTP**, not HTTPS. Keep the device on a trusted
  local network and **never port-forward it to the internet**.
- There is **no dashboard login**. The storage token protects only daily
  detail and CSV import/export; it is transmitted without encryption.
- Public status and aggregate history require no token.
- There is no settings editor page or public settings API.
- The ESP32 SD adapter mounts the card over SPI without formatting it, appends
  daily CSV rows, flushes writes, and verifies appended data by reading it back.
  It validates an existing log's header and separates a new append from an
  unterminated final record; this does not restore the partial record. The SD
  module was not connected during recent testing, so logging, this handling,
  and CSV import/export have not been hardware-verified. The writer has a
  12-sample queue (about 24 seconds at the 2-second sampling interval). If it
  fills during a storage problem, samples can be dropped while water monitoring
  continues.
- Monitor state is saved periodically, not after every measurement, so a
  power loss can lose recent state.
- An unconnected pressure ADC pin can float and appear to have a plausible
  voltage. The firmware has no reliable sensor-presence detection; an
  in-range reading does not prove that a pressure sensor is attached.
- Flowmeter output voltage/polarity, pulse calibration and filter width,
  pressure divider/calibration, SD module compatibility, mDNS, and physical
  pin behavior need hardware measurements. Wi-Fi connection and failover have
  been observed but are not full Wi-Fi verification.
- Native tests do not verify ESP32 GPIO, ADC, NVS, SD, or physical pin behavior.
- Never commit `include/secrets.h`, the storage token, or passwords.

See [`docs/HARDWARE_TEST_CHECKLIST.md`](docs/HARDWARE_TEST_CHECKLIST.md) for
the pre-power and functional checks. Until those checks pass on the actual
hardware, the project remains **hardware-unverified**.

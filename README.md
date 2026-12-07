# ESP32 Water Leak Detector

A local water-use monitor for a barn, small farm, or other property where
someone wants flow totals, pressure readings, SD-card history, and an alert for
flow that stays above a chosen level. The device is built for an ESP32-C3
SuperMini and serves its dashboard on the local network; it is not a cloud
service or a certified safety alarm.

**Project status: hardware is unverified.** Software builds and host tests do
not prove wiring, sensor readings, SD-card operation, Wi-Fi behavior, or OTA
recovery. Nothing is release-ready until the actual board and peripherals pass
the [hardware test checklist](docs/HARDWARE_TEST_CHECKLIST.md).

## Features

- Flow pulse counting, volume totals, and daily CSV logging to SD:
  **implemented, not yet hardware-verified**.
- Pressure sampling and conversion for a 150 PSI, 0.5–4.5 V sensor:
  **implemented, not yet hardware-verified**.
- Leak alerts using configurable flow, duration, and gap settings:
  **implemented, not yet hardware-verified**.
- Local dashboard, public status/aggregate history, and token-protected daily
  CSV access: **implemented, not yet hardware-verified**.
- Wi-Fi primary/backup retry logic, NTP time sync, and mDNS:
  **implemented, not yet hardware-verified**.
- Signed-release OTA checking, image verification, dual-slot installation,
  and startup rollback validation: **implemented, not yet hardware-verified**.
- Host simulator and native tests for the monitoring, storage, dashboard, and
  update logic: **implemented, not yet hardware-verified**. Native tests do not
  exercise physical hardware or prove real OTA/rollback behavior.

## Hardware

- ESP32-C3 SuperMini
- Pressure sensor: 150 PSI range, 0.5–4.5 V output, 5 V supply
- Hall-effect flowmeter
- SD card module and supported FAT-formatted card
- Voltage divider for the pressure sensor output: 5.1 kΩ and 10 kΩ resistors

The board/module electrical details and pin assignments below are proposals
from the firmware configuration and still need to be checked against the
physical hardware and its datasheets.

## Wiring

The firmware pin assignments are in [`include/config.h`](include/config.h).
They have **not** been confirmed on a physical board.

| Signal | ESP32-C3 SuperMini pin |
| --- | --- |
| Flowmeter pulse | GPIO10 |
| Pressure ADC | GPIO0 |
| SD SCK | GPIO4 |
| SD MISO | GPIO5 |
| SD MOSI | GPIO6 |
| SD CS | GPIO7 |

### Pressure sensor and divider

Power the pressure sensor from its specified 5 V supply and connect its ground
to ESP32 ground. Do not connect its 0.5–4.5 V output directly to GPIO0. Use the
divider below, with the 5.1 kΩ resistor on the sensor side and the 10 kΩ
resistor from the ADC node to ground:

```text
Sensor OUT (0.5–4.5 V) --[ 5.1 kΩ ]--+-- GPIO0 / ADC
                                      |
                                   [ 10 kΩ ]
                                      |
Sensor GND --------------------------+-- ESP32 GND
```

The divider ratio is `(5.1 kΩ + 10 kΩ) / 10 kΩ = 1.51`, matching the
configured correction in `include/config.h`. Expected ADC-node voltages are
about **0.33 V** at a 0.5 V sensor output and **2.98 V** at a 4.5 V output.
These are calculated values, not measured readings. Confirm the resistor
values and measure the ADC node before connecting it.

**ESP32-C3 GPIO pins are 3.3 V only.** Never apply 5 V to an ESP32 pin.

### Flowmeter and SD module

The flow input uses GPIO10 with an internal pull-up. **Measure and identify
the flowmeter's output circuit, voltage, and pulse polarity before connecting
it.** Do not connect an unknown or 5 V output directly to GPIO10. Use a
3.3 V-compatible interface or level shifter if the measured output requires
one.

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
| OTA metadata | data/ota | `0xE000` | `0x2000` |
| OTA slot 0 | app/ota_0 | `0x10000` | `0x1F0000` (2,031,616 bytes) |
| OTA slot 1 | app/ota_1 | `0x200000` | `0x1F0000` (2,031,616 bytes) |
| Core dump | data/coredump | `0x3F0000` | `0x10000` |

The reserved range from `0x0` to `0x9000` contains the bootloader, partition
table, and alignment gap. Each OTA image must fit in one `0x1F0000` slot.

## Fresh clone setup

1. Make a local credentials header from the example:

   ```sh
   cp include/secrets.example.h include/secrets.h
   ```

   Set the primary Wi-Fi credentials, backup password, and any local
   overrides in `include/secrets.h`. The example's non-secret backup network
   name is `J&J`; do not put real network names or passwords in tracked files.
   The local header is ignored by Git.

2. Generate a storage API token and enter its output as
   `WATER_STORAGE_API_TOKEN` in `include/secrets.h`:

   ```sh
   openssl rand -hex 24
   ```

   Keep the generated value private. It is sent over plain HTTP, so it only
   reduces casual access on a trusted local network; it is not a substitute
   for encrypted transport.

3. For OTA, create an ECDSA P-256 signing keypair in a private directory
   outside the repository. Keep the private key offline and do not commit it:

   ```sh
   mkdir -p "$HOME/.config/water-monitor/ota"
   chmod 700 "$HOME/.config/water-monitor/ota"
   openssl ecparam -name prime256v1 -genkey -noout \
     -out "$HOME/.config/water-monitor/ota/ota-signing-private.pem"
   openssl pkey \
     -in "$HOME/.config/water-monitor/ota/ota-signing-private.pem" \
     -pubout -out "$HOME/.config/water-monitor/ota/ota-signing-public.pem"
   cp include/ota_trust.example.h include/ota_trust.h
   ```

   Put the public key in `WATER_OTA_PUBLIC_KEY_PEM` in the ignored local
   `include/ota_trust.h`. Check that its manifest URL and HTTPS root CA match
   the release host. Set `WATER_FIRMWARE_VERSION` for each firmware release.
   The private key stays outside the repository.

   OTA is disabled in a clean clone: the local `ota_trust.h` is absent and the
   tracked example has no signing public key. The updater also requires a
   non-empty public key and HTTPS root CA. Creating the header alone does not
   enable updates.

## Build, test, and first USB flash

Build and test the host version with CMake and a C++17 compiler:

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

Build the ESP32-C3 firmware without uploading it:

```sh
pio run -e esp32-c3-supermini
```

Only after reviewing the wiring and completing the relevant pre-power checks
in the hardware checklist, connect the board by USB and perform the first
flash:

```sh
pio run -e esp32-c3-supermini -t upload
pio device monitor -e esp32-c3-supermini
```

The upload command writes firmware to the board. It has not been run as part
of this documentation update.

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
`--leak-max-gap-minutes`. Use `./build/water_monitor --help` for its options.
It writes daily CSV files and preview assets (`status.json`, 24-hour and
14-day history JSON, `index.html`, and `chart.js`) in the output directory.
The settings file is `water_settings.txt` in that directory unless
`--settings-file` is supplied. This is simulated data; it does not exercise
the SD card or sensors.

## Dashboard and API

The device serves a plain-HTTP dashboard. On the local network, open the
device's IP address in a browser. The example hostname is
`http://barn-water.local/` on networks that support mDNS.

Public GET routes:

- `/` — dashboard page.
- `/chart.js` — locally compiled chart renderer.
- `/api/status` — current flow, pressure, leak, Wi-Fi profile status, SD, and
  OTA status.
- `/api/history?range=24h` or `/api/history?range=14d` — aggregate history
  (5-minute buckets for 24 hours and hourly buckets for 14 days).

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
settings editor or firmware-update action in the dashboard/API; the page only
shows OTA status. Invalid route parameters and unsupported routes are rejected.

The board uses its built-in 2.4 GHz Wi-Fi. The firmware tries the configured
primary profile and then its backup, with retry/backoff logic. The dashboard
and serial startup status report connection/profile state without exposing
the configured SSIDs or passwords.

If the firmware cannot join both configured Wi-Fi profiles after bounded
retry/backoff, it starts
a password-protected `WaterMonitor-xxxxxx` hotspot for direct dashboard
access. Its random password is printed to the serial console at 115200 baud.
Connect a phone or computer to that hotspot and open the URL printed on serial
(normally `http://192.168.4.1/`); the hotspot does not provide internet access.
SD storage and sensor hardware are not required to view the dashboard.

If the hotspot is not visible, the dashboard can be served over USB instead.
With the ESP32 connected to COM3, run this from PowerShell:

```powershell
& "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" `
  scripts\serial_dashboard_bridge.py --port COM3
```

Then open `http://127.0.0.1:8000/`. The bridge binds only to this computer and
reads live status frames from the ESP32 over USB. Keep the board connected; the
page reports current readings, while history remains unavailable without an SD
card. With no flow or pressure sensors attached, live readings will reflect
that missing hardware rather than simulated water use.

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

The device samples every 10 seconds by default. Daily CSV logs are written to
the SD card; before network time is available, the firmware uses an uptime
log name. If the SD card is unavailable or logging falls behind, monitoring
continues but some samples may not be logged.

## Signed OTA and release steps

The ESP32 updater checks the configured release manifest over HTTPS, verifies
its ECDSA/SHA-256 signature, board and version, then checks the image size and
SHA-256 while writing to the inactive OTA slot. It starts after essential
network and monitoring tasks have started and a monitoring sample cycle has
completed. A pending image is confirmed only after startup validation. The
dashboard reports update status but cannot start an update. The host update
simulator uses test data and a fake signature verifier; it does not perform a
real update.

To prepare a release:

1. Configure the local trust header and bump `WATER_FIRMWARE_VERSION`.
2. Build the `esp32-c3-supermini` firmware and record its exact byte size and
   lowercase SHA-256 digest.
3. Create a manifest payload with `version`, `board_name`,
   `firmware_filename`, `size`, and `sha256` fields. Use board name
   `esp32-c3-supermini`; sign the exact payload without a trailing newline.
4. Sign it using the offline private key, for example:

   ```sh
   openssl dgst -sha256 -sign \
     "$HOME/.config/water-monitor/ota/ota-signing-private.pem" \
     -out signature.der payload
   ```

5. Add the DER signature's lowercase hexadecimal value as the manifest's
   `signature` field. Publish the firmware and the manifest named
   `esp32-c3-supermini.manifest` as assets in the same GitHub release. The
   configured manifest URL must point to that release asset.

The updater accepts only a newer version and requires the downloaded image
length to match the signed manifest exactly. A connected device checks
immediately when its updater starts and then periodically. **A real signed
update, boot confirmation, rollback, and recovery have not been tested on
hardware.** Do not rely on OTA as the only recovery path.

## Security notes and known limitations

- The dashboard uses **plain HTTP**, not HTTPS. Keep the device on a trusted
  local network and **never port-forward it to the internet**.
- There is **no dashboard login**. The storage token protects only daily
  detail and CSV import/export; it is transmitted without encryption.
- Public status and aggregate history require no token.
- There is no settings editor page or public settings API.
- The SD writer has a 12-sample queue (about two minutes at the default
  sampling interval). If it fills during a storage problem, samples can be
  dropped while water monitoring continues; storage recovery needs hardware
  testing.
- Monitor state is saved periodically, not after every measurement, so a
  power loss can lose recent state.
- An unconnected pressure ADC pin can float and appear to have a plausible
  voltage. The firmware has no reliable sensor-presence detection; an
  in-range reading does not prove that a pressure sensor is attached.
- Flowmeter output voltage/polarity, pulse calibration and filter width,
  pressure divider/calibration, SD module compatibility, Wi-Fi/mDNS, and
  physical pin behavior need hardware measurements.
- Native tests do not verify ESP32 GPIO, ADC, NVS, SD, TLS, cryptographic
  verification, actual OTA installation, or boot rollback.
- Never commit `include/secrets.h`, `include/ota_trust.h`, the storage token,
  passwords, or the OTA private key.

See [`docs/HARDWARE_TEST_CHECKLIST.md`](docs/HARDWARE_TEST_CHECKLIST.md) for
the pre-power, functional, OTA, and recovery checks. Until those checks pass
on the actual hardware, the project remains **hardware-unverified and not
release-ready**.

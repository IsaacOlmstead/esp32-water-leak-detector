# ESP32 Water Leak Detector

The host build exercises flow calculation, daily CSV logging, state recovery,
leak alerts, a read-only dashboard, and the release-update state machine. The
ESP32-C3 target also samples the configured flow input, stores monitor totals in
NVS, logs samples to SD, and serves live status. OTA requires a locally
configured public key and a published signed manifest/firmware. All board,
sensor, SD-module, and OTA-install behavior remains **UNVERIFIED** until tested
on the actual hardware.

## Fresh checkout: private setup

1. Make a private credentials header and fill in `WATER_WIFI_SSID`,
   `WATER_WIFI_PASSWORD`, and `WATER_WIFI_BACKUP_PASSWORD`. The example sets
   the backup SSID to `J&J`; its password belongs only in the ignored local
   header.

   ```sh
   cp include/secrets.example.h include/secrets.h
   ```

2. Generate a storage API token and put the generated output in the
   `WATER_STORAGE_API_TOKEN` definition in `include/secrets.h`:

   ```sh
   openssl rand -hex 24
   ```

   Keep the output private. It protects daily-history reads and SD CSV
   import/export via the `X-Storage-Token` request header; the dashboard has no
   token-entry field. An empty value disables those routes.

3. Keep the OTA signing private key outside the repository. Create the keypair
   in a private directory, then copy the tracked trust example to the ignored
   local trust header:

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

   Copy the public key into `WATER_OTA_PUBLIC_KEY_PEM` in `include/ota_trust.h`.
   The example already supplies the current HTTPS root CA; verify it matches
   your release host. Never copy the private key into the repository. OTA
   checking/installing stays disabled until the local `ota_trust.h` contains
   a nonempty signing public key and root CA. A clean checkout with only
   example headers still builds, but cannot install OTA releases.

## Host build and tests

Requirements: a C++17 compiler and CMake.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

Run the default two-minute flow profile across midnight:

```sh
./build/water_monitor --pulses-per-liter 330 \
  --start-utc 2026-11-30T23:58:00Z --output-dir sim-data
```

The `330` value is only an example and is **UNCALIBRATED**. The meter's
`F = 5.5 * Q` formula implies 330 pulses/L only if `F` is frequency in Hz and
the formula applies to this meter's output. Confirm that with its datasheet or
calibration before using it on hardware.

Useful simulator options:

- `--duration-seconds N`, `--sample-seconds N` (default 120 and 10)
- `--timezone-offset-minutes N` for a fixed UTC offset (default 0)
- `--wifi-unavailable`, `--sd-unavailable`, `--clock-unavailable`
- `--restart-after N` to reload saved lifetime/daily state after N samples
- `--constant-flow-lpm N` to make deterministic test flow
- `--no-pulse-below-flow-lpm N` to model a sensor deadband
- `--sim-pulse-width-us N` and `--minimum-pulse-width-us N` to exercise the
  pulse-width filter; the default synthetic width is a simulator fixture, not
  a measurement of the actual sensor
- `--current-version X.Y.Z --available-version X.Y.Z` for basic version
  comparison only

The synthetic demand profile stays around 2–3 L/min overnight and creates brief
daytime peaks up to 40 L/min, based on the barn flow estimates. A setting file
`water_settings.txt` is loaded from the output directory and written back with
the effective settings. Use `--settings-file PATH` to select another file.
Settings are validated and default to:

- `pulses_per_liter=330` (**UNCALIBRATED**)
- no frequency offset; set to `3` for the optional `F = 5.5 * Q - 3` model
- minimum pulse width 0 us; sample interval 10 s; UTC offset 0 minutes
- leak threshold 0.5 L/min and maximum tolerated gap 5 minutes
  (**UNVERIFIED starting values**); leak duration 2 hours

Configuration options also include `--frequency-offset-hz`,
`--leak-min-flow-lpm`, `--leak-continuous-hours`, and
`--leak-max-gap-minutes`. A leak candidate begins when measured flow is above
the configured threshold. Gaps at or below the maximum gap are tolerated and
count as elapsed wall time; a longer observed gap resets the candidate. The
CSV's `leak_event` column records `start` and `end` rows. The event is logged
on the local date of that sample.

Each sample's pulse count is attributed wholly to the local date of its ending
timestamp. An interval crossing midnight therefore belongs to the new day.
`uptime_seconds` is per boot: it advances across midnight, resets to zero at a
simulated restart, and begins at zero for each simulator invocation.
`boot_count` increments on process start and simulated restart. Lifetime and
daily totals are restored from `water_state.txt`; the simulator appends daily
CSV files named `water_YYYY-MM-DD.csv`. These files are host simulation output,
not evidence of SD-card behavior.

## Dashboard and local preview

The host-testable dashboard data layer streams daily CSV rows; it does not load
all log files into memory. It provides current status, 5-minute buckets for
the last 24 hours, hourly buckets for the last 14 days, 14 daily totals, and a
validated per-day endpoint. Missing/corrupt/unterminated rows are ignored.
`GET /`, `/api/status`, and aggregate history routes are public and read-only.
Detailed day reads and CSV import/export require the `X-Storage-Token` header.
The device serves plain HTTP; keep it on a trusted local network and never
port-forward it to the internet. There are no settings or firmware-update
actions in the web UI or API. Routes include `/api/history?range=24h`,
`/api/history?range=14d`, `/api/day?date=YYYY-MM-DD`,
`/api/export?date=YYYY-MM-DD`, and `POST /api/import?date=YYYY-MM-DD`.
Invalid dates, ranges, extra parameters, and unsupported methods are rejected.

The simulator writes `status.json`, `history.json` (14 days),
`history-24h.json`, `index.html`, and `chart.js` beside the CSV files. To build,
simulate, and preview:

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
./build/water_monitor --output-dir sim-data \
  --start-utc 2026-11-30T23:58:00Z
cd sim-data
python3 -m http.server 8000
```

Open <http://127.0.0.1:8000/>. The page requests the same `/api/*` routes as
the device first, then uses generated static JSON when served by Python's
basic HTTP server. The local `chart.js` is the project's own pinned canvas
renderer, `BarnWaterChart 1.0.0`; its source is compiled into the ESP32
firmware and also written into simulator output. The chart script is
approximately 1.2 KB (uncompressed); dashboard HTML is approximately 5.0 KB.
They are compiled as firmware read-only string data and served locally—there
is no CDN or runtime download. This keeps preview and firmware assets in sync
without adding compression/build tooling.

## Hardware interfaces and verification limits

`PulseCounter`, `Clock`, `Storage`, `TimeSync`, and `SettingsStore` define
host-testable interfaces. The firmware counts rising edges on configured
GPIO10, samples every 10 seconds, uses NTP when available, tracks leak
thresholds, and appends daily CSV records to the SD card. Monitor totals and
boot count are stored in NVS; totals are saved about once per minute, so a
power loss can lose recent state. Monitor settings use a compact versioned NVS
record; if it is absent or invalid, validated compiled defaults are used.

The SD adapter explicitly initializes SPI on GPIO4/5/6/7, mounts without
formatting, validates existing daily-log headers, flushes and checks writes,
and verifies appended bytes by reading them back. A failed/missing card is
retried every 30 seconds. SD operations run in a separate task; a 12-sample
queue buffers about two minutes, after which dropped log samples are reported
on the dashboard while monitoring continues. NVS state updates and the
dashboard task also run independently. CSV logs are written as
`/water_YYYY-MM-DD.csv`, or `/water_uptime.csv` before NTP time is available.
Aggregate history is public; daily detail, export, and import require the
storage token. Imports are limited to 32 KiB, validate the CSV header and
records, and never replace an existing daily file. Exports are limited to
32 KiB and use a verified temporary file plus a backup while replacing
`/water_export.csv`. Incomplete final log lines are ignored.

For hardware setup, confirm the SD module's supply and logic-level
requirements, share ground, and use a supported FAT-formatted card. The
firmware never formats a card or deletes existing logs on mount/read failure.
On an SD error, inspect the concise dashboard status and the local serial
diagnostic, then check card seating, power, SPI pin labels, and the card
filesystem. Arduino's SD `File.flush()` and `File.close()` APIs return no
status; the adapter checks write count, handle/size state, and reads appended
bytes back after close.

The ESP32 pulse adapter can reject pulses shorter than the configurable minimum
high time. The existing default is zero microseconds (filter disabled) until the
actual sensor's pulse width is measured and configured. The pressure ADC is
sampled on GPIO0 using averaged `analogReadMilliVolts` readings and the
configured divider/calibration, but the pressure sensor, resistor values,
voltage scaling, and readings remain **UNVERIFIED** until measured on the
hardware. Signal polarity, pulse voltage/conditioning, SD-module wiring,
filesystem compatibility, NTP, and timing accuracy also need physical
verification. A successful build does not verify any of these.

The Arduino network task starts Wi-Fi separately, serves the dashboard,
advertises mDNS, and prints its IP/hostname over serial. The status route
reports current monitor/SD/OTA state. The dashboard HTTP server is not an
updater: firmware checking/installing runs separately, there is no firmware
download/install route in the web UI or API, and plain HTTP must never be used
for an update.

Host tests cover state reloads and corruption handling, midnight rollover and
daily CSV reconciliation, incomplete final CSV records, transactional state and
settings saves, oversized/malformed imports, per-boot uptime/boot count,
settings validation and persistence, leak threshold/duration/gaps/midnight,
the simulated pulse deadband/filter, dashboard streaming/history/route
validation and credential-field privacy, update validation, and continued
simulated monitoring during storage/update failures. The ESP32 SD, GPIO, NVS,
TLS, cryptographic verification, boot rollback, and real OTA install paths are
not exercised by native tests.

## Wi-Fi setup and dashboard security

The ESP32-C3 SuperMini supports **2.4 GHz Wi-Fi only**. Make a private local
copy of the ignored credentials header before flashing:

```sh
cp include/secrets.example.h include/secrets.h
```

Set `WATER_WIFI_SSID` and `WATER_WIFI_PASSWORD` in `include/secrets.h`. The
firmware tries that primary network first, then the backup profile whose SSID
defaults to `J&J`. Set `WATER_WIFI_BACKUP_PASSWORD` privately in the ignored
`include/secrets.h`; the tracked example contains only an empty password
placeholder. Connection attempts use bounded retries and backoff, and a
connected backup is not displaced by primary-network retries. Never paste
credentials into logs or commit `include/secrets.h`. The mDNS host defaults to
`barn-water`, reachable as
`http://barn-water.local/` on a compatible LAN; override
`WATER_MDNS_HOSTNAME` in the local secrets header if needed. The serial startup
message reports only the assigned IP and hostname, never the SSID or password.
The dashboard reports only whether the device is connecting to or connected
through the primary or backup profile, never the SSID or password. The firmware
has not been tested on physical hardware.

The dashboard page, status endpoint, and aggregate history are public and
read-only. Detailed day reads, CSV export, and CSV import require the storage
token configured privately as `WATER_STORAGE_API_TOKEN`; when it is empty,
those routes are disabled. The token is sent over plain HTTP, so use these
routes only on a trusted local network and never port-forward the device to
the internet. Responses contain no Wi-Fi SSIDs, passwords, signing keys, or
detailed logs. SD-card status, concise actionable errors, OTA progress, and
generic OTA failure reasons are visible; detailed diagnostics remain on the
serial log.

## ESP32-C3 SuperMini wiring proposal — UNVERIFIED

The following is a starting pin assignment from the supplied SuperMini pin
information, not a confirmed physical wiring test. Check the board silkscreen
and module pin labels before connecting power:

| Device signal | ESP32-C3 pin | Wiring notes |
| --- | --- | --- |
| GREDIA GR-108 pulse | GPIO10 | Interrupt input. Power meter from 5 V as specified; its output voltage/pull-up is **UNVERIFIED**. Do not feed a 5 V pulse into GPIO. Use a 3.3 V-compatible open-collector pull-up or a suitable level shifter after confirming the sensor output circuit. |
| Hoypeyfiy pressure analog | GPIO0 / ADC1 | Sensor supply 5 V; connect grounds. The 0.5–4.5 V output must pass through a divider before the 3.3 V ADC. The configured starting divider is 5.1 kΩ signal-to-ADC and 10 kΩ ADC-to-GND (ratio about 1.51); verify actual resistor values and ADC voltage before use. |
| SD SCK / CLK | GPIO4 | SPI clock |
| SD MISO / DO | GPIO5 | SPI data from card |
| SD MOSI / DI | GPIO6 | SPI data to card |
| SD CS | GPIO7 | SPI chip select |
| SD VCC / GND | Verify module labels | The HiLetgo 3-01-0038 board's supply and logic-level behavior are **UNVERIFIED**. Confirm its documentation and voltage requirements; share ground with the ESP32. |
| Sensor grounds | GND | Common ground is required for signal references. |
| Wi-Fi | Onboard 2.4 GHz radio | No external GPIO pin assignment. Credentials are configured privately in `include/secrets.h`. |

All GPIO assignments in the table are centralized in `include/config.h`.
GPIO2/8/9 (strapping pins) and GPIO18/19 (USB pins) are not assigned to
peripherals. Wi-Fi uses the board's built-in radio and does not consume an
external GPIO.

The GREDIA GR-108 listing gives 330 pulses/L as a starting calibration; it is
marked **UNCALIBRATED** and is configurable through the existing
`pulses_per_liter` setting. Recalibrate after measuring actual dispensed
volume. Its signal circuitry and actual pulse rate remain **UNVERIFIED**.
Pressure conversion uses `P(psi) = (Vout - 0.5) * 150 / 4` after applying
the 1.51 divider correction. The firmware averages eight ADC millivolt readings
and reports a pressure fault outside 0.5–4.5 V. These constants are marked
**UNVERIFIED** in `include/config.h`; check actual voltage scaling and ADC
calibration with a meter. Never connect the transducer's 4.5 V output directly
to an ESP32-C3 pin.

## Release updates

`UpdateSimulator` accepts an injected manifest and in-memory asset; it performs
no network access and never writes firmware to a device. The host simulator
keeps this state machine for testing. The manifest contains
`version`, `board_name`, `firmware_filename`, `size`, `sha256`, and `signature`.
The filename is restricted to a basename and the board name must exactly match
the configured board. Only strictly newer versions are accepted. SHA-256 is
checked, and signature verification is behind `SignatureVerifier`; tests use a
fake verifier and test data, not a production signing key.

On the C3, a separate low-priority task checks the configured GitHub Releases
manifest hourly while connected. GitHub Releases is the update channel; the
updater does not install arbitrary commits from `main`. This keeps updates
versioned and tied to the exact firmware/manifest assets that were signed.
It obtains time using NTP for TLS
certificate checks, accepts HTTPS only (including redirects), verifies a
signed ECDSA/SHA-256 manifest for `esp32-c3-supermini`, then streams the
firmware into the inactive OTA partition while computing SHA-256. It selects
the new image and restarts only after the declared size, digest, signature,
board, version, and target-partition checks pass. Firmware downloads must have
an exact `Content-Length` matching the signed manifest. The ESP32-C3 Arduino
framework configuration enables application rollback; startup defers its
default auto-confirm hook and confirms a pending image only after the network
service is ready and the monitoring task completes a full sample cycle.
Pressure faults and unavailable SD storage do not block confirmation; a failed
task start or incomplete monitoring cycle preserves rollback. A completed
cycle does not prove that the physical flow sensor is connected: the dashboard
reports no pulses until it observes them. The updater is not exposed through
the dashboard and does not use plain HTTP.

OTA is disabled in a clean checkout because the example trust header has no
signing public key. Follow the [fresh-checkout setup](#fresh-checkout-private-setup)
to create the ignored local trust header and keep the ECDSA P-256 private key
outside the repository. Matching signed release assets must also be available.

The example uses
the repository's HTTPS `latest/download/esp32-c3-supermini.manifest` path and
a DigiCert root CA; update those trust settings if you host releases elsewhere.
Set `WATER_FIRMWARE_VERSION` to the version built into each firmware image.
The URL, public key, and CA are trust configuration, not dashboard data.

For each release, build the binary with the correct board environment and
version. Create the signed payload with these exact lines and no trailing
newline:

```text
version=1.1.0
board_name=esp32-c3-supermini
firmware_filename=water-monitor-c3.bin
size=<exact byte count>
sha256=<lowercase SHA-256 of water-monitor-c3.bin>
```

Sign the payload with the offline private key using
`openssl dgst -sha256 -sign "$HOME/.config/water-monitor/ota/ota-signing-private.pem" -out signature.der payload`.
Put the DER signature's lowercase hexadecimal encoding in the manifest as
`signature=<hex>`. Upload the manifest named
`esp32-c3-supermini.manifest` and the firmware file to the same GitHub release.
The updater constructs the firmware asset URL from the manifest URL and the
validated filename. A new image will install automatically at its next hourly
check; the firmware version must be bumped for subsequent releases.

The C3 firmware compiles against the configured dual-slot OTA layout in
[partitions.csv](./partitions.csv). The current build size and remaining OTA
slot space are reported in [docs/partitions.md](./docs/partitions.md). Boot
rollback behavior, power-loss recovery, TLS trust-chain compatibility, memory
use, and actual install/reboot behavior remain **UNVERIFIED** on hardware. Do
not rely on OTA as the only recovery path before those checks pass.

## ESP32-C3 SuperMini firmware

The `esp32-c3-supermini` PlatformIO environment builds an Arduino target for
the C3 (using PlatformIO's `esp32-c3-devkitm-1` board profile with USB CDC).
Wi-Fi, HTTP, mDNS, flow-input, SD logging/history/import/export, and versioned
NVS settings paths compile, but physical operation is **UNVERIFIED**. No
public settings editor is provided. A successful build does not verify radio
connection, memory, SD behavior, HTTP responsiveness, or physical pins. See
the [hardware test checklist](docs/HARDWARE_TEST_CHECKLIST.md) before
connecting sensors or testing OTA on a board.

```sh
pio run -e esp32-c3-supermini
pio run -e esp32-c3-supermini -t upload
pio device monitor -e esp32-c3-supermini
```

Before attempting hardware tests, create `include/secrets.h` as above. The
ESP32 OTA client downloads and installs signed GitHub Release assets once
`include/ota_trust.h` is configured and a matching release is published. The
host update state machine remains a separate simulation; neither update
checking nor installation is exposed through the dashboard web server.

Monitor settings are loaded from a small versioned record in NVS at startup.
An absent or invalid record leaves the configured defaults in use and reports
the issue to the local serial log. The firmware store supports saving validated
settings internally; no public settings editor or settings-import endpoint is
provided.

## Leak detection

The current starting values are **0.5 L/min** minimum flow, **2 hours**
continuous duration, and **5 minutes** maximum tolerated low-flow gap. A leak
candidate starts only when flow is greater than the threshold. A gap at or
below the configured allowance preserves continuity; a longer gap resets the
candidate or ends an active alert. These values are `MonitorSettings` fields,
validated and included in the persisted settings record. They are unchanged
pending hardware observation and user approval; the public dashboard does not
provide a settings control.

### Real-board checks still required — UNVERIFIED

After the board and peripherals arrive, verify the pin labels and voltage
levels first. Then measure memory use while serving the page, page load time,
SD log writes/recovery, and pulse counting/logging while one or more pages
load. Also verify Wi-Fi reconnect, mDNS resolution, 2.4 GHz connectivity,
pressure divider/ADC calibration (the ADC sampling is implemented but not
hardware-verified), flow pulse voltage, pulse-width threshold and calibration,
and SD-card initialization, including history, import, and export. Until those
checks pass, hardware behavior remains **UNVERIFIED**.

## Flash partitions

See [docs/partitions.md](docs/partitions.md) for the configured dual-slot 4 MB
layout and measured firmware headroom.

# ESP32 Water Leak Detector

The host build is the actively testable implementation. It simulates flow,
daily CSV logging, state recovery, leak alerts, a read-only dashboard, and a
release-update state machine. An ESP32-C3 OTA client is implemented separately
from the dashboard server, but requires a release signing key and a published
manifest/firmware before it can update a board; hardware operation remains
**UNVERIFIED**.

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
The read-only routes are `GET /`, `/api/status`, `/api/history?range=24h`,
`/api/history?range=14d`, and `/api/day?date=YYYY-MM-DD`. Invalid dates,
ranges, extra parameters, and non-GET methods are rejected. There are no
settings or update actions in the web UI or API. Treat the dashboard as
publicly readable; do not expose it outside a trusted local network.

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
host-testable interfaces. ESP32 peripheral/data adapters live under
`src/esp32/` and are intentionally **UNVERIFIED** stubs; the Arduino network
scaffold is in the ESP32 section of `src/main.cpp`. It starts Wi-Fi in a
separate low-priority task, serves only the public dashboard routes, advertises
mDNS, and prints its IP/hostname over serial. Its status/history responses
are placeholders until real clock, SD, and monitor adapters are implemented
and checked on the board. The dashboard
HTTP server is not an updater: firmware checking/installing runs separately,
there is no firmware download/install route in the web UI or API, and plain
HTTP must never be used for an update.

Host tests cover state reloads, midnight rollover and daily CSV reconciliation,
per-boot uptime/boot count, settings validation and persistence, leak
threshold/duration/gaps/midnight, the pulse deadband/filter, dashboard
streaming/history/route validation and credential-field privacy, update
validation, and continued monitoring during simulated update failures.

## Wi-Fi setup and dashboard security

The ESP32-C3 SuperMini supports **2.4 GHz Wi-Fi only**. Make a private local
copy of the ignored credentials header before flashing:

```sh
cp include/secrets.example.h include/secrets.h
```

Set `WATER_WIFI_SSID` and `WATER_WIFI_PASSWORD` in `include/secrets.h`.
`WATER_WIFI_PASSWORD` may be `""` for an open network; the barn network is
password-protected, so use its password locally. Never paste credentials into
logs or commit `include/secrets.h`. `include/secrets.example.h` deliberately
contains blank values. The mDNS host defaults to `barn-water`, reachable as
`http://barn-water.local/` on a compatible LAN; override
`WATER_MDNS_HOSTNAME` in the local secrets header if needed. The serial startup
message reports only the assigned IP and hostname, never the SSID or password.
The board-side scaffold has not been tested on physical hardware.

All dashboard pages and API responses are public and read-only: they contain no
Wi-Fi status/details, passwords, SSIDs, keys, or control actions. SD-card
availability and the last sample time remain visible so you can tell whether
logging is current. Do not add credentials or update triggers to the dashboard,
and do not port-forward it to the internet.

## ESP32-C3 SuperMini wiring proposal — UNVERIFIED

The following is a starting pin assignment from the supplied SuperMini pin
information, not a confirmed physical wiring test. Check the board silkscreen
and module pin labels before connecting power:

| Device signal | ESP32-C3 pin | Wiring notes |
| --- | --- | --- |
| GREDIA GR-108 pulse | GPIO10 | Interrupt input. Power meter from 5 V as specified; its output voltage/pull-up is **UNVERIFIED**. Do not feed a 5 V pulse into GPIO. Use a 3.3 V-compatible open-collector pull-up or a suitable level shifter after confirming the sensor output circuit. |
| Hoypeyfiy pressure analog | GPIO0 / ADC1 | Sensor supply 5 V; connect grounds. The 0.5–4.5 V output must pass through a divider before the 3.3 V ADC. A proposed 10 kΩ signal-to-ADC and 20 kΩ ADC-to-GND divider gives about 0.33–3.0 V. This is a safe starting ratio, not a calibrated measurement circuit. |
| SD SCK / CLK | GPIO4 | SPI clock |
| SD MISO / DO | GPIO5 | SPI data from card |
| SD MOSI / DI | GPIO6 | SPI data to card |
| SD CS | GPIO7 | SPI chip select |
| SD VCC / GND | Verify module labels | The HiLetgo 3-01-0038 board's supply and logic-level behavior are **UNVERIFIED**. Confirm its documentation and voltage requirements; share ground with the ESP32. |
| Sensor grounds | GND | Common ground is required for signal references. |

The GREDIA GR-108 listing gives 330 pulses/L as a starting calibration; it is
marked **UNCALIBRATED** and is configurable through the existing
`pulses_per_liter` setting. Recalibrate after measuring actual dispensed
volume. Its signal circuitry and actual pulse rate remain **UNVERIFIED**.
The supplied pressure conversion is
`P(psi) = (Vout - 0.5) * 150 / 4`; actual voltage scaling and ADC calibration
must be checked with a meter. Never connect the transducer's 4.5 V output
directly to an ESP32-C3 pin.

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
board, and version checks pass. The update task is not exposed through the
dashboard and does not use plain HTTP.

**OTA is intentionally disabled until you install your own signing public
key and publish matching assets.** No signing private key is included. Create
a local trust configuration and an ECDSA P-256 signing key:

```sh
cp include/ota_trust.example.h include/ota_trust.h
openssl ecparam -name prime256v1 -genkey -noout -out ota-signing-private.pem
openssl pkey -in ota-signing-private.pem -pubout -out ota-signing-public.pem
```

Copy the contents of `ota-signing-public.pem` into the
`WATER_OTA_PUBLIC_KEY_PEM` raw string in the ignored `include/ota_trust.h`.
Keep `ota-signing-private.pem` offline and do not commit it. The example uses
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
`openssl dgst -sha256 -sign ota-signing-private.pem -out signature.der payload`.
Put the DER signature's lowercase hexadecimal encoding in the manifest as
`signature=<hex>`. Upload the manifest named
`esp32-c3-supermini.manifest` and the firmware file to the same GitHub release.
The updater constructs the firmware asset URL from the manifest URL and the
validated filename. A new image will install automatically at its next hourly
check; the firmware version must be bumped for subsequent releases.

The C3 firmware compiles against the selected board profile's dual-slot OTA
layout. The current build uses 1,080,079 of 1,310,720 bytes (82.4%) in an OTA
slot, leaving about 225 KiB for future changes. Final size can grow when the
SD/sensor adapters are added. Boot rollback behavior, power-loss recovery, TLS
trust-chain compatibility, memory use, and actual install/reboot behavior are
still **UNVERIFIED** on hardware. Do not rely on OTA as the only recovery path
before those checks pass.

## ESP32-C3 SuperMini network scaffold

The `esp32-c3-supermini` PlatformIO environment builds an Arduino target for
the C3 (using PlatformIO's `esp32-c3-devkitm-1` board profile with USB CDC).
Wi-Fi, HTTP, and mDNS startup are scaffolding; API data is explicitly
**UNVERIFIED** and SD/sensor adapters are not implemented. A successful build
does not verify radio connection, memory, SD behavior, HTTP responsiveness,
or physical pins.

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

### Real-board checks still required — UNVERIFIED

After the board and peripherals arrive, verify the pin labels and voltage
levels first. Then measure memory use while serving the page, page load time,
SD read speed/history latency, and pulse counting/logging while one or more
pages load. Also verify Wi-Fi reconnect, mDNS resolution, 2.4 GHz connectivity,
pressure divider/ADC calibration, flow pulse voltage and calibration, and SD
card initialization. Until those checks pass, hardware behavior remains
**UNVERIFIED**.

## Flash partition proposal

See [docs/partitions.md](docs/partitions.md) for a proposed dual-slot 4 MB
layout. It is documentation only and is **not** applied to `platformio.ini`.

# ESP32 Water Leak Detector

The host build is the actively testable implementation. It simulates flow,
daily CSV logging, state recovery, leak alerts, and a release-update state
machine without connecting to Wi-Fi or downloading/installing firmware. The
ESP32-C3 Arduino target currently prints a USB hello; its sensor, SD, clock,
and network adapters are stubs.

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

## Hardware interfaces and verification limits

`PulseCounter`, `Clock`, `Storage`, `TimeSync`, and `SettingsStore` define
host-testable interfaces. ESP32 implementations live under `src/esp32/` and
are compiled only for the ESP32 PlatformIO environment. They are intentionally
stubs marked **UNVERIFIED**. No sensor voltage, signal type, pin, SPI wiring,
or SD module behavior is assumed or implemented. The pin placeholders in
`include/config.h` are `-1` and marked **UNCONFIRMED - check board silkscreen**.

Host tests cover state reloads, midnight rollover and daily CSV reconciliation,
per-boot uptime/boot count, settings validation and persistence, leak
threshold/duration/gaps/midnight, the pulse deadband/filter, update validation,
and continued monitoring during simulated update failures.

## Simulation-only release updates

`UpdateSimulator` accepts an injected manifest and in-memory asset; it performs
no network access and never writes firmware to a device. The manifest contains
`version`, `board_name`, `firmware_filename`, `size`, `sha256`, and `signature`.
The filename is restricted to a basename and the board name must exactly match
the configured board. Only strictly newer versions are accepted. SHA-256 is
checked, and signature verification is behind `SignatureVerifier`; tests use a
fake verifier and test data, not a production signing key.

The state sequence is idle → checking → downloading → verifying →
installed-pending-confirm → confirmed, with simulated rollback if monitoring
startup fails. Checks are scheduled hourly on the simulated clock and advance
one state/chunk per simulator sample. Confirmation requires SD and sensor
startup plus the configured main-loop duration; Wi-Fi is not needed to confirm.
For a future real GitHub Releases updater, publish a board-specific firmware
binary and a signed manifest with the exact asset size and SHA-256. A real
implementation would also require a trusted public-key verifier, authenticated
release retrieval, and hardware rollback testing; none is present here.

## ESP32-C3 SuperMini hello target

The `esp32-c3-supermini` PlatformIO environment currently builds an Arduino
firmware whose USB CDC serial output prints a hello message once per second.
PlatformIO does not provide a dedicated SuperMini profile, so it uses
`esp32-c3-devkitm-1` with USB CDC enabled. A firmware build does not verify USB
output or any hardware function; the board has not been connected.

```sh
pio run -e esp32-c3-supermini
pio run -e esp32-c3-supermini -t upload
pio device monitor -e esp32-c3-supermini
```

## Flash partition proposal

See [docs/partitions.md](docs/partitions.md) for a proposed dual-slot 4 MB
layout. It is documentation only and is **not** applied to `platformio.ini`.

# Hardware test checklist

These checks are not complete until performed on the actual ESP32-C3
SuperMini and connected modules. Record measurements and observations. Do not
connect an uncertain signal to a GPIO pin.

## Safety hold

An ESP32-C3 became excessively hot when inserted into the breadboard. The
cause has not been established. Do not power the board in that breadboard
configuration until the electrical problem is diagnosed and resolved. This
observation does not establish that either the board or the breadboard is
defective.

## Before applying power

- [ ] PASS  [ ] FAIL — Verify the board and peripheral pin labels against their
  documentation.
- [ ] PASS  [ ] FAIL — Identify the flowmeter output circuit (for example,
  open-collector or push-pull) from its datasheet or measurement.
- [ ] PASS  [ ] FAIL — For the proposed flowmeter divider, verify that the
  4.7 kΩ series resistor and two 22 kΩ resistors in parallel are connected as
  shown in the README. This calculates to about 3.50 V from a nominal 5 V
  signal, above the ESP32-C3 GPIO level; do not connect this divider to GPIO10
  until the output voltage is safe and measured. Do not add an external 3.3 V
  pull-up or connect a 5 V signal directly to GPIO10.
- [ ] PASS  [ ] FAIL — Confirm the flowmeter pulse polarity and measure its
  output voltage before connecting it to GPIO10.
- [ ] PASS  [ ] FAIL — Verify the pressure sensor supply and output range.
  Measure the 5.1 kΩ/10 kΩ divider values and calculate its output ratio
  (about 1.51:1). Compare it with the firmware's nominal 2.0 correction and
  resolve the mismatch before relying on pressure readings.
- [ ] PASS  [ ] FAIL — With the sensor connected to the divider but not to the
  ESP32 ADC, use a multimeter to confirm the divider output stays within the
  ADC-safe voltage range across the sensor's expected range. Never connect
  the sensor's 4.5 V output directly to GPIO0.
- [ ] PASS  [ ] FAIL — Confirm the SD module's supply and logic-level
  requirements, SPI pin labels (SCK GPIO4, MISO GPIO5, MOSI GPIO6, CS GPIO7),
  common ground, and a supported FAT-formatted card. Do not permit automatic
  formatting; the firmware must not format the card.

## First power-on with nothing connected

After the safety hold above has been cleared and private Wi-Fi credentials
are configured, power only the ESP32-C3 SuperMini over USB. Leave the
flowmeter, pressure sensor, and SD card disconnected.

- [ ] PASS  [ ] FAIL — Confirm it boots without a crash or repeated reboot.
- [ ] PASS  [ ] FAIL — Open the dashboard and confirm flow is reported as
  `not_detected` / no pulses, pressure reports a fault when its voltage is
  outside the supported range, and SD reports unavailable. No leak alert
  should appear with no flow pulses.
- [ ] PASS  [ ] FAIL — Confirm uptime continues increasing and the boot count
  remains stable while the dashboard refreshes. The monitor must continue
  despite the missing peripherals.
- [ ] PASS  [ ] FAIL — If the disconnected pressure ADC happens to show an
  in-range value, mark this check failed: an unconnected ADC can float, so an
  in-range voltage alone does not prove a pressure sensor is attached.

## Powered functional checks

- [ ] PASS  [ ] FAIL — Start with the primary Wi-Fi network available. Confirm
  the dashboard reports the primary profile connected without showing an
  SSID or password.
- [ ] PASS  [ ] FAIL — Make the primary network unavailable and confirm the
  bounded retry/backoff eventually connects to the configured backup network
  (`J&J`). Confirm sensor monitoring continues during Wi-Fi retries and the
  dashboard reports profile status without credentials.
- [ ] PASS  [ ] FAIL — Confirm plausible pressure readings after checking the
  actual divider voltage with a meter. Disconnect or safely simulate an
  out-of-range sensor input and confirm the dashboard reports a pressure
  fault.
- [ ] PASS  [ ] FAIL — Confirm flow pulses are counted at the expected rate.
  Compare the measured pulse width with the configured minimum-width filter
  and verify that noise pulses do not add flow.
- [ ] PASS  [ ] FAIL — Confirm SD initialization and daily CSV logging. Remove
  or disconnect the card only when safe; verify a card/read/write failure is
  reported and water monitoring continues. Reinsert the card and verify
  recovery without formatting or deleting existing files.
- [ ] PASS  [ ] FAIL — On a test card, verify `/api/history` returns aggregate
  data. With a locally configured storage token, verify daily reads and CSV
  export, then import a valid CSV to a date with no existing log. Confirm an
  invalid or oversized CSV is rejected and an existing daily file is never
  overwritten. Do not expose the token or device to the public internet.

## OTA and recovery checks

- [ ] PASS  [ ] FAIL — Confirm the running firmware version, configured
  `0x1F0000` (2,031,616-byte) OTA slot size, and exact signed release manifest
  size/SHA-256 before testing an update.
- [ ] PASS  [ ] FAIL — Install a real signed release over HTTPS and confirm
  the device verifies the signature and image hash, boots the new firmware,
  starts monitoring/dashboard tasks, and confirms the image only after
  startup validation.
- [ ] PASS  [ ] FAIL — In a controlled test, use a deliberately
  non-confirming test image or other documented safe failure path to verify
  rollback selects the previously working firmware. Do not interrupt power
  during an update unless the test plan explicitly permits it.
- [ ] PASS  [ ] FAIL — Verify a USB/serial recovery path is available and
  documented before relying on OTA for recovery.

## Results

- Board/revision: ______________________________
- Firmware version: ____________________________
- Date/tester: _________________________________
- Measurements and notes: ______________________
  ______________________________________________________________

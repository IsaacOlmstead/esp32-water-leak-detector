# Configured 4 MB partition layout

The `esp32-c3-supermini` PlatformIO environment selects this table with
`board_build.partitions = partitions.csv`. The `esp32-c3-devkitm-1` board
definition reports 4 MB of flash (`0x400000` bytes). Offsets and end addresses
below are hexadecimal; ranges are end-exclusive.

| Partition | Type/subtype | Offset | Size | End |
| --- | --- | ---: | ---: | ---: |
| Bootloader, partition table, reserved gap | reserved | `0x000000` | `0x009000` | `0x009000` |
| `nvs` | data/nvs | `0x009000` | `0x005000` | `0x00E000` |
| `factory` | app/factory | `0x010000` | `0x3E0000` | `0x3F0000` |
| `coredump` | data/coredump | `0x3F0000` | `0x010000` | `0x400000` |

The ranges total exactly `0x400000` bytes (4 MiB), including the reserved
`0x000000`–`0x009000` area used by the bootloader, partition table, and gap.
There is an unused `0x2000`-byte gap between NVS and the firmware partition.
The firmware partition is 64 KiB aligned and uses the flash space up to the
coredump partition. NVS and the 64 KiB coredump partition are preserved.

There is no flash filesystem partition. Dashboard assets are compiled into
firmware, monitor settings and totals use NVS, and measurement logs use the
removable SD card. Firmware must be installed over USB/serial.

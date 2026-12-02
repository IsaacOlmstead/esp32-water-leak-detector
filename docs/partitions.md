# Configured 4 MB OTA partition layout

The `esp32-c3-supermini` PlatformIO environment selects this table with
`board_build.partitions = partitions.csv`. The `esp32-c3-devkitm-1` board
definition reports 4 MB of flash (`0x400000` bytes). Offsets and end addresses
below are hexadecimal; ranges are end-exclusive.

| Partition | Type/subtype | Offset | Size | End |
| --- | --- | ---: | ---: | ---: |
| Bootloader, partition table, reserved gap | reserved | `0x000000` | `0x009000` | `0x009000` |
| `nvs` | data/nvs | `0x009000` | `0x005000` | `0x00E000` |
| `otadata` | data/ota | `0x00E000` | `0x002000` | `0x010000` |
| `ota_0` | app/ota_0 | `0x010000` | `0x1F0000` | `0x200000` |
| `ota_1` | app/ota_1 | `0x200000` | `0x1F0000` | `0x3F0000` |
| `coredump` | data/coredump | `0x3F0000` | `0x010000` | `0x400000` |

The ranges total exactly `0x400000` bytes (4 MiB), including the reserved
`0x000000`–`0x009000` area used by the bootloader, partition table, and gap.
Both application slots start at 64 KiB-aligned offsets and have 64 KiB-aligned
sizes. Each slot is `0x1F0000` (2,031,616) bytes. NVS and OTA metadata remain
preserved, as does the 64 KiB coredump partition.

There is no flash filesystem partition. The dashboard assets are compiled into
firmware, monitor settings and totals use NVS, and measurement logs use the
removable SD card.

The firmware updater uses ESP-IDF to select the next OTA app partition, checks
the signed manifest size against that partition's actual size, and installs
only into the non-running slot. The native update simulator uses the same
`0x1F0000` slot limit. The verified ESP32-C3 `.bin` is 1,609,216 bytes
(79.21% of a slot), leaving 422,400 bytes free (20.79%). The release manifest
must contain the exact generated `.bin` byte count.

Devices already running the previous partition layout cannot resize their
partitions through OTA. A device with that old table would need a one-time
USB/serial flash of the new partition table and firmware. Per the project
owner, no devices are running the old layout yet.

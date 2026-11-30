# Proposed 4 MB OTA partition layout

**UNVERIFIED proposal only.** Confirm the exact SuperMini flash size, bootloader
offsets, Arduino/ESP-IDF requirements, and available application size before
using this layout. It is not configured in `platformio.ini`.

The following aligned regions total 4 MiB (`0x400000` bytes):

| Region | Offset | Size | Purpose |
| --- | ---: | ---: | --- |
| NVS | `0x009000` | `0x005000` | Nonvolatile metadata |
| `otadata` | `0x00E000` | `0x002000` | Select active OTA slot |
| `ota_0` | `0x010000` | `0x180000` | First application slot |
| `ota_1` | `0x190000` | `0x180000` | Second application slot |
| Reserved | `0x310000` | `0x0F0000` | Unassigned flash space |

This leaves the bootloader and partition table in their platform-defined
locations before NVS. A routine dual-slot firmware update writes the inactive
OTA application slot and updates `otadata`; it must not rewrite the bootloader
or partition table. The bootloader/partition table offsets above the first
application region must be verified against the selected board framework.

Water logs, persisted measurement state, and settings are intended to live on
the removable microSD card and therefore survive an OTA slot switch. No SD
adapter is implemented yet, so that persistence behavior is **UNVERIFIED**.

# SLM NFC HAL

Chip-specific AIDL implementation of `android.hardware.nfc` for the SLM NFC controller. It is not tied to a particular device and works with any board that exposes the controller through a `/dev/pn553` compatible driver.

The controller is not an NXP PN5xx part. The NXP reference HAL (`hardware/nxp/nfc`) must not be built for boards with this controller: it sends NXP firmware download frames to the controller and invalidates its firmware. This HAL implements the firmware, configuration and bootloader protocol of the SLM controller instead.

## Hardware

| Item | Value |
|------|-------|
| Controller | SLM NFC controller, 8051 core |
| NCI version | 2.0 |
| Firmware | 12.50.1D (`firmware/firmware_slm.bin`, version at offset `0xF7F1`) |
| Host interface | I2C, address `0x28`, 400 kHz |
| Control lines | `IRQ`, `VEN`, `DWL_REQ` |
| Device node | `/dev/pn553` |
| Secure element | None |

## Interface

| | |
|-|-|
| HAL | `android.hardware.nfc` (AIDL, version 2), instance `default` |
| Binary | `/vendor/bin/hw/android.hardware.nfc-service.slm` |
| Init service | `vendor.nfc_hal_service`, class `early_hal`, user `nfc` |
| SELinux domain | `hal_nfc_default` |

## Repository layout

```
Android.bp           Service binary and prebuilt configuration and firmware files
nfc-service-slm.rc   init service definition
nfc-service-slm.xml  VINTF fragment
src/main.cpp         Service entry point
src/Nfc.{h,cpp}      AIDL INfc implementation and NfcConfig
src/NciHal.{h,cpp}   Controller bring-up, configuration, NCI pass-through, firmware update
src/Tml.{h,cpp}      Transport to /dev/pn553
src/Slink.{h,cpp}    SLINK bootloader protocol and image verification
src/NxpExt.{h,cpp}   MIFARE Classic translation, EMV profile, FeliCa reader mode
src/NxpConf.{h,cpp}  Parser for libnfc-*.conf
src/Sha256.{h,cpp}   SHA-256
config/              libnfc-nci.conf, libnfc-nxp.conf, libnfc-slm.conf, libnfc-nxp_RF.conf
firmware/            firmware_slm.bin and firmware_slm.bin.sha256
```

Configuration files, the firmware image and its checksum are installed to `/vendor/etc/`.

## Integration

1. Clone the repository into the source tree:

```
git clone https://github.com/mmetem55/android_hardware_slm_nfc hardware/slm/nfc
```

2. Add the HAL to the device makefile (`device.mk`). The init service, VINTF fragment, configuration files and firmware are installed with it:

```
PRODUCT_PACKAGES += android.hardware.nfc-service.slm
```

3. Label the service binary and the device node in the device sepolicy (`sepolicy/vendor/file_contexts`):

```
/(vendor|system/vendor)/bin/hw/android\.hardware\.nfc-service\.slm   u:object_r:hal_nfc_default_exec:s0
/dev/pn553                                                           u:object_r:nfc_device:s0
```

4. Build the kernel driver that provides `/dev/pn553` and load it at boot.

5. Do not build or install the NXP HAL (`android.hardware.nfc@1.x-service`, `android.hardware.nfc-service` from `hardware/nxp/nfc`) or the vendor NFC HAL for the same device.

The framework NFC feature permissions (`android.hardware.nfc.xml`, `android.hardware.nfc.hce.xml`) are provided by the device as usual.

## Behavior

* `open`: Power-cycles the controller and sends `CORE_RESET` and `CORE_INIT`. If the reported firmware version differs from `firmware_slm.bin`, or the controller does not respond, the verified image is written and the bring-up is repeated.
* `write`: NCI messages are passed to the controller unchanged. Android vendor commands (GID `0xF`, OID `0xC`) are not supported by the firmware and are answered with `STATUS_REJECTED`.
* `coreInitialized`: Writes the vendor configuration from `libnfc-slm.conf`, `libnfc-nxp.conf` and `libnfc-nxp_RF.conf`, repeats `CORE_RESET` and `CORE_INIT`, then sends `POST_INIT_CPLT`.
* `close`: Writes the card emulation configuration for the NFC-off state and sends `CORE_RESET`.
* `getConfig`: Builds `NfcConfig` from `libnfc-nxp.conf`.

### NXP extensions

* MIFARE Classic: Packets of tags activated with RF protocol `0x80` are translated between plain MIFARE commands and the controller framing. Enabled by `MIFARE_READER_ENABLE=1`, disabled by `LEGACY_MIFARE_READER=1`.
* EMV profile: Polling is limited to technologies A and B, and an NFC-DEP activation restarts polling.
* FeliCa reader mode: NFC-DEP over frame RF is reported as T3T.
* Presence check: The empty ISO-DEP data packet is sent as `2F 11 00`.

## Firmware protection

* An image is written only if it is 128 KiB, starts with the 8051 reset vector, carries a valid version, is not blank, and matches `firmware_slm.bin.sha256`.
* At most three writes are made per `open`. After three consecutive failed writes no further write is attempted until the service restarts.
* The bootloader must acknowledge the bank command before any data block is sent.
* A firmware fault notification (`6E 02 .. 02 ..`) restarts the controller and reports `EVENT_ERROR`. The framework then reopens the HAL, which verifies the firmware again.

## SLINK protocol

Download mode is entered with `NFC_SET_PWR(2)`: VEN high, DWL_REQ high, VEN low, VEN high, 10 ms each. The IRQ line is not used; replies are polled. Frames are written in chunks of at most 512 bytes.

| Frame | Layout | Reply |
|-------|--------|-------|
| Bank command | `"SLINK" 00 <bank> 00 00 <size_hi> <size_lo>` | 12 bytes, status `00` |
| Data block | `<01 or 04> <blk> <~blk> <1024 bytes> <crc16>` | 3 bytes, first byte `00` |
| Write info | `"SLINK" 11 <addr> <len>`, data, `<crc16>` | 12 bytes, status `00` |

The checksum is CRC-16/XMODEM (polynomial `0x1021`, initial value `0`). The image is written as two 64 KiB banks. A rejected block is repeated up to three times. The factory information area is not modified.

## Kernel driver

The HAL expects a kernel driver that provides `/dev/pn553` and keeps the ioctl interface of the vendor `pn8xT` driver (magic `0xE9`). `read()` blocks until the IRQ line is high, `write()` performs one I2C transfer, and the node accepts a single open at a time.

| ioctl | Function |
|-------|----------|
| `NFC_SET_PWR` | 0 off, 1 normal mode, 2 download mode, 4 `DWL_REQ` high, 5 forced download |
| `P61_*`, `P544_*`, `PN544_SET_DWNLD_STATUS` | Secure element access, SVDD/DWP synchronization, JCOP download state, secure timer |

## Tested device

| | |
|-|-|
| Device | Infinix Hot 40 Pro (X6837) |
| Chipset | Mediatek Helio G99 (mt6789) |
| Android | LineageOS 24.0 Android 17 |
| Kernel | 6.12.92-android16-6-4k |

## License

Apache License 2.0

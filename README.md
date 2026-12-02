# SLM NFC HAL

AIDL implementation of `android.hardware.nfc` for the SLM NFC controller found in the Infinix X6837
(Hot 40 Pro).

The controller is **not** an NXP PN5xx/PN557 part, even though the vendor ships NXP's NFC middleware
for it. The NXP reference HAL (`hardware/nxp/nfc`) must not be used with this device: it sends NXP
firmware-download frames and NXP vendor configuration to the controller, which makes the controller's
firmware invalid. This HAL replaces it and uses the firmware, configuration and bootloader protocol of
the controller itself.

## Hardware

| Item | Value |
|------|-------|
| Controller | SLM NFC controller, 8051 core (identified from the stock vendor HAL, whose download code is named after "wenbo"/"SLM"; `firmware_slm.bin` is 8051 machine code; the exact part number is not reported by the controller) |
| NCI version | 2.0 (`CORE_RESET_NTF`: NCI 0x20, manufacturer ID 0x04) |
| Firmware | 12.50.1D (reported in `CORE_RESET_NTF`, stored at offset `0xF7F1` of `firmware_slm.bin`) |
| Control packet payload | 255 bytes |
| RF interfaces (`CORE_INIT_RSP`) | NFCEE Direct, Frame RF, ISO-DEP, NFC-DEP and four proprietary interfaces (0x80, 0x82, 0x83, 0x84) |
| Host interface | I2C3, slave address `0x28`, 400 kHz |
| Control lines | `IRQ` GPIO1 (level, active high), `VEN` GPIO44, `DWL_REQ` GPIO10 |
| Device node | `/dev/pn553` (`kernel/X6837/X6837/modules/pn553`) |
| SoC | MediaTek MT6789 |
| Secure element / UICC | not wired; the HAL reports no eSE |

## Interface

| | |
|-|-|
| HAL | `android.hardware.nfc` (AIDL, version 2), instance `default` |
| Binary | `/vendor/bin/hw/android.hardware.nfc-service.slm` |
| Init | `nfc-service-slm.rc`, service `vendor.nfc_hal_service`, class `early_hal`, user `nfc` |
| VINTF | `nfc-service-slm.xml` |
| SELinux | `hal_nfc_default` (labelled in `device/infinix/X6837/sepolicy/vendor/file_contexts`) |

## Source layout

```
Android.bp                 service binary and the prebuilt configuration / firmware files
nfc-service-slm.rc         init service definition
nfc-service-slm.xml        VINTF fragment
src/main.cpp               service entry point, registers INfc/default
src/Nfc.{h,cpp}            AIDL INfc implementation, NfcConfig from libnfc-nxp.conf
src/NciHal.{h,cpp}         controller logic: bring-up, configuration, NCI pass-through, firmware update
src/Tml.{h,cpp}            transport to /dev/pn553: power ioctls, NCI reader thread
src/Slink.{h,cpp}          SLINK bootloader protocol (firmware download)
src/NxpConf.{h,cpp}       parser for the libnfc-*.conf files
config/                    libnfc-nci.conf, libnfc-nxp.conf, libnfc-slm.conf, libnfc-nxp_RF.conf
firmware/firmware_slm.bin  controller firmware image (128 KiB)
```

The configuration files are installed to `/vendor/etc/`, the firmware to
`/vendor/etc/firmware_slm.bin`.

## Behaviour

**open**: the controller is power-cycled (`NFC_SET_PWR` 0, then 1), then `CORE_RESET` and `CORE_INIT` are
sent. The firmware version is taken from the last three bytes of `CORE_RESET_NTF`. If it differs from the
version stored in `firmware_slm.bin`, or if the controller does not answer at all, the image is written
over the SLINK protocol and the bring-up is repeated. `OPEN_CPLT` is sent when the controller answers.

**write**: NCI messages are passed to the controller unchanged. Android vendor commands (GID 0xF,
OID 0xC: capability query, observe mode, polling-frame notifications) are not implemented by the
controller firmware and are never answered by it; the NFC stack would report an NFCC timeout and restart
NFC repeatedly. They are answered by the HAL with `STATUS_REJECTED`, so the stack treats the features as
unsupported.

**coreInitialized**: the vendor configuration is written in this order, followed by `CORE_RESET` and
`CORE_INIT`, then `POST_INIT_CPLT` is sent:

1. `SLM_CORE_RF_FIELD`, `SLM_CORE_RF_FIELD_EXT` (`libnfc-slm.conf`)
2. `NXP_ACT_PROP_EXTN`, VEN configuration, read-back of the clock parameters (never rewritten)
3. `NXP_NFC_PROFILE_EXTN`, `NXP_EXT_TVDD_CFG_1`
4. `NXP_RF_CONF_BLK_1` ... `NXP_RF_CONF_BLK_5` (`libnfc-nxp_RF.conf`)
5. `NXP_CORE_CONF_EXTN`, `NXP_CORE_CONF`
6. parameters `A0 14` (China Tianjin reader mode), `A0 62`, `A0 F3`, `A0 85`, `A0 F1`

**preDiscover**: no controller action is needed. The AIDL NFC stack waits for `PRE_DISCOVER_CPLT` after a
successful call, so the event is sent after the call returns.

**close**: the VEN configuration for card emulation while NFC is off is written, followed by
`CORE_RESET`; `CLOSE_CPLT` is sent. Vendor notifications from the controller (GID 0xE) are consumed by the
HAL and not forwarded to the stack.

**getConfig**: `NfcConfig` is built from `libnfc-nxp.conf` (`NFA_POLL_BAIL_OUT_MODE`,
`ISO_DEP_MAX_TRANSCEIVE`, `DEFAULT_*_ROUTE`, `OFF_HOST_*`, `PRESENCE_CHECK_ALGORITHM`, ...).

## SLINK bootloader protocol

Download mode is entered with `NFC_SET_PWR(2)`: VEN high 10 ms, DWL_REQ high 10 ms, VEN low 10 ms, VEN
high 10 ms. The IRQ line is not used in this mode; replies are polled. All frames are written in chunks of
at most 512 bytes.

| Frame | Layout | Reply |
|-------|--------|-------|
| Bank command | `"SLINK" 00 <bank 0/1> 00 00 <size_hi> <size_lo>` (11 bytes) | 12 bytes: the command followed by status `00` |
| Data block | `<01, or 04 for the last block> <blk> <~blk> <1024 data bytes> <crc16 hi> <crc16 lo>` (1029 bytes) | 3 bytes, first byte `00` = accepted |
| Write info | `"SLINK" 11 <addr> <len>`, then `<len>` bytes and `<crc16>` | 12 bytes: the command followed by status `00` |
| Erase | `"SLINK" 84 00` | the firmware answers with status `FF`; not required |

* CRC-16/XMODEM (polynomial 0x1021, initial value 0), block numbers start at 0.
* The 128 KiB image is written as two 64 KiB banks (`size` is encoded as `00 00` for 0x10000 bytes).
* A rejected block is repeated up to three times.
* The factory information area (calibration) is not touched.
* An image with a single altered byte (the version byte) was accepted by the bootloader but the
  controller then stayed silent in normal mode, so the image must be written unmodified. The HAL treats a
  silent controller like a version mismatch and rewrites the image from `/vendor/etc/firmware_slm.bin`.

## Kernel driver

`/dev/pn553` is provided by `kernel/X6837/X6837/modules/pn553`. The power ioctl is
`_IOW(0xE9, 1, unsigned long)`:

| Value | Action |
|-------|--------|
| 0 | VEN low, DWL_REQ low |
| 1 | DWL_REQ low, VEN high (normal mode) |
| 2 | download mode (see above) |
| 4 / 6 | DWL_REQ high / low |

`read()` blocks until the IRQ line is high; `write()` performs one I2C transfer. The driver does not
probe the controller: it is bound as soon as the I2C device exists.

## Building

The package is picked up through `PRODUCT_PACKAGES` in `device/infinix/X6837/device.mk`:

```
PRODUCT_PACKAGES += android.hardware.nfc-service.slm
```

It installs the service, its init and VINTF fragments, the four configuration files and the firmware.
`hardware/nxp/nfc` is not built for this device.

## Tested on

| | |
|-|-|
| Device | Infinix X6837 (Hot 40 Pro), SoC MT6789V/CD |
| Build | LineageOS 24.0 `24.0-20261202-UNOFFICIAL-X6837`, userdebug, `CP2A.260605.016` |
| Android | release 17, SDK 37, security patch 2026-10-01 |
| Kernel | 6.12.92-android16-6-4k |
| NFC stack | `com.android.nfcservices` 17, SELinux enforcing |
| Controller firmware | 12.50.1D |

Results:

* Controller bring-up, `coreInitialized` configuration burst (compared packet by packet with a capture of
  the stock HAL), RF discovery commands accepted.
* Repeated NFC disable/enable cycles, NFC framework restart (`stop` / `start`) and reboot with SELinux
  enforcing: NFC state `on`, no NFCC timeout, no HAL warning or error, no SELinux denial for the HAL.
* Firmware update path: an image with a different version is written over SLINK; an invalid image leaves
  the controller silent and the HAL restores the stock image on its own.

Not verified: reading or writing tags, card emulation and terminal interoperability (no RF counterpart was
available during testing), and the secure element / UICC routing (not wired on this device).

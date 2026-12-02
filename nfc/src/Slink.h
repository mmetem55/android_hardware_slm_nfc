// SPDX-License-Identifier: Apache-2.0
// "SLINK" bootloader protocol of the SLM (Wenbo) 8051 NFC controller, reverse engineered from the stock
// HAL (nfc_nci_nxp.so: download_firmware / download_bank / erase_chip / write_info).
//
// Download mode is entered through NFC_SET_PWR(2). Frames (all on I2C 0x28, written in <=512 byte chunks):
//   bank command  "SLINK" 00 <bank 0|1> 00 00 <size_hi> <size_lo>      -> 12 byte echo, status byte[11]==0
//   data block    [01|04] [blk] [~blk] [1024 data] [crc16 hi] [crc16 lo] -> 3 byte reply, byte[0]==0 is ok
//   erase         "SLINK" 84 00                                          -> echo (status 0xFF on this chip)
// CRC16 is CCITT/XMODEM (poly 0x1021, init 0). The 128 KiB image is written as two 64 KiB banks.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "Tml.h"

namespace slm_nfc {

class Slink {
 public:
  static constexpr size_t kImageSize = 128 * 1024;
  static constexpr size_t kVersionOffset = 0xF7F1;  // 3 byte firmware version inside the image

  static bool loadImage(const std::string& path, std::vector<uint8_t>* image);
  static uint32_t imageVersion(const std::vector<uint8_t>& image);

  // The device must be open with the reader thread stopped. Returns true when both banks were accepted.
  static bool download(Tml& tml, const std::vector<uint8_t>& image);

 private:
  static bool command(Tml& tml, const std::vector<uint8_t>& cmd, uint8_t* reply12);
  static bool bank(Tml& tml, int index, const uint8_t* data, uint32_t size);
};

}  // namespace slm_nfc

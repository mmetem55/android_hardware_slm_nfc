// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "Tml.h"

namespace slm_nfc {

// SLINK bootloader protocol of the SLM 8051 NFC controller (download mode, 128 KiB in two banks).
class Slink {
 public:
  static constexpr size_t kImageSize = 128 * 1024;
  static constexpr size_t kVersionOffset = 0xF7F1;

  static bool loadImage(const std::string& path, std::vector<uint8_t>* image);
  static bool loadVerifiedImage(const std::string& path, std::vector<uint8_t>* image);
  static uint32_t imageVersion(const std::vector<uint8_t>& image);

  static bool download(Tml& tml, const std::vector<uint8_t>& image);

 private:
  static bool command(Tml& tml, const std::vector<uint8_t>& cmd, uint8_t* reply12);
  static bool bank(Tml& tml, int index, const uint8_t* data, uint32_t size);
};

}  // namespace slm_nfc

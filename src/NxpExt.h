// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace slm_nfc {

using NciPacket = std::vector<uint8_t>;

// MIFARE Classic translation and activation fixes equivalent to the NXP pn8x HAL extensions.
struct MfcRequest {
  NciPacket pre;
  NciPacket main;
  NciPacket post;
};

class NxpExt {
 public:
  static constexpr size_t kMaxMfcBuf = 32;

  static bool buildMfcRequest(const uint8_t* data, size_t len, MfcRequest* out);

  static bool analyzeMfcResponse(NciPacket* p);

  static bool processActivation(NciPacket* p, bool emvProfile, bool felicaReader, bool legacyMfc, bool* mfcActive);
};

}  // namespace slm_nfc

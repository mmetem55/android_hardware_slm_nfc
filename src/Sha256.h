// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace slm_nfc {

std::string sha256Hex(const uint8_t* data, size_t len);

}  // namespace slm_nfc

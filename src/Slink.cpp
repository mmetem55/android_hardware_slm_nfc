// SPDX-License-Identifier: Apache-2.0
#include "Slink.h"

#include <android/log.h>
#include <unistd.h>

#include "Sha256.h"

#include <algorithm>
#include <cstring>
#include <fstream>

#define LOG_TAG "slm_nfc.slink"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace slm_nfc {

static uint16_t crc16(const uint8_t* p, size_t n) {
  static uint16_t table[256];
  static bool init = false;
  if (!init) {
    for (int i = 0; i < 256; i++) {
      uint16_t c = static_cast<uint16_t>(i << 8);
      for (int j = 0; j < 8; j++) c = (c & 0x8000) ? static_cast<uint16_t>((c << 1) ^ 0x1021) : static_cast<uint16_t>(c << 1);
      table[i] = c;
    }
    init = true;
  }
  uint16_t c = 0;
  for (size_t i = 0; i < n; i++) c = static_cast<uint16_t>(table[(p[i] ^ (c >> 8)) & 0xFF] ^ (c << 8));
  return c;
}

bool Slink::loadImage(const std::string& path, std::vector<uint8_t>* image) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  image->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return image->size() == kImageSize;
}

bool Slink::loadVerifiedImage(const std::string& path, std::vector<uint8_t>* image) {
  if (!loadImage(path, image)) {
    ALOGE("firmware image %s missing or not %zu bytes", path.c_str(), kImageSize);
    return false;
  }
  const std::vector<uint8_t>& d = *image;
  uint32_t ver = imageVersion(d);
  size_t blank = 0, ff = 0;
  for (uint8_t b : d) {
    blank += b == 0x00;
    ff += b == 0xFF;
  }
  if (d[0] != 0x02 || ver == 0 || ver == 0xFFFFFF || blank > kImageSize / 2 ||
      ff > kImageSize / 2) {
    ALOGE("firmware image %s fails the structural checks (vector %02x version %06x)", path.c_str(), d[0], ver);
    return false;
  }
  std::ifstream f(path + ".sha256");
  std::string want;
  if (!(f >> want) || want.size() != 64) {
    ALOGE("firmware checksum %s.sha256 missing or malformed", path.c_str());
    return false;
  }
  if (sha256Hex(d.data(), d.size()) != want) {
    ALOGE("firmware image %s does not match its SHA-256: refusing to write it", path.c_str());
    return false;
  }
  return true;
}

uint32_t Slink::imageVersion(const std::vector<uint8_t>& image) {
  if (image.size() < kVersionOffset + 3) return 0;
  return (static_cast<uint32_t>(image[kVersionOffset]) << 16) | (static_cast<uint32_t>(image[kVersionOffset + 1]) << 8) |
         image[kVersionOffset + 2];
}

bool Slink::command(Tml& tml, const std::vector<uint8_t>& cmd, uint8_t* reply12) {
  if (!tml.write(cmd.data(), cmd.size())) return false;
  return tml.readPoll(reply12, 12, 5000) >= 12;
}

bool Slink::bank(Tml& tml, int index, const uint8_t* data, uint32_t size) {
  std::vector<uint8_t> cmd = {'S', 'L', 'I', 'N', 'K', 0x00, static_cast<uint8_t>(index != 1), 0x00, 0x00,
                              static_cast<uint8_t>(size >> 8), static_cast<uint8_t>(size)};
  uint8_t reply[12] = {0};
  if (!command(tml, cmd, reply) || memcmp(reply, cmd.data(), cmd.size()) != 0 || reply[11] != 0) {
    ALOGE("bank %d command rejected", index);
    return false;
  }
  uint8_t pkt[1029];
  uint8_t blk = 0;
  uint32_t off = 0;
  int fails = 0;
  while (off < size) {
    pkt[0] = 0x01;
    pkt[1] = blk;
    pkt[2] = static_cast<uint8_t>(~blk);
    memcpy(pkt + 3, data + off, 1024);
    uint16_t c = crc16(pkt + 3, 1024);
    pkt[1027] = static_cast<uint8_t>(c >> 8);
    pkt[1028] = static_cast<uint8_t>(c);
    if (off + 1024 >= size) pkt[0] = 0x04;
    for (;;) {
      size_t sent = 0;
      while (sent < sizeof(pkt)) {
        size_t chunk = std::min<size_t>(512, sizeof(pkt) - sent);
        if (!tml.write(pkt + sent, chunk)) return false;
        sent += chunk;
        if (sent < sizeof(pkt)) usleep(500);
      }
      uint8_t ack[3] = {0xFF, 0, 0};
      if (tml.readPoll(ack, 3, 5000) <= 0) {
        ALOGE("bank %d block %u: no acknowledge", index, blk);
        return false;
      }
      if (ack[0] == 0) break;
      if (++fails >= 3) {
        ALOGE("bank %d block %u: rejected (0x%02x) three times", index, blk, ack[0]);
        return false;
      }
    }
    fails = 0;
    off += 1024;
    blk++;
  }
  ALOGI("bank %d written (%u blocks)", index, blk);
  return true;
}

bool Slink::download(Tml& tml, const std::vector<uint8_t>& image) {
  if (image.size() != kImageSize) return false;
  if (!tml.power(2)) return false;
  usleep(100000);
  const uint32_t half = kImageSize / 2;
  return bank(tml, 1, image.data(), half) && bank(tml, 2, image.data() + half, half);
}

}  // namespace slm_nfc

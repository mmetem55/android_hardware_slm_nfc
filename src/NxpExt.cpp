// SPDX-License-Identifier: Apache-2.0
#include "NxpExt.h"

#include <string.h>

namespace slm_nfc {

namespace {

constexpr uint8_t kMifareAuthA = 0x60, kMifareAuthB = 0x61, kMifareRead16 = 0x30, kMifareWrite16 = 0xA0;
constexpr uint8_t kMifareInc = 0xC1, kMifareDec = 0xC0, kMifareRestore = 0xC2;

constexpr uint8_t kRawDataXchgHdr = 0x10;
constexpr uint8_t kAuthReq = 0x40;

constexpr uint8_t kEnableKeyB = 0x80;
constexpr uint8_t kEmbeddedKey = 0x10;
constexpr size_t kAuthKeyLen = 6;
constexpr uint8_t kStatusSuccess = 0x00, kStatusFailed = 0xFF;

constexpr uint8_t kPreloadedKeys[3][6] = {
    {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5},
    {0xD3, 0xF7, 0xD3, 0xF7, 0xD3, 0xF7},
    {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF},
};

struct Cmd {
  uint8_t addr = 0;
  size_t len = 0;
  uint8_t buf[80] = {0};
};

void buildRaw(Cmd* c) {
  memmove(c->buf + 1, c->buf, c->len);
  c->len += 1;
  c->buf[0] = kRawDataXchgHdr;
}

bool buildAuth(Cmd* c) {
  if (c->len < 2 + 4 + kAuthKeyLen) return false;
  uint8_t byKey = 0;
  bool preloaded = false;
  if (c->buf[0] == kMifareAuthB) byKey |= kEnableKeyB;
  for (uint8_t i = 0; i < sizeof(kPreloadedKeys) / sizeof(kPreloadedKeys[0]); i++) {
    if (memcmp(kPreloadedKeys[i], &c->buf[6], kAuthKeyLen) == 0) {
      byKey |= i;
      preloaded = true;
      break;
    }
  }
  uint8_t blk = c->buf[1];
  c->addr = blk >= 128 ? static_cast<uint8_t>(32 + (blk - 128) / 16) : static_cast<uint8_t>(blk / 4);
  c->len = 3;
  if (!preloaded) {
    byKey |= kEmbeddedKey;
    memmove(&c->buf[3], &c->buf[6], kAuthKeyLen);
    c->len += kAuthKeyLen;
  }
  c->buf[0] = kAuthReq;
  c->buf[1] = c->addr;
  c->buf[2] = byKey;
  return true;
}

NciPacket makePacket(const uint8_t* body, size_t n) {
  NciPacket p(3 + n);
  p[0] = 0x00;
  p[1] = 0x00;
  p[2] = static_cast<uint8_t>(n);
  memcpy(p.data() + 3, body, n);
  return p;
}

}  // namespace

bool NxpExt::buildMfcRequest(const uint8_t* data, size_t len, MfcRequest* out) {
  if (len < 4) return false;
  size_t dlen = len > kMaxMfcBuf ? kMaxMfcBuf : len;
  Cmd c;
  c.len = dlen - 3;
  memcpy(c.buf, data + 3, c.len);

  switch (c.buf[0]) {
    case kMifareAuthA:
    case kMifareAuthB:
      if (!buildAuth(&c)) return false;
      break;
    case kMifareRead16:
      buildRaw(&c);
      break;
    case kMifareWrite16: {
      if (c.len < 2) return false;
      const uint8_t pre[] = {kRawDataXchgHdr, c.buf[0], c.buf[1]};
      out->pre = makePacket(pre, sizeof(pre));
      c.buf[0] = kRawDataXchgHdr;
      c.len -= 1;
      memmove(c.buf + 1, c.buf + 2, c.len);
      break;
    }
    case kMifareInc:
    case kMifareDec:
      if (c.len < 3) return false;
      c.len = 3;
      memmove(c.buf + 1, c.buf, c.len);
      c.buf[0] = kRawDataXchgHdr;
      break;
    default:
      buildRaw(&c);
      break;
  }
  out->main = makePacket(c.buf, c.len);

  uint8_t cmd = out->main.size() > 4 ? out->main[4] : 0;
  if (cmd == kMifareDec || cmd == kMifareInc || cmd == kMifareRestore) {
    uint8_t p2[] = {kRawDataXchgHdr, 0x00, 0x00, 0x00, 0x00};
    if (data[3] == kMifareInc || data[3] == kMifareDec) {
      for (size_t i = 0; i < 4 && 5 + i < len; i++) p2[1 + i] = data[5 + i];
    }
    out->post = makePacket(p2, sizeof(p2));
  }
  return true;
}

bool NxpExt::analyzeMfcResponse(NciPacket* p) {
  if (p->size() < 4) return false;
  uint8_t* b = p->data() + 3;
  size_t len = p->size() - 3;
  bool ok = false;
  switch (b[0]) {
    case kRawDataXchgHdr:
      if (len == 3) {
        if (b[1] != 0x0A) {
          b[0] = kStatusFailed;
          len = 1;
          ok = false;
        } else {
          b[0] = kStatusSuccess;
          ok = true;
        }
      } else if (b[len - 1] == kStatusSuccess) {
        size_t payload = len - 2;
        memmove(b, b + 1, payload);
        len = payload;
        ok = true;
      }
      break;
    case kAuthReq:
      if (len >= 2) {
        if (b[1] == kStatusSuccess) {
          size_t payload = len - 2;
          b[0] = b[1];
          len = payload + 1;
          ok = true;
        } else {
          b[0] = b[1];
          len = 1;
        }
      }
      break;
    default:
      break;
  }
  (*p)[2] = static_cast<uint8_t>(len);
  p->resize(3 + len);
  return ok;
}

bool NxpExt::processActivation(NciPacket* p, bool emvProfile, bool felicaReader, bool legacyMfc, bool* mfcActive) {
  if (p->size() < 7 || (*p)[0] != 0x61 || (*p)[1] != 0x05) return true;
  if (p->size() < 14) return false;
  uint8_t& intf = (*p)[4];
  uint8_t& proto = (*p)[5];
  uint8_t& mode = (*p)[6];
  if (intf == 0x03 && proto == 0x05 && emvProfile) {
    intf = 0xFF;
    proto = 0xFF;
    mode = 0xFF;
  }
  if (intf == 0x01 && proto == 0x05 && mode == 0x02 && felicaReader) proto = 0x03;
  *mfcActive = !legacyMfc && (*p)[4] == 0x80 && (*p)[5] == 0x80;
  return true;
}

}  // namespace slm_nfc

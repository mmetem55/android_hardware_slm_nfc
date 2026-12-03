// SPDX-License-Identifier: Apache-2.0
#include "NciHal.h"

#include <android/log.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "Slink.h"

#define LOG_TAG "slm_nfc"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace slm_nfc {

static std::atomic<bool> gVerbose{false};
void NciHal::setVerbose(bool v) { gVerbose = v; }
bool NciHal::verbose() { return gVerbose; }

static void dump(const char* what, const uint8_t* d, size_t n) {
  if (!gVerbose) return;
  std::string s;
  char b[4];
  for (size_t i = 0; i < n && i < 64; i++) {
    snprintf(b, sizeof(b), "%02x ", d[i]);
    s += b;
  }
  ALOGI("%s(%zu): %s%s", what, n, s.c_str(), n > 64 ? "..." : "");
}

void NciHal::onPacket(Packet&& p) {
  dump("chip->", p.data(), p.size());
  if (p[0] == 0x6E) {
    if (p.size() > 3 && p[1] == 0x02 && p[3] == 0x02) {
      ALOGE("controller reported a firmware fault (6E 02 .. 02 ..)");
      onFirmwareFault();
    } else if (p.size() > 4 && p[1] == 0x02) {
      ALOGI("SLM info notification (%zu bytes)", p.size());
    }
    return;
  }
  DataCb cb;
  {
    std::lock_guard<std::mutex> l(mu_);
    if (internal_) {
      queue_.push_back(std::move(p));
      cv_.notify_all();
      return;
    }
    cb = dataCb_;
    if (p[0] == 0x00 && mfcSwallow_ > 0) {
      mfcSwallow_--;
      cv_.notify_all();
      return;
    }
  }
  if (p[0] == 0x00 && mfcActive_) {
    NxpExt::analyzeMfcResponse(&p);
  } else if (p[0] == 0x61 && p[1] == 0x05) {
    bool mfc = false;
    if (!NxpExt::processActivation(&p, emvProfile_, felicaReader_, legacyMfc_, &mfc)) {
      mfcActive_ = false;
      return;
    }
    mfcActive_ = mfc;
  }
  if (cb) cb(p.data(), p.size());
}

void NciHal::reply(Packet rsp) {
  std::thread([this, rsp = std::move(rsp)] {
    usleep(3000);
    DataCb cb;
    {
      std::lock_guard<std::mutex> l(mu_);
      cb = dataCb_;
    }
    if (cb) cb(rsp.data(), rsp.size());
  }).detach();
}

bool NciHal::sendSwallowed(const Packet& pkt) {
  {
    std::lock_guard<std::mutex> l(mu_);
    mfcSwallow_ = 1;
  }
  dump("->chip", pkt.data(), pkt.size());
  if (!tml_.write(pkt.data(), pkt.size())) {
    std::lock_guard<std::mutex> l(mu_);
    mfcSwallow_ = 0;
    return false;
  }
  std::unique_lock<std::mutex> l(mu_);
  bool done = cv_.wait_for(l, std::chrono::milliseconds(1000), [this] { return mfcSwallow_ == 0; });
  if (!done) {
    mfcSwallow_ = 0;
    ALOGW("MIFARE auxiliary command: no response");
  }
  return done;
}

int NciHal::writeMfc(const uint8_t* data, size_t len) {
  MfcRequest r;
  if (!NxpExt::buildMfcRequest(data, len, &r)) {
    dump("->chip", data, len);
    return tml_.write(data, len) ? static_cast<int>(len) : 0;
  }
  if (!r.pre.empty()) sendSwallowed(r.pre);
  dump("->chip", r.main.data(), r.main.size());
  if (!tml_.write(r.main.data(), r.main.size())) return 0;
  if (!r.post.empty()) sendSwallowed(r.post);
  return static_cast<int>(len);
}

void NciHal::onFirmwareFault() {
  fwFault_ = true;
  std::thread([this] {
    tml_.power(0);
    usleep(20000);
    tml_.power(1);
    emit(EVT_ERROR, ST_FAILED);
  }).detach();
}

void NciHal::emit(uint8_t event, uint8_t status) {
  EventCb cb;
  {
    std::lock_guard<std::mutex> l(mu_);
    cb = evCb_;
  }
  if (cb) cb(event, status);
}

bool NciHal::waitPacket(Packet* out, uint8_t b0mask, uint8_t b0val, uint8_t oid, int timeoutMs) {
  std::unique_lock<std::mutex> l(mu_);
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  for (;;) {
    while (!queue_.empty()) {
      Packet p = std::move(queue_.front());
      queue_.pop_front();
      if ((p[0] & b0mask) == b0val && (p[1] & 0x3F) == oid) {
        *out = std::move(p);
        return true;
      }
    }
    if (cv_.wait_until(l, deadline) == std::cv_status::timeout && queue_.empty()) return false;
  }
}

bool NciHal::exchange(const Packet& cmd, Packet* rsp, int timeoutMs) {
  {
    std::lock_guard<std::mutex> l(mu_);
    queue_.clear();
  }
  dump("->chip", cmd.data(), cmd.size());
  if (!tml_.write(cmd.data(), cmd.size())) return false;
  Packet r;
  if (!waitPacket(&r, 0xE0, 0x40, cmd[1] & 0x3F, timeoutMs)) {
    ALOGW("no response to %02x %02x", cmd[0], cmd[1]);
    return false;
  }
  if (rsp) *rsp = std::move(r);
  return true;
}

bool NciHal::resetAndInit(uint32_t* fwVersion) {
  Packet rsp;
  if (!exchange({0x20, 0x00, 0x01, 0x00}, &rsp)) return false;
  Packet ntf;
  if (!waitPacket(&ntf, 0xE0, 0x60, 0x00, 1000)) return false;
  if (ntf.size() >= 3 + 9 && fwVersion) {
    size_t n = ntf.size();
    *fwVersion = (static_cast<uint32_t>(ntf[n - 3]) << 16) | (static_cast<uint32_t>(ntf[n - 2]) << 8) | ntf[n - 1];
  }
  return exchange({0x20, 0x01, 0x02, 0x00, 0x00}, &rsp);
}

bool NciHal::bringUp(uint32_t* fwVersion) {
  for (int attempt = 0; attempt < 3; attempt++) {
    tml_.power(0);
    usleep(20000);
    tml_.power(1);
    usleep(100000);
    if (resetAndInit(fwVersion)) return true;
    ALOGW("controller did not answer (attempt %d)", attempt + 1);
  }
  return false;
}

bool NciHal::updateFirmware(const std::vector<uint8_t>& image) {
  ALOGI("downloading firmware %06x over SLINK", Slink::imageVersion(image));
  tml_.stopReader();
  if (!tml_.open(kDevNode)) return false;
  bool ok = Slink::download(tml_, image);
  tml_.power(0);
  usleep(100000);
  tml_.startReader([this](Packet&& p) { onPacket(std::move(p)); });
  ALOGI("firmware download %s", ok ? "done" : "FAILED");
  return ok;
}

// Restores the verified image when the controller runs another version or is silent. Bounded by
// kMaxUpdateAttempts per call and kMaxFailedUpdates in a row.
bool NciHal::ensureFirmware(uint32_t* fw, bool* up) {
  *up = bringUp(fw);
  std::vector<uint8_t> image;
  if (!Slink::loadVerifiedImage(kFirmware, &image)) return *up;
  const uint32_t want = Slink::imageVersion(image);
  for (int attempt = 0; attempt < kMaxUpdateAttempts && (!*up || *fw != want); attempt++) {
    if (failedUpdates_ >= kMaxFailedUpdates) {
      ALOGE("%d firmware writes in a row failed: not writing again until the service restarts", failedUpdates_);
      break;
    }
    ALOGW("controller firmware %06x, image %06x (%s): updating (attempt %d)", *fw, want,
          *up ? "mismatch" : "no answer", attempt + 1);
    bool wrote = updateFirmware(image);
    *up = bringUp(fw);
    if (wrote && *up && *fw == want) {
      failedUpdates_ = 0;
      fwFault_ = false;
      break;
    }
    failedUpdates_++;
  }
  return *up;
}

bool NciHal::open(EventCb ev, DataCb data) {
  nxp_ = NxpConf();
  slm_ = NxpConf();
  rf_ = NxpConf();
  nxp_.load(kNxpConf);
  slm_.load(kSlmConf);
  rf_.load(kRfConf);
  {
    uint32_t v = 0;
    mfcReaderEnabled_ = nxp_.getNum("MIFARE_READER_ENABLE", &v) && v != 0;
    legacyMfc_ = nxp_.getNum("LEGACY_MIFARE_READER", &v) && v != 0;
    mfcActive_ = false;
    emvProfile_ = false;
    felicaReader_ = false;
  }
  {
    std::lock_guard<std::mutex> l(mu_);
    mfcSwallow_ = 0;
  }
  {
    std::lock_guard<std::mutex> l(mu_);
    evCb_ = std::move(ev);
    dataCb_ = std::move(data);
    internal_ = true;
    queue_.clear();
  }
  if (!tml_.open(kDevNode)) return false;
  tml_.startReader([this](Packet&& p) { onPacket(std::move(p)); });

  uint32_t fw = 0;
  bool up = false;
  ensureFirmware(&fw, &up);
  if (!up) {
    ALOGE("NFC controller is not responding");
    {
      std::lock_guard<std::mutex> l(mu_);
      internal_ = false;
    }
    tml_.close();
    return false;
  }
  ALOGI("controller firmware %06x", fw);
  {
    std::lock_guard<std::mutex> l(mu_);
    internal_ = false;
    opened_ = true;
  }
  emit(EVT_OPEN_CPLT, ST_OK);
  return true;
}

bool NciHal::powerCycle() {
  {
    std::lock_guard<std::mutex> l(mu_);
    internal_ = true;
  }
  uint32_t fw = 0;
  bool ok = bringUp(&fw);
  {
    std::lock_guard<std::mutex> l(mu_);
    internal_ = false;
  }
  emit(EVT_OPEN_CPLT, ok ? ST_OK : ST_FAILED);
  return ok;
}

bool NciHal::preDiscover() {
  {
    std::lock_guard<std::mutex> l(mu_);
    if (!opened_) return false;
  }
  std::thread([this] {
    usleep(2000);
    emit(EVT_PRE_DISCOVER_CPLT, ST_OK);
  }).detach();
  return true;
}

bool NciHal::setConfigRaw(const Packet& cmd) {
  Packet rsp;
  if (!exchange(cmd, &rsp)) return false;
  if (rsp.size() >= 4 && rsp[3] != 0) {
    ALOGW("command %02x %02x status %02x", cmd[0], cmd[1], rsp[3]);
    return false;
  }
  return true;
}

bool NciHal::sendConfig(const char* key, const NxpConf& c) {
  Packet b;
  if (!c.getBytes(key, &b) || b.size() < 3) return true;
  return setConfigRaw(b);
}

bool NciHal::getConfig(uint8_t param, Packet* value) {
  Packet rsp;
  if (!exchange({0x20, 0x03, 0x03, 0x01, 0xA0, param}, &rsp)) return false;
  if (rsp.size() < 9 || rsp[3] != 0 || rsp[4] != 1) return false;
  size_t vlen = rsp[7];
  if (rsp.size() < 8 + vlen) return false;
  if (value) value->assign(rsp.begin() + 8, rsp.begin() + 8 + vlen);
  return true;
}

void NciHal::configBurst() {
  sendConfig("SLM_CORE_RF_FIELD", slm_);
  sendConfig("SLM_CORE_RF_FIELD_EXT", slm_);
  sendConfig("NXP_ACT_PROP_EXTN", nxp_);
  setConfigRaw({0x20, 0x02, 0x05, 0x01, 0xA0, 0x07, 0x01, 0x03});
  {
    Packet rsp;
    if (exchange({0x20, 0x03, 0x07, 0x03, 0xA0, 0x02, 0xA0, 0x03, 0xA0, 0x04}, &rsp)) dump("clock cfg", rsp.data(), rsp.size());
  }
  sendConfig("NXP_NFC_PROFILE_EXTN", nxp_);
  uint32_t tvdd = 0;
  if (nxp_.getNum("NXP_EXT_TVDD_CFG", &tvdd) && (tvdd == 1 || tvdd == 2))
    sendConfig(tvdd == 1 ? "NXP_EXT_TVDD_CFG_1" : "NXP_EXT_TVDD_CFG_2", nxp_);
  for (int i = 1; i < 32; i++) {
    std::string k = "NXP_RF_CONF_BLK_" + std::to_string(i);
    Packet b;
    if (!rf_.getBytes(k, &b) && !nxp_.getBytes(k, &b)) break;
    setConfigRaw(b);
  }
  sendConfig("NXP_CORE_CONF_EXTN", rf_);
  sendConfig("NXP_CORE_CONF_EXTN", nxp_);
  sendConfig("NXP_CORE_CONF", rf_);
  sendConfig("NXP_CORE_CONF", nxp_);

  uint32_t tianjin = 0;
  Packet v;
  getConfig(0xEC, nullptr);
  getConfig(0xD4, nullptr);
  if (nxp_.getNum("NXP_CHINA_TIANJIN_RF_ENABLED", &tianjin) && tianjin == 1 && getConfig(0x14, &v) &&
      v.size() == 0x20 && v[1] != 0) {
    v[1] = 0;
    Packet cmd = {0x20, 0x02, static_cast<uint8_t>(4 + v.size()), 0x01, 0xA0, 0x14, static_cast<uint8_t>(v.size())};
    cmd.insert(cmd.end(), v.begin(), v.end());
    setConfigRaw(cmd);
  }
  sendConfig("NXP_CORE_RF_FIELD", nxp_);
  setConfigRaw({0x20, 0x02, 0x06, 0x01, 0xA0, 0xF3, 0x02, 0x10, 0x27});
  if (getConfig(0x85, &v) && v.size() == 4 && !(v[3] & 0x10)) {
    v[3] |= 0x10;
    Packet cmd = {0x20, 0x02, 0x08, 0x01, 0xA0, 0x85, 0x04};
    cmd.insert(cmd.end(), v.begin(), v.end());
    setConfigRaw(cmd);
  }
  setConfigRaw({0x20, 0x02, 0x05, 0x01, 0xA0, 0xF1, 0x01, 0x00});
}

bool NciHal::coreInitialized() {
  {
    std::lock_guard<std::mutex> l(mu_);
    if (!opened_) return false;
    internal_ = true;
  }
  configBurst();
  uint32_t fw = 0;
  bool ok = resetAndInit(&fw);
  {
    std::lock_guard<std::mutex> l(mu_);
    internal_ = false;
  }
  emit(EVT_POST_INIT_CPLT, ok ? ST_OK : ST_FAILED);
  return ok;
}

int NciHal::write(const uint8_t* data, size_t len) {
  if (!opened_ || len < 3) return 0;
  // GID 0xF / OID 0xC (Android vendor commands) is not implemented by the controller; reject it.
  if (len >= 4 && data[0] == 0x2F && data[1] == 0x0C) {
    reply({0x4F, 0x0C, 0x02, data[3], 0x01});
    return static_cast<int>(len);
  }
  if (len >= 4 && data[0] == 0xFE && data[1] == 0xFE && data[2] == 0xFE) {
    felicaReader_ = data[3] != 0;
    reply({0x00, 0x00, 0x00, 0x00});
    return static_cast<int>(len);
  }
  if (mfcActive_ && !legacyMfc_ && data[0] == 0x00) return writeMfc(data, len);

  Packet cmd(data, data + len);
  if (len >= 8 && cmd[0] == 0x20 && cmd[1] == 0x02 && cmd[2] == 0x05 && cmd[3] == 0x01 && cmd[4] == 0xA0 &&
      cmd[5] == 0x44 && cmd[6] == 0x01) {
    emvProfile_ = cmd[7] == 0x01;
  }
  if (emvProfile_ && len >= 4 && cmd[0] == 0x21 && cmd[1] == 0x03) {
    cmd = {0x21, 0x03, 0x05, 0x02, 0x00, 0x01, 0x01, 0x01};
  } else if (mfcReaderEnabled_ && len >= 4 && len <= 252 && cmd[0] == 0x21 && cmd[1] == 0x00) {
    cmd.push_back(0x80);
    cmd.push_back(0x01);
    cmd.push_back(0x80);
    cmd[2] += 3;
    cmd[3] += 1;
    mfcActive_ = false;
  } else if (len == 3 && cmd[0] == 0x00 && cmd[1] == 0x00 && cmd[2] == 0x00) {
    cmd = {0x2F, 0x11, 0x00};
  }
  dump("->chip", cmd.data(), cmd.size());
  return tml_.write(cmd.data(), cmd.size()) ? static_cast<int>(len) : 0;
}

bool NciHal::close(bool hostSwitchedOff) {
  (void)hostSwitchedOff;
  {
    std::lock_guard<std::mutex> l(mu_);
    if (!opened_) return false;
    opened_ = false;
    internal_ = true;
  }
  setConfigRaw({0x20, 0x02, 0x05, 0x01, 0xA0, 0x07, 0x01, 0x02});
  Packet rsp;
  if (exchange({0x20, 0x00, 0x01, 0x00}, &rsp)) {
    Packet ntf;
    waitPacket(&ntf, 0xE0, 0x60, 0x00, 500);
  }
  {
    std::lock_guard<std::mutex> l(mu_);
    internal_ = false;
  }
  emit(EVT_CLOSE_CPLT, ST_OK);
  tml_.close();
  return true;
}

}  // namespace slm_nfc

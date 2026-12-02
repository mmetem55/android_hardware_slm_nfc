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

// ----------------------------------------------------------------------------------------------
// packet routing
// ----------------------------------------------------------------------------------------------

void NciHal::onPacket(Packet&& p) {
  dump("chip->", p.data(), p.size());
  // Vendor notifications (GID 0xE) carry the SLM information block / firmware error reports; the NFC
  // stack must not see them.
  if (p[0] == 0x6E) {
    if (p.size() > 4 && p[1] == 0x02) ALOGI("SLM info notification (%zu bytes)", p.size());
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
  }
  if (cb) cb(p.data(), p.size());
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
  // response: message type RSP (0b010) with the same GID/OID
  if (!waitPacket(&r, 0xE0, 0x40, cmd[1] & 0x3F, timeoutMs)) {
    ALOGW("no response to %02x %02x", cmd[0], cmd[1]);
    return false;
  }
  if (rsp) *rsp = std::move(r);
  return true;
}

// ----------------------------------------------------------------------------------------------
// bring-up
// ----------------------------------------------------------------------------------------------

bool NciHal::resetAndInit(uint32_t* fwVersion) {
  Packet rsp;
  if (!exchange({0x20, 0x00, 0x01, 0x00}, &rsp)) return false;  // CORE_RESET, keep configuration
  Packet ntf;
  if (!waitPacket(&ntf, 0xE0, 0x60, 0x00, 1000)) return false;  // CORE_RESET_NTF
  if (ntf.size() >= 3 + 9 && fwVersion) {
    size_t n = ntf.size();
    *fwVersion = (static_cast<uint32_t>(ntf[n - 3]) << 16) | (static_cast<uint32_t>(ntf[n - 2]) << 8) | ntf[n - 1];
  }
  return exchange({0x20, 0x01, 0x02, 0x00, 0x00}, &rsp);  // CORE_INIT (NCI 2.0)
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

bool NciHal::updateFirmware() {
  std::vector<uint8_t> image;
  if (!Slink::loadImage(kFirmware, &image)) {
    ALOGE("cannot load %s", kFirmware);
    return false;
  }
  ALOGI("downloading firmware %06x over SLINK", Slink::imageVersion(image));
  tml_.stopReader();  // also closes the descriptor
  if (!tml_.open(kDevNode)) return false;
  bool ok = Slink::download(tml_, image);
  tml_.power(0);
  usleep(100000);
  tml_.startReader([this](Packet&& p) { onPacket(std::move(p)); });
  ALOGI("firmware download %s", ok ? "done" : "FAILED");
  return ok;
}

bool NciHal::open(EventCb ev, DataCb data) {
  nxp_ = NxpConf();
  slm_ = NxpConf();
  rf_ = NxpConf();
  nxp_.load(kNxpConf);
  slm_.load(kSlmConf);
  rf_.load(kRfConf);
  {
    std::lock_guard<std::mutex> l(mu_);
    evCb_ = std::move(ev);
    dataCb_ = std::move(data);
    internal_ = true;
    queue_.clear();
  }
  if (!tml_.open(kDevNode)) return false;
  tml_.startReader([this](Packet&& p) { onPacket(std::move(p)); });

  std::vector<uint8_t> image;
  bool haveImage = Slink::loadImage(kFirmware, &image);
  uint32_t fw = 0;
  bool up = bringUp(&fw);
  if (haveImage && (!up || fw != Slink::imageVersion(image))) {
    ALOGW("controller firmware %06x, image %06x (%s): updating", fw, Slink::imageVersion(image),
          up ? "mismatch" : "no answer");
    if (updateFirmware()) up = bringUp(&fw);
  }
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
  // The stack waits for the completion event after a successful preDiscover(); deliver it once the
  // binder call has returned.
  std::thread([this] {
    usleep(2000);
    emit(EVT_PRE_DISCOVER_CPLT, ST_OK);
  }).detach();
  return true;
}

// ----------------------------------------------------------------------------------------------
// post-init vendor configuration
// ----------------------------------------------------------------------------------------------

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
  if (!c.getBytes(key, &b) || b.size() < 3) return true;  // not configured
  return setConfigRaw(b);
}

// CORE_GET_CONFIG for one 2 byte vendor parameter (A0 xx); returns the parameter value.
bool NciHal::getConfig(uint8_t param, Packet* value) {
  Packet rsp;
  if (!exchange({0x20, 0x03, 0x03, 0x01, 0xA0, param}, &rsp)) return false;
  // 40 03 len | status | count | A0 pp vlen value...
  if (rsp.size() < 9 || rsp[3] != 0 || rsp[4] != 1) return false;
  size_t vlen = rsp[7];
  if (rsp.size() < 8 + vlen) return false;
  if (value) value->assign(rsp.begin() + 8, rsp.begin() + 8 + vlen);
  return true;
}

void NciHal::configBurst() {
  sendConfig("SLM_CORE_RF_FIELD", slm_);
  sendConfig("SLM_CORE_RF_FIELD_EXT", slm_);
  sendConfig("NXP_ACT_PROP_EXTN", nxp_);              // 2F 02 00: controller information
  setConfigRaw({0x20, 0x02, 0x05, 0x01, 0xA0, 0x07, 0x01, 0x03});  // VEN_CFG: default
  {  // clock configuration (A0 02/03/04): read back as one query, never rewritten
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
    // "Setting Non-Mifare reader for china tianjin"
    v[1] = 0;
    Packet cmd = {0x20, 0x02, static_cast<uint8_t>(4 + v.size()), 0x01, 0xA0, 0x14, static_cast<uint8_t>(v.size())};
    cmd.insert(cmd.end(), v.begin(), v.end());
    setConfigRaw(cmd);
  }
  sendConfig("NXP_CORE_RF_FIELD", nxp_);                                   // A0 62
  setConfigRaw({0x20, 0x02, 0x06, 0x01, 0xA0, 0xF3, 0x02, 0x10, 0x27});  // standby/idle timer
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
  bool ok = resetAndInit(&fw);  // apply the configuration
  {
    std::lock_guard<std::mutex> l(mu_);
    internal_ = false;
  }
  emit(EVT_POST_INIT_CPLT, ok ? ST_OK : ST_FAILED);
  return ok;
}

// ----------------------------------------------------------------------------------------------
// stack traffic
// ----------------------------------------------------------------------------------------------

int NciHal::write(const uint8_t* data, size_t len) {
  if (!opened_ || len < 3) return 0;
  // Android vendor commands (get caps, observe mode, polling frames...): unknown to this firmware.
  if (len >= 4 && data[0] == 0x2F && data[1] == 0x0C) {
    Packet rsp = {0x4F, 0x0C, 0x02, data[3], 0x01};  // STATUS_REJECTED
    std::thread([this, rsp] {
      usleep(3000);
      DataCb cb;
      {
        std::lock_guard<std::mutex> l(mu_);
        cb = dataCb_;
      }
      if (cb) cb(rsp.data(), rsp.size());
    }).detach();
    return static_cast<int>(len);
  }
  dump("->chip", data, len);
  return tml_.write(data, len) ? static_cast<int>(len) : 0;
}

bool NciHal::close(bool hostSwitchedOff) {
  (void)hostSwitchedOff;
  {
    std::lock_guard<std::mutex> l(mu_);
    if (!opened_) return false;
    opened_ = false;
    internal_ = true;
  }
  // card emulation / VEN behaviour while NFC is off (same as the stock HAL)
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

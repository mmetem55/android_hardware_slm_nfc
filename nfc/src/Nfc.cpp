// SPDX-License-Identifier: Apache-2.0
#include "Nfc.h"

#include <android/binder_auto_utils.h>
#include <android/log.h>

#include <cstdio>

#define LOG_TAG "slm_nfc.aidl"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace aidl::android::hardware::nfc {

static ndk::ScopedAStatus failed() {
  return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(NfcStatus::FAILED));
}

void Nfc::onClientDeath(void* cookie) {
  Nfc* self = static_cast<Nfc*>(cookie);
  ALOGI("NFC stack died, closing the controller");
  std::lock_guard<std::mutex> l(self->lock_);
  self->hal_.close(false);
  std::lock_guard<std::mutex> c(self->cbLock_);
  self->callback_.reset();
}

ndk::ScopedAStatus Nfc::open(const std::shared_ptr<INfcClientCallback>& clientCallback) {
  if (!clientCallback) return failed();
  std::lock_guard<std::mutex> l(lock_);
  {
    std::lock_guard<std::mutex> c(cbLock_);
    callback_ = clientCallback;
  }
  if (!deathRecipient_) deathRecipient_ = AIBinder_DeathRecipient_new(&Nfc::onClientDeath);
  AIBinder_linkToDeath(clientCallback->asBinder().get(), deathRecipient_, this);

  auto onEvent = [this](uint8_t event, uint8_t status) {
    std::shared_ptr<INfcClientCallback> cb;
    {
      std::lock_guard<std::mutex> c(cbLock_);
      cb = callback_;
    }
    if (cb) cb->sendEvent(static_cast<NfcEvent>(event), static_cast<NfcStatus>(status));
  };
  auto onData = [this](const uint8_t* data, size_t len) {
    std::shared_ptr<INfcClientCallback> cb;
    {
      std::lock_guard<std::mutex> c(cbLock_);
      cb = callback_;
    }
    if (cb) cb->sendData(std::vector<uint8_t>(data, data + len));
  };
  return hal_.open(onEvent, onData) ? ndk::ScopedAStatus::ok() : failed();
}

ndk::ScopedAStatus Nfc::close(NfcCloseType type) {
  std::lock_guard<std::mutex> l(lock_);
  bool ok = hal_.close(type == NfcCloseType::HOST_SWITCHED_OFF);
  return ok ? ndk::ScopedAStatus::ok() : failed();
}

ndk::ScopedAStatus Nfc::coreInitialized() {
  std::lock_guard<std::mutex> l(lock_);
  return hal_.coreInitialized() ? ndk::ScopedAStatus::ok() : failed();
}

ndk::ScopedAStatus Nfc::factoryReset() {
  // The controller keeps no host side state worth wiping.
  return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Nfc::powerCycle() {
  std::lock_guard<std::mutex> l(lock_);
  return hal_.powerCycle() ? ndk::ScopedAStatus::ok() : failed();
}

ndk::ScopedAStatus Nfc::preDiscover() { return hal_.preDiscover() ? ndk::ScopedAStatus::ok() : failed(); }

ndk::ScopedAStatus Nfc::write(const std::vector<uint8_t>& data, int32_t* _aidl_return) {
  *_aidl_return = data.empty() ? 0 : hal_.write(data.data(), data.size());
  return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Nfc::setEnableVerboseLogging(bool enable) {
  verbose_ = enable;
  slm_nfc::NciHal::setVerbose(enable);
  return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Nfc::isVerboseLoggingEnabled(bool* _aidl_return) {
  *_aidl_return = verbose_;
  return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Nfc::controlGranted(NfcStatus* _aidl_return) {
  *_aidl_return = NfcStatus::OK;
  return ndk::ScopedAStatus::ok();
}

// Same keys and defaults the stock HAL reads from libnfc-nxp.conf.
ndk::ScopedAStatus Nfc::getConfig(NfcConfig* _aidl_return) {
  slm_nfc::NxpConf c;
  c.load(slm_nfc::NciHal::kNxpConf);
  NfcConfig cfg;
  uint32_t n = 0;
  std::vector<uint8_t> b;
  if (c.getNum("NFA_POLL_BAIL_OUT_MODE", &n)) cfg.nfaPollBailOutMode = n != 0;
  if (c.getNum("ISO_DEP_MAX_TRANSCEIVE", &n)) cfg.maxIsoDepTransceiveLength = static_cast<int32_t>(n);
  if (c.getNum("DEFAULT_OFFHOST_ROUTE", &n)) cfg.defaultOffHostRoute = static_cast<int8_t>(n);
  if (c.getNum("DEFAULT_NFCF_ROUTE", &n)) cfg.defaultOffHostRouteFelica = static_cast<int8_t>(n);
  if (c.getNum("DEFAULT_SYS_CODE_ROUTE", &n)) cfg.defaultSystemCodeRoute = static_cast<int8_t>(n);
  if (c.getNum("DEFAULT_SYS_CODE_PWR_STATE", &n)) cfg.defaultSystemCodePowerState = static_cast<int8_t>(n);
  if (c.getNum("DEFAULT_ROUTE", &n)) cfg.defaultRoute = static_cast<int8_t>(n);
  if (c.getNum("DEFAULT_ISODEP_ROUTE", &n)) cfg.defaultIsoDepRoute = static_cast<int8_t>(n);
  if (c.getNum("OFF_HOST_ESE_PIPE_ID", &n)) cfg.offHostESEPipeId = static_cast<int8_t>(n);
  if (c.getNum("OFF_HOST_SIM_PIPE_ID", &n)) cfg.offHostSIMPipeId = static_cast<int8_t>(n);
  if (c.getNum("T4T_NFCEE_ENABLE", &n)) cfg.t4tNfceeEnable = (n & 1) != 0;
  if (c.getBytes("DEVICE_HOST_WHITE_LIST", &b) || c.getBytes("DEVICE_HOST_ALLOW_LIST", &b))
    cfg.hostAllowlist.assign(b.begin(), b.end());
  if (c.getBytes("OFF_HOST_SIM_PIPE_IDS", &b)) cfg.offHostSimPipeIds.assign(b.begin(), b.end());
  if (c.getBytes("OFFHOST_ROUTE_UICC", &b)) cfg.offHostRouteUicc.assign(b.begin(), b.end());
  if (c.getBytes("OFFHOST_ROUTE_ESE", &b)) cfg.offHostRouteEse.assign(b.begin(), b.end());
  if (c.getBytes("NFA_PROPRIETARY_CFG", &b) && b.size() == 10) {
    cfg.nfaProprietaryCfg.protocol18092Active = static_cast<int8_t>(b[0]);
    cfg.nfaProprietaryCfg.protocolBPrime = static_cast<int8_t>(b[1]);
    cfg.nfaProprietaryCfg.protocolDual = static_cast<int8_t>(b[2]);
    cfg.nfaProprietaryCfg.protocol15693 = static_cast<int8_t>(b[3]);
    cfg.nfaProprietaryCfg.protocolKovio = static_cast<int8_t>(b[4]);
    cfg.nfaProprietaryCfg.protocolMifare = static_cast<int8_t>(b[5]);
    cfg.nfaProprietaryCfg.discoveryPollKovio = static_cast<int8_t>(b[6]);
    cfg.nfaProprietaryCfg.discoveryPollBPrime = static_cast<int8_t>(b[7]);
    cfg.nfaProprietaryCfg.discoveryListenBPrime = static_cast<int8_t>(b[8]);
    cfg.nfaProprietaryCfg.protocolChineseId = static_cast<int8_t>(b[9]);
  } else {
    cfg.nfaProprietaryCfg = {static_cast<int8_t>(0xFF), static_cast<int8_t>(0xFF), static_cast<int8_t>(0xFF),
                             static_cast<int8_t>(0xFF), static_cast<int8_t>(0xFF), static_cast<int8_t>(0xFF),
                             static_cast<int8_t>(0xFF), static_cast<int8_t>(0xFF), static_cast<int8_t>(0xFF),
                             static_cast<int8_t>(0xFF)};
  }
  if (c.getNum("PRESENCE_CHECK_ALGORITHM", &n) && n <= 2) cfg.presenceCheckAlgorithm = static_cast<PresenceCheckAlgorithm>(n);
  *_aidl_return = std::move(cfg);
  return ndk::ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::nfc

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <aidl/android/hardware/nfc/BnNfc.h>
#include <aidl/android/hardware/nfc/INfcClientCallback.h>
#include <aidl/android/hardware/nfc/NfcCloseType.h>
#include <aidl/android/hardware/nfc/NfcConfig.h>
#include <aidl/android/hardware/nfc/NfcEvent.h>
#include <aidl/android/hardware/nfc/NfcStatus.h>

#include <memory>
#include <mutex>

#include "NciHal.h"

namespace aidl::android::hardware::nfc {

class Nfc : public BnNfc {
 public:
  ::ndk::ScopedAStatus open(const std::shared_ptr<INfcClientCallback>& clientCallback) override;
  ::ndk::ScopedAStatus close(NfcCloseType type) override;
  ::ndk::ScopedAStatus coreInitialized() override;
  ::ndk::ScopedAStatus factoryReset() override;
  ::ndk::ScopedAStatus getConfig(NfcConfig* _aidl_return) override;
  ::ndk::ScopedAStatus powerCycle() override;
  ::ndk::ScopedAStatus preDiscover() override;
  ::ndk::ScopedAStatus write(const std::vector<uint8_t>& data, int32_t* _aidl_return) override;
  ::ndk::ScopedAStatus setEnableVerboseLogging(bool enable) override;
  ::ndk::ScopedAStatus isVerboseLoggingEnabled(bool* _aidl_return) override;
  ::ndk::ScopedAStatus controlGranted(NfcStatus* _aidl_return) override;

 private:
  static void onClientDeath(void* cookie);

  slm_nfc::NciHal hal_;
  std::mutex lock_;  // serialises open/close/coreInitialized/powerCycle
  std::mutex cbLock_;
  std::shared_ptr<INfcClientCallback> callback_;
  AIBinder_DeathRecipient* deathRecipient_ = nullptr;
  bool verbose_ = false;
};

}  // namespace aidl::android::hardware::nfc

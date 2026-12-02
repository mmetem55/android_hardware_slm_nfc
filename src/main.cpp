// SPDX-License-Identifier: Apache-2.0
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/log.h>

#include "Nfc.h"

int main() {
  __android_log_print(ANDROID_LOG_INFO, "slm_nfc", "SLM NFC AIDL HAL starting");
  ABinderProcess_setThreadPoolMaxThreadCount(2);
  auto nfc = ndk::SharedRefBase::make<aidl::android::hardware::nfc::Nfc>();
  const std::string name = std::string(aidl::android::hardware::nfc::Nfc::descriptor) + "/default";
  binder_status_t st = AServiceManager_addService(nfc->asBinder().get(), name.c_str());
  if (st != STATUS_OK) {
    __android_log_print(ANDROID_LOG_ERROR, "slm_nfc", "registering %s failed: %d", name.c_str(), st);
    return 1;
  }
  ABinderProcess_joinThreadPool();
  return 1;
}

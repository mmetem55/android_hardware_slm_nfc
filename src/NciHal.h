// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <vector>

#include "NxpConf.h"
#include "NxpExt.h"
#include "Tml.h"

namespace slm_nfc {

enum HalEvent : uint8_t { EVT_OPEN_CPLT = 0, EVT_CLOSE_CPLT = 1, EVT_POST_INIT_CPLT = 2, EVT_PRE_DISCOVER_CPLT = 3, EVT_ERROR = 5 };
enum HalStatus : uint8_t { ST_OK = 0, ST_FAILED = 1 };

class NciHal {
 public:
  using EventCb = std::function<void(uint8_t event, uint8_t status)>;
  using DataCb = std::function<void(const uint8_t* data, size_t len)>;

  static constexpr const char* kDevNode = "/dev/pn553";
  static constexpr const char* kNxpConf = "/vendor/etc/libnfc-nxp.conf";
  static constexpr const char* kSlmConf = "/vendor/etc/libnfc-slm.conf";
  static constexpr const char* kRfConf = "/vendor/etc/libnfc-nxp_RF.conf";
  static constexpr const char* kFirmware = "/vendor/etc/firmware_slm.bin";
  // Firmware write limits: per bring-up, and consecutive failures before writes stop until restart.
  static constexpr int kMaxUpdateAttempts = 3;
  static constexpr int kMaxFailedUpdates = 3;

  bool open(EventCb ev, DataCb data);
  bool close(bool hostSwitchedOff);
  bool coreInitialized();
  bool powerCycle();
  bool preDiscover();
  int write(const uint8_t* data, size_t len);
  const NxpConf& conf() const { return nxp_; }
  static void setVerbose(bool v);
  static bool verbose();

 private:
  using Packet = std::vector<uint8_t>;

  void onPacket(Packet&& p);
  void emit(uint8_t event, uint8_t status);
  bool exchange(const Packet& cmd, Packet* rsp, int timeoutMs = 1000);
  bool waitPacket(Packet* out, uint8_t b0mask, uint8_t b0val, uint8_t oid, int timeoutMs);
  bool resetAndInit(uint32_t* fwVersion);
  bool bringUp(uint32_t* fwVersion);
  bool updateFirmware(const std::vector<uint8_t>& image);
  bool ensureFirmware(uint32_t* fw, bool* up);
  void onFirmwareFault();
  bool sendConfig(const char* key, const NxpConf& c);
  bool setConfigRaw(const Packet& cmd);
  bool getConfig(uint8_t param, Packet* value);
  void configBurst();
  void reply(Packet rsp);
  int writeMfc(const uint8_t* data, size_t len);
  bool sendSwallowed(const Packet& pkt);

  Tml tml_;
  NxpConf nxp_, slm_, rf_;
  EventCb evCb_;
  DataCb dataCb_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Packet> queue_;
  bool internal_ = false;
  bool opened_ = false;
  int failedUpdates_ = 0;
  bool mfcReaderEnabled_ = false;
  bool legacyMfc_ = false;
  std::atomic<bool> mfcActive_{false};
  std::atomic<bool> emvProfile_{false};
  std::atomic<bool> felicaReader_{false};
  int mfcSwallow_ = 0;
  bool fwFault_ = false;
};

}  // namespace slm_nfc

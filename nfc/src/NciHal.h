// SPDX-License-Identifier: Apache-2.0
// HAL core for the SLM NFC controller. Behaviour is a clean-room reimplementation of what the stock
// Transsion/NXP "pn8x" HAL does on this phone (captured with strace on /dev/pn553 and the HAL's
// logs, plus decompilation of nfc_nci_nxp.so):
//   open()            power cycle, CORE_RESET + CORE_INIT to read the firmware version, SLINK update
//                     when the version differs from /vendor/etc/firmware_slm.bin, event OPEN_CPLT
//   write()           transparent NCI pass-through; Android vendor commands (GID 0xF/OID 0xC) that the
//                     firmware does not know are answered locally with STATUS_REJECTED
//   coreInitialized() the vendor configuration burst derived from libnfc-nxp.conf / libnfc-slm.conf
//                     / libnfc-nxp_RF.conf, closing with CORE_RESET + CORE_INIT, event POST_INIT_CPLT
//   close()           VEN_CFG for card emulation in phone-off, CORE_RESET, event CLOSE_CPLT
// Vendor notifications from the controller (GID 0xE, e.g. 6E 02 <slm info>) are consumed here.
#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <vector>

#include "NxpConf.h"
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

  bool open(EventCb ev, DataCb data);
  bool close(bool hostSwitchedOff);
  bool coreInitialized();
  bool powerCycle();
  bool preDiscover();  // no vendor action needed; completes immediately with PRE_DISCOVER_CPLT
  int write(const uint8_t* data, size_t len);  // returns bytes accepted, 0 on failure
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
  bool updateFirmware();
  bool sendConfig(const char* key, const NxpConf& c);
  bool setConfigRaw(const Packet& cmd);
  bool getConfig(uint8_t param, Packet* value);
  void configBurst();

  Tml tml_;
  NxpConf nxp_, slm_, rf_;
  EventCb evCb_;
  DataCb dataCb_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Packet> queue_;
  bool internal_ = false;
  bool opened_ = false;
};

}  // namespace slm_nfc

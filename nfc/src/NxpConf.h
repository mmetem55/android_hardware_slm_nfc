// SPDX-License-Identifier: Apache-2.0
// Parser for the NXP style libnfc-*.conf files:  KEY=0x12 | KEY=34 | KEY="str" | KEY={ 01, 02, ... }
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace slm_nfc {

class NxpConf {
 public:
  // Merge another file into this set (later files win). Returns false if unreadable.
  bool load(const std::string& path);

  bool getNum(const std::string& key, uint32_t* out) const;
  bool getStr(const std::string& key, std::string* out) const;
  bool getBytes(const std::string& key, std::vector<uint8_t>* out) const;

 private:
  struct Value {
    bool isNum = false, isStr = false, isBytes = false;
    uint32_t num = 0;
    std::string str;
    std::vector<uint8_t> bytes;
  };
  std::map<std::string, Value> values_;
};

}  // namespace slm_nfc

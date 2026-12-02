// SPDX-License-Identifier: Apache-2.0
#include "NxpConf.h"

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace slm_nfc {

static bool isKeyChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

bool NxpConf::load(const std::string& path) {
  std::ifstream f(path);
  if (!f) return false;
  std::stringstream ss;
  ss << f.rdbuf();
  // strip comments ('#' to end of line); the files never contain '#' inside strings
  std::string text;
  {
    std::string line;
    ss.seekg(0);
    while (std::getline(ss, line)) {
      size_t h = line.find('#');
      if (h != std::string::npos) line.resize(h);
      text += line;
      text += '\n';
    }
  }
  size_t i = 0, n = text.size();
  while (i < n) {
    while (i < n && !isKeyChar(text[i])) i++;
    size_t ks = i;
    while (i < n && isKeyChar(text[i])) i++;
    if (ks == i) break;
    std::string key = text.substr(ks, i - ks);
    size_t j = i;
    while (j < n && (text[j] == ' ' || text[j] == '\t')) j++;
    if (j >= n || text[j] != '=') continue;  // not an assignment
    j++;
    while (j < n && (text[j] == ' ' || text[j] == '\t')) j++;
    Value v;
    if (j < n && text[j] == '{') {
      size_t e = text.find('}', j);
      if (e == std::string::npos) break;
      std::string body = text.substr(j + 1, e - j - 1);
      size_t k = 0;
      while (k < body.size()) {
        while (k < body.size() && !std::isxdigit(static_cast<unsigned char>(body[k]))) k++;
        size_t s = k;
        while (k < body.size() && std::isxdigit(static_cast<unsigned char>(body[k]))) k++;
        if (k > s) v.bytes.push_back(static_cast<uint8_t>(std::strtoul(body.substr(s, k - s).c_str(), nullptr, 16)));
      }
      v.isBytes = true;
      i = e + 1;
    } else if (j < n && text[j] == '"') {
      size_t e = text.find('"', j + 1);
      if (e == std::string::npos) break;
      v.str = text.substr(j + 1, e - j - 1);
      v.isStr = true;
      i = e + 1;
    } else {
      size_t e = j;
      while (e < n && !std::isspace(static_cast<unsigned char>(text[e]))) e++;
      std::string tok = text.substr(j, e - j);
      v.num = static_cast<uint32_t>(std::strtoul(tok.c_str(), nullptr, 0));
      v.isNum = true;
      i = e;
    }
    values_[key] = std::move(v);
  }
  return true;
}

bool NxpConf::getNum(const std::string& key, uint32_t* out) const {
  auto it = values_.find(key);
  if (it == values_.end() || !it->second.isNum) return false;
  *out = it->second.num;
  return true;
}

bool NxpConf::getStr(const std::string& key, std::string* out) const {
  auto it = values_.find(key);
  if (it == values_.end() || !it->second.isStr) return false;
  *out = it->second.str;
  return true;
}

bool NxpConf::getBytes(const std::string& key, std::vector<uint8_t>* out) const {
  auto it = values_.find(key);
  if (it == values_.end() || !it->second.isBytes) return false;
  *out = it->second.bytes;
  return true;
}

}  // namespace slm_nfc

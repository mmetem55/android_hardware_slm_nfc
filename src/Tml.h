// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>
#include <vector>

namespace slm_nfc {

// Transport to /dev/pn553: power control ioctls, I2C transfers and the NCI reader thread.
class Tml {
 public:
  using PacketCb = std::function<void(std::vector<uint8_t>&&)>;

  ~Tml() { close(); }

  bool open(const char* node);
  void close();
  bool isOpen() const { return fd_ >= 0; }

  bool power(unsigned long mode);

  bool write(const uint8_t* data, size_t len);
  int readPoll(uint8_t* buf, size_t len, int timeoutMs);

  void startReader(PacketCb cb);
  void stopReader();

 private:
  void readerLoop();
  bool readFull(uint8_t* buf, size_t len);

  int fd_ = -1;
  std::atomic<bool> stop_{false};
  std::thread reader_;
  PacketCb cb_;
};

}  // namespace slm_nfc

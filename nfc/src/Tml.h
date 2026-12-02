// SPDX-License-Identifier: Apache-2.0
// Transport to the NFC controller: /dev/pn553 (I2C + IRQ + VEN/DWL power pins behind ioctls).
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>
#include <vector>

namespace slm_nfc {

class Tml {
 public:
  using PacketCb = std::function<void(std::vector<uint8_t>&&)>;

  ~Tml() { close(); }

  bool open(const char* node);
  void close();
  bool isOpen() const { return fd_ >= 0; }

  // NFC_SET_PWR: 0 off, 1 normal mode, 2 download mode (DWL high, VEN toggle), 4 DWL high, 6 DWL low
  bool power(unsigned long mode);

  // One I2C transfer; retries a few times while the controller sleeps (address NACK).
  bool write(const uint8_t* data, size_t len);
  // Raw read used by the download protocol (non blocking, polls until timeout).
  int readPoll(uint8_t* buf, size_t len, int timeoutMs);

  // Reader thread: NCI packets (3 byte header + payload) are delivered through cb.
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

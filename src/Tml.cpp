// SPDX-License-Identifier: Apache-2.0
#include "Tml.h"

#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/ioctl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cstring>

#define LOG_TAG "slm_nfc.tml"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace slm_nfc {

#define NFC_MAGIC 0xE9
#define NFC_SET_PWR _IOW(NFC_MAGIC, 0x01, unsigned long)

bool Tml::open(const char* node) {
  if (fd_ >= 0) return true;
  fd_ = ::open(node, O_RDWR);
  if (fd_ < 0) {
    ALOGE("open(%s): %s", node, strerror(errno));
    return false;
  }
  return true;
}

void Tml::close() {
  stopReader();
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

bool Tml::power(unsigned long mode) {
  if (fd_ < 0) return false;
  if (ioctl(fd_, NFC_SET_PWR, mode) < 0) {
    ALOGE("NFC_SET_PWR(%lu): %s", mode, strerror(errno));
    return false;
  }
  return true;
}

bool Tml::write(const uint8_t* data, size_t len) {
  if (fd_ < 0) return false;
  for (int attempt = 0; attempt < 5; attempt++) {
    ssize_t r = ::write(fd_, data, len);
    if (r == static_cast<ssize_t>(len)) return true;
    // the controller NACKs its address while in standby; give it time to wake up
    if (r < 0 && (errno == EIO || errno == ENXIO || errno == EREMOTEIO || errno == EAGAIN)) {
      usleep(5000);
      continue;
    }
    break;
  }
  ALOGE("write(%zu) failed: %s", len, strerror(errno));
  return false;
}

int Tml::readPoll(uint8_t* buf, size_t len, int timeoutMs) {
  if (fd_ < 0) return -1;
  int fl = fcntl(fd_, F_GETFL);
  fcntl(fd_, F_SETFL, fl | O_NONBLOCK);
  int ret = -1;
  for (int t = 0; t < timeoutMs; t += 5) {
    ssize_t r = ::read(fd_, buf, len);
    if (r > 0) {
      ret = static_cast<int>(r);
      break;
    }
    usleep(5000);
  }
  fcntl(fd_, F_SETFL, fl);
  return ret;
}

bool Tml::readFull(uint8_t* buf, size_t len) {
  size_t got = 0;
  while (got < len && !stop_) {
    ssize_t r = ::read(fd_, buf + got, len - got);  // blocks until the IRQ line is raised
    if (r <= 0) {
      if (r < 0 && (errno == EINTR || errno == EAGAIN)) continue;
      return false;
    }
    got += static_cast<size_t>(r);
  }
  return got == len;
}

void Tml::readerLoop() {
  while (!stop_) {
    uint8_t hdr[3];
    if (!readFull(hdr, 3)) break;
    std::vector<uint8_t> pkt(hdr, hdr + 3);
    if (hdr[2] > 0) {
      pkt.resize(3 + hdr[2]);
      if (!readFull(pkt.data() + 3, hdr[2])) break;
    }
    if (cb_) cb_(std::move(pkt));
  }
}

void Tml::startReader(PacketCb cb) {
  stopReader();
  cb_ = std::move(cb);
  stop_ = false;
  reader_ = std::thread([this] { readerLoop(); });
}

void Tml::stopReader() {
  stop_ = true;
  if (reader_.joinable()) {
    // closing the descriptor makes the driver's flush() wake a reader blocked on the IRQ
    int fd = fd_;
    if (fd >= 0) {
      fd_ = -1;
      ::close(fd);
    }
    reader_.join();
  }
}

}  // namespace slm_nfc

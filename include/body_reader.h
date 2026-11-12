#pragma once
// An HTTP body as ArduinoJson reads it, over a non-blocking TLS socket. NetworkClientSecure::read()
// answers -1 whenever the next TLS record has not been received and decrypted yet, and the core's
// Stream readers take that as the end of the stream: handed the client directly, the parser stops
// at the first record boundary it catches up with, and a ~45 KB network answer never parses.

#include <cstddef>
#include <cstdint>

namespace casambi {

// Client: int read(uint8_t *, size_t), negative or 0 for nothing yet, and connected().
// wait: one pause of about 1 ms, so patience is the read timeout in milliseconds; false ends the
// body there (the caller's own deadline).
template <typename Client, typename Wait>
class BodyReader {
 public:
  BodyReader(Client &client, Wait wait, uint32_t patience) : client_(client), wait_(wait), patience_(patience) {}

  int read() {
    if (pos_ == len_ && !fill()) return -1;
    return buf_[pos_++];
  }

 private:
  bool fill() {
    for (uint32_t waited = 0;; waited++) {
      const int r = client_.read(buf_, sizeof buf_);
      if (r > 0) {
        pos_ = 0;
        len_ = static_cast<size_t>(r);
        return true;
      }
      if (!client_.connected() || waited == patience_ || !wait_()) return false;
    }
  }

  Client &client_;
  Wait wait_;
  uint32_t patience_;
  uint8_t buf_[128];
  size_t pos_ = 0, len_ = 0;
};

}  // namespace casambi

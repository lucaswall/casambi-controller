#pragma once
// The recent console lines, kept so they can be read over WiFi once the controller is mounted
// near the lights and the USB console is out of reach. Fixed size and fixed slots: it runs for
// months without growing or fragmenting the heap. At these sizes the two rings are ~21 KB of
// static RAM.

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace casambi {

constexpr uint8_t LOG_LINES = 64;
constexpr uint8_t ERROR_LINES = 16;
// Every line the firmware formats has to fit, the link status line included; longer lines
// are cut from the right, on the console as well as in the ring.
constexpr size_t LOG_LINE_LEN = 256;

// Templated on depth so the smaller ring for faults costs no duplicated code.
template <uint8_t Lines>
class LogRing {
 public:
  // The uptime is passed in so this stays pure and testable.
  void push(uint32_t uptime_s, const char *message) {
    // A retry loop repeats one line; collapsing consecutive repeats stops a persistent fault
    // from evicting everything worth reading.
    if (count_ > 0) {
      Slot &last = slots_[static_cast<uint8_t>((head_ + Lines - 1) % Lines)];
      if (strncmp(last.message, message, LOG_LINE_LEN - 1) == 0) {
        last.seconds = uptime_s;  // when it last happened beats when it started
        if (last.repeats < 0xFFFF) last.repeats++;
        return;
      }
    }
    Slot &slot = slots_[head_];
    strncpy(slot.message, message, LOG_LINE_LEN - 1);
    slot.message[LOG_LINE_LEN - 1] = '\0';
    slot.seconds = uptime_s;
    slot.repeats = 1;
    head_ = static_cast<uint8_t>((head_ + 1) % Lines);
    if (count_ < Lines) count_++;
  }

  uint8_t count() const { return count_; }

  // Index 0 is the oldest line held: "[hh:mm:ss] message", plus " (xN)" for repeats.
  void render(uint8_t index, char *out, size_t len) const {
    if (len == 0) return;
    if (index >= count_) {
      out[0] = '\0';
      return;
    }
    const uint8_t oldest = static_cast<uint8_t>((head_ + Lines - count_) % Lines);
    const Slot &slot = slots_[(oldest + index) % Lines];
    const unsigned h = slot.seconds / 3600, m = (slot.seconds / 60) % 60, s = slot.seconds % 60;
    if (slot.repeats > 1) {
      snprintf(out, len, "[%02u:%02u:%02u] %s (x%u)", h, m, s, slot.message, slot.repeats);
    } else {
      snprintf(out, len, "[%02u:%02u:%02u] %s", h, m, s, slot.message);
    }
  }

 private:
  struct Slot {
    char message[LOG_LINE_LEN];
    uint32_t seconds;
    uint16_t repeats;
  };

  Slot slots_[Lines] = {};
  uint8_t head_ = 0;
  uint8_t count_ = 0;
};

using LogBuffer = LogRing<LOG_LINES>;
using ErrorBuffer = LogRing<ERROR_LINES>;

}  // namespace casambi

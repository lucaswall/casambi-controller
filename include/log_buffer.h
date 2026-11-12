#pragma once
// The recent console lines, kept so they can be read over WiFi once the controller is mounted
// near the lights and the USB console is out of reach. Fixed size and fixed slots: it runs for
// months without growing or fragmenting the heap. At these sizes the two rings are ~21 KB of
// static RAM.

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace casambi {

// One held line, for the API's JSON log: message points into the ring, so copy it under the lock.
struct LogView {
  uint32_t seq;      // grows with every new line, and moves a collapsed line forward when it repeats
  uint32_t seconds;  // uptime when it last happened
  uint16_t repeats;
  const char *message;
};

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
        last.seq = ++seq_;  // news to a reader following the log with since=
        return;
      }
    }
    Slot &slot = slots_[head_];
    if (count_ == Lines && slot.seq > evicted_) evicted_ = slot.seq;
    slot.seq = ++seq_;
    strncpy(slot.message, message, LOG_LINE_LEN - 1);
    slot.message[LOG_LINE_LEN - 1] = '\0';
    slot.seconds = uptime_s;
    slot.repeats = 1;
    head_ = static_cast<uint8_t>((head_ + 1) % Lines);
    if (count_ < Lines) count_++;
  }

  uint8_t count() const { return count_; }
  uint32_t last_seq() const { return seq_; }
  // The newest seq that has left the ring: a reader whose since= is below it missed lines.
  uint32_t evicted_seq() const { return evicted_; }

  // The oldest line held with a seq above since: a reader steps through the ring by seq, so lines
  // arriving meanwhile, which shift every index, are neither skipped nor read twice.
  bool after(uint32_t since, LogView &out) const {
    for (uint8_t i = 0; i < count_; i++) {
      const Slot &slot = at(i);
      if (slot.seq > since) {
        out = {slot.seq, slot.seconds, slot.repeats, slot.message};
        return true;
      }
    }
    return false;
  }

  // Index 0 is the oldest line held.
  bool view(uint8_t index, LogView &out) const {
    if (index >= count_) return false;
    const Slot &slot = at(index);
    out = {slot.seq, slot.seconds, slot.repeats, slot.message};
    return true;
  }

  // Index 0 is the oldest line held: "[hh:mm:ss] message", plus " (xN)" for repeats.
  void render(uint8_t index, char *out, size_t len) const {
    if (len == 0) return;
    if (index >= count_) {
      out[0] = '\0';
      return;
    }
    const Slot &slot = at(index);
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
    uint32_t seq;
    uint16_t repeats;
  };

  const Slot &at(uint8_t index) const {
    const uint8_t oldest = static_cast<uint8_t>((head_ + Lines - count_) % Lines);
    return slots_[(oldest + index) % Lines];
  }

  Slot slots_[Lines] = {};
  uint8_t head_ = 0;
  uint8_t count_ = 0;
  uint32_t seq_ = 0;
  uint32_t evicted_ = 0;
};

using LogBuffer = LogRing<LOG_LINES>;
using ErrorBuffer = LogRing<ERROR_LINES>;

}  // namespace casambi

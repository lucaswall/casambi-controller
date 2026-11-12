#pragma once
// Whether the mesh carried out a light command, measured and never acted on: each one is checked
// against the target's next report of the commanded state. Any report would prove nothing, since
// idle state reports exist (akumap/esp32-casambi); the Homey implementation, on hardware, resolves
// a command only on a notification whose state equals the one asked for.

#include <cstdint>

#include "casambi_model.h"
#include "command_queue.h"
#include "timing.h"

namespace casambi {

// A SetState echo arrived 54 ms after its write (casambi-bt-hass#41): units report the target at
// once, not after the fade.
constexpr uint32_t kConfirmMs = 2000;
constexpr uint8_t kConfirmSlots = 8;

enum class Track : uint8_t { None, Expect, Noop };

// Offline by its last report: not tracked. Already in the commanded state: a no-op, unless that
// state may be the local echo of a command no report has confirmed (awaited, or unconfirmed).
inline Track track(const Unit &u, const FixtureType &t, const Expect &e, bool awaited) {
  if (u.heard && !u.online) return Track::None;
  if (u.heard && !awaited && !u.unconfirmed && reached(u, t, e)) return Track::Noop;
  return Track::Expect;
}

// Bit i of expect and noop: units[i].
struct Sent {
  uint64_t expect;
  uint64_t noop;
  uint32_t sent_at;
  Expect what;
  Command cmd;
};

struct ConfirmCounts {
  uint32_t confirmed;      // commands whose units all reported the commanded state in time
  uint32_t unconfirmed;    // units that did not
  uint32_t noop_reported;  // units already in the commanded state that reported anyway
  uint32_t noop_silent;    // and that did not
  uint32_t dropped;        // pushed out of a full table
  uint32_t last_latency_ms;
  uint32_t max_latency_ms;
};

class Confirmations {
 public:
  // A newer command for a unit replaces what an older one awaited from it: the unit can go
  // straight to the newer state, so the older one is neither confirmed nor missed.
  void on_sent(uint64_t expect, uint64_t noop, uint32_t now, const Expect &what, const Command &cmd) {
    const uint64_t units = expect | noop;
    if (!units) return;
    for (uint8_t i = 0; i < count_;) {
      slots_[i].expect &= ~units;
      slots_[i].noop &= ~units;
      if (slots_[i].expect | slots_[i].noop) {
        i++;
      } else {
        remove(i);
      }
    }
    if (count_ == kConfirmSlots) {
      remove(0);
      counts_.dropped++;
    }
    slots_[count_++] = {expect, noop, now, what, cmd};
  }

  bool awaited(uint8_t index) const {
    for (uint8_t i = 0; i < count_; i++) {
      if (slots_[i].expect >> index & 1) return true;
    }
    return false;
  }

  // units[index] has just been updated from a report received at `at`; matches(what) says whether
  // it now shows that. Returns how long the cleared expectation waited, -1 when none cleared.
  template <class Matches>
  int32_t on_report(uint8_t index, uint32_t at, Matches &&matches) {
    const uint64_t bit = uint64_t{1} << index;
    int32_t latency = -1;
    for (uint8_t i = 0; i < count_;) {
      Sent &s = slots_[i];
      // Strictly after the stamp, which is taken before the write: one received in the same
      // millisecond can only predate it.
      if (static_cast<int32_t>(at - s.sent_at) > 0) {
        if (s.noop & bit) {
          s.noop &= ~bit;
          counts_.noop_reported++;
        }
        if ((s.expect & bit) && matches(s.what)) {
          s.expect &= ~bit;
          latency = static_cast<int32_t>(at - s.sent_at);
          if (!s.expect) confirmed(static_cast<uint32_t>(latency));
        }
      }
      if (s.expect | s.noop) {
        i++;
      } else {
        remove(i);
      }
    }
    return latency;
  }

  // fn(const Sent &) sees each entry kConfirmMs old with what it still awaits, then it goes.
  template <class Fn>
  void expire(uint32_t now, Fn &&fn) {
    for (uint8_t i = 0; i < count_;) {
      if (!elapsed(now, slots_[i].sent_at, kConfirmMs)) {
        i++;
        continue;
      }
      counts_.unconfirmed += popcount(slots_[i].expect);
      counts_.noop_silent += popcount(slots_[i].noop);
      fn(static_cast<const Sent &>(slots_[i]));
      remove(i);
    }
  }

  void clear() { count_ = 0; }
  uint8_t count() const { return count_; }
  const ConfirmCounts &counts() const { return counts_; }

 private:
  static uint32_t popcount(uint64_t v) { return static_cast<uint32_t>(__builtin_popcountll(v)); }

  void confirmed(uint32_t latency) {
    counts_.confirmed++;
    counts_.last_latency_ms = latency;
    if (latency > counts_.max_latency_ms) counts_.max_latency_ms = latency;
  }

  void remove(uint8_t i) {
    for (uint8_t j = i; j + 1 < count_; j++) slots_[j] = slots_[j + 1];
    count_--;
  }

  Sent slots_[kConfirmSlots] = {};
  uint8_t count_ = 0;
  ConfirmCounts counts_ = {};
};

}  // namespace casambi

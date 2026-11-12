#pragma once
// Whether the mesh carried out a light command, measured, and acted on only for a group command,
// whose members that miss it get their own: each one is checked against the target's next report
// of the commanded state. Any report would prove nothing, since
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
  uint8_t tracked;  // units expected or found already there when it was sent
  uint64_t replaced;  // expected units a newer command took over before they reported
};

inline bool is_group(const Command &c) { return c.kind == Command::Kind::Group || c.kind == Command::Kind::All; }

// Of a group command's members that never showed the state (left), the ones to send their own
// command: not one a newer command has named since (touch[i]: the seq of the last command taken
// naming units[i], alone or in a group), and none once a newer scene was taken.
inline uint64_t fallback_members(uint64_t left, uint32_t entry_seq, const uint32_t touch[kMaxUnits],
                                 uint32_t scene_seq) {
  if (scene_seq > entry_seq) return 0;
  uint64_t out = 0;
  for (uint8_t i = 0; i < kMaxUnits; i++) {
    if ((left >> i & 1) && touch[i] <= entry_seq) out |= uint64_t{1} << i;
  }
  return out;
}

struct ConfirmCounts {
  uint32_t confirmed;      // commands whose units all reported the commanded state in time
  uint32_t unconfirmed;    // units that did not
  uint32_t noop_reported;  // units already in the commanded state that reported anyway
  uint32_t noop_silent;    // and that did not
  uint32_t dropped;        // pushed out of a full table
  uint32_t last_latency_ms;
  uint32_t max_latency_ms;
};

// What became of an entry, beyond what the callbacks below are handed: every unit it awaited showed
// the state (with the latency of the last), or the last of the units it awaited went to a newer
// command (Sent::replaced says which), the rest having shown it or been there already.
enum class Settled : uint8_t { Confirmed, Replaced };
using SettledFn = void (*)(const Sent &, Settled, uint32_t latency_ms);

class Confirmations {
 public:
  // A newer command for a unit replaces what an older one awaited from it: the unit can go
  // straight to the newer state, so the older one is neither confirmed nor missed. A full table
  // hands gone() its oldest single-unit entry, or, when all are group entries, its oldest one,
  // which carries its members' fallback.
  template <class Fn>
  void on_sent(uint64_t expect, uint64_t noop, uint32_t now, const Expect &what, const Command &cmd, Fn &&gone) {
    const uint64_t units = expect | noop;
    if (!units) return;
    for (uint8_t i = 0; i < count_;) {
      Sent &s = slots_[i];
      const uint64_t taken = s.expect & units;
      s.replaced |= taken;
      s.expect &= ~units;
      s.noop &= ~units;
      // Its last awaited units went to the newer command: whatever already-there members it still
      // watches, nothing left can confirm it.
      if (taken && !s.expect) tell(s, Settled::Replaced, 0);
      if (s.expect | s.noop) {
        i++;
      } else {
        remove(i);
      }
    }
    if (count_ == kConfirmSlots) {
      uint8_t i = 0;
      while (i < count_ && is_group(slots_[i].cmd)) i++;
      if (i == count_) {
        retire(0, gone);
      } else {
        counts_.dropped++;
        gone(take(i));
      }
    }
    slots_[count_++] = {expect, noop, now, what, cmd, static_cast<uint8_t>(popcount(units)), 0};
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
          if (!s.expect) {
            // Some of its units went to a newer command first: not every one showed this state.
            if (!s.replaced) confirmed(static_cast<uint32_t>(latency));
            tell(s, s.replaced ? Settled::Replaced : Settled::Confirmed, static_cast<uint32_t>(latency));
          }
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

  // fn(const Sent &) sees each entry kConfirmMs old with what it still awaits, once it is gone.
  template <class Fn>
  void expire(uint32_t now, Fn &&fn) {
    for (uint8_t i = 0; i < count_;) {
      if (elapsed(now, slots_[i].sent_at, kConfirmMs)) {
        retire(i, fn);
      } else {
        i++;
      }
    }
  }

  // The session ended: every entry goes to fn, a group entry so its members can be sent in the
  // next one.
  template <class Fn>
  void end_session(Fn &&fn) {
    while (count_) {
      if (is_group(slots_[0].cmd)) {
        retire(0, fn);
      } else {
        fn(take(0));
      }
    }
  }

  uint8_t count() const { return count_; }
  const ConfirmCounts &counts() const { return counts_; }

  void observe(SettledFn fn) { settled_ = fn; }

 private:
  void tell(const Sent &s, Settled how, uint32_t latency) const {
    if (settled_) settled_(s, how, latency);
  }

  static uint32_t popcount(uint64_t v) { return static_cast<uint32_t>(__builtin_popcountll(v)); }

  template <class Fn>
  void retire(uint8_t i, Fn &&fn) {
    counts_.unconfirmed += popcount(slots_[i].expect);
    counts_.noop_silent += popcount(slots_[i].noop);
    fn(take(i));
  }

  Sent take(uint8_t i) {
    const Sent s = slots_[i];
    remove(i);
    return s;
  }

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
  SettledFn settled_ = nullptr;
};

}  // namespace casambi

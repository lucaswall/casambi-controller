#pragma once
// Commands waiting for the mesh link. A switch flicked during a reconnect should still take
// effect when the link comes back seconds later; one flicked minutes ago should not turn a light
// on long after whoever asked has given up. So: held for a short while, the latest command per
// light replacing earlier ones, oldest dropped first when full.

#include <cstdint>

#include "casambi_model.h"
#include "timing.h"

namespace casambi {

struct Command {
  enum class Kind : uint8_t { Light, Scene } kind;
  uint8_t id;      // unit or scene id
  int8_t channel;  // -1 for the whole unit, and for scenes
  LightCommand light;
  uint32_t at_ms;  // when it arrived
};

// Home Assistant sends an area or "all lights" call as one command per light, all at once.
constexpr uint8_t kPendingCommands = 64;
constexpr uint32_t kPendingMaxAgeMs = 15000;

class PendingCommands {
 public:
  void push(const Command &c) {
    if (c.kind == Command::Kind::Light) {
      for (uint8_t i = 0; i < count_; i++) {
        Command &held = slots_[i];
        if (held.kind == c.kind && held.id == c.id && held.channel == c.channel) {
          remove(i);
          break;
        }
      }
    }
    if (count_ == kPendingCommands) {
      remove(0);
      dropped_++;
    }
    slots_[count_++] = c;
  }

  // The oldest command still fresh at `now`, in arrival order; stale ones are discarded.
  bool pop(uint32_t now, Command &out) {
    while (count_ > 0) {
      const Command c = slots_[0];
      remove(0);
      if (!elapsed(now, c.at_ms, kPendingMaxAgeMs)) {
        out = c;
        return true;
      }
      dropped_++;
    }
    return false;
  }

  uint8_t count() const { return count_; }
  uint32_t dropped() const { return dropped_; }  // expired or pushed out

 private:
  void remove(uint8_t i) {
    for (uint8_t j = i; j + 1 < count_; j++) slots_[j] = slots_[j + 1];
    count_--;
  }

  Command slots_[kPendingCommands] = {};
  uint8_t count_ = 0;
  uint32_t dropped_ = 0;
};

}  // namespace casambi

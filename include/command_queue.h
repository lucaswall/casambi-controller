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
  enum class Kind : uint8_t { Light, Scene, Group, All } kind;
  // Who asked: the web API or page, Home Assistant, or a group command for a member that did not
  // show its state.
  enum class Source : uint8_t { Web, Mqtt, Fallback };
  uint8_t id;      // unit, scene or group id; 0 for All
  int8_t channel;  // -1 for the whole unit, and for everything but a light
  LightCommand light;
  uint32_t at_ms;  // when it arrived
  uint32_t seq;    // the order the mesh task took it in, from push()
  uint32_t ticket;  // what the API's reply names it by (command_journal.h); 0 none
  uint32_t parent;  // a member's own command: its group command's ticket
  Source source;
};

// Why a command left the queue unsent.
enum class Gone : uint8_t { Superseded, Overflow, Expired };
using GoneFn = void (*)(const Command &, Gone);

// Home Assistant sends an area or "all lights" call as one command per light, all at once.
constexpr uint8_t kPendingCommands = 64;
constexpr uint32_t kPendingMaxAgeMs = 15000;

class PendingCommands {
 public:
  // The latest command per light, group or All replaces one still waiting, and a group or All
  // command also replaces its members' (member(unit id)): it would override them when it ran.
  // Every scene is kept. Returns the command's seq.
  template <class Member>
  uint32_t push(Command c, Member &&member) {
    using Kind = Command::Kind;
    const bool covers = c.kind == Kind::Group || c.kind == Kind::All;
    for (uint8_t i = 0; i < count_;) {
      const Command &held = slots_[i];
      const bool same = c.kind != Kind::Scene && held.kind == c.kind && held.id == c.id && held.channel == c.channel;
      if (same || (covers && held.kind == Kind::Light && member(held.id))) {
        tell(slots_[i], Gone::Superseded);
        remove(i);
      } else {
        i++;
      }
    }
    if (count_ == kPendingCommands) {
      tell(slots_[0], Gone::Overflow);
      remove(0);
      dropped_++;
    }
    c.seq = ++seq_;
    slots_[count_++] = c;
    return c.seq;
  }

  // The oldest fresh command, in arrival order; stale ones are discarded. One that was waiting when
  // the link came back (`back`) is judged at that moment, not after the settle and the commands
  // ahead of it; one that arrived since is judged at `now`.
  bool pop(uint32_t now, uint32_t back, Command &out) {
    while (count_ > 0) {
      const Command c = slots_[0];
      remove(0);
      // As ages: a signed difference of the two stamps flips in a session past 24.8 days.
      const bool waited = now - c.at_ms > now - back;
      if (!elapsed(waited ? back : now, c.at_ms, kPendingMaxAgeMs)) {
        out = c;
        return true;
      }
      tell(c, Gone::Expired);
      dropped_++;
    }
    return false;
  }

  // With no session: drops what has waited past its time, judged now. When the link comes back, pop()
  // judges a command by when it did; one already too old now is too old then.
  void prune(uint32_t now) {
    for (uint8_t i = 0; i < count_;) {
      if (elapsed(now, slots_[i].at_ms, kPendingMaxAgeMs)) {
        tell(slots_[i], Gone::Expired);
        remove(i);
        dropped_++;
      } else {
        i++;
      }
    }
  }

  // A command whose write failed goes back where it came from, ahead of everything that arrived
  // after it: a scene and then a light command for one of its lights must not run swapped.
  void requeue(const Command &c) {
    if (count_ == kPendingCommands) {  // it is the oldest
      tell(c, Gone::Overflow);
      dropped_++;
      return;
    }
    for (uint8_t j = count_; j > 0; j--) slots_[j] = slots_[j - 1];
    slots_[0] = c;
    count_++;
  }

  uint8_t count() const { return count_; }
  uint32_t dropped() const { return dropped_; }  // expired or pushed out

  // fn sees every command that leaves unsent, and why.
  void observe(GoneFn fn) { gone_ = fn; }

 private:
  void tell(const Command &c, Gone why) const {
    if (gone_) gone_(c, why);
  }

  void remove(uint8_t i) {
    for (uint8_t j = i; j + 1 < count_; j++) slots_[j] = slots_[j + 1];
    count_--;
  }

  Command slots_[kPendingCommands] = {};
  uint8_t count_ = 0;
  uint32_t dropped_ = 0;
  uint32_t seq_ = 0;
  GoneFn gone_ = nullptr;
};

}  // namespace casambi

#pragma once
// What each connection attempt's ending leads to. These rules interact, and a mistake between them
// could keep the board off the network for good, so they live here, tested.

#include <cstdint>

#include "casambi_protocol.h"

namespace casambi {

// Ready this long, a session is lasting: its key-exchange form locks and the failure count clears.
// Shorter, it is a failed attempt, or a gateway that ends every session would be redialled forever.
constexpr uint32_t kStableMs = 30000;

// Asked: Reconnect, or a pause for OTA. Rolled: the RSSI gate hanging up before ready. Neither is a
// failure, backs off or says anything about the key-exchange form. WriteFailed is not a drop.
enum class End : uint8_t { Failed, Refused, Rolled, Asked, Dropped, Desynchronised, WriteFailed };

struct Attempt {
  bool reply_written;  // our key-exchange reply went out: what followed may be its form's doing
  End end;
};

inline bool backs_off(End end, bool lasting) { return end != End::Asked && end != End::Rolled && !lasting; }

// After authentication the units report: first within 0.8 s (2.1 s once), in bursts with 375 ms
// gaps, not always every unit (casambi-bt-hass#33, #35, #41, #94).
constexpr uint32_t kSettleMaxMs = 4000;
constexpr uint32_t kSettleQuietMs = 600;
constexpr uint32_t kSettleMinMs = 2000;  // akumap/esp32-casambi: an earlier link RSSI is unreliable

// min_ms: kSettleMinMs while a roll is possible, else 0. quiet_ms: since the last unit-state packet.
inline bool settle_done(uint32_t since_auth_ms, uint32_t min_ms, bool all_reported, bool any_report,
                        uint32_t quiet_ms) {
  if (since_auth_ms >= kSettleMaxMs) return true;
  if (since_auth_ms < min_ms) return false;
  return all_reported || (any_report && quiet_ms >= kSettleQuietMs);
}

// akumap/esp32-casambi (MIT), on hardware: the network address lands on whichever unit answers
// first, so a weaker link is dialled again, at most twice, keeping the last draw.
constexpr int kGateDbm = -85;
constexpr uint8_t kMaxRolls = 2;
constexpr uint32_t kRollBudgetMs = 8000;  // after a drop: inside Home Assistant's 15 s hold

// Never while a command waits: a roll would trade the command just sent for link quality.
inline bool may_roll(uint8_t rolls, bool held, bool recovering, uint32_t since_drop_ms) {
  return rolls < kMaxRolls && !held && (!recovering || since_drop_ms < kRollBudgetMs);
}

// 0 is a reading that failed: kept.
inline bool should_roll(int rssi, uint8_t rolls, bool held, bool recovering, uint32_t since_drop_ms) {
  return rssi != 0 && rssi < kGateDbm && may_roll(rolls, held, recovering, since_drop_ms);
}

// The mesh task's alone: no lock.
class LinkPolicy {
 public:
  // True when the next attempt sends the other form. Both work on real networks, so a needless flip
  // costs one attempt, where keeping a form a unit refuses would cost the whole boot.
  bool after_attempt(const Attempt &a) {
    if (locked_ || !a.reply_written || a.end == End::Asked || a.end == End::Rolled) return false;
    form_ = form_ == KexForm::App ? KexForm::Library : KexForm::App;
    return true;
  }

  void on_lasting() { locked_ = true; }

  // True from the second refusal in a row: one the form caused has flipped it before the second.
  bool on_auth(AuthAnswer a) {
    if (a == AuthAnswer::Accepted) refusals_ = 0;
    if (a == AuthAnswer::Refused && refusals_ < 255) refusals_++;
    return a == AuthAnswer::Refused && refusals_ >= 2;
  }

  KexForm form() const { return form_; }
  bool locked() const { return locked_; }

 private:
  KexForm form_ = KexForm::App;
  bool locked_ = false;
  uint8_t refusals_ = 0;
};

}  // namespace casambi

#pragma once
// Which address each connection attempt dials, and what its ending leads to. These rules interact,
// and a mistake between them could keep the board off the network for good, so they live here,
// tested.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "advert_table.h"
#include "casambi_protocol.h"

namespace casambi {

// Ready this long, a session is lasting: its key-exchange form locks and the failure count clears.
// Shorter, it is a failed attempt, or a gateway that ends every session would be redialled forever.
constexpr uint32_t kStableMs = 30000;

// Asked: Reconnect, Connect via, or a pause for OTA. Rolled: the RSSI gate hanging up before ready. Neither is a
// failure, backs off or says anything about the key-exchange form. WriteFailed is not a drop.
enum class End : uint8_t { Failed, Refused, Rolled, Asked, Dropped, Desynchronised, WriteFailed };

struct Attempt {
  bool reply_written;  // our key-exchange reply went out: what followed may be its form's doing
  End end;
  bool lasting;
  bool link_lost;  // the radio dropped the link under it
  bool timed_out;  // with a supervision timeout (0x208)
  bool form_locked;
  bool never_linked;  // the connection request went out and no link formed (0x3e)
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

// Never while a command waits: a roll would trade the command just sent for link quality. Never
// for an attempt asked from the page (asked): the address dialled is the comparison being made.
inline bool may_roll(uint8_t rolls, bool held, bool asked, bool recovering, uint32_t since_drop_ms) {
  return !asked && rolls < kMaxRolls && !held && (!recovering || since_drop_ms < kRollBudgetMs);
}

// 0 is a reading that failed: kept.
inline bool should_roll(int rssi, uint8_t rolls, bool held, bool asked, bool recovering, uint32_t since_drop_ms) {
  return rssi != 0 && rssi < kGateDbm && may_roll(rolls, held, asked, recovering, since_drop_ms);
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

// --- which address to dial ---------------------------------------------------------------------
// Casambi's app connects to the first unit it sees, usually the strongest, and reaches the whole
// mesh through it (support article 12000103988); the rankjie fork authenticated through a chosen
// unit's own address on a real network. The network address, casambi-bt's only target, stays the
// fallback.

constexpr uint8_t kNodeAdvertLen = 23;  // the official app's node branch reads 23 bytes (rankjie fork)
constexpr uint32_t kCoolMs = 300000;
constexpr int kStrongerDb = 6;
constexpr uint8_t kFallbackAfter = 2;  // failed node attempts in a row before the network address
// On hardware, from one spot: the unit that carried every session linked on about half its dials,
// the rest on almost none (0x3e, "the connection was never established", whatever the parameters).
// A link that has lasted through a target is kept through this many such dials in a row.
constexpr uint8_t kProvenMisses = 3;
constexpr int16_t kNoUnit = -2;

struct UnitSet {
  uint32_t bits[8];
  void add(uint8_t u) { bits[u >> 5] |= uint32_t{1} << (u & 31); }
  bool has(int16_t u) const { return u >= 0 && u < 256 && (bits[u >> 5] >> (u & 31) & 1); }
};

struct Via {
  uint8_t addr[6];  // as NimBLE holds it
  uint8_t type;
  int16_t unit;  // -1: the network address
};

enum class Why : uint8_t { Nothing, Asked, Fallback, Sticky, Stronger, Strongest, NetworkStronger, NoNode };

struct Choice {
  bool any;
  Why why;
  Via via;
  int8_t rssi;          // its advertisement's, 0 with no row
  int8_t network_rssi;  // the network address's, 0 unless a candidate
  uint8_t nodes;        // node candidates
  uint8_t db;           // the margin `why` names
};

inline bool node_advert(const AdvSlot &s) {
  return s.used && !s.network && s.unit >= 0 && s.len >= kNodeAdvertLen && s.protocol >= kMinProtocol;
}

inline bool current(const AdvSlot &s, uint32_t now) { return s.used && now - s.seen <= kFreshMs; }

// A node is cooled for what it did, never for a refused key (the network's) or a key exchange
// that the form, still unlocked, may have caused.
inline bool cools(const Attempt &a) {
  switch (a.end) {
    case End::Rolled: return true;
    case End::Failed: return !a.reply_written || a.link_lost || a.form_locked;
    case End::Dropped:
    case End::Desynchronised:
    case End::WriteFailed: return !a.lasting;
    default: return false;
  }
}

inline void reason_text(const Choice &c, char *out, size_t cap) {
  switch (c.why) {
    case Why::Asked: snprintf(out, cap, "asked from the page"); break;
    case Why::Fallback: snprintf(out, cap, "%u attempts through units' own addresses failed", kFallbackAfter); break;
    case Why::Sticky: snprintf(out, cap, "last lasting session"); break;
    case Why::Stronger: snprintf(out, cap, "%u dB stronger than the last", c.db); break;
    case Why::Strongest:
      if (c.nodes == 1) snprintf(out, cap, "the only usable node");
      else snprintf(out, cap, "strongest of %u nodes", c.nodes);
      break;
    case Why::NetworkStronger: snprintf(out, cap, "network address %u dB stronger", c.db); break;
    case Why::NoNode: snprintf(out, cap, "no usable node advertisement heard"); break;
    default: snprintf(out, cap, "nothing usable heard"); break;
  }
}

// Shared by the mesh task, the scan callback and the page: under the caller's lock.
class NodePolicy {
 public:
  struct Outcome {
    bool cooled;
    bool fell_back;
    bool kept;  // the last lasting target, after a dial that never linked
  };

  // Battery units do not repeat (Casambi's installer guide), and a unit without a light is not
  // known to be on mains.
  void set_lights(const UnitSet &lights) { lights_ = lights; }

  uint32_t cool_left_ms(int16_t unit, uint32_t now) const {
    for (const Cool &c : cool_) {
      if (unit >= 0 && c.unit == unit && now - c.at < kCoolMs) return kCoolMs - (now - c.at);
    }
    return 0;
  }

  bool distrusted(int16_t unit) const { return distrusted_.has(unit); }

  bool candidate(const AdvSlot &s, uint32_t now) const {
    if (!s.connectable || !current(s, now)) return false;
    if (s.network) return true;
    return node_advert(s) && s.samples >= 2 && lights_.has(s.unit) && !cool_left_ms(s.unit, now) &&
           !distrusted(s.unit);
  }

  template <size_t N>
  Choice choose(const AdvSlot (&t)[N], uint32_t now) const {
    Choice c{};
    int net = -1, best = -1, forced = -1;
    const int sticky = sticky_row(t);
    for (int i = 0; i < static_cast<int>(N); i++) {
      const AdvSlot &s = t[i];
      if (s.used && s.network) net = i;
      if (forced_ != kNoUnit && (forced_ < 0 ? s.used && s.network : node_advert(s) && s.unit == forced_)) forced = i;
      if (!s.network && candidate(s, now)) {
        c.nodes++;
        if (best < 0 || s.rssi > t[best].rssi) best = i;
      }
    }
    const bool net_ok = net >= 0 && candidate(t[net], now);
    if (net_ok) c.network_rssi = t[net].rssi;
    if (forced >= 0) return pick(c, t[forced], Why::Asked, 0);
    // Only when it has been heard: otherwise the fallback would wait for it with every node barred.
    if (failures_ >= kFallbackAfter && net >= 0 && t[net].connectable) return pick(c, t[net], Why::Fallback, 0);
    if (sticky_usable(t, sticky, now)) {
      int other = -1;
      for (int i = 0; i < static_cast<int>(N); i++) {
        if (i != sticky && candidate(t[i], now) && (other < 0 || t[i].rssi > t[other].rssi)) other = i;
      }
      if (sticky >= 0 && current(t[sticky], now) && other >= 0 && t[other].rssi - t[sticky].rssi >= kStrongerDb) {
        return pick(c, t[other], Why::Stronger, t[other].rssi - t[sticky].rssi);
      }
      c.any = true;
      c.why = Why::Sticky;
      c.via = sticky_;
      c.rssi = sticky >= 0 ? t[sticky].rssi : 0;
      return c;
    }
    if (best >= 0) {
      const int gap = net_ok ? t[net].rssi - t[best].rssi : 0;
      return gap >= kStrongerDb ? pick(c, t[net], Why::NetworkStronger, gap) : pick(c, t[best], Why::Strongest, 0);
    }
    return net_ok ? pick(c, t[net], Why::NoNode, 0) : c;
  }

  // After a supervision timeout: the last lasting target is heard again.
  template <size_t N>
  bool sticky_back(const AdvSlot (&t)[N], uint32_t now) const {
    const int s = sticky_row(t);
    return recheck_ && s >= 0 && heard_since_recheck(t[s], now);
  }

  // "Connect via" on the page: the next attempt, once, whatever the signal or a cool-down says.
  template <size_t N>
  bool ask(const AdvSlot (&t)[N], int16_t unit) {
    for (const AdvSlot &s : t) {
      if (unit < 0 ? s.used && s.network : node_advert(s) && s.unit == unit) {
        forced_ = unit;
        failures_ = 0;
        return true;
      }
    }
    return false;
  }

  // The attempt about to start, with what choose() just returned.
  void dial(const Choice &c) {
    forced_ = kNoUnit;
    dialled_ = c.any;
    target_ = c.via;
  }

  Outcome after_attempt(const Attempt &a, uint32_t now) {
    Outcome o{};
    if (!dialled_) return o;  // a scan that found nothing
    dialled_ = false;
    // The node may have vanished: not dialled again until it is heard.
    if (a.timed_out) {
      recheck_ = true;
      recheck_at_ = now;
    }
    if (a.end == End::Asked || a.lasting) return o;
    const bool on_sticky = has_sticky_ && same(target_, sticky_);
    if (on_sticky && a.never_linked && ++sticky_misses_ < kProvenMisses) {
      o.kept = true;
      return o;
    }
    const bool counted = a.end != End::Rolled && a.end != End::Refused;
    if (counted && on_sticky) {
      has_sticky_ = false;
      sticky_misses_ = 0;
    }
    if (target_.unit < 0) {
      if (a.end != End::Rolled && failures_ >= kFallbackAfter) failures_ = 0;  // the nodes again
      return o;
    }
    if (cools(a)) {
      cool(target_.unit, now);
      o.cooled = true;
    }
    if (counted && failures_ < 255) o.fell_back = ++failures_ == kFallbackAfter;
    return o;
  }

  // A last lasting target kept from an earlier boot: dialled first once it is heard again, and
  // kept like any other.
  void remember(const Via &v, uint32_t now) {
    sticky_ = v;
    has_sticky_ = true;
    sticky_misses_ = 0;
    recheck_ = true;
    recheck_at_ = now;
  }

  bool last_lasting(Via &out) const {
    if (has_sticky_) out = sticky_;
    return has_sticky_;
  }

  void on_lasting() {
    failures_ = 0;
    recheck_ = false;
    sticky_misses_ = 0;
    if (!dialled_) return;
    sticky_ = target_;
    has_sticky_ = true;
  }

  // True when the unit answering is not the one the advertisement named; keys are network-wide,
  // so the session is kept, but that advertisement is not trusted again.
  bool on_node_info(uint16_t unit) {
    if (!dialled_ || target_.unit < 0 || target_.unit == unit) return false;
    distrusted_.add(static_cast<uint8_t>(target_.unit));
    return true;
  }

  const Via &target() const { return target_; }
  uint8_t node_failures() const { return failures_; }
  uint8_t sticky_misses() const { return sticky_misses_; }

 private:
  struct Cool {
    int16_t unit = -1;
    uint32_t at = 0;
  };

  static bool same(const Via &a, const Via &b) { return memcmp(a.addr, b.addr, 6) == 0; }

  static Choice pick(Choice c, const AdvSlot &s, Why why, int db) {
    c.any = true;
    c.why = why;
    c.db = static_cast<uint8_t>(db);
    memcpy(c.via.addr, s.addr, 6);
    c.via.type = s.addr_type;
    c.via.unit = s.network ? -1 : s.unit;
    c.rssi = s.rssi;
    return c;
  }

  template <size_t N>
  int sticky_row(const AdvSlot (&t)[N]) const {
    for (int i = 0; has_sticky_ && i < static_cast<int>(N); i++) {
      if (t[i].used && memcmp(t[i].addr, sticky_.addr, 6) == 0) return i;
    }
    return -1;
  }

  bool heard_since_recheck(const AdvSlot &s, uint32_t now) const { return now - s.seen < now - recheck_at_; }

  // Even unheard for long: a unit serving a session need not advertise.
  template <size_t N>
  bool sticky_usable(const AdvSlot (&t)[N], int row, uint32_t now) const {
    if (!has_sticky_) return false;
    if (sticky_.unit >= 0 && (cool_left_ms(sticky_.unit, now) || distrusted(sticky_.unit))) return false;
    return !recheck_ || (row >= 0 && heard_since_recheck(t[row], now));
  }

  // A full list gives up the cool-down ending first.
  void cool(int16_t unit, uint32_t now) {
    Cool *slot = &cool_[0];
    for (Cool &c : cool_) {
      if (c.unit == unit) {
        slot = &c;
        break;
      }
      if (slot->unit >= 0 && (c.unit < 0 || now - c.at > now - slot->at)) slot = &c;
    }
    slot->unit = unit;
    slot->at = now;
  }

  UnitSet lights_{};
  UnitSet distrusted_{};
  Cool cool_[8];
  Via target_{};
  Via sticky_{};
  bool dialled_ = false;
  bool has_sticky_ = false;
  bool recheck_ = false;
  uint32_t recheck_at_ = 0;
  int16_t forced_ = kNoUnit;
  uint8_t failures_ = 0;
  uint8_t sticky_misses_ = 0;  // dials in a row through the last lasting target that never linked
};

}  // namespace casambi

#pragma once
// The network as the controller holds it: fixture types and their controls, units with their
// last reported state, scenes, and the one key the session authenticates with. Fixed-size and
// static — the firmware runs for months — and free of Arduino headers so `make test` reaches it.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "casambi_protocol.h"

namespace casambi {

constexpr uint8_t kMaxUnits = 64;
constexpr uint8_t kMaxTypes = 16;
constexpr uint8_t kMaxScenes = 32;
constexpr uint8_t kMaxGroups = 32;
constexpr uint8_t kMaxControls = 8;
constexpr uint8_t kMaxState = 8;
constexpr size_t kNameLen = 49;
constexpr size_t kUuidLen = 37;
constexpr size_t kModelLen = 33;
constexpr size_t kFirmwareLen = 12;
constexpr size_t kNetworkIdLen = 33;
constexpr size_t kMaxKey = 32;

enum class ControlType : uint8_t { Dimmer, OnOff, Battery, Overheat, Other };

struct Control {
  ControlType type;
  uint16_t offset;  // bits, little-endian across the state bytes
  uint8_t length;
  uint32_t def;
  bool readonly;
};

struct FixtureType {
  uint32_t id;
  char model[kModelLen];
  uint8_t state_len;
  int16_t read_only_len = -1;  // the cloud's readOnlyLength in bits; -1 when the fixture has none
  uint8_t controls;
  Control control[kMaxControls];
};

struct Unit {
  uint8_t device_id;
  char uuid[kUuidLen];
  char name[kNameLen];
  char firmware[kFirmwareLen];
  uint32_t type_id;  // past 16 bits: an EnOcean switch is 200005
  int8_t type;  // index into Network::types, -1 when the cloud had no definition for it
  uint8_t raw[kMaxState];
  bool reported;  // a state has arrived from the mesh, or been sent to it, since boot
  bool heard;     // a report has arrived from the mesh since boot
  bool online;
  bool on;
  // The last report's own bytes (UnitReport), and when it arrived.
  uint8_t flags;
  uint8_t priority;
  int16_t con;
  int16_t sid;
  uint8_t extra;
  uint32_t reported_at;  // millis()
  bool unconfirmed;  // no report showed the last light command's state in time; the next report clears it
};

struct Scene {
  uint8_t id;
  char name[kNameLen];
};

struct Group {
  uint8_t id;
  char name[kNameLen];
  uint64_t members;  // bit i: units[i]
};

struct Network {
  char id[kNetworkIdLen];
  char name[kNameLen];
  uint32_t revision;
  uint8_t protocol;
  uint8_t key_id;
  uint8_t key[kMaxKey];
  uint8_t key_len;
  FixtureType types[kMaxTypes];
  uint8_t ntypes;
  Unit units[kMaxUnits];
  uint8_t nunits;
  Scene scenes[kMaxScenes];
  uint8_t nscenes;
  Group groups[kMaxGroups];
  uint8_t ngroups;
  uint8_t groups_skipped;  // past kMaxGroups, or with an id outside 1..255 or taken

  const FixtureType *type_of(const Unit &u) const { return u.type >= 0 ? &types[u.type] : nullptr; }

  // Bit i: units[i]. A group's index, or -1 for every unit.
  uint64_t members(int group) const {
    if (group >= 0) return groups[group].members;
    return nunits >= 64 ? ~uint64_t{0} : (uint64_t{1} << nunits) - 1;
  }

  int unit_index(uint8_t device_id) const {
    for (uint8_t i = 0; i < nunits; i++) {
      if (units[i].device_id == device_id) return i;
    }
    return -1;
  }

  int scene_index(uint8_t id) const {
    for (uint8_t i = 0; i < nscenes; i++) {
      if (scenes[i].id == id) return i;
    }
    return -1;
  }

  int group_index(uint8_t id) const {
    for (uint8_t i = 0; i < ngroups; i++) {
      if (groups[i].id == id) return i;
    }
    return -1;
  }
};

// --- bit fields ------------------------------------------------------------------------------

inline uint32_t get_bits(const uint8_t *raw, size_t len, uint16_t offset, uint8_t length) {
  if (length == 0 || length > 32) return 0;
  uint64_t v = 0;
  const size_t first = offset / 8;
  const size_t n = (length + offset % 8 + 7) / 8;
  for (size_t i = 0; i < n && first + i < len; i++) v |= static_cast<uint64_t>(raw[first + i]) << (8 * i);
  return static_cast<uint32_t>((v >> (offset % 8)) & ((uint64_t{1} << length) - 1));
}

inline void set_bits(uint8_t *raw, size_t len, uint16_t offset, uint8_t length, uint32_t value) {
  if (length == 0 || length > 32) return;
  const size_t first = offset / 8;
  const size_t n = (length + offset % 8 + 7) / 8;
  uint64_t v = 0;
  for (size_t i = 0; i < n && first + i < len; i++) v |= static_cast<uint64_t>(raw[first + i]) << (8 * i);
  const uint64_t mask = ((uint64_t{1} << length) - 1) << (offset % 8);
  v = (v & ~mask) | ((static_cast<uint64_t>(value) << (offset % 8)) & mask);
  for (size_t i = 0; i < n && first + i < len; i++) raw[first + i] = static_cast<uint8_t>(v >> (8 * i));
}

// --- what kind of light a fixture is ---------------------------------------------------------

enum class LightKind : uint8_t { None, OnOff, Dimmer, Channels };

inline const Control *nth_control(const FixtureType &t, ControlType type, uint8_t n) {
  for (uint8_t i = 0; i < t.controls; i++) {
    if (t.control[i].type == type && n-- == 0) return &t.control[i];
  }
  return nullptr;
}

inline uint8_t count_controls(const FixtureType &t, ControlType type) {
  uint8_t c = 0;
  for (uint8_t i = 0; i < t.controls; i++) c += t.control[i].type == type;
  return c;
}

// A unit with several dimmers is exposed one light per channel: a single brightness cannot
// stand for two independent outputs. Colour controls are not modelled; such a unit still gets
// its dimmer.
inline LightKind light_kind(const FixtureType &t) {
  const uint8_t dimmers = count_controls(t, ControlType::Dimmer);
  if (dimmers > 1) return LightKind::Channels;
  if (dimmers == 1) return LightKind::Dimmer;
  if (count_controls(t, ControlType::OnOff) > 0) return LightKind::OnOff;
  return LightKind::None;
}

// Whether a light command for this unit and channel (-1: the whole unit) can be sent: exactly the
// ones plan_light makes an action of.
inline bool is_light(const Network &n, uint8_t id, int channel) {
  const int i = n.unit_index(id);
  const FixtureType *t = i >= 0 ? n.type_of(n.units[i]) : nullptr;
  return t && light_kind(*t) != LightKind::None && channel < count_controls(*t, ControlType::Dimmer);
}

// Brightness on Home Assistant's 0..255 scale from a control of any width, and back, to the
// nearest step: the rankjie fork's rounding. casambi-bt shifts, which only 8 bits get right.
inline uint8_t to_brightness(uint32_t value, uint8_t length) {
  if (length == 0 || length > 32) return 0;
  const uint64_t max = (uint64_t{1} << length) - 1;
  return static_cast<uint8_t>(((value & max) * 255 + max / 2) / max);
}

inline uint32_t from_brightness(uint8_t brightness, uint8_t length) {
  if (length == 0 || length > 32) return 0;
  const uint64_t max = (uint64_t{1} << length) - 1;
  return static_cast<uint32_t>((brightness * max + 127) / 255);
}

inline void default_state(const FixtureType &t, uint8_t out[kMaxState]) {
  memset(out, 0, kMaxState);
  for (uint8_t i = 0; i < t.controls; i++) {
    set_bits(out, t.state_len, t.control[i].offset, t.control[i].length, t.control[i].def);
  }
}

// What the mesh means by "on", per casambi-bt: the unit's on flag, and for a dimmer a non-zero
// level, for a switch its on/off control. With several dimmers casambi-bt reads its last one; here
// any lit one counts, as each channel's light reads it.
inline bool unit_is_on(const Unit &u, const FixtureType &t) {
  if (const Control *c = nth_control(t, ControlType::OnOff, 0)) {
    return u.on && get_bits(u.raw, t.state_len, c->offset, c->length) != 0;
  }
  bool lit = count_controls(t, ControlType::Dimmer) == 0;
  for (uint8_t i = 0; const Control *c = nth_control(t, ControlType::Dimmer, i); i++) {
    lit |= get_bits(u.raw, t.state_len, c->offset, c->length) != 0;
  }
  return u.on && lit;
}

// --- groups as lights ------------------------------------------------------------------------

// Units as one light, by Home Assistant's own group-light rules: on when any member is, at the
// mean level of those that are, available when any member is. A member's level is its dimmer's, a
// multi-channel unit's highest channel's (on, as each channel's light is, at any non-zero level),
// and 255 for an on/off light. Members without a light are left out.
struct GroupLight {
  uint8_t lights;
  uint8_t on;
  uint8_t brightness;  // 0 while none is on
  bool online;
  bool reported;  // a member has a state since boot
  bool dims;
};

inline GroupLight group_light(const Network &n, uint64_t members) {
  GroupLight g{};
  uint32_t sum = 0;
  for (uint8_t i = 0; i < n.nunits; i++) {
    const Unit &u = n.units[i];
    const FixtureType *t = n.type_of(u);
    const LightKind kind = t ? light_kind(*t) : LightKind::None;
    if (!(members >> i & 1) || kind == LightKind::None) continue;
    g.lights++;
    g.online |= u.online;
    g.reported |= u.reported;
    g.dims |= kind != LightKind::OnOff;
    bool on = unit_is_on(u, *t);
    uint8_t level = 255;
    for (uint8_t ch = 0; kind != LightKind::OnOff && ch < count_controls(*t, ControlType::Dimmer); ch++) {
      const Control *c = nth_control(*t, ControlType::Dimmer, ch);
      const uint8_t b = to_brightness(get_bits(u.raw, t->state_len, c->offset, c->length), c->length);
      level = ch == 0 || b > level ? b : level;
    }
    if (kind == LightKind::Channels) on = level > 0;
    if (on) {
      g.on++;
      sum += level;
    }
  }
  if (g.on) g.brightness = static_cast<uint8_t>((sum + g.on / 2) / g.on);
  return g;
}

// --- read-only controls ----------------------------------------------------------------------

// The official Android app 3.21's battery conversion (mf3.C2), restated from the rankjie fork's
// casambi-bt-hass diagnostic_sensor.py: 0 is no reading, 1..100 a percentage, above that a curve
// over 169..203.
constexpr uint8_t kBatteryCurve[] = {100, 96, 88, 79, 68, 57, 46, 35, 24, 12, 1};

inline int battery_percent(uint32_t raw) {
  if (raw == 0) return -1;
  if (raw <= 100) return static_cast<int>(raw);
  const uint32_t v = raw < 169 ? 169 : raw > 203 ? 203 : raw;
  return kBatteryCurve[(10 * (203 - v) + 17) / 34];
}

// -1: the fixture has no such control, or the unit has not reported.
inline int control_raw(const Unit &u, const FixtureType &t, ControlType type) {
  const Control *c = nth_control(t, type, 0);
  return c && u.heard ? static_cast<int>(get_bits(u.raw, t.state_len, c->offset, c->length)) : -1;
}

inline int battery_raw(const Unit &u, const FixtureType &t) { return control_raw(u, t, ControlType::Battery); }

inline int overheat_raw(const Unit &u, const FixtureType &t) { return control_raw(u, t, ControlType::Overheat); }

// --- commands --------------------------------------------------------------------------------

struct LightCommand {
  bool on;
  int16_t brightness;  // 0..255, or -1 when the command carries none
};

// One operation to send. When `state` is set, the payload is the unit's complete new state and
// is applied locally as soon as it is sent: a second channel command right behind the first
// must build on it, not on the report the mesh has not sent yet.
struct Action {
  OpCode op;
  Target target;
  uint8_t payload[kMaxState];
  uint8_t len;
  bool state;
  bool valid;
};

inline Action set_level(Target target, uint8_t level) {
  Action a{OpCode::SetLevel, target, {level}, 1, false, true};
  return a;
}

// Restore the last level, as the official app does: 0xFF with RestoreLastLevel (1) and
// UseFullTime (4).
inline Action turn_on(Target target) {
  Action a{OpCode::SetLevel, target, {0xFF, 0x05}, 2, false, true};
  return a;
}

// The bits below the first writable control (in list order) belong to the unit: an overheat flag
// and the like. The official app 3.21.1 sends them as 0 in every SetState, and takes their length
// from the fixture's readOnlyLength when it has one.
inline uint16_t read_only_prefix(const FixtureType &t) {
  if (t.read_only_len >= 0) {
    return static_cast<uint16_t>(t.read_only_len < t.state_len * 8 ? t.read_only_len : t.state_len * 8);
  }
  for (uint8_t i = 0; i < t.controls; i++) {
    if (!t.control[i].readonly) return t.control[i].offset;
  }
  return static_cast<uint16_t>(t.state_len * 8);
}

inline Action set_state(const Unit &u, const FixtureType &t, uint8_t const base[kMaxState]) {
  Action a{OpCode::SetState, {TargetKind::Unit, u.device_id}, {}, t.state_len, true, true};
  memcpy(a.payload, base, kMaxState);
  const uint16_t prefix = read_only_prefix(t);
  for (uint16_t at = 0; at < prefix; at += 32) {
    set_bits(a.payload, t.state_len, at, static_cast<uint8_t>(prefix - at < 32 ? prefix - at : 32), 0);
  }
  return a;
}

// channel < 0 is the whole unit. Mirrors the Home Assistant integration's choices, so a light
// behaves the same whichever controller drives it.
inline Action plan_light(const Unit &u, const FixtureType &t, int channel, const LightCommand &cmd) {
  if (light_kind(t) == LightKind::None) return Action{};  // the integration makes no light of it
  const Target target{TargetKind::Unit, u.device_id};
  uint8_t base[kMaxState];
  if (u.reported) {
    memcpy(base, u.raw, kMaxState);
  } else if (channel >= 0) {
    // As casambi-bt's setControlValue: the other channel stays off rather than jumping to its
    // fixture default (full brightness on a 2xDIM).
    memset(base, 0, kMaxState);
  } else {
    default_state(t, base);
  }

  if (channel >= 0) {
    const Control *c = nth_control(t, ControlType::Dimmer, static_cast<uint8_t>(channel));
    if (!c) return Action{};
    const uint32_t max = (uint32_t{1} << c->length) - 1;
    uint32_t value = 0;
    if (cmd.on) {
      if (cmd.brightness >= 0) {
        value = from_brightness(static_cast<uint8_t>(cmd.brightness), c->length);
      } else {
        const uint32_t now = u.reported ? get_bits(u.raw, t.state_len, c->offset, c->length) : 0;
        value = now ? now : max;
      }
    }
    set_bits(base, t.state_len, c->offset, c->length, value > max ? max : value);
    return set_state(u, t, base);
  }

  const bool off = !cmd.on || cmd.brightness == 0;
  if (off) {
    if (const Control *c = nth_control(t, ControlType::OnOff, 0)) {
      set_bits(base, t.state_len, c->offset, c->length, 0);
      return set_state(u, t, base);
    }
    return set_level(target, 0);
  }
  const Control *dim = nth_control(t, ControlType::Dimmer, 0);
  if (cmd.brightness < 0 || !dim) return turn_on(target);
  set_bits(base, t.state_len, dim->offset, dim->length,
           from_brightness(static_cast<uint8_t>(cmd.brightness), dim->length));
  return set_state(u, t, base);
}

inline Action plan_scene(uint8_t scene_id) { return set_level({TargetKind::Scene, scene_id}, 0xFF); }

// A group, or every unit (TargetKind::All), in one operation: casambi-bt's setLevel and turnOn,
// as casambi-bt-hass's group lights call them.
inline Action plan_group(TargetKind kind, uint8_t group_id, const LightCommand &cmd) {
  const Target target{kind, kind == TargetKind::All ? uint8_t{0} : group_id};
  if (!cmd.on || cmd.brightness == 0) return set_level(target, 0);
  return cmd.brightness < 0 ? turn_on(target) : set_level(target, static_cast<uint8_t>(cmd.brightness));
}

// The local echo of a sent state. The on flag follows what was asked: the mesh will say so in
// its own report a moment later, and until then the light should not read as off.
inline void apply_sent_state(Unit &u, const FixtureType &t, const Action &a) {
  if (!a.state) return;
  // The read-only bits went out as 0; the unit's own values stay until it reports.
  uint8_t before[kMaxState];
  memcpy(before, u.raw, kMaxState);
  memcpy(u.raw, a.payload, kMaxState);
  const uint16_t prefix = read_only_prefix(t);
  for (uint16_t at = 0; at < prefix; at += 32) {
    const uint8_t n = static_cast<uint8_t>(prefix - at < 32 ? prefix - at : 32);
    set_bits(u.raw, t.state_len, at, n, get_bits(before, t.state_len, at, n));
  }
  u.reported = true;
  bool any = false;
  for (uint8_t i = 0; i < t.controls; i++) {
    const Control &c = t.control[i];
    if ((c.type == ControlType::Dimmer || c.type == ControlType::OnOff) &&
        get_bits(u.raw, t.state_len, c.offset, c.length) != 0) {
      any = true;
    }
  }
  u.on = any;
}

// --- confirmation ----------------------------------------------------------------------------

// What a sent light command should make the unit report.
struct Expect {
  enum class Kind : uint8_t { Off, On, State, Level } kind;
  uint8_t state[kMaxState];
  uint8_t level;
};

inline Expect expect_of(const Action &a) {
  Expect e{Expect::Kind::State, {}, 0};
  if (a.op == OpCode::SetState) {
    memcpy(e.state, a.payload, kMaxState);
  } else if (a.payload[0] == 0) {
    e.kind = Expect::Kind::Off;
  } else if (a.len == 1) {
    e.kind = Expect::Kind::Level;
    e.level = a.payload[0];
  } else {
    e.kind = Expect::Kind::On;
  }
  return e;
}

// A level reaches a unit through its own scaling onto its dimmer's width: a step or two either way
// is the level asked for.
constexpr int kLevelSlack = 2;

// Read-only controls are left out: an overheat flag can change under any command.
inline bool reached(const Unit &u, const FixtureType &t, const Expect &e) {
  if (e.kind == Expect::Kind::Off) return !unit_is_on(u, t);
  if (e.kind == Expect::Kind::On) return unit_is_on(u, t);
  if (e.kind == Expect::Kind::Level) {
    if (count_controls(t, ControlType::Dimmer) != 1) return unit_is_on(u, t);  // no one level to compare
    const Control *c = nth_control(t, ControlType::Dimmer, 0);
    const int level = to_brightness(get_bits(u.raw, t.state_len, c->offset, c->length), c->length);
    return unit_is_on(u, t) && level - e.level <= kLevelSlack && e.level - level <= kLevelSlack;
  }
  for (uint8_t i = 0; i < t.controls; i++) {
    const Control &c = t.control[i];
    if ((c.type == ControlType::Dimmer || c.type == ControlType::OnOff) &&
        get_bits(u.raw, t.state_len, c.offset, c.length) != get_bits(e.state, t.state_len, c.offset, c.length)) {
      return false;
    }
  }
  return true;
}

}  // namespace casambi

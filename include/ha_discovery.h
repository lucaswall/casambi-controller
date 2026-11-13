#pragma once
// Home Assistant's side of the wire: which entities a network has, their discovery documents and
// states, what their availability says, and the light commands it sends. Built with ArduinoJson so
// unit and scene names, which come from the Casambi app and can hold anything, are always escaped.

#include <ArduinoJson.h>

#include <cstdio>
#include <cstring>
#include <ctime>

#include "casambi_model.h"
#include "command_queue.h"
#include "timing.h"
#include "topics.h"

namespace casambi::ha {

// What every discovery document says about the board: the build, and the host its page is on.
struct Bridge {
  const char *build;
  const char *host;
};

namespace detail {

// Named in Home Assistant's discovery log, so a config can be traced to the build that sent it.
inline void origin(JsonDocument &doc, const Bridge &b) {
  JsonObject o = doc["origin"].to<JsonObject>();
  o["name"] = "casambi-controller";
  o["sw_version"] = b.build;
}

inline void bridge_device(JsonObject d, const Bridge &b) {
  char url[72];
  snprintf(url, sizeof url, "http://%s.local/", b.host);
  d["identifiers"].add(topics::kBridgeId);
  d["name"] = "Casambi Bridge";
  d["manufacturer"] = "casambi-controller";
  d["model"] = "ESP32";
  d["sw_version"] = b.build;
  d["configuration_url"] = url;  // the device page's "Visit" link: the board's own page
}

// Refused, never cut: a truncated document is no JSON, and Home Assistant would read none of it.
inline size_t finish(const JsonDocument &doc, char *out, size_t cap) {
  const size_t need = measureJson(doc);
  if (need + 1 > cap) return 0;
  return serializeJson(doc, out, cap);
}

// A unit's own device, named as in the Casambi app: its lights and readings sit on it.
inline void unit_device(JsonObject d, const Unit &u, const FixtureType &t) {
  char uid[64];
  topics::unit_uid(u.uuid, -1, uid, sizeof uid);
  d["identifiers"].add(uid);
  d["name"] = u.name;
  d["manufacturer"] = "Casambi";
  d["model"] = t.model;
  d["sw_version"] = u.firmware;
  d["via_device"] = topics::kBridgeId;
}

inline void json_light(JsonDocument &doc, const char *set, const char *state, bool dims) {
  doc["schema"] = "json";
  doc["command_topic"] = set;
  doc["state_topic"] = state;
  doc["supported_color_modes"].add(dims ? "brightness" : "onoff");
  // Home Assistant assumes both unless told otherwise. Units fade by the network's own fade
  // settings, and no public source gives the Bluetooth encoding of a per-command fade, so Home
  // Assistant is told neither: declared off, they are neither offered nor sent.
  doc["flash"] = false;
  doc["transition"] = false;
}

// The board and the mesh (kMesh), and with `state` the entity's own online flag in it.
inline void availability(JsonDocument &doc, const char *state) {
  JsonArray avail = doc["availability"].to<JsonArray>();
  avail.add<JsonObject>()["topic"] = topics::kAvailability;
  avail.add<JsonObject>()["topic"] = topics::kMesh;
  if (state) {
    JsonObject own = avail.add<JsonObject>();
    own["topic"] = state;
    own["value_template"] = "{{ 'online' if value_json.online else 'offline' }}";
  }
  doc["availability_mode"] = "all";
}

}  // namespace detail

inline void reading_uid(const char *uuid, ControlType which, char *out, size_t cap) {
  topics::unit_sensor_uid(uuid, which == ControlType::Battery ? "battery" : "overheat", out, cap);
}

// One light: a whole unit (channel < 0) or one channel of a multi-channel unit, on the unit's
// own device.
inline size_t light_config(const Unit &u, const FixtureType &t, int channel, const Bridge &b, char *out,
                           size_t cap) {
  JsonDocument doc;
  char uid[64], state[48], set[48], name[24];
  topics::unit_uid(u.uuid, channel, uid, sizeof uid);
  topics::light_topic(u.device_id, channel, "state", state, sizeof state);
  topics::light_topic(u.device_id, channel, "set", set, sizeof set);
  if (channel < 0) {
    doc["name"] = nullptr;  // the entity takes the device's name
  } else {
    snprintf(name, sizeof name, "Channel %d", channel + 1);
    doc["name"] = name;
  }
  doc["unique_id"] = uid;
  detail::json_light(doc, set, state, channel >= 0 || light_kind(t) == LightKind::Dimmer);
  detail::availability(doc, state);
  detail::unit_device(doc["device"].to<JsonObject>(), u, t);
  detail::origin(doc, b);
  return detail::finish(doc, out, cap);
}

inline size_t scene_config(const Scene &s, const Bridge &b, char *out, size_t cap) {
  JsonDocument doc;
  char uid[32], set[32];
  topics::scene_uid(s.id, uid, sizeof uid);
  topics::scene_topic(s.id, set, sizeof set);
  doc["name"] = s.name;
  doc["unique_id"] = uid;
  doc["command_topic"] = set;
  doc["payload_on"] = "ON";
  detail::availability(doc, nullptr);
  detail::bridge_device(doc["device"].to<JsonObject>(), b);
  detail::origin(doc, b);
  return detail::finish(doc, out, cap);
}

// A Casambi group (an index into n.groups) or, with -1, every unit: "All lights". One operation
// each on the mesh; they sit on the Casambi Bridge device.
inline size_t group_config(const Network &n, int group, const Bridge &b, char *out, size_t cap) {
  JsonDocument doc;
  const int id = group >= 0 ? n.groups[group].id : -1;
  char uid[40], state[40], set[40];
  topics::group_uid(id, uid, sizeof uid);
  topics::group_topic(id, "state", state, sizeof state);
  topics::group_topic(id, "set", set, sizeof set);
  doc["name"] = group >= 0 ? n.groups[group].name : "All lights";
  doc["unique_id"] = uid;
  detail::json_light(doc, set, state, group_light(n, n.members(group)).dims);
  detail::availability(doc, state);
  detail::bridge_device(doc["device"].to<JsonObject>(), b);
  detail::origin(doc, b);
  return detail::finish(doc, out, cap);
}

inline const char *reading_component(ControlType which) {
  return which == ControlType::Battery ? "sensor" : "binary_sensor";
}

// A unit's battery or overheat control as a diagnostic on its own device, read from
// casambi/unit/<id>/state. The official app 3.21.1 reads overheat 1 as "was overheated" and 2 as
// "is overheated" and shows both as overheating, so the problem is any non-zero value, and the raw
// value is an attribute beside it. A battery unit reports
// itself offline (the Xpress does, casambi-bt-hass#33 and #94), so its battery leaves that flag out.
inline size_t reading_config(const Unit &u, const FixtureType &t, ControlType which, const Bridge &b, char *out,
                             size_t cap) {
  JsonDocument doc;
  const bool battery = which == ControlType::Battery;
  char uid[72], state[40];
  reading_uid(u.uuid, which, uid, sizeof uid);
  topics::unit_topic(u.device_id, "state", state, sizeof state);
  doc["name"] = battery ? "Battery" : "Overheat";
  doc["unique_id"] = uid;
  doc["state_topic"] = state;
  if (battery) {
    doc["value_template"] = "{{ value_json.battery }}";
    doc["device_class"] = "battery";
    doc["unit_of_measurement"] = "%";
    doc["state_class"] = "measurement";
  } else {
    doc["value_template"] = "{{ 'ON' if value_json.overheat else 'OFF' }}";
    doc["device_class"] = "problem";
    doc["json_attributes_topic"] = state;
  }
  doc["entity_category"] = "diagnostic";
  detail::availability(doc, battery ? nullptr : state);
  detail::unit_device(doc["device"].to<JsonObject>(), u, t);
  detail::origin(doc, b);
  return detail::finish(doc, out, cap);
}

inline size_t link_config(const Bridge &b, char *out, size_t cap) {
  JsonDocument doc;
  char uid[40];
  topics::bridge_uid("link", uid, sizeof uid);
  doc["name"] = "Mesh link";
  doc["unique_id"] = uid;
  doc["state_topic"] = topics::kLink;
  doc["payload_on"] = "online";
  doc["payload_off"] = "offline";
  doc["device_class"] = "connectivity";
  doc["availability_topic"] = topics::kAvailability;
  detail::bridge_device(doc["device"].to<JsonObject>(), b);
  detail::origin(doc, b);
  return detail::finish(doc, out, cap);
}

// The bridge's diagnostics, all read out of the one state document on kBridgeState.
struct BridgeSensor {
  const char *key;
  const char *name;
  const char *unit;
  const char *device_class;
  const char *state_class;
  bool diagnostic;
};

constexpr BridgeSensor kBridgeSensors[] = {
    {"gateway_rssi", "Gateway signal", "dBm", "signal_strength", "measurement", false},
    {"drops", "Link drops", nullptr, nullptr, "total_increasing", false},
    {"last_reconnect", "Last reconnect", "s", "duration", "measurement", false},
    {"link_since", "Link up since", nullptr, "timestamp", nullptr, true},
    {"wifi_rssi", "WiFi signal", "dBm", "signal_strength", "measurement", true},
    {"uptime", "Last boot", nullptr, "uptime", nullptr, true},
    {"revision", "Network revision", nullptr, nullptr, nullptr, true},
    {"gateway_unit", "Serving unit", nullptr, nullptr, nullptr, true},
};

inline size_t bridge_sensor_config(const BridgeSensor &s, const Bridge &b, char *out, size_t cap) {
  JsonDocument doc;
  char uid[48], tpl[64];
  topics::bridge_uid(s.key, uid, sizeof uid);
  snprintf(tpl, sizeof tpl, "{{ value_json.%s }}", s.key);
  doc["name"] = s.name;
  doc["unique_id"] = uid;
  doc["state_topic"] = topics::kBridgeState;
  doc["value_template"] = tpl;
  if (s.unit) doc["unit_of_measurement"] = s.unit;
  if (s.device_class) doc["device_class"] = s.device_class;
  if (s.state_class) doc["state_class"] = s.state_class;
  if (s.diagnostic) doc["entity_category"] = "diagnostic";
  doc["availability_topic"] = topics::kAvailability;
  detail::bridge_device(doc["device"].to<JsonObject>(), b);
  detail::origin(doc, b);
  return detail::finish(doc, out, cap);
}

// A moment as the timestamp and uptime sensors read it; null, not absent, when it is not known:
// the template then renders None, which Home Assistant takes as unknown rather than malformed.
inline void set_time(JsonDocument &doc, const char *key, bool known, int64_t unix_s) {
  if (!known) {
    doc[key] = nullptr;
    return;
  }
  const time_t t = static_cast<time_t>(unix_s);
  tm parts;
  gmtime_r(&t, &parts);
  char text[24];
  strftime(text, sizeof text, "%Y-%m-%dT%H:%M:%SZ", &parts);
  doc[key] = text;
}

// What the bridge sensors read. The largest, a 48-byte unit name with every byte escaped and every
// counter at its maximum, is under 300 bytes.
constexpr size_t kBridgeStateBytes = 384;

struct BridgeState {
  int32_t gateway_rssi;  // the live link's, 0 while it is down: an advertisement's can be hours old
  uint32_t drops;
  uint32_t last_reconnect_ms;
  int64_t link_since;  // unix seconds, 0 unknown
  int32_t wifi_rssi;
  int64_t boot;  // unix seconds, 0 unknown
  uint32_t revision;
  const char *gateway_unit;  // the serving unit's name, nullptr while the link is down
};

inline size_t bridge_state(const BridgeState &s, char *out, size_t cap) {
  JsonDocument doc;
  if (s.gateway_rssi) {
    doc["gateway_rssi"] = s.gateway_rssi;
  } else {
    doc["gateway_rssi"] = nullptr;
  }
  doc["drops"] = s.drops;
  doc["last_reconnect"] = s.last_reconnect_ms / 1000.0;
  set_time(doc, "link_since", s.link_since != 0, s.link_since);
  doc["wifi_rssi"] = s.wifi_rssi;
  set_time(doc, "uptime", s.boot != 0, s.boot);
  doc["revision"] = s.revision;
  doc["gateway_unit"] = s.gateway_unit;
  return detail::finish(doc, out, cap);
}

// When the mesh session came up, in unix seconds; 0 while it is down or the clock is not set.
// Stamped once per session: recomputed from two clocks every minute it would wander by a second,
// and Home Assistant records every change of a timestamp.
class LinkSince {
 public:
  int64_t update(bool ready, bool clock, uint32_t session, uint32_t session_ms, int64_t now) {
    if (!ready || !clock) return at_ = 0;
    if (!at_ || session != session_) {
      at_ = now - session_ms / 1000;
      session_ = session;
    }
    return at_;
  }

 private:
  int64_t at_ = 0;
  uint32_t session_ = 0;
};

// What kMesh says. Home Assistant drops a call to an unavailable light or scene before it reaches
// MQTT, so they stay available while a command would still be held for the session's return, and
// a short drop costs neither a call nor an unavailable/available pair on every entity.
class MeshHold {
 public:
  bool online(bool ready, uint32_t now) {
    if (ready) {
      state_ = State::Up;
    } else if (state_ == State::Up) {
      state_ = State::Holding;
      down_at_ = now;
    } else if (state_ == State::Holding && elapsed(now, down_at_, kPendingMaxAgeMs)) {
      state_ = State::Down;
    }
    return state_ != State::Down;
  }

 private:
  enum class State : uint8_t { Down, Up, Holding } state_ = State::Down;
  uint32_t down_at_ = 0;
};

// Every light of a network as fn(unit index, channel), channel -1 for a whole-unit light. A unit
// without a light control, or whose fixture type the cloud did not have, has none.
template <class Fn>
void each_light(const Network &n, Fn &&fn) {
  for (uint8_t i = 0; i < n.nunits; i++) {
    const FixtureType *t = n.type_of(n.units[i]);
    if (!t) continue;
    switch (light_kind(*t)) {
      case LightKind::None:
        break;
      case LightKind::Channels:
        for (uint8_t ch = 0; ch < count_controls(*t, ControlType::Dimmer); ch++) fn(i, static_cast<int>(ch));
        break;
      default:
        fn(i, -1);
    }
  }
}

// Every battery and overheat control of a network as fn(unit index, ControlType).
template <class Fn>
void each_reading(const Network &n, Fn &&fn) {
  for (uint8_t i = 0; i < n.nunits; i++) {
    const FixtureType *t = n.type_of(n.units[i]);
    if (!t) continue;
    if (nth_control(*t, ControlType::Battery, 0)) fn(i, ControlType::Battery);
    if (nth_control(*t, ControlType::Overheat, 0)) fn(i, ControlType::Overheat);
  }
}

// What `old` announced that `fresh` does not have, by unique id, as fn(component, unique id, state
// topic or nullptr): lights (a unit that changed its number of channels among them), units'
// readings, scenes and groups. Their retained discovery would otherwise keep entities that look
// available and still take commands.
template <class Fn>
void each_gone(const Network &old, const Network &fresh, Fn &&fn) {
  char uid[72], other[72], state[48];
  each_light(old, [&](uint8_t i, int ch) {
    topics::unit_uid(old.units[i].uuid, ch, uid, sizeof uid);
    bool kept = false;
    each_light(fresh, [&](uint8_t j, int fresh_ch) {
      topics::unit_uid(fresh.units[j].uuid, fresh_ch, other, sizeof other);
      kept |= strcmp(uid, other) == 0;
    });
    if (kept) return;
    topics::light_topic(old.units[i].device_id, ch, "state", state, sizeof state);
    fn("light", uid, state);
  });
  each_reading(old, [&](uint8_t i, ControlType which) {
    reading_uid(old.units[i].uuid, which, uid, sizeof uid);
    bool kept = false;
    each_reading(fresh, [&](uint8_t j, ControlType fresh_which) {
      reading_uid(fresh.units[j].uuid, fresh_which, other, sizeof other);
      kept |= strcmp(uid, other) == 0;
    });
    if (kept) return;
    topics::unit_topic(old.units[i].device_id, "state", state, sizeof state);
    fn(reading_component(which), uid, state);
  });
  for (uint8_t i = 0; i < old.nscenes; i++) {
    if (fresh.scene_index(old.scenes[i].id) >= 0) continue;
    topics::scene_uid(old.scenes[i].id, uid, sizeof uid);
    fn("scene", uid, nullptr);
  }
  for (uint8_t i = 0; i < old.ngroups; i++) {
    if (fresh.group_index(old.groups[i].id) >= 0) continue;
    topics::group_uid(old.groups[i].id, uid, sizeof uid);
    topics::group_topic(old.groups[i].id, "state", state, sizeof state);
    fn("light", uid, state);
  }
}

// {"state", "brightness" (dimming lights only), "color_mode", "online"}. A channel reads as on
// whenever its own level is non-zero, as the integration it replaces had it.
inline size_t light_state(const Unit &u, const FixtureType &t, int channel, char *out, size_t cap) {
  JsonDocument doc;
  if (channel >= 0) {
    const Control *c = nth_control(t, ControlType::Dimmer, static_cast<uint8_t>(channel));
    if (!c) return 0;
    const uint32_t v = get_bits(u.raw, t.state_len, c->offset, c->length);
    doc["state"] = v ? "ON" : "OFF";
    doc["brightness"] = to_brightness(v, c->length);
    doc["color_mode"] = "brightness";
  } else {
    doc["state"] = unit_is_on(u, t) ? "ON" : "OFF";
    if (light_kind(t) == LightKind::Dimmer) {
      const Control *c = nth_control(t, ControlType::Dimmer, 0);
      doc["brightness"] = to_brightness(get_bits(u.raw, t.state_len, c->offset, c->length), c->length);
      doc["color_mode"] = "brightness";
    } else {
      doc["color_mode"] = "onoff";
    }
  }
  doc["online"] = u.online;
  return detail::finish(doc, out, cap);
}

// {"battery": percent or null, "battery_raw", "overheat", "online"}, each reading only where the
// fixture has it. Nothing until the unit has reported since boot: an Xpress can be missing from a
// state burst (casambi-bt-hass#94), and the retained value from before the boot then stands.
inline size_t unit_state(const Unit &u, const FixtureType &t, char *out, size_t cap) {
  const int battery = battery_raw(u, t), overheat = overheat_raw(u, t);
  if (battery < 0 && overheat < 0) return 0;
  JsonDocument doc;
  if (battery >= 0) {
    const int percent = battery_percent(static_cast<uint32_t>(battery));
    if (percent >= 0) {
      doc["battery"] = percent;
    } else {
      doc["battery"] = nullptr;
    }
    doc["battery_raw"] = battery;
  }
  if (overheat >= 0) doc["overheat"] = overheat;
  doc["online"] = u.online;
  return detail::finish(doc, out, cap);
}

// A group (an index into n.groups) or every unit (-1) as one light state; nothing until a member
// has a state since boot.
inline size_t group_state(const Network &n, int group, char *out, size_t cap) {
  const GroupLight g = group_light(n, n.members(group));
  if (!g.reported) return 0;
  JsonDocument doc;
  doc["state"] = g.on ? "ON" : "OFF";
  if (g.dims && g.on) doc["brightness"] = g.brightness;
  doc["color_mode"] = g.dims ? "brightness" : "onoff";
  doc["online"] = g.online;
  return detail::finish(doc, out, cap);
}

// {"state": "ON"|"OFF", "brightness": 0..255}; anything else is ignored.
inline bool parse_light_command(const char *payload, size_t len, LightCommand &cmd) {
  JsonDocument doc;
  if (deserializeJson(doc, payload, len)) return false;
  const char *state = doc["state"] | "";
  if (strcmp(state, "ON") == 0) {
    cmd.on = true;
  } else if (strcmp(state, "OFF") == 0) {
    cmd.on = false;
  } else {
    return false;
  }
  cmd.brightness = -1;
  if (doc["brightness"].is<int>()) {
    const int b = doc["brightness"];
    if (b < 0 || b > 255) return false;
    cmd.brightness = static_cast<int16_t>(b);
  }
  return true;
}

}  // namespace casambi::ha

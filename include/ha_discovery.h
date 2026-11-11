#pragma once
// Home Assistant's side of the wire: discovery documents, light states, and the light commands
// it sends. Built with ArduinoJson so unit and scene names, which come from the Casambi app and
// can hold anything, are always escaped.

#include <ArduinoJson.h>

#include <cstdio>
#include <cstring>

#include "casambi_model.h"
#include "topics.h"

namespace casambi::ha {

namespace detail {

inline void bridge_device(JsonObject d, const char *build) {
  d["identifiers"].add(topics::kBridgeId);
  d["name"] = "Casambi Bridge";
  d["manufacturer"] = "casambi-controller";
  d["model"] = "ESP32";
  d["sw_version"] = build;
}

inline size_t finish(const JsonDocument &doc, char *out, size_t cap) {
  const size_t need = measureJson(doc);
  if (need + 1 > cap) return 0;
  return serializeJson(doc, out, cap);
}

}  // namespace detail

// One light: a whole unit (channel < 0) or one channel of a multi-channel unit. Every light of
// a unit sits on that unit's own device, named as in the Casambi app.
inline size_t light_config(const Unit &u, const FixtureType &t, int channel, char *out, size_t cap) {
  JsonDocument doc;
  char uid[64], device_uid[64], state[48], set[48], name[24];
  topics::unit_uid(u.uuid, channel, uid, sizeof uid);
  topics::unit_uid(u.uuid, -1, device_uid, sizeof device_uid);
  topics::light_topic(u.device_id, channel, "state", state, sizeof state);
  topics::light_topic(u.device_id, channel, "set", set, sizeof set);
  if (channel < 0) {
    doc["name"] = nullptr;  // the entity takes the device's name
  } else {
    snprintf(name, sizeof name, "Channel %d", channel + 1);
    doc["name"] = name;
  }
  doc["unique_id"] = uid;
  doc["schema"] = "json";
  doc["command_topic"] = set;
  doc["state_topic"] = state;
  const bool dims = channel >= 0 || light_kind(t) == LightKind::Dimmer;
  doc["supported_color_modes"].add(dims ? "brightness" : "onoff");
  JsonArray avail = doc["availability"].to<JsonArray>();
  avail.add<JsonObject>()["topic"] = topics::kAvailability;
  avail.add<JsonObject>()["topic"] = topics::kLink;
  JsonObject unit = avail.add<JsonObject>();
  unit["topic"] = state;
  unit["value_template"] = "{{ 'online' if value_json.online else 'offline' }}";
  doc["availability_mode"] = "all";
  JsonObject d = doc["device"].to<JsonObject>();
  d["identifiers"].add(device_uid);
  d["name"] = u.name;
  d["manufacturer"] = "Casambi";
  d["model"] = t.model;
  d["sw_version"] = u.firmware;
  d["via_device"] = topics::kBridgeId;
  return detail::finish(doc, out, cap);
}

inline size_t scene_config(const Scene &s, const char *build, char *out, size_t cap) {
  JsonDocument doc;
  char uid[32], set[32];
  topics::scene_uid(s.id, uid, sizeof uid);
  topics::scene_topic(s.id, set, sizeof set);
  doc["name"] = s.name;
  doc["unique_id"] = uid;
  doc["command_topic"] = set;
  doc["payload_on"] = "ON";
  JsonArray avail = doc["availability"].to<JsonArray>();
  avail.add<JsonObject>()["topic"] = topics::kAvailability;
  avail.add<JsonObject>()["topic"] = topics::kLink;
  doc["availability_mode"] = "all";
  detail::bridge_device(doc["device"].to<JsonObject>(), build);
  return detail::finish(doc, out, cap);
}

inline size_t link_config(const char *build, char *out, size_t cap) {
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
  detail::bridge_device(doc["device"].to<JsonObject>(), build);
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
    {"link_age", "Link age", "s", "duration", nullptr, true},
    {"wifi_rssi", "WiFi signal", "dBm", "signal_strength", "measurement", true},
    {"uptime", "Uptime", "s", "duration", nullptr, true},
    {"revision", "Network revision", nullptr, nullptr, nullptr, true},
};

inline size_t bridge_sensor_config(const BridgeSensor &s, const char *build, char *out, size_t cap) {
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
  detail::bridge_device(doc["device"].to<JsonObject>(), build);
  return detail::finish(doc, out, cap);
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

// {"state": "ON"|"OFF", "brightness": 0..255}; anything else Home Assistant adds (a transition,
// a flash) is not something a Casambi unit can be told and is ignored.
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

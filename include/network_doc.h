#pragma once
// The network document: what the Casambi cloud says about the network, reduced to what the
// controller uses, and the one format kept in flash. The board fetches it (src/cloud.cpp),
// stores it as-is (src/store.cpp) and builds the model from it at every boot, so a board that
// fetched once runs without the internet.
//
//   {"network": {id, name, revision, protocolVersion, keyStore: {keys: [{id, type, role, key}]},
//                units: [{deviceID, uuid, name, type, firmware}], scenes: [{sceneID, name, hidden, siteSceneID}],
//                grid: {cells: [{type, groupID, name, cells: [{type, unit}]}]}},
//    "fixtures": [{id, model, stateLength, readOnlyLength, controls: [{type, offset, length, default, readonly}]}]}
//
// The keys are the network's credentials. The document never leaves the board; nothing serves
// it, logs it or publishes it.

#include <ArduinoJson.h>

#include <strings.h>  // strcasecmp

#include <cstdio>
#include <cstring>

#include "casambi_model.h"

namespace casambi {

// Applied to the cloud's answer as it streams in: the full network JSON is ~45 KB, most of it
// per-unit settings and layout this firmware never reads.
// The stored document's format: raised whenever network_filter or fixture_filter keeps more. A
// document stored by an older firmware lacks those keys and answers UPTODATE at its revision, so
// the board fetches the whole network once instead (src/main.cpp).
// 2: scenes' hidden and siteSceneID, fixtures' readOnlyLength.
constexpr uint8_t kDocFormat = 2;

inline bool doc_current(JsonVariantConst doc) { return (doc["format"] | 0) >= kDocFormat; }

inline void network_filter(JsonDocument &f) {
  f.clear();
  JsonObject n = f["network"].to<JsonObject>();
  n["id"] = true;
  n["name"] = true;
  n["revision"] = true;
  n["protocolVersion"] = true;
  JsonObject key = n["keyStore"]["keys"].add<JsonObject>();
  key["id"] = true;
  key["type"] = true;
  key["role"] = true;
  key["key"] = true;
  JsonObject unit = n["units"].add<JsonObject>();
  unit["deviceID"] = true;
  unit["uuid"] = true;
  unit["name"] = true;
  unit["type"] = true;
  unit["firmware"] = true;
  JsonObject scene = n["scenes"].add<JsonObject>();
  scene["sceneID"] = true;
  scene["name"] = true;
  scene["hidden"] = true;
  scene["siteSceneID"] = true;
  JsonObject cell = n["grid"]["cells"].add<JsonObject>();
  cell["type"] = true;
  cell["groupID"] = true;
  cell["name"] = true;
  JsonObject member = cell["cells"].add<JsonObject>();
  member["type"] = true;
  member["unit"] = true;
  f["status"] = true;
}

// The nesting limit for parsing the cloud's answers. Branches the filter drops still count against
// it, and the network answer's layout and switch branches are not known to stay under
// ArduinoJson's default of 10.
constexpr uint8_t kCloudNesting = 16;

inline void fixture_filter(JsonDocument &f) {
  f.clear();
  f["id"] = true;
  f["model"] = true;
  f["stateLength"] = true;
  f["readOnlyLength"] = true;
  JsonObject c = f["controls"].add<JsonObject>();
  c["type"] = true;
  c["offset"] = true;
  c["length"] = true;
  c["default"] = true;
  c["readonly"] = true;
}

namespace doc_detail {

// Names are cut to fit, between characters: Home Assistant drops a discovery payload that is not
// valid UTF-8.
inline void copy(char *out, size_t cap, const char *s) {
  snprintf(out, cap, "%s", s ? s : "");
  const size_t n = strlen(out);
  size_t i = n;
  while (i && (static_cast<uint8_t>(out[i - 1]) & 0xC0) == 0x80) i--;
  if (!i) return;
  const uint8_t lead = static_cast<uint8_t>(out[i - 1]);
  const size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
  if (i - 1 + need > n) out[i - 1] = '\0';
}

inline int hex_nibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Ids go past 16 bits. `| uint32_t{0}`, not as<>(), which would parse a string.
inline bool parse_fixture(JsonObjectConst j, FixtureType &t) {
  t.id = j["id"] | uint32_t{0};
  copy(t.model, sizeof t.model, j["model"] | "");
  t.state_len = j["stateLength"] | 0;
  t.read_only_len = j["readOnlyLength"] | int16_t{-1};
  t.controls = 0;
  if (t.id == 0 || t.state_len == 0 || t.state_len > kMaxState) return false;
  // The official app 3.21.1 places each control right after the one before; a control without an
  // offset is placed that way here too.
  uint16_t next = 0;
  for (JsonObjectConst c : j["controls"].as<JsonArrayConst>()) {
    if (t.controls == kMaxControls) return false;
    Control &ctl = t.control[t.controls++];
    const char *type = c["type"] | "";
    ctl.type = strcasecmp(type, "dimmer") == 0     ? ControlType::Dimmer
               : strcasecmp(type, "onoff") == 0    ? ControlType::OnOff
               : strcasecmp(type, "battery") == 0  ? ControlType::Battery
               : strcasecmp(type, "overheat") == 0 ? ControlType::Overheat
                                                   : ControlType::Other;
    ctl.offset = c["offset"].is<int>() ? c["offset"].as<uint16_t>() : next;
    ctl.length = c["length"] | 0;
    next = static_cast<uint16_t>(ctl.offset + ctl.length);
    ctl.def = c["default"] | 0;
    ctl.readonly = c["readonly"] | false;
    if (ctl.length == 0 || ctl.length > 32 || ctl.offset + ctl.length > t.state_len * 8) return false;
  }
  return true;
}

}  // namespace doc_detail

// Whether a fixture definition fits the model: at most kMaxState bytes of state and kMaxControls
// controls, each inside the state.
inline bool fixture_usable(JsonObjectConst j) {
  FixtureType t{};
  return doc_detail::parse_fixture(j, t);
}

// Builds the model; nullptr on success, otherwise why not. On failure `out` is unusable.
inline const char *load_network(JsonVariantConst doc, Network &out) {
  memset(&out, 0, sizeof out);
  JsonObjectConst n = doc["network"];
  if (n.isNull()) return "no network object";
  doc_detail::copy(out.id, sizeof out.id, n["id"] | "");
  doc_detail::copy(out.name, sizeof out.name, n["name"] | "");
  out.revision = n["revision"] | 0;
  out.protocol = n["protocolVersion"] | 0;
  if (out.protocol < kMinProtocol) return "not an Evolution network (protocol below 10)";

  // The highest role wins, the first of equals: casambi-bt's KeyStore.getKey(). A role outside
  // 0-3 counts as 0, as the official app reads it.
  int best_role = -1;
  const char *best_key = nullptr;
  for (JsonObjectConst k : n["keyStore"]["keys"].as<JsonArrayConst>()) {
    int role = k["role"] | 0;
    if (role < 0 || role > 3) role = 0;
    if (role > best_role && k["key"].is<const char *>()) {
      best_role = role;
      best_key = k["key"];
      out.key_id = k["id"] | 0;
    }
  }
  // casambi-bt takes an empty key store for an open network and skips authentication; that path
  // has no library-generated vectors here, so such a network is refused.
  if (!best_key) return "no key in the key store";
  const size_t hex = strlen(best_key);
  if (hex == 0 || hex % 2 || hex / 2 > kMaxKey) return "key is not hex of a usable length";
  for (size_t i = 0; i < hex / 2; i++) {
    const int hi = doc_detail::hex_nibble(best_key[2 * i]), lo = doc_detail::hex_nibble(best_key[2 * i + 1]);
    if (hi < 0 || lo < 0) return "key is not hex";
    out.key[i] = static_cast<uint8_t>(hi << 4 | lo);
  }
  out.key_len = static_cast<uint8_t>(hex / 2);

  for (JsonObjectConst f : doc["fixtures"].as<JsonArrayConst>()) {
    if (out.ntypes == kMaxTypes) return "too many fixture types";
    if (!doc_detail::parse_fixture(f, out.types[out.ntypes])) return "a fixture definition is malformed";
    out.ntypes++;
  }

  for (JsonObjectConst u : n["units"].as<JsonArrayConst>()) {
    if (out.nunits == kMaxUnits) return "too many units";
    const int id = u["deviceID"] | -1;
    if (id < 0 || id > 255) return "a unit id is out of range";
    Unit &unit = out.units[out.nunits++];
    unit.device_id = static_cast<uint8_t>(id);
    doc_detail::copy(unit.uuid, sizeof unit.uuid, u["uuid"] | "");
    doc_detail::copy(unit.name, sizeof unit.name, u["name"] | "");
    if (u["firmware"].is<const char *>()) {
      doc_detail::copy(unit.firmware, sizeof unit.firmware, u["firmware"].as<const char *>());
    } else {
      snprintf(unit.firmware, sizeof unit.firmware, "%ld", static_cast<long>(u["firmware"] | 0L));
    }
    unit.type_id = u["type"] | uint32_t{0};
    unit.type = -1;
    for (uint8_t t = 0; t < out.ntypes; t++) {
      if (out.types[t].id == unit.type_id) unit.type = static_cast<int8_t>(t);
    }
    if (unit.uuid[0] == '\0') return "a unit has no uuid";
  }

  // The official app 3.21.1 lists only scenes that are neither hidden nor a site's.
  for (JsonObjectConst s : n["scenes"].as<JsonArrayConst>()) {
    if ((s["hidden"] | false) || (s["siteSceneID"] | 0) != 0) continue;
    if (out.nscenes == kMaxScenes) return "too many scenes";
    const int id = s["sceneID"] | -1;
    if (id < 0 || id > 255) return "a scene id is out of range";
    Scene &scene = out.scenes[out.nscenes++];
    scene.id = static_cast<uint8_t>(id);
    doc_detail::copy(scene.name, sizeof scene.name, s["name"] | "");
  }

  // As casambi-bt reads the grid: a top-level cell of type 2 is a group, and its cells of type 1
  // name its units; anything else in it is passed over. A group that does not fit is no reason to
  // refuse the network.
  for (JsonObjectConst c : n["grid"]["cells"].as<JsonArrayConst>()) {
    if ((c["type"] | 0) != 2) continue;
    const int id = c["groupID"] | -1;
    if (id < 1 || id > 255 || out.group_index(static_cast<uint8_t>(id)) >= 0 || out.ngroups == kMaxGroups) {
      if (out.groups_skipped < 255) out.groups_skipped++;
      continue;
    }
    Group &g = out.groups[out.ngroups++];
    g.id = static_cast<uint8_t>(id);
    doc_detail::copy(g.name, sizeof g.name, c["name"] | "");
    for (JsonObjectConst m : c["cells"].as<JsonArrayConst>()) {
      const int unit = m["unit"] | -1;
      const int i = (m["type"] | 0) == 1 && unit >= 0 && unit <= 255 ? out.unit_index(static_cast<uint8_t>(unit)) : -1;
      if (i >= 0) g.members |= uint64_t{1} << i;
    }
  }
  return nullptr;
}

// The fixture type ids the units reference but the document does not define yet.
inline uint8_t missing_fixtures(JsonVariantConst doc, uint32_t *out, uint8_t cap) {
  uint8_t n = 0;
  for (JsonObjectConst u : doc["network"]["units"].as<JsonArrayConst>()) {
    const uint32_t type = u["type"] | uint32_t{0};
    bool known = false;
    for (JsonObjectConst f : doc["fixtures"].as<JsonArrayConst>()) known |= (f["id"] | uint32_t{0}) == type;
    for (uint8_t i = 0; i < n; i++) known |= out[i] == type;
    if (!known && type != 0 && n < cap) out[n++] = type;
  }
  return n;
}

}  // namespace casambi

#pragma once
// MQTT topics and Home Assistant unique ids. A published interface: Home Assistant keys the
// lights, their automations and dashboards on these strings, so new ones may be added and the
// existing ones are not free to change. test/test_topics pins them.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace casambi::topics {

constexpr const char *kAvailability = "casambi/bridge/availability";  // the board, by last will
constexpr const char *kLink = "casambi/bridge/link";                  // the mesh session
constexpr const char *kMesh = "casambi/bridge/mesh";                  // availability: the session, held 15 s
constexpr const char *kBridgeState = "casambi/bridge/state";
constexpr const char *kLightSetFilter = "casambi/light/+/set";
constexpr const char *kSceneSetFilter = "casambi/scene/+/set";
constexpr const char *kHaStatus = "homeassistant/status";
constexpr const char *kDiscoveryPrefix = "homeassistant";
constexpr const char *kBridgeId = "casambi_bridge";

// A light's key is its unit id, plus "c<n>" for one channel of a multi-channel unit: "12", "3c1".
inline void light_key(uint8_t device_id, int channel, char *out, size_t cap) {
  if (channel < 0) {
    snprintf(out, cap, "%u", device_id);
  } else {
    snprintf(out, cap, "%uc%d", device_id, channel);
  }
}

inline void light_topic(uint8_t device_id, int channel, const char *leaf, char *out, size_t cap) {
  char key[16];
  light_key(device_id, channel, key, sizeof key);
  snprintf(out, cap, "casambi/light/%s/%s", key, leaf);
}

inline void scene_topic(uint8_t scene_id, char *out, size_t cap) {
  snprintf(out, cap, "casambi/scene/%u/set", scene_id);
}

namespace detail {

// A decimal 0..255 with nothing else: no sign, no leading zero, no overflow.
inline bool parse_id(const char *s, size_t len, uint8_t &out) {
  if (len == 0 || len > 3 || (len > 1 && s[0] == '0')) return false;
  unsigned v = 0;
  for (size_t i = 0; i < len; i++) {
    if (s[i] < '0' || s[i] > '9') return false;
    v = v * 10 + static_cast<unsigned>(s[i] - '0');
  }
  if (v > 255) return false;
  out = static_cast<uint8_t>(v);
  return true;
}

inline const char *middle(const char *topic, const char *prefix, const char *suffix, size_t &len) {
  const size_t p = strlen(prefix), s = strlen(suffix), t = strlen(topic);
  if (t <= p + s || strncmp(topic, prefix, p) != 0 || strcmp(topic + t - s, suffix) != 0) return nullptr;
  len = t - p - s;
  return topic + p;
}

}  // namespace detail

inline bool parse_light_set(const char *topic, uint8_t &device_id, int &channel) {
  size_t len = 0;
  const char *key = detail::middle(topic, "casambi/light/", "/set", len);
  if (!key) return false;
  const char *c = static_cast<const char *>(memchr(key, 'c', len));
  if (!c) {
    channel = -1;
    return detail::parse_id(key, len, device_id);
  }
  uint8_t ch = 0;
  if (!detail::parse_id(key, static_cast<size_t>(c - key), device_id)) return false;
  if (!detail::parse_id(c + 1, len - static_cast<size_t>(c - key) - 1, ch) || ch > 7) return false;
  channel = ch;
  return true;
}

inline bool parse_scene_set(const char *topic, uint8_t &scene_id) {
  size_t len = 0;
  const char *key = detail::middle(topic, "casambi/scene/", "/set", len);
  return key && detail::parse_id(key, len, scene_id);
}

// "casambi_" and the unit's uuid without its dashes, so it is stable across renames, moves and
// re-pairing of the controller; "_ch<n>" for a channel.
inline void unit_uid(const char *uuid, int channel, char *out, size_t cap) {
  size_t n = static_cast<size_t>(snprintf(out, cap, "casambi_"));
  for (const char *p = uuid; *p && n + 1 < cap; p++) {
    if (*p == '-') continue;
    out[n++] = (*p >= 'A' && *p <= 'Z') ? static_cast<char>(*p - 'A' + 'a') : *p;
  }
  out[n < cap ? n : cap - 1] = '\0';
  if (channel >= 0) {
    const size_t used = strlen(out);
    snprintf(out + used, cap - used, "_ch%d", channel);
  }
}

inline void scene_uid(uint8_t scene_id, char *out, size_t cap) { snprintf(out, cap, "casambi_scene_%u", scene_id); }

inline void bridge_uid(const char *key, char *out, size_t cap) { snprintf(out, cap, "%s_%s", kBridgeId, key); }

inline void discovery_topic(const char *component, const char *uid, char *out, size_t cap) {
  snprintf(out, cap, "%s/%s/%s/config", kDiscoveryPrefix, component, uid);
}

}  // namespace casambi::topics

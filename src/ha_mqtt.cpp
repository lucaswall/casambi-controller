#include "ha_mqtt.h"

#include <Arduino.h>
#include <PubSubClient.h>
#include <WiFi.h>

#include <cstdio>
#include <cstring>

#include "command_queue.h"
#include "ha_discovery.h"
#include "log.h"
#include "mesh.h"
#include "net.h"
#include "timing.h"
#include "topics.h"

namespace casambi::ha_mqtt {
namespace {

constexpr const char *kClientId = "casambi-controller";
// A broker that is down must not cost a blocking connect every few seconds: while one blocks,
// OTA and the web page wait.
constexpr uint32_t kRetryMinMs = 5000;
constexpr uint32_t kRetryMaxMs = 60000;
constexpr uint16_t kSocketTimeoutS = 2;
constexpr uint16_t kKeepaliveS = 30;
// The largest document is a light's discovery config, about 900 bytes with a long unit name.
constexpr uint16_t kBufferBytes = 1536;
constexpr uint32_t kBridgeStateMs = 60000;

WiFiClient g_net;
PubSubClient g_client(g_net);
const char *g_host = "";
uint16_t g_port = 1883;
const char *g_user = "";
const char *g_password = "";
const char *g_build = "";
const Network *g_network = nullptr;

bool g_attempted = false;
uint32_t g_last_attempt = 0;
uint32_t g_retry_ms = kRetryMinMs;
uint32_t g_connections = 0;
bool g_was_connected = false;
bool g_announce = false;  // Home Assistant restarted: everything again
int8_t g_link = -1;       // what kLink last said: -1 nothing yet
uint32_t g_last_bridge = 0;
uint32_t g_last_drops = 0;
bool g_published = false;
uint32_t g_last_publish = 0;
char g_state[40] = "off";

bool publish(const char *topic, const char *payload, bool retained) {
  if (!g_client.publish(topic, payload, retained)) {
    logerror("mqtt", "publish to %s failed (%u bytes)", topic, (unsigned)strlen(payload));
    return false;
  }
  g_published = true;
  g_last_publish = millis();
  return true;
}

// Visits every light: (unit index, channel), channel -1 for a whole-unit light.
template <class Fn>
void each_light(Fn &&fn) {
  for (uint8_t i = 0; i < g_network->nunits; i++) {
    const FixtureType *t = g_network->type_of(g_network->units[i]);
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

void publish_unit(uint8_t index) {
  const FixtureType *t = g_network->type_of(g_network->units[index]);
  if (!t || light_kind(*t) == LightKind::None) return;
  const int channels = light_kind(*t) == LightKind::Channels ? count_controls(*t, ControlType::Dimmer) : 0;
  for (int ch = channels ? 0 : -1; ch < channels; ch++) {
    char topic[48], payload[160];
    size_t n = 0;
    {
      mesh::ModelLock hold;
      const Unit &u = g_network->units[index];
      if (!u.reported) return;
      topics::light_topic(u.device_id, ch, "state", topic, sizeof topic);
      n = ha::light_state(u, *t, ch, payload, sizeof payload);
    }
    if (n) publish(topic, payload, true);
  }
}

void publish_bridge_state() {
  const mesh::Stats s = mesh::stats();
  JsonDocument doc;
  if (s.gateway_rssi) {
    doc["gateway_rssi"] = s.link_rssi ? s.link_rssi : s.gateway_rssi;
  } else {
    doc["gateway_rssi"] = nullptr;
  }
  doc["drops"] = s.drops;
  doc["last_reconnect"] = s.last_reconnect_ms / 1000.0;
  doc["link_age"] = s.session_ms / 1000;
  doc["wifi_rssi"] = net::rssi();
  doc["uptime"] = millis() / 1000;
  doc["revision"] = g_network->revision;
  char payload[256];
  serializeJson(doc, payload, sizeof payload);
  publish(topics::kBridgeState, payload, true);
  g_last_bridge = millis();
  g_last_drops = s.drops;
}

void publish_discovery() {
  char topic[128], uid[64], payload[kBufferBytes];
  each_light([&](uint8_t i, int ch) {
    size_t n;
    {
      mesh::ModelLock hold;
      const Unit &u = g_network->units[i];
      topics::unit_uid(u.uuid, ch, uid, sizeof uid);
      n = ha::light_config(u, *g_network->type_of(u), ch, payload, sizeof payload);
    }
    topics::discovery_topic("light", uid, topic, sizeof topic);
    if (n) {
      publish(topic, payload, true);
    } else {
      logerror("mqtt", "discovery for %s did not fit", uid);
    }
  });
  for (uint8_t i = 0; i < g_network->nscenes; i++) {
    topics::scene_uid(g_network->scenes[i].id, uid, sizeof uid);
    topics::discovery_topic("scene", uid, topic, sizeof topic);
    if (ha::scene_config(g_network->scenes[i], g_build, payload, sizeof payload)) publish(topic, payload, true);
  }
  topics::bridge_uid("link", uid, sizeof uid);
  topics::discovery_topic("binary_sensor", uid, topic, sizeof topic);
  if (ha::link_config(g_build, payload, sizeof payload)) publish(topic, payload, true);
  for (const ha::BridgeSensor &s : ha::kBridgeSensors) {
    topics::bridge_uid(s.key, uid, sizeof uid);
    topics::discovery_topic("sensor", uid, topic, sizeof topic);
    if (ha::bridge_sensor_config(s, g_build, payload, sizeof payload)) publish(topic, payload, true);
  }
}

void announce() {
  publish(topics::kAvailability, "online", true);
  publish_discovery();
  g_link = -1;  // republished by the loop
  for (uint8_t i = 0; i < g_network->nunits; i++) publish_unit(i);
  publish_bridge_state();
}

void on_message(char *topic, uint8_t *payload, unsigned int len) {
  if (strcmp(topic, topics::kHaStatus) == 0) {
    if (len == 6 && memcmp(payload, "online", 6) == 0) g_announce = true;
    return;
  }
  Command c{};
  c.at_ms = millis();
  uint8_t id = 0;
  int channel = -1;
  if (topics::parse_light_set(topic, id, channel)) {
    if (!ha::parse_light_command(reinterpret_cast<const char *>(payload), len, c.light)) {
      logerror("mqtt", "unreadable command on %s", topic);
      return;
    }
    c.kind = Command::Kind::Light;
    c.channel = static_cast<int8_t>(channel);
  } else if (topics::parse_scene_set(topic, id)) {
    c.kind = Command::Kind::Scene;
    c.channel = -1;
  } else {
    return;
  }
  c.id = id;
  if (!mesh::submit(c)) logerror("mqtt", "command on %s dropped", topic);
}

bool connect() {
  g_client.setServer(g_host, g_port);
  g_client.setBufferSize(kBufferBytes);
  g_client.setKeepAlive(kKeepaliveS);
  g_client.setSocketTimeout(kSocketTimeoutS);
  g_client.setCallback(on_message);
  if (!g_client.connect(kClientId, g_user, g_password, topics::kAvailability, 0, true, "offline")) {
    snprintf(g_state, sizeof g_state, "connect failed (state %d)", g_client.state());
    logerror("mqtt", "%s:%u %s, retry in %us", g_host, g_port, g_state, (unsigned)(g_retry_ms / 1000));
    return false;
  }
  g_connections++;
  snprintf(g_state, sizeof g_state, "connected");
  logline("mqtt", "connected to %s:%u%s", g_host, g_port, g_connections > 1 ? " (reconnect)" : "");
  g_client.subscribe(topics::kLightSetFilter);
  g_client.subscribe(topics::kSceneSetFilter);
  g_client.subscribe(topics::kHaStatus);
  announce();
  return true;
}

}  // namespace

void begin(const char *host, uint16_t port, const char *user, const char *password, const char *build,
           const Network *network) {
  g_host = host;
  g_port = port;
  g_user = user;
  g_password = password;
  g_build = build;
  g_network = network;
  snprintf(g_state, sizeof g_state, "%s", host[0] ? "waiting for wifi" : "off");
}

void loop() {
  if (g_host[0] == '\0' || !net::connected()) return;

  if (!g_client.connected()) {
    if (g_was_connected) {
      g_was_connected = false;
      snprintf(g_state, sizeof g_state, "lost (state %d)", g_client.state());
      logerror("mqtt", "connection %s", g_state);
    }
    const uint32_t now = millis();
    if (g_attempted && !elapsed(now, g_last_attempt, g_retry_ms)) return;
    g_attempted = true;
    const bool ok = connect();
    // Stamped after the attempt: one that burns its whole timeout must not find the window expired.
    g_last_attempt = millis();
    if (!ok) {
      g_retry_ms = g_retry_ms * 2 >= kRetryMaxMs ? kRetryMaxMs : g_retry_ms * 2;
      return;
    }
    g_retry_ms = kRetryMinMs;
    g_was_connected = true;
  }
  g_client.loop();

  if (g_announce) {
    g_announce = false;
    logline("mqtt", "announcing the network again");
    announce();
  }
  const int8_t link = mesh::ready() ? 1 : 0;
  if (link != g_link) {
    g_link = link;
    publish(topics::kLink, link ? "online" : "offline", true);
    publish_bridge_state();
  }
  for (uint64_t changed = mesh::take_changed(); changed; changed &= changed - 1) {
    publish_unit(static_cast<uint8_t>(__builtin_ctzll(changed)));
  }
  if (elapsed(millis(), g_last_bridge, kBridgeStateMs) || mesh::stats().drops != g_last_drops) publish_bridge_state();
}

void announce_again() { g_announce = true; }

const char *state() { return g_state; }

int64_t publish_age_s() { return g_published ? (millis() - g_last_publish) / 1000 : -1; }

uint32_t reconnects() { return g_connections > 1 ? g_connections - 1 : 0; }

}  // namespace casambi::ha_mqtt

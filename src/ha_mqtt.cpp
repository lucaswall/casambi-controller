#include "ha_mqtt.h"

#include <Arduino.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <esp_timer.h>

#include <cstdio>
#include <cstring>
#include <ctime>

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
// The largest document is an overheat sensor's discovery config: about 930 bytes with the longest
// unit name and model, every byte escaped.
constexpr uint16_t kBufferBytes = 1536;
constexpr uint32_t kBridgeStateMs = 60000;

WiFiClient g_net;
PubSubClient g_client(g_net);
const char *g_host = "";
uint16_t g_port = 1883;
const char *g_user = "";
const char *g_password = "";
ha::Bridge g_bridge{"", ""};
const Network *g_network = nullptr;

bool g_attempted = false;
uint32_t g_last_attempt = 0;
uint32_t g_retry_ms = kRetryMinMs;
uint32_t g_connections = 0;
bool g_was_connected = false;
bool g_announce = false;  // Home Assistant restarted: everything again
int8_t g_link = -1;       // what kLink last said: -1 nothing yet
int8_t g_mesh = -1;       // and kMesh
ha::MeshHold g_hold;
bool g_held = false;  // what g_hold last said
ha::LinkSince g_link_since;
uint32_t g_last_bridge = 0;
uint32_t g_last_drops = 0;
bool g_published = false;
uint32_t g_last_publish = 0;
char g_state[40] = "off";

bool publish(const char *topic, const char *payload, bool retained) {
  if (!g_client.connected()) return false;
  if (!g_client.publish(topic, payload, retained)) {
    const size_t len = strlen(payload);
    logerror("mqtt", "publish to %s failed (%u bytes)", topic, (unsigned)len);
    // Not refused for size, so the write timed out: part of a packet is on a socket that is still
    // open, and every later write would wait as long. stop(), not disconnect(): a DISCONNECT
    // tells the broker to drop the will, and availability would stay online.
    if (strlen(topic) + len + 7 <= kBufferBytes) g_net.stop();
    return false;
  }
  g_published = true;
  g_last_publish = millis();
  return true;
}

// Its lights' states and its own readings.
void publish_unit(uint8_t index) {
  const FixtureType *t = g_network->type_of(g_network->units[index]);
  if (!t) return;
  const int channels = light_kind(*t) == LightKind::Channels ? count_controls(*t, ControlType::Dimmer) : 0;
  for (int ch = channels ? 0 : -1; light_kind(*t) != LightKind::None && ch < channels; ch++) {
    char topic[48], payload[160];
    size_t n = 0;
    {
      mesh::ModelLock hold;
      const Unit &u = g_network->units[index];
      if (!u.reported) break;
      topics::light_topic(u.device_id, ch, "state", topic, sizeof topic);
      n = ha::light_state(u, *t, ch, payload, sizeof payload);
    }
    if (n) publish(topic, payload, true);
  }
  char topic[48], payload[96];
  size_t n = 0;
  {
    mesh::ModelLock hold;
    const Unit &u = g_network->units[index];
    topics::unit_topic(u.device_id, "state", topic, sizeof topic);
    n = ha::unit_state(u, *t, payload, sizeof payload);
  }
  if (n) publish(topic, payload, true);
}

// group: an index into the network's groups, or -1 for All lights.
void publish_group(int group) {
  char topic[40], payload[96];
  size_t n = 0;
  {
    mesh::ModelLock hold;
    n = ha::group_state(*g_network, group, payload, sizeof payload);
  }
  topics::group_topic(group >= 0 ? g_network->groups[group].id : -1, "state", topic, sizeof topic);
  if (n) publish(topic, payload, true);
}

// The groups with a member among `changed` (bit i: units[i]), and All lights.
void publish_groups(uint64_t changed) {
  if (!changed) return;
  for (uint8_t g = 0; g < g_network->ngroups && g_client.connected(); g++) {
    if (g_network->groups[g].members & changed) publish_group(g);
  }
  publish_group(-1);
}

// The serving unit by its name in the network, or its id when the network has none for it.
const char *serving_unit(int32_t unit, char *out, size_t cap) {
  const int i = unit >= 0 && unit <= 255 ? g_network->unit_index(static_cast<uint8_t>(unit)) : -1;
  if (i >= 0 && g_network->units[i].name[0]) return g_network->units[i].name;
  snprintf(out, cap, "unit %ld", static_cast<long>(unit));
  return out;
}

void publish_bridge_state() {
  const mesh::Stats s = mesh::stats();
  const bool ready = mesh::ready();
  const bool clock = net::clock_trusted();
  const int64_t now = time(nullptr);
  char unit[24];
  const ha::BridgeState b{s.link_rssi,
                          s.drops,
                          s.last_reconnect_ms,
                          g_link_since.update(ready, clock, s.sessions, s.session_ms, now),
                          net::rssi(),
                          clock ? now - esp_timer_get_time() / 1000000 : 0,
                          g_network->revision,
                          ready && s.gateway_unit >= 0 ? serving_unit(s.gateway_unit, unit, sizeof unit) : nullptr};
  char payload[ha::kBridgeStateBytes];
  if (ha::bridge_state(b, payload, sizeof payload)) {
    publish(topics::kBridgeState, payload, true);
  } else {
    logerror("mqtt", "the bridge state did not fit in %u bytes: not sent", (unsigned)sizeof payload);
  }
  g_last_bridge = millis();
  g_last_drops = s.drops;
}

// The bridge's own entities first: they create the device every light names as its via_device.
void publish_discovery() {
  char topic[128], uid[64], payload[kBufferBytes];
  topics::bridge_uid("link", uid, sizeof uid);
  topics::discovery_topic("binary_sensor", uid, topic, sizeof topic);
  if (ha::link_config(g_bridge, payload, sizeof payload)) publish(topic, payload, true);
  for (const ha::BridgeSensor &s : ha::kBridgeSensors) {
    topics::bridge_uid(s.key, uid, sizeof uid);
    topics::discovery_topic("sensor", uid, topic, sizeof topic);
    if (ha::bridge_sensor_config(s, g_bridge, payload, sizeof payload)) publish(topic, payload, true);
  }
  for (uint8_t i = 0; i < g_network->nscenes && g_client.connected(); i++) {
    topics::scene_uid(g_network->scenes[i].id, uid, sizeof uid);
    topics::discovery_topic("scene", uid, topic, sizeof topic);
    if (ha::scene_config(g_network->scenes[i], g_bridge, payload, sizeof payload)) publish(topic, payload, true);
  }
  const auto send = [&](const char *component) {
    topics::discovery_topic(component, uid, topic, sizeof topic);
    publish(topic, payload, true);
  };
  for (int g = -1; g < g_network->ngroups && g_client.connected(); g++) {
    topics::group_uid(g >= 0 ? g_network->groups[g].id : -1, uid, sizeof uid);
    size_t n;
    {
      mesh::ModelLock hold;
      n = ha::group_config(*g_network, g, g_bridge, payload, sizeof payload);
    }
    if (n) send("light");
  }
  ha::each_light(*g_network, [&](uint8_t i, int ch) {
    if (!g_client.connected()) return;
    size_t n;
    {
      mesh::ModelLock hold;
      const Unit &u = g_network->units[i];
      topics::unit_uid(u.uuid, ch, uid, sizeof uid);
      n = ha::light_config(u, *g_network->type_of(u), ch, g_bridge, payload, sizeof payload);
    }
    if (n) {
      send("light");
    } else {
      logerror("mqtt", "discovery for %s did not fit", uid);
    }
  });
  ha::each_reading(*g_network, [&](uint8_t i, ControlType which) {
    if (!g_client.connected()) return;
    size_t n;
    {
      mesh::ModelLock hold;
      const Unit &u = g_network->units[i];
      ha::reading_uid(u.uuid, which, uid, sizeof uid);
      n = ha::reading_config(u, *g_network->type_of(u), which, g_bridge, payload, sizeof payload);
    }
    if (n) {
      send(ha::reading_component(which));
    } else {
      logerror("mqtt", "discovery for %s did not fit", uid);
    }
  });
}

// kLink is the session as it is, for the Mesh link sensor; kMesh is what the lights' and scenes'
// availability follows (ha::MeshHold). True when the session went up or down.
bool publish_link() {
  const int8_t link = mesh::ready() ? 1 : 0;
  const int8_t held = g_held ? 1 : 0;
  if (held != g_mesh) {
    g_mesh = held;
    publish(topics::kMesh, held ? "online" : "offline", true);
  }
  if (link == g_link) return false;
  g_link = link;
  publish(topics::kLink, link ? "online" : "offline", true);
  return true;
}

void announce() {
  // Before availability: both are retained without a will and may still say online from before
  // a reboot.
  g_link = g_mesh = -1;
  publish_link();
  publish(topics::kAvailability, "online", true);
  publish_discovery();
  for (uint8_t i = 0; i < g_network->nunits && g_client.connected(); i++) publish_unit(i);
  publish_groups(g_network->members(-1));
  publish_bridge_state();
}

void on_message(char *topic, uint8_t *payload, unsigned int len) {
  if (strcmp(topic, topics::kHaStatus) == 0) {
    if (len == 6 && memcmp(payload, "online", 6) == 0) g_announce = true;
    return;
  }
  Command c{};
  c.at_ms = millis();
  c.source = Command::Source::Mqtt;
  uint8_t id = 0;
  int channel = -1, group = 0;
  if (topics::parse_light_set(topic, id, channel)) {
    c.kind = Command::Kind::Light;
  } else if (topics::parse_group_set(topic, group)) {
    c.kind = group < 0 ? Command::Kind::All : Command::Kind::Group;
    id = group < 0 ? 0 : static_cast<uint8_t>(group);
  } else if (topics::parse_scene_set(topic, id)) {
    c.kind = Command::Kind::Scene;
  } else {
    return;
  }
  if (c.kind != Command::Kind::Scene &&
      !ha::parse_light_command(reinterpret_cast<const char *>(payload), len, c.light)) {
    logerror("mqtt", "unreadable command on %s", topic);
    return;
  }
  c.id = id;
  c.channel = static_cast<int8_t>(channel);
  if (!mesh::submit(c)) logerror("mqtt", "command on %s dropped", topic);
}

// The wait after a failed attempt: doubled each time, up to kRetryMaxMs.
uint32_t next_retry() { return g_retry_ms * 2 >= kRetryMaxMs ? kRetryMaxMs : g_retry_ms * 2; }

bool connect() {
  g_client.setServer(g_host, g_port);
  g_client.setBufferSize(kBufferBytes);
  g_client.setKeepAlive(kKeepaliveS);
  g_client.setSocketTimeout(kSocketTimeoutS);
  g_client.setCallback(on_message);
  if (!g_client.connect(kClientId, g_user, g_password, topics::kAvailability, 0, true, "offline")) {
    snprintf(g_state, sizeof g_state, "connect failed (state %d)", g_client.state());
    logerror("mqtt", "%s:%u %s, retry in %us", g_host, g_port, g_state, (unsigned)(next_retry() / 1000));
    return false;
  }
  g_connections++;
  snprintf(g_state, sizeof g_state, "connected");
  logline("mqtt", "connected to %s:%u%s", g_host, g_port, g_connections > 1 ? " (reconnect)" : "");
  g_client.subscribe(topics::kLightSetFilter);
  g_client.subscribe(topics::kSceneSetFilter);
  g_client.subscribe(topics::kGroupSetFilter);
  g_client.subscribe(topics::kAllSet);
  g_client.subscribe(topics::kHaStatus);
  announce();
  if (!g_client.connected()) {  // a write that failed while announcing closed it
    snprintf(g_state, sizeof g_state, "lost while announcing");
    logerror("mqtt", "connection %s, retry in %us", g_state, (unsigned)(next_retry() / 1000));
    return false;
  }
  return true;
}

}  // namespace

void begin(const char *host, uint16_t port, const char *user, const char *password, const char *build,
           const char *hostname, const Network *network) {
  g_host = host;
  g_port = port;
  g_user = user;
  g_password = password;
  g_bridge = {build, hostname};
  g_network = network;
  snprintf(g_state, sizeof g_state, "%s", host[0] ? "waiting for wifi" : "off");
}

void loop() {
  // Every pass, MQTT up or not: a drop during an outage is held from when it happened, not from
  // the reconnect. Reading the state burst counts as up, or the wait for it would eat the hold.
  g_held = g_hold.online(mesh::ready() || mesh::settling(), millis());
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
      g_retry_ms = next_retry();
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
  if (publish_link()) publish_bridge_state();
  const uint64_t changed = mesh::take_changed();
  for (uint64_t left = changed; left; left &= left - 1) publish_unit(static_cast<uint8_t>(__builtin_ctzll(left)));
  publish_groups(changed);
  if (elapsed(millis(), g_last_bridge, kBridgeStateMs) || mesh::stats().drops != g_last_drops) publish_bridge_state();
}

void announce_again() { g_announce = true; }

void retract(const Network &fresh) {
  if (g_host[0] == '\0') return;  // MQTT is off: no broker to retract from, nothing to report
  char topic[128];
  unsigned gone = 0;
  ha::each_gone(*g_network, fresh, [&](const char *component, const char *uid, const char *state) {
    gone++;
    topics::discovery_topic(component, uid, topic, sizeof topic);
    publish(topic, "", true);
    if (state) publish(state, "", true);
  });
  if (!gone) return;
  if (g_client.connected()) {
    logline("mqtt", "%u entities left the network: removed from Home Assistant", gone);
  } else {
    logerror("mqtt", "%u entities left the network; MQTT is down, so they stay in Home Assistant", gone);
  }
}

const char *state() { return g_state; }

int64_t publish_age_s() { return g_published ? static_cast<int64_t>((millis() - g_last_publish) / 1000) : -1; }

uint32_t reconnects() { return g_connections > 1 ? g_connections - 1 : 0; }

}  // namespace casambi::ha_mqtt

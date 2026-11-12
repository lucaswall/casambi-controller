#include "web.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_timer.h>

#include <cstdlib>
#include <cstring>

#include "command_queue.h"
#include "http_origin.h"
#include "log.h"
#include "log_buffer.h"
#include "mesh.h"
#include "ha_mqtt.h"
#include "net.h"
#include "page.h"

namespace casambi::web {
namespace {

WebServer server(80);
const char *g_hostname = "";
const char *g_build = "";
const Network *g_network = nullptr;
Hooks g_hooks{};
bool g_started = false;

const char *kCollected[] = {"Origin"};

const char *kind_name(LightKind k) {
  switch (k) {
    case LightKind::OnOff: return "switch";
    case LightKind::Dimmer: return "dimmer";
    case LightKind::Channels: return "channels";
    default: return "none";
  }
}

void send_log(bool errors) {
  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/plain; charset=utf-8", "");
  char line[LOG_LINE_LEN + 32];
  const uint8_t n = log_count(errors);
  for (uint8_t i = 0; i < n && log_render(errors, i, line, sizeof line); i++) {
    server.sendContent(line);
    server.sendContent("\n");
  }
  server.sendContent("");
}

// A number, or null when there is none yet: the page shows a dash rather than a zero.
void number_or_null(JsonVariant v, bool has, long long value) {
  if (has) {
    v.set(value);
  } else {
    v.set(nullptr);
  }
}

const char *unit_name(int id) {
  const int i = id >= 0 ? g_network->unit_index(static_cast<uint8_t>(id)) : -1;
  return i >= 0 ? g_network->units[i].name : nullptr;
}

void send_status() {
  JsonDocument doc;
  const mesh::Stats s = mesh::stats();

  JsonObject link = doc["link"].to<JsonObject>();
  link["phase"] = mesh::phase_name(s.phase);
  link["ready"] = s.phase == mesh::Phase::Ready;
  link["gateway_unit"] = s.gateway_unit;
  link["gateway_name"] = unit_name(s.gateway_unit);
  number_or_null(link["gateway_rssi"], s.gateway_rssi != 0, s.gateway_rssi);
  number_or_null(link["link_rssi"], s.link_rssi != 0, s.link_rssi);
  link["session_s"] = s.session_ms / 1000;
  link["valid_rx_age_s"] = s.valid_rx_age_ms / 1000;
  link["longest_s"] = s.longest_session_ms / 1000;
  link["last_reconnect_ms"] = s.last_reconnect_ms;
  link["attempts"] = s.attempts;
  link["sessions"] = s.sessions;
  link["drops"] = s.drops;
  link["failures"] = s.failures;
  link["last_failure"] = s.last_failure;
  link["last_disconnect"] = s.last_disconnect;
  link["interval_ms"] = s.interval_us / 1000.0;
  link["supervision_ms"] = s.supervision_ms;
  link["mtu"] = s.mtu;
  link["packets_in"] = s.packets_in;
  link["packets_out"] = s.packets_out;
  link["bad_packets"] = s.bad_packets;
  link["switch_packets"] = s.switch_packets;
  link["param_requests"] = s.param_requests;
  if (s.param_requests) {
    JsonObject r = link["param_request"].to<JsonObject>();
    r["interval_min_ms"] = s.last_request.interval_min * 1.25;
    r["interval_max_ms"] = s.last_request.interval_max * 1.25;
    r["latency"] = s.last_request.latency;
    r["timeout_ms"] = s.last_request.timeout * 10;
  } else {
    link["param_request"] = nullptr;
  }
  link["surveying"] = s.surveying;
  link["pending"] = s.pending;
  link["pending_dropped"] = s.pending_dropped;

  mesh::Advertiser adv[mesh::kMaxAdvertisers];
  const uint8_t nadv = mesh::advertisers(adv, mesh::kMaxAdvertisers);
  JsonArray heard = doc["heard"].to<JsonArray>();
  for (uint8_t i = 0; i < nadv; i++) {
    JsonObject a = heard.add<JsonObject>();
    a["address"] = adv[i].address;
    a["rssi"] = adv[i].rssi;
    a["network"] = adv[i].network;
    a["connectable"] = adv[i].connectable;
    a["unit"] = adv[i].unit;
    a["name"] = unit_name(adv[i].unit);
    a["age_s"] = adv[i].age_ms / 1000;
  }

  JsonObject net = doc["network"].to<JsonObject>();
  net["name"] = g_network->name;
  net["revision"] = g_network->revision;
  net["protocol"] = g_network->protocol;
  net["units"] = g_network->nunits;
  net["cloud"] = g_hooks.cloud_status();
  const int64_t age = g_hooks.cloud_age_s();
  number_or_null(net["cloud_age_s"], age >= 0, age);

  JsonArray lights = doc["lights"].to<JsonArray>();
  {
    mesh::ModelLock hold;
    for (uint8_t i = 0; i < g_network->nunits; i++) {
      const Unit &u = g_network->units[i];
      const FixtureType *t = g_network->type_of(u);
      const LightKind kind = t ? light_kind(*t) : LightKind::None;
      const int channels = kind == LightKind::Channels ? count_controls(*t, ControlType::Dimmer) : 0;
      for (int ch = channels ? 0 : -1; ch < channels; ch++) {
        JsonObject l = lights.add<JsonObject>();
        l["id"] = u.device_id;
        l["channel"] = ch;
        l["name"] = u.name;
        l["model"] = t ? t->model : "unknown type";
        l["kind"] = kind_name(kind);
        l["reported"] = u.reported;
        l["online"] = u.online;
        if (!t || kind == LightKind::None) continue;
        if (ch >= 0) {
          const Control *c = nth_control(*t, ControlType::Dimmer, static_cast<uint8_t>(ch));
          const uint32_t v = get_bits(u.raw, t->state_len, c->offset, c->length);
          l["on"] = v != 0;
          l["brightness"] = to_brightness(v, c->length);
        } else {
          l["on"] = unit_is_on(u, *t);
          if (kind == LightKind::Dimmer) {
            const Control *c = nth_control(*t, ControlType::Dimmer, 0);
            l["brightness"] = to_brightness(get_bits(u.raw, t->state_len, c->offset, c->length), c->length);
          }
        }
      }
    }
  }
  JsonArray scenes = doc["scenes"].to<JsonArray>();
  for (uint8_t i = 0; i < g_network->nscenes; i++) {
    JsonObject sc = scenes.add<JsonObject>();
    sc["id"] = g_network->scenes[i].id;
    sc["name"] = g_network->scenes[i].name;
  }

  JsonObject dev = doc["device"].to<JsonObject>();
  dev["build"] = g_build;
  dev["uptime_s"] = static_cast<uint32_t>(esp_timer_get_time() / 1000000);  // millis() wraps at 49.7 days
  dev["reset"] = g_hooks.reset_reason();
  dev["heap"] = ESP.getFreeHeap();
  dev["heap_min"] = ESP.getMinFreeHeap();
  dev["heap_max_block"] = ESP.getMaxAllocHeap();  // a TLS session needs one large block
  dev["stack_loop_free"] = uxTaskGetStackHighWaterMark(nullptr);  // this handler runs on the loop task
  dev["stack_mesh_free"] = mesh::stack_free();
  dev["errors"] = errors_logged();
  dev["wifi"] = net::connected();
  dev["ip"] = net::ip();
  dev["wifi_rssi"] = net::rssi();
  dev["mqtt"] = ha_mqtt::state();
  const int64_t pub = ha_mqtt::publish_age_s();
  number_or_null(dev["mqtt_publish_age_s"], pub >= 0, pub);
  dev["mqtt_reconnects"] = ha_mqtt::reconnects();

  String body;
  serializeJson(doc, body);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", body);
}

// Every endpoint that changes something: the Host must be a name this device answers to, and a
// browser's Origin, when it sends one, must be that same host. See include/http_origin.h.
bool same_origin() {
  const String host = server.hostHeader();
  if (!http::hostIsOurs(host.c_str(), g_hostname, net::ip())) {
    server.send(403, "text/plain", "request refused: unrecognised Host\n");
    logerror("web", "refused Host '%s'", host.c_str());
    return false;
  }
  if (!server.hasHeader("Origin") || http::originMatchesHost(server.header("Origin").c_str(), host.c_str())) {
    return true;
  }
  server.send(403, "text/plain", "cross-origin request refused\n");
  logerror("web", "cross-origin POST refused");
  return false;
}

bool arg_int(const char *name, long lo, long hi, long &out) {
  if (!server.hasArg(name)) return false;
  const String v = server.arg(name);
  char *end = nullptr;
  out = strtol(v.c_str(), &end, 10);
  return v.length() > 0 && *end == '\0' && out >= lo && out <= hi;
}

void reply(int code, const char *text) {
  server.sendHeader("Cache-Control", "no-store");
  server.send(code, "text/plain; charset=utf-8", text);
}

void light() {
  if (!same_origin()) return;
  long id = 0, ch = -1, brightness = -1;
  if (!arg_int("id", 0, 255, id) || (server.hasArg("ch") && !arg_int("ch", -1, 7, ch)) ||
      (server.hasArg("brightness") && !arg_int("brightness", 0, 255, brightness))) {
    reply(400, "id 0-255, ch -1..7 and brightness 0-255, please\n");
    return;
  }
  const String state = server.arg("state");
  if (state != "on" && state != "off") {
    reply(400, "state must be on or off\n");
    return;
  }
  Command c{};
  c.kind = Command::Kind::Light;
  c.id = static_cast<uint8_t>(id);
  c.channel = static_cast<int8_t>(ch);
  c.light = {state == "on", static_cast<int16_t>(brightness)};
  c.at_ms = millis();
  mesh::submit(c);
  reply(202, mesh::ready() ? "sent\n" : "the link is down; it goes out when the link is back\n");
}

void scene() {
  if (!same_origin()) return;
  long id = 0;
  if (!arg_int("id", 0, 255, id)) {
    reply(400, "id 0-255, please\n");
    return;
  }
  Command c{};
  c.kind = Command::Kind::Scene;
  c.id = static_cast<uint8_t>(id);
  c.channel = -1;
  c.at_ms = millis();
  mesh::submit(c);
  reply(202, mesh::ready() ? "sent\n" : "the link is down; it goes out when the link is back\n");
}

void start() {
  server.collectHeaders(kCollected, sizeof kCollected / sizeof kCollected[0]);
  server.on("/", HTTP_GET, [] {
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "text/html; charset=utf-8", PAGE_HTML);
  });
  server.on("/api/status", HTTP_GET, send_status);
  server.on("/log", HTTP_GET, [] { send_log(false); });
  server.on("/errors", HTTP_GET, [] { send_log(true); });
  server.on("/api/light", HTTP_POST, light);
  server.on("/api/scene", HTTP_POST, scene);
  server.on("/api/reconnect", HTTP_POST, [] {
    if (!same_origin()) return;
    logline("web", "reconnect asked for");
    mesh::reconnect();
    reply(202, "reconnecting\n");
  });
  server.on("/api/survey", HTTP_POST, [] {
    if (!same_origin()) return;
    mesh::survey();
    reply(202, mesh::ready() ? "listening beside the session\n" : "listening on the next attempt\n");
  });
  server.on("/api/refresh", HTTP_POST, [] {
    if (!same_origin()) return;
    logline("web", "network refresh asked for");
    g_hooks.refresh_network();
    reply(202, "fetching the network from the cloud\n");
  });
  server.onNotFound([] { server.send(404, "text/plain", "not found\n"); });
  server.begin();
  MDNS.addService("http", "tcp", 80);
  g_started = true;
  logline("web", "http://%s.local/", g_hostname);
}

}  // namespace

void begin(const char *hostname, const char *build, const Network *network, Hooks hooks) {
  g_hostname = hostname;
  g_build = build;
  g_network = network;
  g_hooks = hooks;
}

void loop() {
  if (!g_started) {
    if (net::connected()) start();
    return;
  }
  server.handleClient();
}

}  // namespace casambi::web

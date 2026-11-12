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
#include "connect_policy.h"
#include "http_origin.h"
#include "log.h"
#include "log_buffer.h"
#include "mesh.h"
#include "ha_mqtt.h"
#include "net.h"
#include "page.h"
#include "timing.h"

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

const char *control_name(ControlType t) {
  switch (t) {
    case ControlType::Dimmer: return "dimmer";
    case ControlType::OnOff: return "onoff";
    case ControlType::Battery: return "battery";
    case ControlType::Overheat: return "overheat";
    default: return "other";
  }
}

constexpr size_t kChunkHead = 6;      // "%04x\r\n": leading zeros keep it one width
constexpr size_t kChunkBody = 1400;   // about one TCP segment

// One write per chunk, framed in place. A short write closes the client: one that stopped reading
// then costs one write's timeout, not one per line.
bool write_chunk(NetworkClient &client, char *chunk, size_t body, bool framed) {
  const char *start = chunk + kChunkHead;
  size_t len = body;
  if (framed) {
    char head[kChunkHead + 1];
    snprintf(head, sizeof head, "%04x\r\n", static_cast<unsigned>(body));
    memcpy(chunk, head, kChunkHead);
    memcpy(chunk + kChunkHead + body, "\r\n", 2);
    start = chunk;
    len = body + kChunkHead + 2;
  }
  if (client.write(start, len) == len) return true;
  client.stop();
  return false;
}

// A segment's worth of lines at a time rather than three writes per line: the radio is shared
// with the mesh link. WebServer ends the chunked body itself once the handler returns.
void send_log(bool errors) {
  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/plain; charset=utf-8", "");
  const bool framed = server.version() != "HTTP/1.0";  // WebServer chunks only from HTTP/1.1 on
  char chunk[kChunkHead + kChunkBody + 2], line[LOG_LINE_LEN + 32];
  size_t used = 0;
  const uint8_t n = log_count(errors);
  for (uint8_t i = 0;; i++) {
    const bool more = i < n && log_render(errors, i, line, sizeof line);
    const size_t len = more ? strlen(line) + 1 : 0;
    if (used > 0 && (!more || used + len > kChunkBody)) {
      if (!write_chunk(server.client(), chunk, used, framed)) return;
      used = 0;
    }
    if (!more) return;
    memcpy(chunk + kChunkHead + used, line, len - 1);
    chunk[kChunkHead + used + len - 1] = '\n';
    used += len;
  }
}

// Grown 31 bytes at a time, the String reallocates some two hundred times and truncates the
// JSON when one fails; one allocation up front either fits or says so. A document that ran out of
// memory while being built would serialise with entries missing.
void send_json(const JsonDocument &doc) {
  String body;
  if (doc.overflowed() || !body.reserve(measureJson(doc) + 1)) {
    server.send(503, "text/plain; charset=utf-8", "low memory\n");
    return;
  }
  serializeJson(doc, body);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", body);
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
  link["via"] = s.via_unit == kNoUnit ? nullptr : s.via_address;
  link["via_unit"] = s.via_unit;
  link["via_name"] = unit_name(s.via_unit);
  link["via_reason"] = s.via_unit == kNoUnit ? nullptr : s.via_reason;
  number_or_null(link["via_advert_rssi"], s.via_advert_rssi != 0, s.via_advert_rssi);
  link["node_failures"] = s.node_failures;
  if (s.auth_bytes >= 0) {
    JsonObject auth = link["auth"].to<JsonObject>();
    number_or_null(auth["code"], s.auth_code >= 0, s.auth_code);
    auth["bytes"] = s.auth_bytes;
    number_or_null(auth["role"], s.auth_role >= 0, s.auth_role);
  } else {
    link["auth"] = nullptr;
  }
  if (s.node_bytes) {
    JsonObject node = link["node"].to<JsonObject>();
    node["version"] = s.node_version;
    node["mtu"] = s.node_mtu;
    node["flags"] = s.node_flags;
    node["bytes"] = s.node_bytes;
  } else {
    link["node"] = nullptr;
  }
  link["kex_form"] = s.kex_form == KexForm::App ? "app" : "casambi-bt";
  link["kex_locked"] = s.kex_locked;
  if (s.burst_units >= 0) {
    JsonObject b = link["burst"].to<JsonObject>();
    number_or_null(b["first_ms"], s.burst_first_ms >= 0, s.burst_first_ms);
    b["units"] = s.burst_units;
    b["online"] = s.burst_online;
    b["ms"] = s.burst_ms;
  } else {
    link["burst"] = nullptr;
  }
  number_or_null(link["gateway_rssi"], s.gateway_rssi != 0, s.gateway_rssi);
  number_or_null(link["link_rssi"], s.link_rssi != 0, s.link_rssi);
  number_or_null(link["settled_rssi"], s.settled_rssi != 0, s.settled_rssi);
  link["rolls"] = s.rolls;
  link["session_s"] = s.session_ms / 1000;
  link["valid_rx_age_s"] = s.valid_rx_age_ms / 1000;
  link["longest_gap_ms"] = s.longest_gap_ms;
  link["longest_s"] = s.longest_session_ms / 1000;
  link["last_reconnect_ms"] = s.last_reconnect_ms;
  link["attempts"] = s.attempts;
  link["sessions"] = s.sessions;
  link["drops"] = s.drops;
  link["drops_timeout"] = s.drops_timeout;
  link["drops_closed"] = s.drops_closed;
  link["drops_desync"] = s.drops_desync;
  link["drops_other"] = s.drops_other;
  link["failures"] = s.failures;
  link["last_failure"] = s.last_failure;
  link["last_disconnect"] = s.last_disconnect;
  link["interval_ms"] = s.interval_us / 1000.0;
  link["supervision_ms"] = s.supervision_ms;
  link["mtu"] = s.mtu;
  link["packets_in"] = s.packets_in;
  link["packets_out"] = s.packets_out;
  link["bad_packets"] = s.bad_packets;
  link["last_write_ms"] = s.last_write_ms;
  link["max_write_ms"] = s.max_write_ms;
  link["switch_packets"] = s.switch_packets;
  link["switch_frames"] = s.switch_frames;
  link["switch_copies"] = s.switch_copies;
  link["client_frames"] = s.client_frames;
  if (s.config_bytes >= 0) {
    JsonObject cfg = link["config"].to<JsonObject>();
    cfg["bytes"] = s.config_bytes;
    number_or_null(cfg["head"], s.config_bytes >= 2, s.config_head);
  } else {
    link["config"] = nullptr;
  }
  JsonObject confirm = link["confirm"].to<JsonObject>();
  confirm["confirmed"] = s.confirm.confirmed;
  confirm["unconfirmed"] = s.confirm.unconfirmed;
  confirm["noop_reported"] = s.confirm.noop_reported;
  confirm["noop_silent"] = s.confirm.noop_silent;
  confirm["confirm_dropped"] = s.confirm.dropped;
  confirm["last_latency_ms"] = s.confirm.last_latency_ms;
  confirm["max_latency_ms"] = s.confirm.max_latency_ms;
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
    a["len"] = adv[i].len;
    a["protocol"] = adv[i].protocol;
    a["candidate"] = adv[i].candidate;
    number_or_null(a["cooling_s"], adv[i].cooling_ms != 0, (adv[i].cooling_ms + 999) / 1000);
    a["distrusted"] = adv[i].distrusted;
    a["age_s"] = adv[i].age_ms / 1000;
  }

  JsonObject net = doc["network"].to<JsonObject>();
  net["id_is_address"] = s.id_is_address;
  net["name"] = g_network->name;
  net["revision"] = g_network->revision;
  net["protocol"] = g_network->protocol;
  net["units"] = g_network->nunits;
  net["groups"] = g_network->ngroups;
  net["groups_skipped"] = g_network->groups_skipped;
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
        l["unconfirmed"] = u.unconfirmed;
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
  // All lights first, then each group, as Home Assistant reads them.
  JsonArray groups = doc["groups"].to<JsonArray>();
  {
    mesh::ModelLock hold;
    for (int g = -1; g < g_network->ngroups; g++) {
      const GroupLight l = group_light(*g_network, g_network->members(g));
      JsonObject o = groups.add<JsonObject>();
      if (g < 0) {
        o["id"] = "all";
        o["name"] = "All lights";
      } else {
        o["id"] = g_network->groups[g].id;
        o["name"] = g_network->groups[g].name;
      }
      o["lights"] = l.lights;
      o["lights_on"] = l.on;
      o["dims"] = l.dims;
      o["reported"] = l.reported;
      o["online"] = l.online;
      o["on"] = l.on > 0;
      if (l.dims && l.on) o["brightness"] = l.brightness;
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
  number_or_null(dev["wifi_channel"], net::connected(), WiFi.channel());
  if (net::connected()) {
    dev["bssid"] = WiFi.BSSIDstr();
  } else {
    dev["bssid"] = nullptr;
  }
  dev["mqtt"] = ha_mqtt::state();
  const int64_t pub = ha_mqtt::publish_age_s();
  number_or_null(dev["mqtt_publish_age_s"], pub >= 0, pub);
  dev["mqtt_reconnects"] = ha_mqtt::reconnects();

  send_json(doc);
}

// One entry per unit, lights or not, for the page's raw table while it is open: the live states,
// names and public fixture layouts, never the network document.
void send_units() {
  JsonDocument doc;
  JsonArray units = doc["units"].to<JsonArray>();
  {
    mesh::ModelLock hold;
    const uint32_t now = millis();
    for (uint8_t i = 0; i < g_network->nunits; i++) {
      const Unit &u = g_network->units[i];
      const FixtureType *t = g_network->type_of(u);
      JsonObject o = units.add<JsonObject>();
      o["id"] = u.device_id;
      o["name"] = u.name;
      o["model"] = t ? t->model : nullptr;
      char layout[kMaxControls * 20] = "";
      size_t used = 0;
      for (uint8_t c = 0; t && c < t->controls && used < sizeof layout; c++) {
        const Control &ctl = t->control[c];
        used += snprintf(layout + used, sizeof layout - used, "%s%s@%u/%u", used ? " " : "", control_name(ctl.type),
                         ctl.offset, ctl.length);
      }
      o["controls"] = layout;
      o["reported"] = u.heard;
      number_or_null(o["report_age_s"], u.heard, (now - u.reported_at) / 1000);
      o["online"] = u.online;
      number_or_null(o["flags"], u.heard, u.flags);
      number_or_null(o["priority"], u.heard, u.priority);
      number_or_null(o["con"], u.heard && u.con >= 0, u.con);
      number_or_null(o["sid"], u.heard && u.sid >= 0, u.sid);
      number_or_null(o["extra"], u.heard && (u.flags & 0x10), u.extra);
      char state[2 * kMaxState + 1] = "";
      const uint8_t len = t ? t->state_len : kMaxState;
      for (uint8_t b = 0; b < len; b++) snprintf(state + 2 * b, 3, "%02x", u.raw[b]);
      if (u.heard) {
        o["state"] = state;
      } else {
        o["state"] = nullptr;
      }
      const int battery = t ? battery_raw(u, *t) : -1;
      const int percent = battery >= 0 ? battery_percent(static_cast<uint32_t>(battery)) : -1;
      number_or_null(o["battery_raw"], battery >= 0, battery);
      number_or_null(o["battery"], percent >= 0, percent);
      const int overheat = t ? overheat_raw(u, *t) : -1;
      number_or_null(o["overheat"], overheat >= 0, overheat);
      o["unconfirmed"] = u.unconfirmed;
    }
  }
  send_json(doc);
}

// A scanner or a stale bookmark repeats itself every few seconds, and none of it is a fault of
// this device: a line a minute in the log, never the fault ring.
void note_refusal(const char *what) {
  static bool noted = false;
  static uint32_t at = 0;
  if (noted && !elapsed(millis(), at, 60000)) return;
  noted = true;
  at = millis();
  logline("web", "refused %s, Host '%s'", what, server.hostHeader().c_str());
}

// Every request: the Host must be a name this device answers to, or a DNS-rebinding page reads
// the names, the addresses and the log as its own. See include/http_origin.h.
bool host_is_ours(WebServer &s, Middleware::Callback next) {
  if (http::hostIsOurs(s.hostHeader().c_str(), g_hostname, net::ip())) return next();
  char text[96];
  snprintf(text, sizeof text, "open http://%s.local/ or the board's IP address\n", g_hostname);
  s.send(403, "text/plain; charset=utf-8", text);
  note_refusal("a request");
  return true;
}

// Every endpoint that changes something: a browser's Origin, when it sends one, must be the Host
// the middleware has already checked.
bool same_origin() {
  if (!server.hasHeader("Origin") ||
      http::originMatchesHost(server.header("Origin").c_str(), server.hostHeader().c_str())) {
    return true;
  }
  server.send(403, "text/plain; charset=utf-8", "cross-origin request refused\n");
  note_refusal("a cross-origin POST");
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

// 200 only while the link is up: a held command expires if the link is not back in time.
void queued(bool taken) {
  if (!taken) {
    reply(503, "not sent: the controller could not take it; the reason is under Errors\n");
  } else if (mesh::ready()) {
    reply(200, "sent\n");
  } else if (mesh::settling()) {
    char text[80];
    snprintf(text, sizeof text, "the link is back; held until the units have reported, %u s at most\n",
             static_cast<unsigned>(kSettleMaxMs / 1000));
    reply(202, text);
  } else {
    char text[80];
    snprintf(text, sizeof text, "the link is down; held for %u s and sent if it is back by then\n",
             static_cast<unsigned>(kPendingMaxAgeMs / 1000));
    reply(202, text);
  }
}

// Checked here so the reply can say so: the mesh would discard it after the page had said sent.
bool takes_light(uint8_t id, int channel) {
  mesh::ModelLock hold;
  return is_light(*g_network, id, channel);
}

bool is_scene(uint8_t id) {
  mesh::ModelLock hold;
  return g_network->scene_index(id) >= 0;
}

bool has_group(uint8_t id) {
  mesh::ModelLock hold;
  return g_network->group_index(id) >= 0;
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
  if (!takes_light(static_cast<uint8_t>(id), static_cast<int>(ch))) {
    reply(404, "that unit is not a light\n");
    return;
  }
  Command c{};
  c.kind = Command::Kind::Light;
  c.id = static_cast<uint8_t>(id);
  c.channel = static_cast<int8_t>(ch);
  c.light = {state == "on", static_cast<int16_t>(brightness)};
  c.at_ms = millis();
  queued(mesh::submit(c));
}

// A Casambi group by its id, or "all": one operation on the mesh.
void group() {
  if (!same_origin()) return;
  const bool all = server.arg("id") == "all";
  long id = 0, brightness = -1;
  if ((!all && !arg_int("id", 1, 255, id)) ||
      (server.hasArg("brightness") && !arg_int("brightness", 0, 255, brightness))) {
    reply(400, "id 1-255 or all, and brightness 0-255, please\n");
    return;
  }
  const String state = server.arg("state");
  if (state != "on" && state != "off") {
    reply(400, "state must be on or off\n");
    return;
  }
  if (!all && !has_group(static_cast<uint8_t>(id))) {
    reply(404, "no such group\n");
    return;
  }
  Command c{};
  c.kind = all ? Command::Kind::All : Command::Kind::Group;
  c.id = static_cast<uint8_t>(id);
  c.channel = -1;
  c.light = {state == "on", static_cast<int16_t>(brightness)};
  c.at_ms = millis();
  queued(mesh::submit(c));
}

void scene() {
  if (!same_origin()) return;
  long id = 0;
  if (!arg_int("id", 0, 255, id)) {
    reply(400, "id 0-255, please\n");
    return;
  }
  if (!is_scene(static_cast<uint8_t>(id))) {
    reply(404, "no such scene\n");
    return;
  }
  Command c{};
  c.kind = Command::Kind::Scene;
  c.id = static_cast<uint8_t>(id);
  c.channel = -1;
  c.at_ms = millis();
  queued(mesh::submit(c));
}

void connect_through() {
  if (!same_origin()) return;
  long unit = -1;
  if (server.arg("via") != "network" && !arg_int("via", 0, 255, unit)) {
    reply(400, "via 0-255 or network, please\n");
    return;
  }
  char what[24] = "the network address", text[80];
  if (unit >= 0) snprintf(what, sizeof what, "unit %ld", unit);
  if (!mesh::connect_via(static_cast<int16_t>(unit))) {
    snprintf(text, sizeof text, "%s %s\n", what, unit < 0 ? "has not been heard" : "is not heard as a node of this network");
    reply(404, text);
    return;
  }
  logline("web", "connecting via %s asked for", what);
  snprintf(text, sizeof text, "connecting via %s\n", what);
  reply(202, text);
}

void start() {
  server.collectHeaders(kCollected, sizeof kCollected / sizeof kCollected[0]);
  server.addMiddleware(host_is_ours);
  server.on("/", HTTP_GET, [] {
    server.sendHeader("Cache-Control", "no-store");
    server.sendHeader("X-Frame-Options", "DENY");  // no other page can frame the controls
    server.send_P(200, "text/html; charset=utf-8", PAGE_HTML, sizeof PAGE_HTML - 1);
  });
  server.on("/api/status", HTTP_GET, send_status);
  server.on("/api/units", HTTP_GET, send_units);
  server.on("/log", HTTP_GET, [] { send_log(false); });
  server.on("/errors", HTTP_GET, [] { send_log(true); });
  server.on("/api/light", HTTP_POST, light);
  server.on("/api/group", HTTP_POST, group);
  server.on("/api/scene", HTTP_POST, scene);
  server.on("/api/reconnect", HTTP_POST, [] {
    if (!same_origin()) return;
    logline("web", "reconnect asked for");
    mesh::reconnect();
    reply(202, "reconnecting\n");
  });
  server.on("/api/connect", HTTP_POST, connect_through);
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

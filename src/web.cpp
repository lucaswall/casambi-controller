#include "web.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_app_desc.h>
#include <esp_core_dump.h>
#include <esp_heap_caps.h>
#include <esp_idf_version.h>
#include <esp_ota_ops.h>
#include <esp_timer.h>
#include <sys/time.h>

#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <new>

#include "api_routes.h"
#include "command_journal.h"
#include "command_queue.h"
#include "confirm.h"
#include "connect_policy.h"
#include "ha_mqtt.h"
#include "http_origin.h"
#include "log.h"
#include "log_buffer.h"
#include "mesh.h"
#include "net.h"
#include "openapi.h"
#include "page.h"
#include "restart.h"
#include "store.h"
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

const char *command_kind(Command::Kind k) {
  switch (k) {
    case Command::Kind::Light: return "light";
    case Command::Kind::Scene: return "scene";
    case Command::Kind::Group: return "group";
    case Command::Kind::All: return "all";
  }
  return "?";
}

const char *source_name(Command::Source s) {
  switch (s) {
    case Command::Source::Web: return "web";
    case Command::Source::Mqtt: return "mqtt";
    case Command::Source::Fallback: return "fallback";
  }
  return "?";
}

constexpr size_t kChunkHead = 6;      // "%04x\r\n": leading zeros keep it one width
constexpr size_t kChunkBody = 1400;   // about one TCP segment
constexpr uint32_t kStreamMs = 30000;  // a whole reply, however slowly the client reads

// A response body streamed a segment at a time, as chunks from HTTP/1.1 on: nothing is built whole,
// so no reply needs one large free block, which TLS also wants. NetworkClient::write gives up after
// ten EAGAINs in a row, which lwIP returns at once while it has no buffer to queue into (a low heap
// beside Bluetooth): the rest of a short write is sent again after a pause, until the reply's
// deadline. A client that dropped or stopped reading ends the reply. WebServer ends the chunked body
// itself once the handler returns. One at a time, on the loop task: the buffer is static rather
// than on the loop's 8 KB stack.
class Chunked : public Print {
 public:
  explicit Chunked(const char *type) : framed_(server.version() != "HTTP/1.0"), started_(millis()) {
    server.sendHeader("Cache-Control", "no-store");
    server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    server.send(200, type, "");
  }
  ~Chunked() override { push(); }
  Chunked(const Chunked &) = delete;
  Chunked &operator=(const Chunked &) = delete;

  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t *data, size_t len) override {
    if (dead_) return 0;
    size_t done = 0;
    while (done < len) {
      const size_t n = len - done < kChunkBody - used_ ? len - done : kChunkBody - used_;
      memcpy(buf_ + kChunkHead + used_, data + done, n);
      used_ += n;
      done += n;
      if (used_ == kChunkBody && !push()) return done;
    }
    return len;
  }

 private:
  bool push() {
    if (dead_ || used_ == 0) return !dead_;
    const char *start = buf_ + kChunkHead;
    size_t len = used_;
    if (framed_) {
      char head[kChunkHead + 1];
      snprintf(head, sizeof head, "%04x\r\n", static_cast<unsigned>(used_ & 0xFFFF));  // used_ <= kChunkBody
      memcpy(buf_, head, kChunkHead);
      memcpy(buf_ + kChunkHead + used_, "\r\n", 2);
      start = buf_;
      len = used_ + kChunkHead + 2;
    }
    used_ = 0;
    NetworkClient client = server.client();
    // A client draining a trickle would hold the loop task, and with it MQTT and the watchdog.
    size_t sent = 0;
    while (!elapsed(millis(), started_, kStreamMs) && client.connected()) {
      sent += client.write(start + sent, len - sent);
      if (sent == len) return true;
      delay(kRetryMs);
    }
    client.stop();
    dead_ = true;
    return false;
  }

  static constexpr uint32_t kRetryMs = 20;

  static char buf_[kChunkHead + kChunkBody + 2];
  size_t used_ = 0;
  bool framed_;
  uint32_t started_;
  bool dead_ = false;
};

char Chunked::buf_[kChunkHead + kChunkBody + 2];

LogLine g_line;  // 270 bytes: off the loop task's stack

void send_log(bool errors) {
  Chunked out("text/plain; charset=utf-8");
  char text[LOG_LINE_LEN + 32];
  for (uint32_t seq = 0; log_after(errors, seq, g_line); seq = g_line.seq) {
    const unsigned h = g_line.seconds / 3600, m = (g_line.seconds / 60) % 60, s = g_line.seconds % 60;
    if (g_line.repeats > 1) {
      snprintf(text, sizeof text, "[%02u:%02u:%02u] %s (x%u)\n", h, m, s, g_line.text, g_line.repeats);
    } else {
      snprintf(text, sizeof text, "[%02u:%02u:%02u] %s\n", h, m, s, g_line.text);
    }
    out.print(text);
  }
}

// {"boot":..,"restarted":..,"lines":[{seq,uptime_s,repeats,text}],"gap":..,"next":N}: a caller
// passes next as since= on its following call, with boot=. restarted: the board has rebooted since
// (boot= differs, or since= is past every line), and the lines start over from the oldest held.
// gap: lines after since= left the ring before they were read, judged after reading. A line that
// would not fit in memory ends the reply before it, and next stays below it.
void write_log(Print &out, bool errors, uint32_t since, bool other_boot) {
  const uint32_t last = log_last_seq(errors);
  const bool restarted = other_boot || since > last;
  if (restarted) since = 0;
  out.print(R"({"boot":)");
  out.print(restart::boot_id());
  out.print(R"(,"restarted":)");
  out.print(restarted ? "true" : "false");
  out.print(R"(,"lines":[)");
  uint32_t next = since;
  bool first = true, cut = false;
  for (uint32_t seq = since; log_after(errors, seq, g_line); seq = g_line.seq) {
    JsonDocument d;
    d["seq"] = g_line.seq;
    d["uptime_s"] = g_line.seconds;
    d["repeats"] = g_line.repeats;
    d["text"] = static_cast<const char *>(g_line.text);
    if (d.overflowed()) {
      cut = true;
      break;
    }
    if (!first) out.print(',');
    first = false;
    serializeJson(d, out);
    next = g_line.seq;
  }
  if (!cut && last > next) next = last;
  out.print(R"(],"gap":)");
  out.print(since < log_evicted_seq(errors) ? "true" : "false");
  out.print(R"(,"next":)");
  out.print(next);
  out.print('}');
}

// A document that ran out of memory while being built would serialise with entries missing.
void send_json(const JsonDocument &doc) {
  if (doc.overflowed()) {
    server.send(503, "text/plain; charset=utf-8", "low memory\n");
    return;
  }
  Chunked out("application/json");
  serializeJson(doc, out);
}

// A number, or null when there is none yet: the page shows a dash rather than a zero. Takes the
// member proxy itself: converted to a JsonVariant first, a member that does not exist yet stays
// unbound and the assignment is dropped, so the key was missing from every reply.
template <typename Slot>
void number_or_null(Slot slot, bool has, long long value) {
  if (has) {
    slot = value;
  } else {
    slot = nullptr;
  }
}

template <typename Slot>
void hex_or_null(Slot slot, bool has, uint32_t value) {
  if (!has) {
    slot = nullptr;
    return;
  }
  char text[12];
  snprintf(text, sizeof text, "0x%08x", static_cast<unsigned>(value));
  slot = text;
}

const char *unit_name(int id) {
  const int i = id >= 0 ? g_network->unit_index(static_cast<uint8_t>(id)) : -1;
  return i >= 0 ? g_network->units[i].name : nullptr;
}

// The copies are static: off the loop task's stack (the advertisers alone are 1.3 KB), and not
// const, because ArduinoJson 7 stores a const char array by pointer and serialises it after this
// returns.
// The copies are static: off the loop task's stack (the advertisers alone are 1.3 KB), and not
// const, because ArduinoJson 7 stores a const char array by pointer and serialises it after this
// returns. One part a call, under its own key: the stats are read with the first.
enum class Part : uint8_t { Link, Heard, Answerers, Network, Lights, Groups, Scenes, Device };

struct StatusPart {
  Part part;
  const char *name;
};
constexpr StatusPart kStatusParts[] = {{Part::Link, "link"},       {Part::Heard, "heard"},   {Part::Answerers, "answerers"},
                                       {Part::Network, "network"}, {Part::Lights, "lights"}, {Part::Groups, "groups"},
                                       {Part::Scenes, "scenes"},   {Part::Device, "device"}};

__attribute__((noinline)) void build_status(JsonDocument &doc, Part part) {
  static mesh::Stats s;
  if (part == Part::Link) s = mesh::stats();

  if (part == Part::Link) {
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
      const char *access = access_name(s.auth_role);
      if (access) {
        auth["access"] = access;
      } else {
        auth["access"] = nullptr;
      }
      if (s.auth_proof < 0) {
        auth["gateway_proof"] = nullptr;
      } else {
        auth["gateway_proof"] = s.auth_proof ? "matched" : "mismatched";
      }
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
    link["active_survey"] = s.active_survey;
    {
      const mesh::Radio rd = mesh::radio();
      const mesh::TxPower tx = mesh::tx_power();
      JsonObject o = link["radio"].to<JsonObject>();
      o["bt_sleep"] = rd.bt_sleep;
      o["coex_ble"] = rd.coex_ble;
      o["sessions"] = rd.sessions;
      number_or_null(o["tx_default_dbm"], tx.default_dbm != -128, tx.default_dbm);
      number_or_null(o["tx_adv_dbm"], tx.adv_dbm != -128, tx.adv_dbm);
      number_or_null(o["tx_scan_dbm"], tx.scan_dbm != -128, tx.scan_dbm);
      number_or_null(o["tx_conn0_dbm"], tx.conn0_dbm != -128, tx.conn0_dbm);
      const mesh::Controller c = mesh::controller();
      o["controller_hooked"] = c.hooked;
      o["sca_ppm"] = c.sca_ppm;
      o["chan_assess"] = c.chan_assess;
      o["next_sca_ppm"] = c.next_sca_ppm;
      o["next_chan_assess"] = c.next_chan_assess;
    }
    static mesh::ProbeResult pr;  // static and not const: the address is serialised after this returns
    pr = mesh::probe_result();
    if (pr.id) {
      JsonObject o = link["probe"].to<JsonObject>();
      o["id"] = pr.id;
      o["state"] = pr.done ? "done" : pr.running ? "running" : "waiting";
      o["address"] = pr.address;
      o["type"] = pr.asked.type ? "random" : "public";
      JsonObject a = o["asked"].to<JsonObject>();
      a["interval_min"] = pr.asked.interval_min;
      a["interval_max"] = pr.asked.interval_max;
      a["latency"] = pr.asked.latency;
      a["timeout"] = pr.asked.timeout;
      a["scan_interval"] = pr.asked.scan_interval;
      a["scan_window"] = pr.asked.scan_window;
      a["retries"] = pr.asked.retries;
      a["hold_ms"] = pr.asked.hold_ms;
      a["repeat"] = pr.asked.repeat;
      a["watch"] = pr.asked.watch;
      a["wifi_off"] = pr.asked.wifi_off;
      o["connected"] = pr.connected;
      o["held"] = pr.held;
      hex_or_null(o["error"], pr.done && pr.error != 0, pr.error);
      number_or_null(o["ms"], pr.done, pr.ms);
      number_or_null(o["interval"], pr.connected, pr.interval);
      number_or_null(o["latency"], pr.connected, pr.latency);
      number_or_null(o["timeout"], pr.connected, pr.timeout);
      number_or_null(o["tries"], pr.done && !pr.asked.watch, pr.tries);
      number_or_null(o["links"], pr.done && !pr.asked.watch, pr.links);
      if (pr.done && !pr.asked.watch) {
        o["outcomes"] = pr.outcomes;
      } else {
        o["outcomes"] = nullptr;
      }
      if (pr.asked.watch && pr.done) {
        JsonObject w = o["watch"].to<JsonObject>();
        w["requested"] = pr.requested;
        w["request_ms"] = pr.request_ms;
        number_or_null(w["window_ms"], pr.requested, pr.window_ms);
        static const char *const kStretch[] = {"before", "during", "after"};
        for (int i = 0; i < 3; i++) {
          JsonObject st = w[kStretch[i]].to<JsonObject>();
          st["adverts"] = pr.heard[i];
          st["ms"] = pr.span_ms[i];
          number_or_null(st["first_ms"], pr.first_ms[i] >= 0, pr.first_ms[i]);
        }
      } else {
        o["watch"] = nullptr;
      }
    } else {
      link["probe"] = nullptr;
    }
    number_or_null(link["scan_responses_units"], s.active_survey, s.scan_responses_units);
    number_or_null(link["scan_responses_other"], s.active_survey, s.scan_responses_other);
    link["pending"] = s.pending;
    link["pending_dropped"] = s.pending_dropped;
  }

  if (part == Part::Heard) {
    static mesh::Advertiser adv[mesh::kMaxAdvertisers];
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
      number_or_null(a["scan_responses"], s.active_survey, adv[i].scan_responses);
    }
  }

  if (part == Part::Answerers) {
    static mesh::Answerer ans[mesh::kMaxAnswerers];
    const uint8_t nans = mesh::answerers(ans, mesh::kMaxAnswerers);
    JsonArray answered = doc["answerers"].to<JsonArray>();
    for (uint8_t i = 0; i < nans; i++) {
      JsonObject a = answered.add<JsonObject>();
      a["address"] = ans[i].address;
      a["type"] = ans[i].type ? "random" : "public";
      a["rssi"] = ans[i].rssi;
      a["answers"] = ans[i].answers;
      number_or_null(a["company"], ans[i].company >= 0, ans[i].company);
      if (ans[i].name[0]) a["name"] = ans[i].name;
      else a["name"] = nullptr;
    }
  }

  if (part == Part::Network) {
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
  }

  if (part == Part::Lights) {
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
  }

  if (part == Part::Groups) {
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
  }

  if (part == Part::Scenes) {
    JsonArray scenes = doc["scenes"].to<JsonArray>();
    for (uint8_t i = 0; i < g_network->nscenes; i++) {
      JsonObject sc = scenes.add<JsonObject>();
      sc["id"] = g_network->scenes[i].id;
      sc["name"] = g_network->scenes[i].name;
    }
  }

  if (part == Part::Device) {
    JsonObject dev = doc["device"].to<JsonObject>();
    dev["build"] = g_build;
    dev["uptime_s"] = static_cast<uint32_t>(esp_timer_get_time() / 1000000);  // millis() wraps at 49.7 days
    dev["reset"] = g_hooks.reset_reason();
    dev["restart_cause"] = *restart::cause() ? restart::cause() : nullptr;
    dev["boots"] = restart::boots();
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
    number_or_null(dev["wifi_down_s"], !net::connected(), net::down_ms() / 1000);
    dev["wifi_kicks"] = net::kicks();
    if (net::connected()) {
      dev["bssid"] = WiFi.BSSIDstr();
    } else {
      dev["bssid"] = nullptr;
    }
    dev["mqtt"] = ha_mqtt::state();
    const int64_t pub = ha_mqtt::publish_age_s();
    number_or_null(dev["mqtt_publish_age_s"], pub >= 0, pub);
    dev["mqtt_reconnects"] = ha_mqtt::reconnects();
  }
}

// Built and sent a part at a time: the whole document at once needed more heap than a session
// leaves, and lwIP then had none to send it with. A part that runs out of memory is null and
// named in truncated.
void write_status(Print &out) {
  JsonDocument doc;
  char truncated[80] = "";
  for (const StatusPart &p : kStatusParts) {
    doc.clear();
    build_status(doc, p.part);
    out.print(p.part == Part::Link ? "{\"" : ",\"");
    out.print(p.name);
    out.print("\":");
    if (!doc.overflowed()) {
      serializeJson(doc[p.name], out);
      continue;
    }
    out.print("null");
    const size_t used = strlen(truncated);
    snprintf(truncated + used, sizeof truncated - used, "%s\"%s\"", used ? "," : "", p.name);
  }
  if (*truncated) {
    out.print(R"(,"truncated":[)");
    out.print(truncated);
    out.print(']');
  }
  out.print('}');
}

void send_status() {
  Chunked out("application/json");
  write_status(out);
}

// One entry per unit, lights or not, for the page's raw table while it is open: the live states,
// names and public fixture layouts, never the network document.
__attribute__((noinline)) void build_units(JsonArray units) {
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
    const char *by = u.heard ? priority_name(u.priority) : nullptr;
    if (by) {
      o["priority_name"] = by;
    } else {
      o["priority_name"] = nullptr;
    }
    number_or_null(o["con"], u.heard && u.con >= 0, u.con);
    const char *condition = u.heard ? condition_name(u.con) : nullptr;
    if (condition) {
      o["condition"] = condition;
      o["problem"] = condition_problem(u.con);
    } else {
      o["condition"] = nullptr;
      o["problem"] = nullptr;
    }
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

void send_units() {
  JsonDocument doc;
  build_units(doc["units"].to<JsonArray>());
  send_json(doc);
}

// The network's structure, as an agent needs it to address things: never its keys or its id.
__attribute__((noinline)) void build_network(JsonObject out) {
  out["name"] = g_network->name;
  out["revision"] = g_network->revision;
  out["protocol"] = g_network->protocol;
  JsonArray units = out["units"].to<JsonArray>();
  JsonArray groups = out["groups"].to<JsonArray>();
  JsonArray scenes = out["scenes"].to<JsonArray>();
  mesh::ModelLock hold;
  for (uint8_t i = 0; i < g_network->nunits; i++) {
    const Unit &u = g_network->units[i];
    const FixtureType *t = g_network->type_of(u);
    const LightKind kind = t ? light_kind(*t) : LightKind::None;
    JsonObject o = units.add<JsonObject>();
    o["id"] = u.device_id;
    o["name"] = u.name;
    o["fixture"] = u.type_id;
    o["model"] = t ? t->model : nullptr;
    o["kind"] = kind_name(kind);
    o["channels"] = kind == LightKind::Channels ? count_controls(*t, ControlType::Dimmer) : 0;
    o["state_bytes"] = t ? t->state_len : 0;
    JsonArray controls = o["controls"].to<JsonArray>();
    for (uint8_t c = 0; t && c < t->controls; c++) {
      JsonObject ctl = controls.add<JsonObject>();
      ctl["type"] = control_name(t->control[c].type);
      ctl["offset"] = t->control[c].offset;
      ctl["bits"] = t->control[c].length;
      ctl["readonly"] = t->control[c].readonly;
    }
  }
  for (uint8_t g = 0; g < g_network->ngroups; g++) {
    JsonObject o = groups.add<JsonObject>();
    o["id"] = g_network->groups[g].id;
    o["name"] = g_network->groups[g].name;
    JsonArray members = o["members"].to<JsonArray>();
    const uint64_t bits = g_network->members(g);
    for (uint8_t i = 0; i < g_network->nunits; i++) {
      if (bits >> i & 1) members.add(g_network->units[i].device_id);
    }
  }
  out["groups_skipped"] = g_network->groups_skipped;
  for (uint8_t i = 0; i < g_network->nscenes; i++) {
    JsonObject sc = scenes.add<JsonObject>();
    sc["id"] = g_network->scenes[i].id;
    sc["name"] = g_network->scenes[i].name;
  }
}

void send_network() {
  JsonDocument doc;
  build_network(doc.to<JsonObject>());
  send_json(doc);
}

void command_json(JsonObject o, const JournalEntry &e, uint32_t now) {
  o["ticket"] = e.ticket;
  number_or_null(o["parent"], e.parent != 0, e.parent);
  o["source"] = source_name(e.source);
  o["kind"] = command_kind(e.kind);
  o["id"] = e.id;
  o["channel"] = e.channel;
  if (e.kind == Command::Kind::Scene) {
    o["state"] = nullptr;
  } else {
    o["state"] = e.on ? "on" : "off";
  }
  number_or_null(o["brightness"], e.kind != Command::Kind::Scene && e.brightness >= 0, e.brightness);
  o["outcome"] = outcome_name(e.outcome);
  o["final"] = is_final(e.outcome);
  o["writes"] = e.writes;
  o["failed_writes"] = e.failed_writes;
  o["tracked"] = e.tracked;
  o["reached"] = e.reached;
  o["children"] = e.children;
  o["age_ms"] = now - e.at_ms;
  number_or_null(o["sent_after_ms"], e.sent_ms != 0, static_cast<int32_t>(e.sent_ms - e.at_ms));
  number_or_null(o["done_after_ms"], e.done_ms != 0, static_cast<int32_t>(e.done_ms - e.at_ms));
  number_or_null(o["latency_ms"], e.outcome == Outcome::Confirmed && e.latency_ms, e.latency_ms);
}

// False when there was no memory to copy the journal: an empty list would read as no commands.
bool build_commands(JsonArray out) {
  std::unique_ptr<JournalEntry[]> list(new (std::nothrow) JournalEntry[kJournalEntries]);
  if (!list) return false;
  const uint8_t n = mesh::commands(list.get(), kJournalEntries);
  const uint32_t now = millis();
  for (uint8_t i = 0; i < n; i++) command_json(out.add<JsonObject>(), list[i], now);
  return true;
}

void reply_json(int code, bool ok, const char *state, const char *message, uint32_t ticket = 0);

bool arg_int(const char *name, long lo, long hi, long &out) {
  if (!server.hasArg(name)) return false;
  const String v = server.arg(name);
  char *end = nullptr;
  out = strtol(v.c_str(), &end, 10);
  return v.length() > 0 && *end == '\0' && out >= lo && out <= hi;
}

void send_commands() {
  long ticket = 0;
  JsonDocument doc;
  if (server.hasArg("ticket")) {
    if (!arg_int("ticket", 1, 0x7FFFFFFF, ticket)) {
      reply_json(400, false, nullptr, "ticket must be a positive number");
      return;
    }
    JournalEntry e;
    if (!mesh::command(static_cast<uint32_t>(ticket), e)) {
      reply_json(404, false, nullptr, "no such ticket: never issued, or one of the oldest past the last 32",
                 static_cast<uint32_t>(ticket));
      return;
    }
    command_json(doc.to<JsonObject>(), e, millis());
  } else if (!build_commands(doc["commands"].to<JsonArray>())) {
    server.send(503, "text/plain; charset=utf-8", "low memory\n");
    return;
  }
  send_json(doc);
}

void send_log_json() {
  long since = 0;
  if (server.hasArg("since") && !arg_int("since", 0, 0x7FFFFFFF, since)) {
    reply_json(400, false, nullptr, "since must be a number from a previous reply's next");
    return;
  }
  long boot = 0;
  if (server.hasArg("boot") && !arg_int("boot", 0, 0x7FFFFFFF, boot)) {
    reply_json(400, false, nullptr, "boot must be the number a previous reply carried");
    return;
  }
  const bool errors = server.arg("errors") == "1";
  Chunked out("application/json");
  write_log(out, errors, static_cast<uint32_t>(since),
            server.hasArg("boot") && static_cast<uint32_t>(boot) != restart::boot_id());
}

const char *ota_state_name(esp_ota_img_states_t s) {
  switch (s) {
    case ESP_OTA_IMG_NEW: return "new";
    case ESP_OTA_IMG_PENDING_VERIFY: return "pending verify";
    case ESP_OTA_IMG_VALID: return "valid";
    case ESP_OTA_IMG_INVALID: return "invalid";
    case ESP_OTA_IMG_ABORTED: return "aborted";
    default: return "undefined";
  }
}

void partition_json(JsonObject o, const esp_partition_t *p) {
  if (!p) return;
  o["label"] = p->label;
  hex_or_null(o["address"], true, p->address);
  o["size"] = p->size;
  esp_ota_img_states_t state;
  if (esp_ota_get_state_partition(p, &state) == ESP_OK) {
    o["state"] = ota_state_name(state);
  } else {
    o["state"] = nullptr;
  }
  // Arduino links the core's prebuilt app description: its project, version and date name the
  // library build, not this firmware. The ELF hash is the image's own, as device.elf_sha256 has it.
  esp_app_desc_t desc;
  if (esp_ota_get_partition_description(p, &desc) == ESP_OK) {
    static_assert(APP_ELF_SHA256_SZ <= 2 * 16, "the prefix fits the hex of 16 bytes");
    char elf[2 * 16 + 1];
    for (size_t i = 0; i < 16; i++) snprintf(elf + 2 * i, 3, "%02x", desc.app_elf_sha256[i]);
    elf[APP_ELF_SHA256_SZ - 1] = '\0';  // as long as esp_app_get_elf_sha256's
    o["elf_sha256"] = elf;
  } else {
    o["elf_sha256"] = nullptr;
  }
}

// The last crash's summary, kept in flash until the next one: the task, the address and the
// backtrace, which xtensa-esp32-elf-addr2line resolves against the ELF whose SHA prefix matches.
__attribute__((noinline)) void crash_json(JsonObject o) {
  static esp_core_dump_summary_t sum;  // ~250 bytes: off the loop task's stack
  const esp_err_t check = esp_core_dump_image_check();
  if (check != ESP_OK) {
    o["present"] = false;
    o["check"] = esp_err_to_name(check);
    return;
  }
  if (esp_core_dump_get_summary(&sum) != ESP_OK) {
    o["present"] = true;
    o["readable"] = false;
    return;
  }
  o["present"] = true;
  o["readable"] = true;
  o["task"] = sum.exc_task;
  hex_or_null(o["pc"], true, sum.exc_pc);
  hex_or_null(o["exc_cause"], true, sum.ex_info.exc_cause);
  hex_or_null(o["exc_vaddr"], true, sum.ex_info.exc_vaddr);
  JsonArray bt = o["backtrace"].to<JsonArray>();
  const uint32_t depth = sum.exc_bt_info.depth < 16 ? sum.exc_bt_info.depth : 16;
  char text[12];
  for (uint32_t i = 0; i < depth; i++) {
    snprintf(text, sizeof text, "0x%08x", static_cast<unsigned>(sum.exc_bt_info.bt[i]));
    bt.add(text);
  }
  o["backtrace_corrupted"] = sum.exc_bt_info.corrupted;
  const char *elf = reinterpret_cast<const char *>(sum.app_elf_sha256);
  o["elf_sha256"] = elf;
  char running[APP_ELF_SHA256_SZ];
  esp_app_get_elf_sha256(running, sizeof running);
  o["this_build"] = strncmp(elf, running, sizeof running - 1) == 0;
}

__attribute__((noinline)) void build_device(JsonObject dev) {
  const BootFacts facts = g_hooks.facts();
  dev["build"] = g_build;
  char elf[APP_ELF_SHA256_SZ];
  esp_app_get_elf_sha256(elf, sizeof elf);
  dev["elf_sha256"] = elf;
  dev["idf"] = esp_get_idf_version();
  dev["arduino"] = ESP_ARDUINO_VERSION_STR;
  dev["chip"] = ESP.getChipModel();
  dev["chip_revision"] = ESP.getChipRevision();
  dev["cores"] = ESP.getChipCores();
  dev["cpu_mhz"] = ESP.getCpuFreqMHz();
  dev["flash_size"] = ESP.getFlashChipSize();
  dev["flash_speed"] = ESP.getFlashChipSpeed();
  dev["uptime_ms"] = static_cast<long long>(esp_timer_get_time() / 1000);
  dev["reset"] = g_hooks.reset_reason();
  dev["restart_cause"] = *restart::cause() ? restart::cause() : nullptr;
  dev["boots"] = restart::boots();
  dev["boot_id"] = restart::boot_id();
  dev["p256_self_test"] = facts.p256_ok;
  dev["address_ok"] = facts.address_ok;
  dev["network_loaded"] = facts.network_loaded;
  dev["network_current"] = facts.network_current;
  dev["image_kept"] = facts.image_kept;

  JsonObject clock = dev["clock"].to<JsonObject>();
  clock["ntp"] = net::clock_trusted();
  if (net::clock_trusted()) {
    const time_t now = time(nullptr);
    struct tm utc;
    gmtime_r(&now, &utc);
    char text[24];
    strftime(text, sizeof text, "%Y-%m-%dT%H:%M:%SZ", &utc);
    clock["utc"] = text;
  } else {
    clock["utc"] = nullptr;
  }

  JsonObject mem = dev["memory"].to<JsonObject>();
  mem["heap"] = ESP.getFreeHeap();
  mem["heap_min"] = ESP.getMinFreeHeap();
  mem["heap_max_block"] = ESP.getMaxAllocHeap();
  mem["internal"] = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  mem["internal_max_block"] = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
  mem["dma"] = heap_caps_get_free_size(MALLOC_CAP_DMA);
  mem["tasks"] = uxTaskGetNumberOfTasks();
  mem["stack_loop_free"] = uxTaskGetStackHighWaterMark(nullptr);
  mem["stack_mesh_free"] = mesh::stack_free();

  JsonObject ota = dev["ota"].to<JsonObject>();
  partition_json(ota["running"].to<JsonObject>(), esp_ota_get_running_partition());
  partition_json(ota["other"].to<JsonObject>(), esp_ota_get_next_update_partition(nullptr));
  const esp_partition_t *boot = esp_ota_get_boot_partition();
  ota["boot"] = boot ? boot->label : nullptr;
  ota["listening"] = net::ota_ready();

  const store::Usage fs = store::usage();
  JsonObject files = dev["filesystem"].to<JsonObject>();
  files["mounted"] = fs.mounted;
  files["total"] = fs.total;
  files["used"] = fs.used;
  number_or_null(files["network_bytes"], fs.network_bytes != 0, fs.network_bytes);

  JsonObject wifi = dev["wifi"].to<JsonObject>();
  wifi["connected"] = net::connected();
  number_or_null(wifi["down_s"], !net::connected(), net::down_ms() / 1000);
  wifi["kicks"] = net::kicks();
  wifi["hostname"] = g_hostname;
  wifi["mac"] = WiFi.macAddress();
  if (net::connected()) {
    wifi["ip"] = net::ip();
    wifi["gateway"] = WiFi.gatewayIP().toString();
    wifi["netmask"] = WiFi.subnetMask().toString();
    wifi["dns"] = WiFi.dnsIP(0).toString();
    wifi["rssi"] = net::rssi();
    wifi["channel"] = WiFi.channel();
    wifi["bssid"] = WiFi.BSSIDstr();
    wifi["tx_power_dbm"] = static_cast<int>(WiFi.getTxPower()) / 4.0;
  }

  JsonObject mqtt = dev["mqtt"].to<JsonObject>();
  mqtt["state"] = ha_mqtt::state();
  const int64_t pub = ha_mqtt::publish_age_s();
  number_or_null(mqtt["publish_age_s"], pub >= 0, pub);
  mqtt["reconnects"] = ha_mqtt::reconnects();

  crash_json(dev["crash"].to<JsonObject>());
}

// What this build asks of the link and how long it holds things: the numbers the log lines and
// the counters are read against.
__attribute__((noinline)) void build_settings(JsonObject o) {
  const mesh::Settings m = mesh::settings();
  JsonObject link = o["link"].to<JsonObject>();
  link["interval_min_ms"] = m.interval_min_ms;
  link["interval_max_ms"] = m.interval_max_ms;
  link["supervision_ms"] = m.supervision_ms;
  link["mtu"] = m.mtu;
  link["tx_power_dbm"] = m.tx_power_dbm;
  link["scan_ms"] = m.scan_ms;
  link["survey_ms"] = m.survey_ms;
  link["connect_timeout_ms"] = m.connect_timeout_ms;
  link["step_timeout_ms"] = m.step_timeout_ms;
  link["backoff_max_ms"] = m.backoff_max_ms;
  link["mesh_stack_bytes"] = m.stack_bytes;
  link["loop_stuck_ms"] = m.loop_stuck_ms;
  JsonObject policy = o["policy"].to<JsonObject>();
  policy["settle_min_ms"] = kSettleMinMs;
  policy["settle_quiet_ms"] = kSettleQuietMs;
  policy["settle_max_ms"] = kSettleMaxMs;
  policy["rssi_gate_dbm"] = kGateDbm;
  policy["rssi_rolls_max"] = kMaxRolls;
  policy["node_cool_ms"] = kCoolMs;
  policy["node_stronger_db"] = kStrongerDb;
  policy["node_fallback_after"] = kFallbackAfter;
  policy["stable_session_ms"] = kStableMs;
  JsonObject commands = o["commands"].to<JsonObject>();
  commands["held_max"] = kPendingCommands;
  commands["held_max_age_ms"] = kPendingMaxAgeMs;
  commands["confirm_ms"] = kConfirmMs;
  commands["journal"] = kJournalEntries;
  JsonObject log = o["log"].to<JsonObject>();
  log["lines"] = LOG_LINES;
  log["errors"] = ERROR_LINES;
  log["line_len"] = LOG_LINE_LEN;
}

// One document, built and streamed a section at a time so no more than one is in memory. A section
// that ran out of memory is null and named in truncated[], never sent with entries missing.
void send_debug() {
  Chunked out("application/json");
  char truncated[96] = "";
  bool first = true;
  auto section = [&](const char *name, JsonDocument &doc, bool built) {
    out.print(first ? "{\"" : ",\"");
    first = false;
    out.print(name);
    out.print("\":");
    if (built && !doc.overflowed()) {
      serializeJson(doc, out);
      return;
    }
    out.print("null");
    const size_t used = strlen(truncated);
    snprintf(truncated + used, sizeof truncated - used, "%s\"%s\"", used ? "," : "", name);
  };
  JsonDocument doc;  // one, cleared between sections: one stack slot, one section's memory
  build_device(doc.to<JsonObject>());
  section("device", doc, true);
  doc.clear();
  build_settings(doc.to<JsonObject>());
  section("settings", doc, true);
  doc.clear();
  out.print(R"(,"status":)");
  write_status(out);
  build_units(doc.to<JsonArray>());
  section("units", doc, true);
  doc.clear();
  build_network(doc.to<JsonObject>());
  section("network", doc, true);
  doc.clear();
  const bool built = build_commands(doc.to<JsonArray>());
  section("commands", doc, built);
  doc.clear();
  out.print(R"(,"log":)");
  write_log(out, false, 0, false);
  out.print(R"(,"errors":)");
  write_log(out, true, 0, false);
  if (*truncated) {
    out.print(R"(,"truncated":[)");
    out.print(truncated);
    out.print(']');
  }
  out.print('}');
}

void send_index() {
  JsonDocument doc;
  doc["name"] = "casambi-controller";
  doc["build"] = g_build;
  doc["openapi"] = "/openapi.json";
  doc["docs"] = "docs/api.md in the casambi-controller repository";
  doc["note"] = "Actions reply with a ticket; read /api/commands?ticket=N until final is true.";
  JsonArray list = doc["endpoints"].to<JsonArray>();
  for (const ApiRoute &r : kApiRoutes) {
    JsonObject o = list.add<JsonObject>();
    o["method"] = r.method;
    o["path"] = r.path;
    o["summary"] = r.summary;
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

// Every reply to an action and every refusal: {ok, ticket, state, message} or {ok:false, error}.
void reply_json(int code, bool ok, const char *state, const char *message, uint32_t ticket) {
  JsonDocument doc;
  doc["ok"] = ok;
  number_or_null(doc["ticket"], ticket != 0, ticket);
  if (ok) {
    doc["state"] = state;
    doc["message"] = message;
  } else {
    doc["error"] = message;
  }
  String body;
  serializeJson(doc, body);
  server.sendHeader("Cache-Control", "no-store");
  server.send(code, "application/json", body);
}

// Every endpoint that changes something: a browser's Origin, when it sends one, must be the Host
// the middleware has already checked.
bool same_origin() {
  if (!server.hasHeader("Origin") ||
      http::originMatchesHost(server.header("Origin").c_str(), server.hostHeader().c_str())) {
    return true;
  }
  reply_json(403, false, nullptr, "cross-origin request refused");
  note_refusal("a cross-origin POST");
  return false;
}

// 200 only while the link is up: a held command expires if the link is not back in time.
void queued(bool taken, uint32_t ticket) {
  char text[96];
  if (!taken) {
    reply_json(503, false, nullptr, "not sent: the controller could not take it; the reason is under Errors", ticket);
  } else if (mesh::ready()) {
    reply_json(200, true, "sent", "sent", ticket);
  } else if (mesh::settling()) {
    snprintf(text, sizeof text, "the link is back; held until the units have reported, %u s at most",
             static_cast<unsigned>(kSettleMaxMs / 1000));
    reply_json(202, true, "settling", text, ticket);
  } else {
    snprintf(text, sizeof text, "the link is down; held for %u s and sent if it is back by then",
             static_cast<unsigned>(kPendingMaxAgeMs / 1000));
    reply_json(202, true, "held", text, ticket);
  }
}

void submit(const Command &c) {
  uint32_t ticket = 0;
  const bool taken = mesh::submit(c, &ticket);
  queued(taken, ticket);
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
    reply_json(400, false, nullptr, "id 0-255, ch -1..7 and brightness 0-255, please");
    return;
  }
  const String state = server.arg("state");
  if (state != "on" && state != "off") {
    reply_json(400, false, nullptr, "state must be on or off");
    return;
  }
  if (!takes_light(static_cast<uint8_t>(id), static_cast<int>(ch))) {
    reply_json(404, false, nullptr, "that unit is not a light");
    return;
  }
  Command c{};
  c.kind = Command::Kind::Light;
  c.id = static_cast<uint8_t>(id);
  c.channel = static_cast<int8_t>(ch);
  c.light = {state == "on", static_cast<int16_t>(brightness)};
  c.at_ms = millis();
  submit(c);
}

// A Casambi group by its id, or "all": one operation on the mesh.
void group() {
  if (!same_origin()) return;
  const bool all = server.arg("id") == "all";
  long id = 0, brightness = -1;
  if ((!all && !arg_int("id", 1, 255, id)) ||
      (server.hasArg("brightness") && !arg_int("brightness", 0, 255, brightness))) {
    reply_json(400, false, nullptr, "id 1-255 or all, and brightness 0-255, please");
    return;
  }
  const String state = server.arg("state");
  if (state != "on" && state != "off") {
    reply_json(400, false, nullptr, "state must be on or off");
    return;
  }
  if (!all && !has_group(static_cast<uint8_t>(id))) {
    reply_json(404, false, nullptr, "no such group");
    return;
  }
  Command c{};
  c.kind = all ? Command::Kind::All : Command::Kind::Group;
  c.id = static_cast<uint8_t>(id);
  c.channel = -1;
  c.light = {state == "on", static_cast<int16_t>(brightness)};
  c.at_ms = millis();
  submit(c);
}

void scene() {
  if (!same_origin()) return;
  long id = 0;
  if (!arg_int("id", 0, 255, id)) {
    reply_json(400, false, nullptr, "id 0-255, please");
    return;
  }
  if (!is_scene(static_cast<uint8_t>(id))) {
    reply_json(404, false, nullptr, "no such scene");
    return;
  }
  Command c{};
  c.kind = Command::Kind::Scene;
  c.id = static_cast<uint8_t>(id);
  c.channel = -1;
  c.at_ms = millis();
  submit(c);
}

void connect_through() {
  if (!same_origin()) return;
  long unit = -1;
  if (server.arg("via") != "network" && !arg_int("via", 0, 255, unit)) {
    reply_json(400, false, nullptr, "via 0-255 or network, please");
    return;
  }
  char what[24] = "the network address", text[80];
  if (unit >= 0) snprintf(what, sizeof what, "unit %ld", unit);
  if (!mesh::connect_via(static_cast<int16_t>(unit))) {
    snprintf(text, sizeof text, "%s %s", what, unit < 0 ? "has not been heard" : "is not heard as a node of this network");
    reply_json(404, false, nullptr, text);
    return;
  }
  logline("web", "connecting via %s asked for", what);
  snprintf(text, sizeof text, "connecting via %s", what);
  reply_json(202, true, "connecting", text);
}

// As NimBLE prints it, most significant byte first; held least significant first.
bool parse_address(const String &text, uint8_t out[6]) {
  unsigned b[6];
  char tail;
  if (text.length() != 17 || sscanf(text.c_str(), "%2x:%2x:%2x:%2x:%2x:%2x%c", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5],
                                    &tail) != 6) {
    return false;
  }
  for (int i = 0; i < 6; i++) out[5 - i] = static_cast<uint8_t>(b[i]);
  return true;
}

void probe_link() {
  if (!same_origin()) return;
  mesh::Probe p = mesh::probe_defaults();
  char text[96];
  if (server.hasArg("address")) {
    const String type = server.arg("type");
    if (!parse_address(server.arg("address"), p.addr) || (type.length() && type != "public" && type != "random")) {
      reply_json(400, false, nullptr, "address as six hex bytes with colons, most significant first, and type public or random, please");
      return;
    }
    p.type = type == "random" ? 1 : 0;
  } else {
    long unit = -1;
    if (server.arg("via") != "network" && !arg_int("via", 0, 255, unit)) {
      reply_json(400, false, nullptr, "via=<unit id>|network or address=, please");
      return;
    }
    if (!mesh::advert_address(static_cast<int16_t>(unit), p.addr, p.type)) {
      reply_json(404, false, nullptr, unit < 0 ? "the network address has not been heard" : "that unit has not been heard");
      return;
    }
  }
  struct Field {
    const char *name;
    long lo, hi;
    uint16_t *to;
  };
  const Field fields[] = {{"interval_min", 6, 3200, &p.interval_min}, {"interval_max", 6, 3200, &p.interval_max},
                          {"latency", 0, 499, &p.latency},             {"timeout", 10, 3200, &p.timeout},
                          {"scan_interval", 4, 16384, &p.scan_interval}, {"scan_window", 4, 16384, &p.scan_window},
                          {"hold_ms", 0, 30000, &p.hold_ms}};
  long v;
  for (const Field &f : fields) {
    if (!server.hasArg(f.name)) continue;
    if (!arg_int(f.name, f.lo, f.hi, v)) {
      snprintf(text, sizeof text, "%s %ld-%ld, please", f.name, f.lo, f.hi);
      reply_json(400, false, nullptr, text);
      return;
    }
    *f.to = static_cast<uint16_t>(v);
  }
  if (server.hasArg("repeat")) {
    if (!arg_int("repeat", 1, 50, v)) {
      reply_json(400, false, nullptr, "repeat 1-50, please");
      return;
    }
    p.repeat = static_cast<uint8_t>(v);
  }
  if (server.hasArg("wifi_off")) {
    if (!arg_int("wifi_off", 0, 1, v)) {
      reply_json(400, false, nullptr, "wifi_off 0 or 1, please");
      return;
    }
    p.wifi_off = v == 1;
  }
  if (server.hasArg("watch")) {
    if (!arg_int("watch", 0, 1, v)) {
      reply_json(400, false, nullptr, "watch 0 or 1, please");
      return;
    }
    p.watch = v == 1;
  }
  if (server.hasArg("retries")) {
    if (!arg_int("retries", 0, 7, v)) {
      reply_json(400, false, nullptr, "retries 0-7, please");
      return;
    }
    p.retries = static_cast<uint8_t>(v);
  }
  // Bluetooth's own rules: the timeout must outlast two intervals stretched by the latency.
  if (p.interval_min > p.interval_max || p.scan_window > p.scan_interval ||
      4ul * p.timeout <= (1ul + p.latency) * p.interval_max) {
    reply_json(400, false, nullptr, "interval_min <= interval_max, scan_window <= scan_interval, timeout x 4 > (1 + latency) x interval_max");
    return;
  }
  uint32_t id;
  if (!mesh::probe(p, id)) {
    reply_json(409, false, nullptr, "a probe is already waiting");
    return;
  }
  logline("web", "probe %u asked for", (unsigned)id);
  snprintf(text, sizeof text, "probe %u: read link.probe in /api/status", (unsigned)id);
  reply_json(202, true, "probing", text);
}

// The board's own clocks, read at once and sent without building a document, for measuring the
// crystal against an accurate clock elsewhere: the radio's frequency comes from the same crystal,
// so the drift in ppm is its frequency error in ppm.
void send_clock() {
  const int64_t up = esp_timer_get_time();
  timeval tv;
  gettimeofday(&tv, nullptr);
  const bool synced = net::clock_trusted();
  char body[160];
  snprintf(body, sizeof body, "{\"uptime_us\":%lld,\"unix_us\":%s%lld,\"chip_c\":%.1f}", static_cast<long long>(up),
           synced ? "" : "null,\"unsynced_us\":",
           static_cast<long long>(tv.tv_sec) * 1000000LL + tv.tv_usec, temperatureRead());
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", body);
}

// Radio settings for testing what linking depends on; any subset, each 0 or 1.
void set_radio() {
  if (!same_origin()) return;
  mesh::Radio r = mesh::radio();
  struct Flag {
    const char *name;
    bool *to;
  };
  const Flag flags[] = {{"bt_sleep", &r.bt_sleep}, {"coex_ble", &r.coex_ble}, {"sessions", &r.sessions}};
  long v;
  for (const Flag &f : flags) {
    if (!server.hasArg(f.name)) continue;
    if (!arg_int(f.name, 0, 1, v)) {
      char text[48];
      snprintf(text, sizeof text, "%s 0 or 1, please", f.name);
      reply_json(400, false, nullptr, text);
      return;
    }
    *f.to = v == 1;
  }
  char why[96] = "";
  if (!mesh::set_radio(r, why, sizeof why)) {
    reply_json(503, false, nullptr, why);
    return;
  }
  if (server.hasArg("sca") || server.hasArg("chan_assess")) {
    const mesh::Controller c = mesh::controller();
    long sca = c.next_sca_ppm, chan = c.next_chan_assess;
    if ((server.hasArg("sca") && !arg_int("sca", 250, 500, sca)) ||
        (server.hasArg("chan_assess") && !arg_int("chan_assess", 0, 1, chan))) {
      reply_json(400, false, nullptr, "sca 500 or 250, chan_assess 0 or 1, please");
      return;
    }
    if (!mesh::set_controller(static_cast<uint16_t>(sca), chan == 1, why, sizeof why)) {
      reply_json(400, false, nullptr, why);
      return;
    }
    reply_json(200, true, "set", "the controller settings apply from the next boot: POST /api/reboot");
    return;
  }
  reply_json(200, true, "set", "read link.radio in /api/status");
}

void reboot() {
  if (!same_origin()) return;
  logline("web", "reboot asked for");
  reply_json(202, true, "rebooting", g_hooks.reboot());
}

bool route_known(const char *path, HTTPMethod method) {
  const char *name = method == HTTP_POST ? "POST" : "GET";
  for (const ApiRoute &r : kApiRoutes) {
    if (strcmp(r.path, path) == 0 && strcmp(r.method, name) == 0) return true;
  }
  return false;
}

// Every route goes through here and is in include/api_routes.h, which GET /api serves and the
// OpenAPI spec is tested against.
void route(const char *path, HTTPMethod method, WebServer::THandlerFunction fn) {
  if (!route_known(path, method)) logerror("web", "%s is missing from include/api_routes.h", path);
  server.on(path, method, fn);
}

void start() {
  server.collectHeaders(kCollected, sizeof kCollected / sizeof kCollected[0]);
  server.addMiddleware(host_is_ours);
  route("/", HTTP_GET, [] {
    server.sendHeader("Cache-Control", "no-store");
    server.sendHeader("X-Frame-Options", "DENY");  // no other page can frame the controls
    server.send_P(200, "text/html; charset=utf-8", PAGE_HTML, sizeof PAGE_HTML - 1);
  });
  route("/api", HTTP_GET, send_index);
  route("/openapi.json", HTTP_GET, [] {
    server.sendHeader("Cache-Control", "no-store");
    server.send_P(200, "application/json", OPENAPI_JSON, sizeof OPENAPI_JSON - 1);
  });
  route("/api/status", HTTP_GET, send_status);
  route("/api/units", HTTP_GET, send_units);
  route("/api/network", HTTP_GET, send_network);
  route("/api/commands", HTTP_GET, send_commands);
  route("/api/log", HTTP_GET, send_log_json);
  route("/api/clock", HTTP_GET, send_clock);
  route("/api/debug", HTTP_GET, send_debug);
  route("/log", HTTP_GET, [] { send_log(false); });
  route("/errors", HTTP_GET, [] { send_log(true); });
  route("/api/light", HTTP_POST, light);
  route("/api/group", HTTP_POST, group);
  route("/api/scene", HTTP_POST, scene);
  route("/api/reconnect", HTTP_POST, [] {
    if (!same_origin()) return;
    logline("web", "reconnect asked for");
    mesh::reconnect();
    reply_json(202, true, "reconnecting", "reconnecting");
  });
  route("/api/connect", HTTP_POST, connect_through);
  route("/api/probe", HTTP_POST, probe_link);
  route("/api/radio", HTTP_POST, set_radio);
  route("/api/survey", HTTP_POST, [] {
    if (!same_origin()) return;
    const String active = server.arg("active");
    if (active.length() && active != "0" && active != "1") {
      reply_json(400, false, nullptr, "active must be 0 or 1");
      return;
    }
    mesh::survey(active == "1");
    reply_json(202, true, "listening", mesh::ready() ? "listening beside the session" : "listening on the next attempt");
  });
  route("/api/refresh", HTTP_POST, [] {
    if (!same_origin()) return;
    logline("web", "network refresh asked for");
    g_hooks.refresh_network();
    reply_json(202, true, "fetching",
               mesh::started() ? "checking the cloud; if the heap beside Bluetooth is too small, the board reboots to check "
                                 "before Bluetooth starts"
                               : "fetching the network from the cloud");
  });
  route("/api/reboot", HTTP_POST, reboot);
  server.onNotFound([] { reply_json(404, false, nullptr, "not found; GET /api lists the endpoints"); });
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
    if (net::ota_ready()) start();  // after OTA has started mDNS, which the server is advertised on
    return;
  }
  server.handleClient();
}

}  // namespace casambi::web

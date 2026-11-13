#include "mesh.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <Preferences.h>
#include <esp_bt.h>
#include <esp_coexist.h>
// Tells the core this firmware uses BLE: otherwise its startup releases the BLE controller's memory,
// as for a sketch with no Bluetooth, and NimBLE's controller init fails later.
#include <esp32-hal-alloc-ble-mem.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include <atomic>
#include <cstdarg>
#include <cstring>
#include <mutex>

#include "advert_table.h"
#include "casambi_crypto.h"
#include "casambi_protocol.h"
#include "command_journal.h"
#include "connect_policy.h"
#include "ecdh.h"
#include "invocation.h"
#include "log.h"
#include "net.h"
#include "restart.h"
#include "timing.h"

namespace casambi::mesh {
namespace {

// The network advertises several times a second; six seconds finds it through interference.
constexpr uint32_t kScanMs = 6000;
constexpr uint32_t kChooseScanMs = 2000;  // long enough for each unit to report twice
constexpr uint16_t kScanIntervalMs = 100;
constexpr uint16_t kScanWindowMs = 50;  // half the time: WiFi shares the radio
// Asked for during a session: a tenth of the radio's time, so the live link keeps its packets.
// Ten seconds of it is one second of listening.
constexpr uint32_t kSurveyMs = 10000;
constexpr uint16_t kSurveyIntervalMs = 300;
constexpr uint16_t kSurveyWindowMs = 30;
constexpr uint32_t kConnectTimeoutMs = 8000;
// NimBLE's own redials after a 0x3e, the attempt's connection request again at once: on hardware a
// unit that links at all linked on about one dial in four.
constexpr uint8_t kConnectRetries = 4;
// Each handshake step. casambi-bt allows 15 s; a healthy gateway answers in well under one.
constexpr uint32_t kStepTimeoutMs = 10000;
// What the controller asks for, in the units the controller speaks (1.25 ms, 1.25 ms, events,
// 10 ms). The interval sits inside the gateway's own 20-40 ms preference. Its 1 s supervision
// timeout ends the session on one second of lost packets; on a weak link in a busy 2.4 GHz band
// that is what made the lights drop every few minutes. Four seconds rides out a burst of
// interference.
constexpr uint16_t kIntervalMin = 24;   // 30 ms
constexpr uint16_t kIntervalMax = 32;   // 40 ms
constexpr uint16_t kLatency = 0;
constexpr uint16_t kSupervision = 400;  // 4 s
constexpr int8_t kTxPowerDbm = 9;          // the ESP32's maximum
constexpr uint16_t kMtu = 247;
constexpr uint32_t kBackoffMs[] = {0, 500, 1000, 2000, 4000, 8000, 15000};
constexpr uint8_t kRescanAfter = 3;  // consecutive failures before an attempt scans first
constexpr uint32_t kRssiEveryMs = 10000;
// casambi-bt's first read and its send(): three tries, 0.5 s apart. A unit can answer ATT 0x0E
// right after connecting.
constexpr uint8_t kTries = 3;
constexpr uint32_t kRetryMs = 500;
// Well above the ~110 ms an acknowledged write took on a Pi (callosumnl/casambi-bt-webui).
constexpr uint32_t kSlowWriteMs = 300;
constexpr int32_t kSlowConfirmMs = 500;  // ten times the 54 ms a field echo took (casambi-bt-hass#41)
// Every switch frame is logged for a capture, but a slider dragged elsewhere must not flood the log.
constexpr uint8_t kFrameLines = 16;
constexpr uint32_t kFrameWindowMs = 10000;
constexpr size_t kRxMax = 244;  // a notification's payload at an MTU of 247
// A full state burst is a handful of notifications (28 units in a few packets), drained between
// commands; an overflow is counted in the log.
constexpr UBaseType_t kRxDepth = 16;
constexpr UBaseType_t kCmdDepth = kPendingCommands;
constexpr uint8_t kDesyncAfter = 8;  // packets in a row failing their MAC: the keys no longer match
// About 4 KB used at its deepest, through the P-256 handshake and a session (stack_mesh_free).
constexpr uint32_t kStackBytes = 8192;
// The main loop restarts the board when this task stops, and this task does the same for the loop.
// Longer than the slowest thing the loop does on purpose: a cloud fetch, 90 s and the overrun of
// its last request at most (cloud.cpp).
constexpr uint32_t kLoopStuckMs = 180000;
// Above the loop task's 1 so a busy web request cannot starve the session; it blocks on its
// queues almost all the time. Core 1, away from the WiFi and Bluetooth host tasks on core 0.
constexpr UBaseType_t kPriority = 2;
constexpr BaseType_t kCore = 1;

struct Rx {
  uint32_t at;  // millis() when it arrived
  uint16_t len;
  uint8_t data[kRxMax];
};

Network *g_net = nullptr;
uint8_t g_address[6];
std::mutex g_model;
std::atomic<uint64_t> g_changed{0};
std::atomic<uint32_t> g_heartbeat{0};
std::atomic<uint32_t> g_loop_beat{0};
std::atomic<bool> g_reconnect{false};
std::atomic<bool> g_survey{false};
std::atomic<bool> g_survey_active{false};
std::atomic<bool> g_probe_waiting{false};
std::atomic<bool> g_sessions{true};
Radio g_radio{true, false, true};  // written by the web task only
Controller g_controller{false, 250, true, 250, true};  // the in-force half written once, at Bluetooth's start
ProbeResult g_probe;  // under g_stats_lock
std::atomic<bool> g_pause{false};
std::atomic<bool> g_link_lost{false};
std::atomic<int> g_disconnect_reason{0};
std::atomic<uint32_t> g_rx_overflow{0};
std::atomic<bool> g_ready{false};
std::atomic<bool> g_settling{false};
std::atomic<bool> g_refresh{false};
QueueHandle_t g_rx = nullptr;
QueueHandle_t g_cmd = nullptr;
TaskHandle_t g_task = nullptr;

// g_stats, g_adv, g_net_id, g_id_news and g_nodes. NimBLE host-task callbacks take it, so nothing
// takes g_model while holding it.
std::mutex g_stats_lock;
Stats g_stats{};
AdvSlot g_adv[kMaxAdvertisers];
uint8_t g_net_id[6];  // what units' advertisements carry: the address until the network says otherwise
bool g_id_news = false;
NodePolicy g_nodes;

NimBLEClient *g_client = nullptr;
NimBLERemoteCharacteristic *g_chr = nullptr;
DeviceInfo g_info{};
uint8_t g_key[16];
uint32_t g_out_counter = 0;
uint32_t g_in_counter = 0;
bool g_logged_replay = false;
uint8_t g_origin = 1;
PendingCommands g_pending;
LinkPolicy g_policy;
bool g_reply_written = false;
bool g_never_linked = false;  // this attempt's connection request went out and no link formed
void save_last();
// A probe's dials only (radio.coex_ble): held on, it starved Wi-Fi off the network.
void prefer_ble(bool on) {
  if (on) {
    esp_coex_status_bit_set(ESP_COEX_ST_TYPE_BLE, ESP_COEX_BLE_ST_MESH_CONFIG);
  } else {
    esp_coex_status_bit_clear(ESP_COEX_ST_TYPE_BLE, ESP_COEX_BLE_ST_MESH_CONFIG);
  }
}
const char *g_kex_why = "";  // what a flip of the key-exchange form names, after a failed step
char g_why[160];             // what ended the attempt, for a cool-down's log line
int16_t g_via_unit = kNoUnit;
bool g_timed_out = false;    // the last attempt's link ended in a supervision timeout
bool g_id_logged = false;
bool g_lasting = false;
uint8_t g_rolls = 0;
uint8_t g_failures_in_row = 0;
uint8_t g_bad_in_row = 0;
uint32_t g_back_at = 0;  // the authentication answer
uint64_t g_reported = 0;  // bit i: units[i] reported since g_back_at
int32_t g_first_report_ms = -1;
uint32_t g_report_at = 0;
uint32_t g_burst_ms = 0;
int16_t g_last_burst = -1;
std::atomic<uint32_t> g_ready_since{0};
std::atomic<uint32_t> g_last_valid_rx{0};
uint32_t g_dropped_at = 0;
bool g_was_dropped = false;
uint32_t g_last_rssi = 0;
uint32_t g_logged_requests = 0;
uint32_t g_logged_overflow = 0;
uint32_t g_logged_dropped = 0;
bool g_scanned = false;
bool g_surveying = false;
std::atomic<bool> g_survey_asks{false};  // the survey running sends scan requests; read on the host task
uint32_t g_valid_at = 0;  // the last packet that passed its MAC, as received
// Once per session each.
bool g_logged_mac = false;
bool g_logged_config = false;
// A node's own debug log (packet type 255) can be chatty: a few lines per session.
constexpr uint8_t kNodeLogLines = 5;
uint8_t g_node_log_lines = 0;
bool g_logged_client = false;
bool g_logged_stream = false;
Confirmations g_confirm;
// What became of every command, for the agent API: written by the loop task (submit) and this
// one. A leaf lock: nothing else is taken while it is held.
std::mutex g_journal_lock;
CommandJournal g_journal;
std::atomic<uint32_t> g_tickets{0};
// The seq of the last command taken that names each unit, alone or in a group, and of the last
// scene: a group's fallback must override neither.
uint32_t g_touch[kMaxUnits];
uint32_t g_scene_seq = 0;
CopyFilter g_copies;
uint8_t g_frame_lines = 0;
uint32_t g_frame_window_at = 0;
uint32_t g_frames_unlogged = 0;

void beat() {
  g_heartbeat = millis();
  const uint32_t last = g_loop_beat;  // before millis(), as in heartbeat_age_ms()
  const uint32_t stuck = millis() - last;
  // Not while paused: an OTA upload holds the loop as long as it takes, and ends in a reboot.
  if (!g_pause && static_cast<int32_t>(stuck) > static_cast<int32_t>(kLoopStuckMs)) {
    logerror("mesh", "the main loop has not run for %us; restarting", (unsigned)(stuck / 1000));
    restart::now("the main loop stalled");
  }
}

void set_phase(Phase p) {
  std::lock_guard<std::mutex> hold(g_stats_lock);
  g_stats.phase = p;
}

// NimBLE's codes: HCI errors offset by 0x200, its own host errors below that.
const char *error_name(int code) {
  switch (code) {
    case 0x208: return "supervision timeout: the radio lost the gateway";
    case 0x213: return "the gateway closed the connection";
    case 0x216: return "closed by this controller";
    case 0x21f: return "unspecified error";
    case 0x222: return "link-layer response timeout";
    case 0x223: return "link-layer procedure collision";
    case 0x228: return "instant passed: a parameter update failed on a weak link";
    case 0x22a: return "different transaction collision";
    case 0x23a: return "controller busy";
    case 0x23b: return "connection parameters refused";
    case 0x23d: return "message integrity failure";
    case 0x23e: return "the connection was never established";
    case BLE_HS_ENOTCONN: return "not connected";
    case BLE_HS_ETIMEOUT: return "timed out";
    case BLE_HS_EBUSY: return "busy";
    case BLE_HS_EREJECT: return "the last connection had not closed yet";
    default: return "other";
  }
}

const char *form_name(KexForm f) { return f == KexForm::App ? "app form" : "casambi-bt form"; }

const char *form_bytes(KexForm f) {
  return f == KexForm::App ? "the app's form (67 bytes)" : "casambi-bt's form (66 bytes)";
}

void note_form() {
  std::lock_guard<std::mutex> hold(g_stats_lock);
  g_stats.kex_form = g_policy.form();
  g_stats.kex_locked = g_policy.locked();
}

// Logged outside g_stats_lock: the scan and connection callbacks on the NimBLE host task wait
// for it, and a console line takes milliseconds.
bool fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
bool fail(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  const int n = vsnprintf(g_why, sizeof g_why, fmt, ap);
  va_end(ap);
  // Until a form has lasted, which one a failure followed is the evidence of a unit telling them apart.
  if (g_reply_written && !g_policy.locked() && n >= 0 && static_cast<size_t>(n) < sizeof g_why) {
    snprintf(g_why + n, sizeof g_why - n, " (%s)", form_name(g_policy.form()));
  }
  char text[sizeof g_stats.last_failure];
  if (g_via_unit >= 0) {
    snprintf(text, sizeof text, "via unit %d's own address: %s", g_via_unit, g_why);
  } else if (g_via_unit == -1) {
    snprintf(text, sizeof text, "via the network address: %s", g_why);
  } else {
    snprintf(text, sizeof text, "%s", g_why);
  }
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    memcpy(g_stats.last_failure, text, sizeof text);
    g_stats.failures++;
  }
  logerror("mesh", "attempt failed: %s", text);
  return false;
}

// A step after our key-exchange reply went out. A dropped link outranks the step's own reason.
bool fail_after_reply(const char *why, const char *what) {
  g_kex_why = g_link_lost ? "link dropped" : why;
  return fail("%s", what);
}

class ScanCallbacks : public NimBLEScanCallbacks {
  // Everything is read from d before the lock: release_scan() frees d once the scan stops.
  void onResult(const NimBLEAdvertisedDevice *d) override {
    const NimBLEAddress address = d->getAddress();
    const bool exact = is_network_address(address.getVal(), g_address);
    const std::string md = d->haveManufacturerData() ? d->getManufacturerData() : std::string();
    const uint8_t *p = reinterpret_cast<const uint8_t *>(md.data());
    if (!exact && !is_casambi(p, md.size())) return;
    uint8_t addr[6];
    memcpy(addr, address.getVal(), 6);
    const uint8_t type = address.getType();
    const int8_t rssi = d->getRSSI();
    const bool connectable = d->isConnectable();
    const std::string text = address.toString();
    const uint32_t now = millis();
    std::lock_guard<std::mutex> hold(g_stats_lock);
    uint8_t id[6];
    // From the configured address only: another device can repeat the payload (casambi-bt-hass#53).
    if (exact && network_id_from(p, md.size(), id) && memcmp(id, g_net_id, 6) != 0) {
      memcpy(g_net_id, id, 6);
      g_stats.id_is_address = memcmp(id, g_address, 6) == 0;
      g_id_news = true;
    }
    AdvertInfo info{-1, 0, 0};
    if (!parse_advert(p, md.size(), g_net_id, info) && !exact) return;
    if (AdvSlot *slot = slot_for(g_adv, text.c_str(), now)) {
      note_rssi(*slot, rssi, now);
      memcpy(slot->addr, addr, 6);
      slot->addr_type = type;
      slot->unit = info.unit;
      slot->len = info.len;
      slot->protocol = info.protocol;
      slot->network = exact;
      slot->connectable = connectable;
    }
    if (exact) g_stats.gateway_rssi = rssi;
  }
};

std::atomic<int> g_connect_fail{0};  // an asynchronous dial's failure, from onConnectFail

class ClientCallbacks : public NimBLEClientCallbacks {
  void onConnectFail(NimBLEClient *, int reason) override { g_connect_fail = reason ? reason : -1; }

  void onDisconnect(NimBLEClient *, int reason) override {
    g_disconnect_reason = reason;
    g_link_lost = true;
    g_ready = false;
  }

  // Accepted with the gateway's interval and latency, and our timeout when it is longer. A refusal
  // (0x3B) has never met a Casambi unit, and nRF5's ble_conn_params ends a link whose requests keep
  // failing. NimBLE answers a link-layer request with the client's parameters and applies an L2CAP
  // one from *p, a writable local in ble_l2cap_sig_update_req_rx, so both are set.
  bool onConnParamsUpdateRequest(NimBLEClient *client, const ble_gap_upd_params *p) override {
    {
      std::lock_guard<std::mutex> hold(g_stats_lock);
      g_stats.param_requests++;
      g_stats.last_request = {p->itvl_min, p->itvl_max, p->latency, p->supervision_timeout};
    }
    // The longer of the two: a timeout must exceed (1 + latency) x interval x 2, so a request that
    // met that rule still does.
    const uint16_t timeout = p->supervision_timeout > kSupervision ? p->supervision_timeout : kSupervision;
    client->setConnectionParams(p->itvl_min, p->itvl_max, p->latency, timeout);
    const_cast<ble_gap_upd_params *>(p)->supervision_timeout = timeout;
    return true;
  }
};

ScanCallbacks g_scan_callbacks;
ClientCallbacks g_client_callbacks;

#if CONFIG_BT_NIMBLE_EXT_ADV
#error "on_gap reads legacy discovery reports"
#endif

// NimBLEScan does not say which reports answered a scan request; the host's listeners see every
// report after its callback, so the advertiser's slot is already filled in.
ble_gap_event_listener g_gap_listener;

struct AnswerSlot {
  bool used;
  uint8_t addr[6];
  uint8_t type;
  int8_t rssi;
  uint16_t answers;
  int32_t company;
  char name[24];
};
AnswerSlot g_answerers[kMaxAnswerers];  // under g_stats_lock; cleared when an active survey starts

// The local name and company id in an advertisement or scan response, where it carries them.
void read_fields(const uint8_t *d, uint8_t len, AnswerSlot &a) {
  for (uint8_t i = 0; i + 1 < len;) {
    const uint8_t n = d[i];
    if (n == 0 || i + 1 + n > len) break;
    const uint8_t type = d[i + 1];
    const uint8_t *v = d + i + 2;
    const uint8_t vlen = n - 1;
    if ((type == 0x09 || (type == 0x08 && !a.name[0])) && vlen) {
      const uint8_t k = vlen < sizeof a.name - 1 ? vlen : sizeof a.name - 1;
      for (uint8_t j = 0; j < k; j++) a.name[j] = v[j] >= 0x20 && v[j] < 0x7F ? static_cast<char>(v[j]) : '?';
      a.name[k] = '\0';
    } else if (type == 0xFF && vlen >= 2 && a.company < 0) {
      a.company = v[0] | (v[1] << 8);
    }
    i += 1 + n;
  }
}

void note_answerer(const ble_gap_disc_desc &d, bool answer) {
  // A free slot, else the weakest held: a full table keeps the strongest answerers.
  AnswerSlot *slot = nullptr, *spare = nullptr;
  for (AnswerSlot &a : g_answerers) {
    if (a.used && a.type == d.addr.type && memcmp(a.addr, d.addr.val, 6) == 0) {
      slot = &a;
      break;
    }
    if (!a.used) {
      if (!spare || spare->used) spare = &a;
    } else if (!spare || (spare->used && a.rssi < spare->rssi)) {
      spare = &a;
    }
  }
  if (!slot) {
    if (!answer || !spare || (spare->used && spare->rssi >= d.rssi)) return;
    slot = spare;
    *slot = AnswerSlot{};
    slot->used = true;
    memcpy(slot->addr, d.addr.val, 6);
    slot->type = d.addr.type;
    slot->company = -1;
  }
  slot->rssi = d.rssi;
  if (answer && slot->answers < 0xFFFF) slot->answers++;
  read_fields(d.data, d.length_data, *slot);
}

// A watching probe's count of its target's advertisements, by stretch (before, during, after).
struct Watch {
  uint8_t addr[6];
  uint8_t stretch;  // 0 none, 1-3
  uint32_t at;
  uint16_t heard[3];
  int32_t first_ms[3];
};
Watch g_watch;  // under g_stats_lock
std::atomic<bool> g_watching{false};

void note_watch(const ble_gap_disc_desc &d) {
  std::lock_guard<std::mutex> hold(g_stats_lock);
  if (!g_watch.stretch || memcmp(g_watch.addr, d.addr.val, 6) != 0) return;
  const uint8_t i = g_watch.stretch - 1;
  if (g_watch.heard[i] < 0xFFFF) g_watch.heard[i]++;
  if (g_watch.first_ms[i] < 0) g_watch.first_ms[i] = static_cast<int32_t>(millis() - g_watch.at);
}

int on_gap(ble_gap_event *event, void *) {
  if (event->type != BLE_GAP_EVENT_DISC) return 0;
  if (g_watching) note_watch(event->disc);
  if (!g_survey_asks) return 0;
  const bool answer = event->disc.event_type == BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP;
  std::lock_guard<std::mutex> hold(g_stats_lock);
  for (AdvSlot &a : g_adv) {
    if (!a.used || memcmp(a.addr, event->disc.addr.val, 6) != 0) continue;
    if (answer && a.scan_responses < 0xFFFF) a.scan_responses++;
    if (answer) g_stats.scan_responses_units++;
    return 0;
  }
  if (answer) g_stats.scan_responses_other++;
  note_answerer(event->disc, answer);
  return 0;
}

void on_notify(NimBLERemoteCharacteristic *, uint8_t *data, size_t len, bool) {
  Rx rx;
  rx.at = millis();
  rx.len = static_cast<uint16_t>(len < kRxMax ? len : kRxMax);
  memcpy(rx.data, data, rx.len);
  if (xQueueSend(g_rx, &rx, 0) != pdTRUE) g_rx_overflow++;
}

uint32_t next_ticket() {
  uint32_t t = ++g_tickets;
  if (!t) t = ++g_tickets;  // 0 means none
  return t;
}

template <class Fn>
void journal(Fn &&fn) {
  std::lock_guard<std::mutex> hold(g_journal_lock);
  fn(g_journal);
}

void journal_finish(uint32_t ticket, Outcome o) {
  journal([&](CommandJournal &j) { j.finish(ticket, o, millis()); });
}

void on_pending_gone(const Command &c, Gone why) {
  journal_finish(c.ticket, why == Gone::Superseded ? Outcome::Superseded
                           : why == Gone::Expired  ? Outcome::Expired
                                                   : Outcome::Overflow);
}

// Units that reached the state: those tracked, less the ones still awaited and the ones a newer
// command took over.
uint8_t reached_of(const Sent &s) {
  const unsigned gone = static_cast<unsigned>(__builtin_popcountll(s.expect | s.replaced));
  return static_cast<uint8_t>(s.tracked > gone ? s.tracked - gone : 0);
}

void on_settled(const Sent &s, Settled how, uint32_t latency) {
  journal([&](CommandJournal &j) {
    if (how == Settled::Confirmed) {
      j.confirmed(s.cmd.ticket, millis(), latency);
    } else {
      j.replaced(s.cmd.ticket, millis(), reached_of(s));
    }
  });
}

// Every command goes through g_pending: the latest per light replaces one still waiting (a
// slider drag sends dozens), and the queue cannot fill during an outage.
void take(const Command &c) {
  uint64_t named = 0;  // bit i: units[i]
  if (c.kind == Command::Kind::All) {
    named = g_net->members(-1);
  } else if (c.kind == Command::Kind::Group) {
    const int g = g_net->group_index(c.id);
    if (g >= 0) named = g_net->members(g);
  } else if (c.kind == Command::Kind::Light) {
    const int i = g_net->unit_index(c.id);
    if (i >= 0) named = uint64_t{1} << i;
  }
  const uint32_t seq = g_pending.push(c, [&](uint8_t id) {
    const int i = g_net->unit_index(id);
    return i >= 0 && (named >> i & 1);
  });
  if (c.kind == Command::Kind::Scene) g_scene_seq = seq;
  for (uint8_t i = 0; i < g_net->nunits; i++) {
    if (named >> i & 1) g_touch[i] = seq;
  }
}

// What Home Assistant would have sent units[index] for a group command: a command per channel of a
// multi-channel unit, at the group command's arrival time.
// Each gets its own ticket naming the group command's. Returns how many were taken.
uint8_t take_for_unit(uint8_t index, const Command &group) {
  const FixtureType *t = g_net->type_of(g_net->units[index]);
  if (!t) return 0;
  Command c = group;
  c.kind = Command::Kind::Light;
  c.id = g_net->units[index].device_id;
  c.parent = group.ticket;
  c.source = Command::Source::Fallback;
  const int channels = light_kind(*t) == LightKind::Channels ? count_controls(*t, ControlType::Dimmer) : 0;
  uint8_t n = 0;
  for (int ch = channels ? 0 : -1; ch < channels; ch++) {
    c.channel = static_cast<int8_t>(ch);
    c.ticket = next_ticket();
    journal([&](CommandJournal &j) { j.received(c, c.at_ms); });
    take(c);
    n++;
  }
  return n;
}

void absorb_commands() {
  Command c;
  while (xQueueReceive(g_cmd, &c, 0) == pdTRUE) take(c);
  // An outage must not leave a ticket held for as long as it lasts.
  if (!g_ready && !g_settling) g_pending.prune(millis());
  const uint32_t dropped = g_pending.dropped();
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.pending = g_pending.count();
    g_stats.pending_dropped = dropped;
  }
  if (dropped != g_logged_dropped) {
    logerror("mesh", "%u held commands expired or were pushed out", (unsigned)(dropped - g_logged_dropped));
    g_logged_dropped = dropped;
  }
}

// Waits, keeping the heartbeat, the command queue and the stop requests alive.
void idle(uint32_t ms) {
  const uint32_t start = millis();
  while (!elapsed(millis(), start, ms) && !g_pause && !g_reconnect && !g_probe_waiting) {
    beat();
    absorb_commands();
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

void hang_up() {
  g_ready = false;
  g_settling = false;
  // On a bad link the disconnect can take a whole supervision timeout, the gateway's when it asked
  // for a longer one, and NimBLE refuses the next connect until it lands, even one an earlier call
  // stopped waiting for.
  uint32_t timeout = kSupervision;
  if (g_client->getConnHandle() != BLE_HS_CONN_HANDLE_NONE) {
    const uint16_t in_force = g_client->getConnInfo().getConnTimeout();
    if (in_force > timeout) timeout = in_force;
  }
  if (g_client->isConnected()) g_client->disconnect();
  const uint32_t start = millis(), limit = timeout * 10u + 1000u;
  while (g_client->getConnHandle() != BLE_HS_CONN_HANDLE_NONE && !elapsed(millis(), start, limit)) {
    beat();
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  g_chr = nullptr;
  std::lock_guard<std::mutex> hold(g_stats_lock);
  g_stats.auth_bytes = -1;
  g_stats.auth_code = -1;
  g_stats.auth_role = -1;
  g_stats.auth_proof = -1;
}

// stop() from this task can land while onResult runs on the host task, holding a device that
// clearResults() deletes; the wait lets that callback finish. With no results kept, stop() would
// clear them itself, at once: they are kept across it.
void release_scan() {
  NimBLEScan *s = NimBLEDevice::getScan();
  s->setMaxResults(0xFF);
  if (s->isScanning()) s->stop();
  beat();
  vTaskDelay(pdMS_TO_TICKS(100));
  s->clearResults();
  s->setMaxResults(0);
  s->setActiveScan(false);
}

// A survey that asks for scan responses starts its count from zero.
void ask_for_answers(NimBLEScan *s, bool active) {
  g_survey_asks = active;
  s->setActiveScan(active);
  std::lock_guard<std::mutex> hold(g_stats_lock);
  g_stats.active_survey = active;
  if (!active) return;
  g_stats.scan_responses_units = 0;
  g_stats.scan_responses_other = 0;
  for (AdvSlot &a : g_adv) a.scan_responses = 0;
  for (AnswerSlot &a : g_answerers) a = AnswerSlot{};
}

// Only a connectable advertisement must answer a scan request; the rest are counted apart.
void log_answers() {
  if (!g_survey_asks) return;
  g_survey_asks = false;
  uint8_t connectable = 0, answered = 0, others = 0;
  uint32_t units, other;
  char who[160] = "";
  size_t at = 0;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    for (const AdvSlot &a : g_adv) {
      if (!a.used) continue;
      if (!a.connectable) {
        others++;
        continue;
      }
      connectable++;
      if (!a.scan_responses) continue;
      answered++;
      if (at < sizeof who) {
        const int n = a.network ? snprintf(who + at, sizeof who - at, " network(%d dBm)", a.rssi)
                                : snprintf(who + at, sizeof who - at, " %d(%d dBm)", a.unit, a.rssi);
        if (n > 0) at += static_cast<size_t>(n);
      }
    }
    units = g_stats.scan_responses_units;
    other = g_stats.scan_responses_other;
  }
  logline("mesh", "scan requests: %u of %u connectable network advertisers answered (%u answers; %u not connectable); "
          "other devices %u answers", answered, connectable, (unsigned)units, others, (unsigned)other);
  if (answered) logline("mesh", "answered:%s", who);
}

// The callback that learns it runs on the host task, under the lock: logged from here.
void note_network_id() {
  uint8_t id[6];
  bool news;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    news = g_id_news && !g_stats.id_is_address;
    g_id_news = false;
    memcpy(id, g_net_id, 6);
  }
  if (!news || g_id_logged) return;
  g_id_logged = true;
  logline("mesh", "the network advertises id %02x:%02x:%02x:%02x:%02x:%02x, not its address: units matched on the advertised id",
          id[0], id[1], id[2], id[3], id[4], id[5]);
}

// full: listen for the whole scan, so the page lists every advertiser. Otherwise until something
// can be dialled, after a supervision timeout until the last lasting target is heard again.
// active: a full scan that asks every advertiser for its scan response.
bool scan(bool full, bool active) {
  set_phase(Phase::Scanning);
  NimBLEScan *s = NimBLEDevice::getScan();
  s->setInterval(kScanIntervalMs);
  s->setWindow(kScanWindowMs);
  if (full) ask_for_answers(s, active);
  if (!s->start(kScanMs, false, true)) {
    release_scan();
    return fail("the scan would not start");
  }
  if (full) {
    logline("mesh", "listening for every advertiser for %us%s", (unsigned)(kScanMs / 1000),
            active ? ", asking each for its scan response" : "");
  }
  g_scanned = true;
  const uint32_t start = millis();
  bool enough = false;
  while (s->isScanning() && !enough && !g_pause) {
    beat();
    absorb_commands();
    vTaskDelay(pdMS_TO_TICKS(50));
    if (full) continue;
    const uint32_t now = millis();
    std::lock_guard<std::mutex> hold(g_stats_lock);
    enough = g_nodes.sticky_back(g_adv, now) || (elapsed(now, start, kChooseScanMs) && g_nodes.choose(g_adv, now).any);
  }
  release_scan();
  log_answers();
  note_network_id();
  return true;
}

// NimBLE prints an address most significant byte first; it holds it least significant first.
void format_address(const uint8_t a[6], char out[18]) {
  snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x", a[5], a[4], a[3], a[2], a[1], a[0]);
}

void log_choice(const Choice &c, const char *address, const char *reason) {
  char signal[16] = "no advert";
  if (c.rssi) snprintf(signal, sizeof signal, "%d dBm", c.rssi);
  if (c.via.unit < 0) {
    logline("mesh", "chose the network address %s (%s): %s", address, signal, reason);
    return;
  }
  char network[24] = "not usable";
  if (c.network_rssi) snprintf(network, sizeof network, "%d dBm", c.network_rssi);
  logline("mesh", "chose unit %d's own address %s (%s, %s; network address %s)", c.via.unit, address, signal, reason,
          network);
}

// What this attempt dials; it never changes during a session.
bool choose_target(Choice &c) {
  char address[18] = "", reason[sizeof g_stats.via_reason];
  uint8_t nodes_heard = 0;
  bool network_heard = false;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    const uint32_t now = millis();
    c = g_nodes.choose(g_adv, now);
    g_nodes.dial(c);
    // This dial answers the page's Connect via; its reconnect flag, set under this lock, must not
    // end it at the settle.
    if (c.why == Why::Asked) g_reconnect = false;
    for (const AdvSlot &a : g_adv) {
      if (!current(a, now)) continue;
      if (a.network) network_heard = true;
      else if (a.unit >= 0) nodes_heard++;
    }
    if (c.any) format_address(c.via.addr, address);
    reason_text(c, reason, sizeof reason);
    g_stats.via_unit = c.any ? c.via.unit : kNoUnit;
    memcpy(g_stats.via_address, address, sizeof address);
    memcpy(g_stats.via_reason, reason, sizeof reason);
    g_stats.via_advert_rssi = c.rssi;
  }
  g_via_unit = c.any ? c.via.unit : kNoUnit;
  if (!c.any) {
    return fail("nothing usable heard in a %us scan (%u node adverts, network address %s)", (unsigned)(kScanMs / 1000),
                nodes_heard, network_heard ? "heard" : "not heard");
  }
  log_choice(c, address, reason);
  return true;
}

void set_surveying(bool on) {
  g_surveying = on;
  std::lock_guard<std::mutex> hold(g_stats_lock);
  g_stats.surveying = on;
}

void start_survey(bool active) {
  NimBLEScan *s = NimBLEDevice::getScan();
  s->setInterval(kSurveyIntervalMs);
  s->setWindow(kSurveyWindowMs);
  ask_for_answers(s, active);
  if (!s->start(kSurveyMs, false, true)) {
    release_scan();
    g_survey_asks = false;
    logerror("mesh", "the survey scan would not start");
    return;
  }
  set_surveying(true);
  logline("mesh", "listening for every advertiser for %us, beside the session%s", (unsigned)(kSurveyMs / 1000),
          active ? ", asking each for its scan response" : "");
}

void end_survey() {
  release_scan();
  set_surveying(false);
  log_answers();
  note_network_id();
}

void note_write(uint32_t ms) {
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.last_write_ms = ms;
    if (ms > g_stats.max_write_ms) g_stats.max_write_ms = ms;
  }
  if (ms > kSlowWriteMs) logline("mesh", "write took %u ms", (unsigned)ms);
}

// timed: an operation, whose write time decides whether writes without response are worth it.
bool write(const uint8_t *data, size_t len, bool timed = false) {
  const bool response = g_chr->canWrite();
  for (uint8_t i = 0; i < kTries && !g_link_lost; i++) {
    if (i) {
      beat();
      vTaskDelay(pdMS_TO_TICKS(kRetryMs));
    }
    const uint32_t start = millis();
    const bool ok = g_chr->writeValue(data, len, response);
    if (timed) note_write(millis() - start);
    if (ok) return true;
  }
  return false;
}

bool wait_rx(Rx &out) {
  const uint32_t start = millis();
  while (!elapsed(millis(), start, kStepTimeoutMs)) {
    beat();
    absorb_commands();
    if (g_link_lost || g_pause) return false;
    if (xQueueReceive(g_rx, &out, pdMS_TO_TICKS(50)) == pdTRUE) return true;
  }
  return false;
}

// The gateway can move the interval and timeout at any time. True when they changed.
bool read_conn_info() {
  const NimBLEConnInfo info = g_client->getConnInfo();
  const uint32_t interval = info.getConnInterval() * 1250u, timeout = info.getConnTimeout() * 10u;
  std::lock_guard<std::mutex> hold(g_stats_lock);
  const bool changed = interval != g_stats.interval_us || timeout != g_stats.supervision_ms;
  g_stats.interval_us = interval;
  g_stats.supervision_ms = timeout;
  g_stats.mtu = info.getMTU();
  return changed;
}

bool connect(const Via &via) {
  set_phase(Phase::Connecting);
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.attempts++;
  }
  // Not NimBLEAddress(bytes, type): that one reverses them.
  ble_addr_t raw{};
  raw.type = via.type;
  memcpy(raw.val, via.addr, 6);
  const NimBLEAddress target(raw);
  g_link_lost = false;
  g_disconnect_reason = 0;
  xQueueReset(g_rx);
  // The last session may have taken the gateway's interval.
  g_client->setConnectionParams(kIntervalMin, kIntervalMax, kLatency, kSupervision);
  const uint32_t start = millis();
  // Attributes found afresh each time: their handles differ between units ("Handle: 8" in
  // casambi-bt-hass#41, "Handle: 9" in #94).
  if (!g_client->connect(target, true, false, true)) {
    const int err = g_client->getLastError();
    g_never_linked = err == BLE_HS_HCI_ERR(BLE_ERR_CONN_ESTABLISHMENT);
    return fail("connect failed (0x%x) after %ums: %s", err, (unsigned)(millis() - start), error_name(err));
  }
  NimBLERemoteService *svc = g_client->getService(NimBLEUUID(kServiceUuid));
  g_chr = svc ? svc->getCharacteristic(NimBLEUUID(kAuthCharUuid)) : nullptr;
  if (!g_chr) {
    for (NimBLERemoteService *s : g_client->getServices(true)) {
      if ((g_chr = s->getCharacteristic(NimBLEUUID(kAuthCharUuid))) != nullptr) break;
    }
  }
  if (!g_chr && (g_link_lost || !g_client->isConnected())) {
    const int reason = g_disconnect_reason;
    return fail("the link dropped during service discovery (0x%x): %s", reason, error_name(reason));
  }
  if (!g_chr) return fail("connected, but the gateway has no Casambi characteristic");
  read_conn_info();
  return true;
}

bool handshake(End &end) {
  set_phase(Phase::Handshake);
  const uint32_t start = millis();
  NimBLEAttValue first;
  uint8_t reads = 0;
  while (first.size() == 0 && reads < kTries && !g_link_lost && !g_pause) {
    if (reads++) idle(kRetryMs);
    first = g_chr->readValue();
  }
  if (first.size() == 0) return fail("the first read of the gateway returned nothing (%u tries)", reads);
  if (reads > 1) logline("mesh", "the first read answered on try %u", reads);
  if (!parse_first_response(first.data(), first.size(), g_net->protocol, g_info)) {
    return fail("unexpected first answer: %02x %02x, %u bytes (protocol %u expected)", first.data()[0],
                first.size() > 1 ? first.data()[1] : 0, (unsigned)first.size(), g_net->protocol);
  }
  int16_t advertised;
  bool mismatch;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.gateway_unit = g_info.unit;
    g_stats.node_bytes = static_cast<uint8_t>(first.size() < 255 ? first.size() : 255);
    g_stats.node_version = first.data()[1];
    g_stats.node_mtu = g_info.mtu;
    g_stats.node_flags = g_info.flags;
    advertised = g_nodes.target().unit;
    mismatch = g_nodes.on_node_info(g_info.unit);
  }
  if (mismatch) {
    logline("mesh", "unit %d's advertisement led to unit %u: not trusted again this boot", advertised, g_info.unit);
  }
  if (!g_chr->subscribe(true, on_notify, true)) return fail("subscribing to the gateway's notifications");

  Rx rx;
  if (!wait_rx(rx)) return fail("the gateway sent no public key");
  uint8_t px[32], py[32], ox[32], oy[32], shared[32];
  if (!parse_device_pubkey(rx.data, rx.len, px, py)) {
    return fail("expected the gateway's public key, got type %02x, %u bytes", rx.data[0], rx.len);
  }
  if (!ecdh::exchange(px, py, ox, oy, shared)) return fail("ECDH with the gateway's key failed");
  transport_key(shared, g_key);
  // Not casambi-bt's 66 bytes alone: the official app's 67 first, falling back (connect_policy.h).
  const KexForm form = g_policy.form();
  uint8_t answer[kKeyExchangeMax];
  const size_t len = key_exchange_response(ox, oy, form, answer);
  // Set before the write: a unit that refuses the bytes may fail the write itself.
  g_reply_written = true;
  if (!write(answer, len)) return fail_after_reply("the write failed", "writing our public key");
  if (!wait_rx(rx)) return fail_after_reply("no answer", "the gateway did not answer the key exchange");
  if (!is_key_exchange_ack(rx.data, rx.len)) {
    g_kex_why = "refused";
    return fail("the gateway refused the key exchange: type %02x, %u bytes", rx.data[0], rx.len);
  }

  uint8_t digest[32], packet[kAuthPacketLen], nonce[16], sealed[kAuthPacketLen + kMacLen];
  auth_digest(g_net->key, g_net->key_len, g_info.nonce, g_key, digest);
  auth_packet(g_net->key_id, digest, packet);
  outgoing_nonce(g_info.nonce, 1, nonce);
  encrypt_then_mac(g_key, nonce, packet, sizeof packet, sealed, sizeof sealed);
  if (!write(sealed, sizeof sealed)) return fail_after_reply("the write failed", "writing the authentication");
  if (!wait_rx(rx)) return fail_after_reply("no answer", "the gateway did not answer the authentication");
  const uint32_t answered = millis();
  uint8_t body[kRxMax];
  incoming_nonce(g_info.nonce, rx.data, nonce);
  const int n = rx.len < kHeaderLen + kMacLen ? -1 : decrypt_and_verify(g_key, nonce, rx.data, rx.len, body, sizeof body);
  // The MAC is keyed on the session key alone, so it verifies whatever network key was sent; the
  // body says whether the key was taken (role 0 is not) and proves the gateway knows the key.
  if (n < 0) return fail_after_reply("the answer did not verify", "the authentication answer did not verify");
  int16_t role = -1;
  const AuthAnswer verdict = auth_answer(body, n, role);
  // Reported, not yet enforced: the official app refuses a session whose proof does not match.
  // Enforce once a real gateway has matched on this board (link.auth.gateway_proof).
  int8_t proof = -1;
  if (verdict == AuthAnswer::Accepted && n >= static_cast<int>(kGatewayProofAt + 32)) {
    uint8_t expected[32];
    gateway_proof(g_net->key, g_net->key_len, answer + 1, g_key, expected);
    proof = memcmp(expected, body + kGatewayProofAt, 32) == 0 ? 1 : 0;
    if (!proof) logerror("mesh", "the gateway's proof of the network key did not match: continuing for now");
  }
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.auth_bytes = static_cast<int16_t>(n);
    g_stats.auth_code = n >= 1 ? body[0] : -1;
    g_stats.auth_role = role;
    g_stats.auth_proof = proof;
  }
  const bool ask_cloud = g_policy.on_auth(verdict);
  if (verdict == AuthAnswer::Refused) {
    end = End::Refused;
    g_kex_why = "refused the key";
    fail("the network denied key %u access: the stored network may be out of date", g_net->key_id);
    // Taken by the main loop at most hourly; until then the request stays raised and quiet.
    if (ask_cloud && !g_refresh.exchange(true)) {
      logline("mesh", "the network refused key %u twice: asking the cloud for the network", g_net->key_id);
    }
    return false;
  }
  if (verdict == AuthAnswer::Accepted) g_refresh = false;
  char code[3] = "--";
  if (n >= 1) snprintf(code, sizeof code, "%02x", body[0]);
  if (verdict == AuthAnswer::Unexpected) {
    logerror("mesh", "unexpected authentication answer %s, %d bytes: continuing as casambi-bt does", code, n);
  } else if (n != kAuthAnswerLen) {
    logline("mesh", "authentication answer of %d bytes, %d expected", n, kAuthAnswerLen);
  }
  g_out_counter = 2;
  g_in_counter = le32(rx.data);
  g_logged_replay = false;
  g_back_at = answered;
  g_last_valid_rx = answered;
  g_valid_at = rx.at;
  g_bad_in_row = 0;
  g_reported = 0;
  g_first_report_ms = -1;
  g_logged_mac = g_logged_config = g_logged_client = g_logged_stream = false;
  g_node_log_lines = 0;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.longest_gap_ms = 0;
  }
  char byte1[64] = "";
  if (role >= 0) {
    const char *access = access_name(role);
    snprintf(byte1, sizeof byte1, ", access %s%s", access ? access : "unknown role",
             proof == 1 ? ", gateway proof matched" : proof == 0 ? ", gateway proof MISMATCHED" : "");
  }
  logline("mesh",
          "handshake with unit %u in %ums: version byte %02x, key exchange: %s, authentication answer %s, %d bytes%s",
          g_info.unit, (unsigned)(answered - start), first.data()[1], form_name(form), code, n, byte1);
  return true;
}

bool send(const Action &a) {
  uint8_t op[kOpHeaderLen + kMaxState], packet[5 + sizeof op], nonce[16], sealed[sizeof packet + kMacLen];
  const size_t n = operation(g_origin, a.op, a.target, a.payload, a.len, op, sizeof op);
  const size_t m = data_packet(g_out_counter, op, n, packet, sizeof packet);
  outgoing_nonce(g_info.nonce, g_out_counter, nonce);
  const size_t len = encrypt_then_mac(g_key, nonce, packet, m, sealed, sizeof sealed);
  if (n == 0 || m == 0 || len == 0 || !write(sealed, len, true)) return false;
  g_out_counter++;
  // Not casambi-bt's per-session count: the app reads origin >> 8 as the sender (rankjie fork).
  g_origin = next_origin(g_origin);
  std::lock_guard<std::mutex> hold(g_stats_lock);
  g_stats.packets_out++;
  return true;
}

// "unit 3 channel 2", "group 3" or "All lights", and "on at 128", "on" or "off".
void command_text(const Command &c, char *target, size_t target_cap, char *state, size_t state_cap) {
  if (c.kind == Command::Kind::All) {
    snprintf(target, target_cap, "All lights");
  } else if (c.kind == Command::Kind::Group) {
    snprintf(target, target_cap, "group %u", c.id);
  } else if (c.channel >= 0) {
    snprintf(target, target_cap, "unit %u channel %d", c.id, c.channel + 1);
  } else {
    snprintf(target, target_cap, "unit %u", c.id);
  }
  if (c.light.on && c.light.brightness >= 0) {
    snprintf(state, state_cap, "on at %d", c.light.brightness);
  } else {
    snprintf(state, state_cap, "%s", c.light.on ? "on" : "off");
  }
}

// For the page: no report showed these units the last command's state in time.
void mark_unconfirmed(uint64_t units) {
  if (!units) return;
  std::lock_guard<std::mutex> hold(g_model);
  for (uint8_t i = 0; i < g_net->nunits; i++) {
    if (units >> i & 1) g_net->units[i].unconfirmed = true;
  }
}

// "unit 5" or "units 5, 9", cut with "..." to fit.
void unit_list(uint64_t units, char *out, size_t cap) {
  size_t used = snprintf(out, cap, "unit%s", __builtin_popcountll(units) == 1 ? "" : "s");
  const char *sep = " ";
  for (uint8_t i = 0; i < g_net->nunits; i++) {
    if (!(units >> i & 1)) continue;
    if (used + 11 > cap) {  // room for this id, then ", ..." and the end
      snprintf(out + used, cap - used, ", ...");
      return;
    }
    used += snprintf(out + used, cap - used, "%s%u", sep, g_net->units[i].device_id);
    sep = ", ";
  }
}

// A group entry is over: its time ran out, the table needed its slot, or the session ended (ended).
// Each member that never showed the state gets the command Home Assistant would have sent it, held
// from the group command's arrival like any other; one a newer command or scene has named since is
// left to that. One line says how it went: whether the group or all-units operation worked here.
void group_done(const Sent &s, bool ended) {
  mark_unconfirmed(s.expect);
  const uint64_t resend = fallback_members(s.expect, s.cmd.seq, g_touch, g_scene_seq);
  const uint64_t skipped = s.expect & ~resend;
  const unsigned reached = reached_of(s);
  // The group's outcome before its members' own commands, each of which takes a journal entry.
  journal([&](CommandJournal &j) {
    j.group_done(s.cmd.ticket, millis(), static_cast<uint8_t>(reached),
                 static_cast<uint8_t>(__builtin_popcountll(s.replaced)), ended);
  });
  uint8_t children = 0;
  for (uint8_t i = 0; i < g_net->nunits; i++) {
    if (resend >> i & 1) children += take_for_unit(i, s.cmd);
  }
  journal([&](CommandJournal &j) { j.add_children(s.cmd.ticket, children); });
  char target[32], state[16], head[96], sent[112] = "", left[112] = "", list[80];
  command_text(s.cmd, target, sizeof target, state, sizeof state);
  const uint32_t ms = millis() - s.sent_at;
  if (ended) {
    snprintf(head, sizeof head, "%s %s: %u of %u reached before the session ended", target, state, reached, s.tracked);
  } else {
    snprintf(head, sizeof head, "%s %s: %u of %u reached within %u.%u s", target, state, reached, s.tracked,
             (unsigned)(ms / 1000), (unsigned)(ms % 1000 / 100));
  }
  if (resend) {
    unit_list(resend, list, sizeof list);
    snprintf(sent, sizeof sent, ended ? "; %s held for the next one" : "; sent to %s one by one", list);
  }
  if (skipped) {
    unit_list(skipped, list, sizeof list);
    snprintf(left, sizeof left, "; skipped %s (%s)", list, g_scene_seq > s.cmd.seq ? "a scene since" : "newer command");
  }
  logline("mesh", "%s%s%s", head, sent, left);
}

// An entry the table gave up before its 2 s: pushed out of a full one, or its session ended
// (ended). A unit entry's local echo would otherwise pass for a report, and a later group command
// would skip that unit as a no-op.
void entry_gone(const Sent &s, bool ended) {
  if (is_group(s.cmd)) {
    group_done(s, ended);
    return;
  }
  mark_unconfirmed(s.expect);
  journal_finish(s.cmd.ticket, ended ? Outcome::SessionEnded : Outcome::Overflow);
}

void pushed_out(const Sent &s) { entry_gone(s, false); }

// One operation for a group or every unit, checked against each member with a light as a unit
// command is (confirm.h); group_done() sends their own command to those that do not show it.
bool execute_group(const Command &c) {
  const bool all = c.kind == Command::Kind::All;
  const int group = all ? -1 : g_net->group_index(c.id);
  if (!all && group < 0) {
    logerror("mesh", "no group %u in this network", c.id);
    journal_finish(c.ticket, Outcome::Invalid);
    return true;
  }
  const Action a = plan_group(all ? TargetKind::All : TargetKind::Group, c.id, c.light);
  const Expect what = expect_of(a);
  const uint64_t members = g_net->members(group);
  uint64_t expect = 0, noop = 0, onoff = 0;
  {
    std::lock_guard<std::mutex> hold(g_model);
    for (uint8_t i = 0; i < g_net->nunits; i++) {
      const Unit &u = g_net->units[i];
      const FixtureType *t = g_net->type_of(u);
      if (!(members >> i & 1) || !t || light_kind(*t) == LightKind::None) continue;
      const Track how = track(u, *t, what, g_confirm.awaited(i));
      const uint64_t bit = uint64_t{1} << i;
      // casambi-bt-hass turns an on/off-only light off with SetState: "SetLevel doesn't seem to work".
      if (what.kind == Expect::Kind::Off && light_kind(*t) == LightKind::OnOff) {
        if (how == Track::Expect) onoff |= bit;
      } else if (how == Track::Expect) {
        expect |= bit;
      } else if (how == Track::Noop) {
        noop |= bit;
      }
    }
  }
  const uint32_t sent_at = millis();
  if (!send(a)) return false;
  journal([&](CommandJournal &j) {
    j.sent(c.ticket, sent_at, static_cast<uint8_t>(__builtin_popcountll(expect | noop)),
           static_cast<uint8_t>(__builtin_popcountll(expect)));
  });
  g_confirm.on_sent(expect, noop, sent_at, what, c, pushed_out);
  const uint64_t own = fallback_members(onoff, c.seq, g_touch, g_scene_seq);
  uint8_t children = 0;
  for (uint8_t i = 0; i < g_net->nunits; i++) {
    if (own >> i & 1) children += take_for_unit(i, c);
  }
  journal([&](CommandJournal &j) { j.add_children(c.ticket, children); });
  char target[32], state[16], list[80], own_text[128] = "";
  command_text(c, target, sizeof target, state, sizeof state);
  if (own) {
    unit_list(own, list, sizeof list);
    snprintf(own_text, sizeof own_text, "; on/off-only %s sent off one by one", list);
  }
  logline("mesh", "%s %s%s", target, state, own_text);
  return true;
}

// False only when the link failed under it; a command naming nothing known is logged and spent.
bool execute(const Command &c) {
  if (is_group(c)) return execute_group(c);
  Action a{};
  int index = -1;
  Track how = Track::None;
  Expect what{};
  {
    std::lock_guard<std::mutex> hold(g_model);
    if (c.kind == Command::Kind::Scene) {
      if (g_net->scene_index(c.id) < 0) {
        logerror("mesh", "no scene %u in this network", c.id);
        journal_finish(c.ticket, Outcome::Invalid);
        return true;
      }
      a = plan_scene(c.id);
    } else {
      index = g_net->unit_index(c.id);
      const FixtureType *t = index >= 0 ? g_net->type_of(g_net->units[index]) : nullptr;
      if (t) a = plan_light(g_net->units[index], *t, c.channel, c.light);
      if (!a.valid) {
        logerror("mesh", "unit %u channel %d is not a light this network has", c.id, c.channel);
        journal_finish(c.ticket, Outcome::Invalid);
        return true;
      }
      // Before the local echo below changes what the unit holds.
      what = expect_of(a);
      how = track(g_net->units[index], *t, what, g_confirm.awaited(static_cast<uint8_t>(index)));
    }
  }
  // Before the write, which waits for its response: the unit's report can arrive meanwhile.
  const uint32_t sent_at = millis();
  if (!send(a)) return false;
  journal([&](CommandJournal &j) {
    j.sent(c.ticket, sent_at, how == Track::None ? 0 : 1, how == Track::Expect ? 1 : 0);
  });
  if (how != Track::None) {
    const uint64_t bit = uint64_t{1} << index;
    g_confirm.on_sent(how == Track::Expect ? bit : 0, how == Track::Noop ? bit : 0, sent_at, what, c, pushed_out);
  }
  if (a.state && index >= 0) {
    std::lock_guard<std::mutex> hold(g_model);
    Unit &u = g_net->units[index];
    apply_sent_state(u, *g_net->type_of(u), a);
    g_changed.fetch_or(uint64_t{1} << index);
  }
  if (c.kind == Command::Kind::Scene) {
    logline("mesh", "scene %u", c.id);
  } else {
    char unit[32], state[16];
    command_text(c, unit, sizeof unit, state, sizeof state);
    logline("mesh", "%s %s", unit, state);
  }
  return true;
}

// Every serve pass. An entry's units that never showed the state are marked for the page, and
// the misses go in one line: an area call must not flood the log, let alone the error ring.
void expire_confirmations() {
  char text[200];
  size_t used = 0;
  bool cut = false;
  g_confirm.expire(millis(), [&](const Sent &s) {
    if (is_group(s.cmd)) {
      group_done(s, false);
      return;
    }
    mark_unconfirmed(s.expect);
    if (s.expect) journal_finish(s.cmd.ticket, Outcome::Unconfirmed);
    if (!s.expect || cut) return;
    char unit[32], state[16];
    command_text(s.cmd, unit, sizeof unit, state, sizeof state);
    const int n = snprintf(text + used, sizeof text - used, "%s%s (%s)", used ? ", " : "", unit, state);
    if (n > 0 && used + n < sizeof text) {
      used += n;
    } else {
      text[used] = '\0';
      cut = true;
    }
  });
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.confirm = g_confirm.counts();
  }
  if (!used) return;
  logline("mesh", "no matching state report within %us: %s%s", (unsigned)(kConfirmMs / 1000), text, cut ? ", ..." : "");
}

void log_frame(const Frame &f) {
  char from[16] = "a client", name[24] = "", handle[16] = "", hex[2 * 63 + 1] = "";
  if (!is_client_frame(f)) snprintf(from, sizeof from, "unit %u", (unsigned)(f.origin >> 8));
  // As the official app 3.21.1 tells them: a button event goes to the switch's own unit (target
  // type 6), byte 0 bit 7 pressed; an input event to target type 18.
  const uint8_t kind = f.target & 0xFF;
  if (kind == kButtonTarget && f.opcode >= kButtonEventOp && f.opcode < kButtonEventOp + 8 && f.len >= 1) {
    snprintf(name, sizeof name, " (button %d %s)", f.opcode - kButtonEventOp,
             f.payload[0] & 0x80 ? "pressed" : "released");
  } else if (kind == kInputTarget && f.opcode >= kNotifyInputOp && f.opcode < kNotifyInputOp + 8) {
    snprintf(name, sizeof name, " (input %d)", f.opcode - kNotifyInputOp);
  }
  if (f.handle >= 0) snprintf(handle, sizeof handle, " handle %d", f.handle);
  for (uint8_t i = 0; i < f.len; i++) snprintf(hex + 2 * i, 3, "%02x", f.payload[i]);
  logline("mesh", "switch frame from %s to unit %u/type %u: op %u%s origin %04x age 0x%04x life %u%s payload %s", from,
          (unsigned)(f.target >> 8), (unsigned)(f.target & 0xFF), f.opcode, name, f.origin, f.age, f.lifetime, handle,
          hex);
}

// Closes a rate window that has run its 10 s, saying what it held back.
void frame_budget() {
  if (!g_frame_lines || !elapsed(millis(), g_frame_window_at, kFrameWindowMs)) return;
  if (g_frames_unlogged) logline("mesh", "%u switch frames not logged (rate limit)", (unsigned)g_frames_unlogged);
  g_frame_lines = 0;
  g_frames_unlogged = 0;
}

void log_hex(const char *what, const uint8_t *body, size_t n) {
  constexpr size_t kPerLine = 96;
  char hex[2 * kPerLine + 1];
  for (size_t at = 0; at < n; at += kPerLine) {
    const size_t m = n - at < kPerLine ? n - at : kPerLine;
    for (size_t i = 0; i < m; i++) snprintf(hex + 2 * i, 3, "%02x", body[at + i]);
    logline("mesh", "%s, %u bytes, from %u: %s", what, (unsigned)n, (unsigned)at, hex);
  }
}

// Unit ids, opcodes and payloads, no key material. Frames from units are what a capture of a
// Casambi switch needs; whether clients' operations echo back as frames is not known, so they are
// counted apart and only the first is shown.
void log_frames(const uint8_t *body, size_t n, uint32_t at) {
  frame_budget();
  uint32_t frames = 0, copies = 0, clients = 0;
  const bool whole = parse_invocations(body, n, [&](const Frame &f) {
    if (is_client_frame(f)) {
      clients++;
      if (!g_logged_client) {
        g_logged_client = true;
        log_frame(f);
      }
      return;
    }
    frames++;
    if (g_copies.copy(f, at)) {
      copies++;
    } else if (g_frame_lines < kFrameLines) {
      if (!g_frame_lines++) g_frame_window_at = millis();
      log_frame(f);
    } else {
      g_frames_unlogged++;
    }
  });
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.switch_frames += frames;
    g_stats.switch_copies += copies;
    g_stats.client_frames += clients;
  }
  if (!whole && !g_logged_stream) {
    g_logged_stream = true;
    log_hex("switch packet that did not parse", body, n);
  }
}

// Only its length and first two bytes: the body is the network's configuration.
void note_config(const uint8_t *body, size_t n) {
  if (g_logged_config) return;
  g_logged_config = true;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.config_bytes = static_cast<int16_t>(n);
    g_stats.config_head = n >= 2 ? be16(body) : 0;
  }
  if (n >= 2) {
    logline("mesh", "network config packet: %u bytes, type bytes %02x %02x", (unsigned)n, body[0], body[1]);
  } else {
    logline("mesh", "network config packet: %u bytes", (unsigned)n);
  }
}

void handle(const Rx &rx) {
  uint8_t nonce[16], body[kRxMax];
  int n = -1;
  if (rx.len >= kHeaderLen + kMacLen) {
    incoming_nonce(g_info.nonce, rx.data, nonce);
    n = decrypt_and_verify(g_key, nonce, rx.data, rx.len, body, sizeof body);
  }
  // Units count up from the authentication answer. casambi-bt does not check, so a packet
  // replayed into the session would be taken again; refused here, the first one logged.
  const uint32_t counter = n >= 1 ? le32(rx.data) : 0;
  const bool replayed = n >= 1 && counter <= g_in_counter;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.packets_in++;
    if (n < 1 || replayed) {
      g_stats.bad_packets++;
    } else if (body[0] == static_cast<uint8_t>(Packet::SwitchEvent)) {
      g_stats.switch_packets++;
    }
  }
  if (n < 1) {
    if (g_bad_in_row < 255) g_bad_in_row++;
    if (!g_logged_mac) {
      g_logged_mac = true;
      char head[17] = "";
      for (uint16_t i = 0; i < rx.len && i < 8; i++) snprintf(head + 2 * i, 3, "%02x", rx.data[i]);
      logerror("mesh", "a notification failed its MAC: %u bytes, starting %s", rx.len, head);
    }
    return;
  }
  if (replayed) {
    if (!g_logged_replay) {
      g_logged_replay = true;
      logerror("mesh", "packet counter %u after %u: refused as a replay", (unsigned)counter, (unsigned)g_in_counter);
    }
    return;
  }
  g_in_counter = counter;
  g_bad_in_row = 0;
  g_last_valid_rx = millis();
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    if (rx.at - g_valid_at > g_stats.longest_gap_ms) g_stats.longest_gap_ms = rx.at - g_valid_at;
  }
  g_valid_at = rx.at;
  const size_t len = static_cast<size_t>(n - 1);
  if (body[0] == static_cast<uint8_t>(Packet::SwitchEvent)) log_frames(body + 1, len, rx.at);
  if (body[0] == static_cast<uint8_t>(Packet::NetworkConfig)) note_config(body + 1, len);
  if (body[0] == static_cast<uint8_t>(Packet::Unpaired)) {
    logerror("mesh", "unit %u says it was unpaired from the network", g_info.unit);
  }
  if (body[0] == static_cast<uint8_t>(Packet::SignatureRole) && len >= 1) {
    logline("mesh", "signature authentication answer: access %s", access_name(body[1]) ? access_name(body[1]) : "unknown");
  }
  if (body[0] == static_cast<uint8_t>(Packet::NodeLog) && g_node_log_lines < kNodeLogLines) {
    g_node_log_lines++;
    char text[97];
    const size_t m = len < sizeof text - 1 ? len : sizeof text - 1;
    for (size_t i = 0; i < m; i++) text[i] = body[1 + i] >= 0x20 && body[1 + i] < 0x7F ? static_cast<char>(body[1 + i]) : '.';
    text[m] = '\0';
    logline("mesh", "unit %u's own log: %s%s", g_info.unit, text, len > m ? "..." : "");
  }
  if (body[0] != static_cast<uint8_t>(Packet::UnitState)) return;
  const uint32_t now = millis();
  if (g_first_report_ms < 0) g_first_report_ms = static_cast<int32_t>(now - g_back_at);
  g_report_at = now;
  struct Late {
    uint8_t id;
    int32_t ms;
  } late[kConfirmSlots];
  uint8_t nlate = 0;
  bool whole;
  {
    std::lock_guard<std::mutex> hold(g_model);
    whole = parse_unit_states(body + 1, len, [&](const UnitReport &r) {
      const int i = g_net->unit_index(r.id);
      if (i < 0) return;
      if (!(g_reported >> i & 1)) {
        g_reported |= uint64_t{1} << i;
        g_burst_ms = now - g_back_at;
      }
      Unit &u = g_net->units[i];
      uint8_t raw[kMaxState] = {0};
      memcpy(raw, r.state, r.state_len < kMaxState ? r.state_len : kMaxState);
      // Not con, sid or extra: nothing published carries them, and a scene recall moves sid.
      const bool changed = !u.reported || u.online != r.online || u.on != r.on || memcmp(u.raw, raw, kMaxState) != 0;
      memcpy(u.raw, raw, kMaxState);
      u.online = r.online;
      u.on = r.on;
      u.reported = u.heard = true;
      u.flags = r.flags;
      u.priority = r.priority;
      u.con = r.con;
      u.sid = r.sid;
      u.extra = r.extra;
      u.reported_at = rx.at;
      u.unconfirmed = false;
      if (changed) g_changed.fetch_or(uint64_t{1} << i);
      const FixtureType *t = g_net->type_of(u);
      if (!t) return;
      const int32_t ms =
          g_confirm.on_report(static_cast<uint8_t>(i), rx.at, [&](const Expect &e) { return reached(u, *t, e); });
      if (ms > kSlowConfirmMs && nlate < kConfirmSlots) late[nlate++] = {r.id, ms};
    });
  }
  for (uint8_t i = 0; i < nlate; i++) {
    logline("mesh", "unit %u reported its new state after %d ms", late[i].id, (int)late[i].ms);
  }
  if (!whole) logerror("mesh", "a unit state packet ended mid-entry (%d bytes)", n);
}

void log_side_counters() {
  frame_budget();
  uint32_t requests;
  ParamRequest r;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    requests = g_stats.param_requests;
    r = g_stats.last_request;
  }
  if (requests != g_logged_requests) {
    g_logged_requests = requests;
    const unsigned lo = r.interval_min * 125u, hi = r.interval_max * 125u;  // hundredths of a ms
    logline("mesh", "the gateway asked for a %u.%02u-%u.%02ums interval, latency %u, a %ums timeout (%u so far)",
            lo / 100, lo % 100, hi / 100, hi % 100, r.latency, r.timeout * 10u, (unsigned)requests);
  }
  const uint32_t overflow = g_rx_overflow;
  if (overflow != g_logged_overflow) {
    g_logged_overflow = overflow;
    logerror("mesh", "%u notifications dropped: the receive queue was full", (unsigned)overflow);
  }
}

bool all_reported() {
  const uint64_t all = g_net->members(-1);
  return (g_reported & all) == all;
}

// One line per session: what the burst after authentication carried, against the session before.
void log_burst() {
  uint8_t units = 0, online = 0;
  char missing[72] = "";
  size_t used = 0;
  bool cut = false;
  {
    std::lock_guard<std::mutex> hold(g_model);
    for (uint8_t i = 0; i < g_net->nunits; i++) {
      if (g_reported >> i & 1) {
        units++;
        if (g_net->units[i].online) online++;
      } else if (used < 60) {
        used += snprintf(missing + used, sizeof missing - used, "%s%u", used ? ", " : "", g_net->units[i].device_id);
      } else {
        cut = true;
      }
    }
  }
  if (cut) snprintf(missing + used, sizeof missing - used, ", ...");
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.burst_units = units;
    g_stats.burst_online = online;
    g_stats.burst_first_ms = g_first_report_ms;
    g_stats.burst_ms = g_burst_ms;
  }
  const int16_t last = g_last_burst;
  g_last_burst = units;
  if (g_first_report_ms < 0) {
    logline("mesh", "no state report within %ums of authentication", (unsigned)(millis() - g_back_at));
    return;
  }
  char gone[96] = "", before[32] = "";
  if (used) snprintf(gone, sizeof gone, "; not reported: %s", missing);
  if (last >= 0) snprintf(before, sizeof before, "; previous session %d", last);
  logline("mesh", "state burst: first report %d ms after authentication, %u of %u units reported (%u online) by %u ms%s%s",
          (int)g_first_report_ms, units, g_net->nunits, online, (unsigned)g_burst_ms, gone, before);
}

// casambi-bt is ready at the authentication answer, and a held command built on a unit's state
// would then build on the state before the outage. The settle bounds and why: connect_policy.h.
// asked: Connect via chose this address.
bool settle(End &end, bool asked) {
  set_phase(Phase::Settling);
  g_settling = true;
  Rx rx;
  for (;;) {
    beat();
    absorb_commands();
    if (g_link_lost) {
      end = End::Dropped;
      const int reason = g_disconnect_reason;
      return fail("the link dropped while reading the state burst (0x%x): %s", reason, error_name(reason));
    }
    if (g_pause || g_reconnect) {
      end = End::Asked;
      return false;
    }
    if (g_bad_in_row >= kDesyncAfter) {
      end = End::Desynchronised;
      return fail("session desynchronised while reading the state burst: %u bad MACs in a row", (unsigned)kDesyncAfter);
    }
    const uint32_t now = millis();
    const bool roll = may_roll(g_rolls, g_pending.count() != 0, asked, g_was_dropped, now - g_dropped_at);
    if (settle_done(now - g_back_at, roll ? kSettleMinMs : 0, all_reported(), g_first_report_ms >= 0,
                    now - g_report_at)) {
      break;
    }
    if (xQueueReceive(g_rx, &rx, pdMS_TO_TICKS(20)) == pdTRUE) handle(rx);
  }
  log_burst();
  return true;
}

// The network address lands on whichever unit answers first; a weak draw is dialled again
// (akumap/esp32-casambi, connect_policy.h).
bool gate(End &end, bool asked) {
  const int rssi = g_client->getRssi();
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.settled_rssi = rssi;
  }
  const bool held = g_pending.count() != 0;
  const uint32_t since_drop = millis() - g_dropped_at;
  if (should_roll(rssi, g_rolls, held, asked, g_was_dropped, since_drop)) {
    g_rolls++;
    {
      std::lock_guard<std::mutex> hold(g_stats_lock);
      g_stats.rolls++;
    }
    logline("mesh", "link %d dBm through unit %u after %us: below %d dBm, roll %u of %u", rssi, g_info.unit,
            (unsigned)((millis() - g_back_at) / 1000), kGateDbm, g_rolls, kMaxRolls);
    snprintf(g_why, sizeof g_why, "link %d dBm, below %d dBm", rssi, kGateDbm);
    end = End::Rolled;
    return false;
  }
  if (rssi == 0 || rssi >= kGateDbm) return true;
  if (asked) {
    logline("mesh", "accepted unit %u at %d dBm: asked from the page", g_info.unit, rssi);
  } else if (held) {
    logline("mesh", "accepted unit %u at %d dBm: commands waiting", g_info.unit, rssi);
  } else if (g_rolls < kMaxRolls) {
    logline("mesh", "accepted unit %u at %d dBm: %us since the drop", g_info.unit, rssi, (unsigned)(since_drop / 1000));
  } else {
    logline("mesh", "accepted unit %u at %d dBm after %u rolls", g_info.unit, rssi, g_rolls);
  }
  return true;
}

End serve() {
  set_phase(Phase::Ready);
  const uint32_t now = millis();
  g_ready_since = now;
  g_last_rssi = now;  // the gate has just read it
  Stats s;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.sessions++;
    // Before ready: the bridge state Home Assistant gets on the link's up edge carries it.
    g_stats.link_rssi = g_stats.settled_rssi;
    if (g_was_dropped) g_stats.last_reconnect_ms = now - g_dropped_at;
    s = g_stats;
  }
  g_ready = true;
  g_settling = false;
  char back[40] = "";
  if (g_was_dropped) snprintf(back, sizeof back, ", back %ums after the drop", (unsigned)s.last_reconnect_ms);
  logline("mesh", "ready: interval %ums, timeout %ums, mtu %u, rolls %u%s; heap %u, largest block %u, stack %u free",
          (unsigned)(s.interval_us / 1000), (unsigned)s.supervision_ms, s.mtu, g_rolls, back,
          (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap(), (unsigned)uxTaskGetStackHighWaterMark(nullptr));
  g_was_dropped = false;
  g_rolls = 0;
  Rx rx;
  for (;;) {
    beat();
    log_side_counters();
    if (g_link_lost) return End::Dropped;
    if (g_pause || g_reconnect) return End::Asked;
    if (g_bad_in_row >= kDesyncAfter) return End::Desynchronised;
    if (!g_lasting && elapsed(millis(), g_ready_since, kStableMs)) {
      g_lasting = true;
      g_failures_in_row = 0;
      {
        std::lock_guard<std::mutex> hold(g_stats_lock);
        g_nodes.on_lasting();
        g_stats.node_failures = g_nodes.node_failures();
      }
      save_last();
      if (!g_policy.locked()) {
        g_policy.on_lasting();
        note_form();
        logline("mesh", "key exchange locked to %s after a lasting session", form_bytes(g_policy.form()));
      }
    }
    if (g_survey.exchange(false) && !g_surveying) start_survey(g_survey_active.exchange(false));
    if (g_surveying && !NimBLEDevice::getScan()->isScanning()) end_survey();
    absorb_commands();
    // One command per pass, notifications drained between them: the gateway answers each with
    // unit states, and a burst written back to back would overflow g_rx.
    if (xQueueReceive(g_rx, &rx, g_pending.count() ? 0 : pdMS_TO_TICKS(20)) == pdTRUE) {
      handle(rx);
      while (xQueueReceive(g_rx, &rx, 0) == pdTRUE) handle(rx);
    }
    Command c;
    if (!g_link_lost && g_pending.pop(millis(), g_back_at, c) && !execute(c)) {
      journal([&](CommandJournal &j) { j.write_failed(c.ticket); });
      g_pending.requeue(c);
      return g_link_lost ? End::Dropped : End::WriteFailed;
    }
    expire_confirmations();
    if (elapsed(millis(), g_last_rssi, kRssiEveryMs)) {
      g_last_rssi = millis();
      const int rssi = g_client->getRssi();
      {
        std::lock_guard<std::mutex> hold(g_stats_lock);
        g_stats.link_rssi = rssi;
      }
      if (read_conn_info()) {
        const Stats now = stats();
        logline("mesh", "now interval %u.%02ums, timeout %ums", (unsigned)(now.interval_us / 1000),
                (unsigned)(now.interval_us % 1000 / 10), (unsigned)now.supervision_ms);
      }
    }
  }
}

void ended(End end) {
  const uint32_t lasted = millis() - g_ready_since;
  const unsigned secs = lasted / 1000;
  const int reason = g_disconnect_reason;
  if (end == End::Dropped || end == End::Desynchronised) {
    g_dropped_at = millis();
    g_was_dropped = true;
  }
  uint32_t gap;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    gap = g_stats.longest_gap_ms;
  }
  char text[sizeof g_stats.last_disconnect] = "";
  switch (end) {
    default:  // Asked: serve() ends no other way
      break;
    case End::Dropped:
      snprintf(text, sizeof text, "%s (0x%x) after %us", error_name(reason), reason, secs);
      break;
    case End::Desynchronised:
      snprintf(text, sizeof text, "session desynchronised: %u bad MACs in a row, after %us", (unsigned)kDesyncAfter, secs);
      break;
    case End::WriteFailed:
      snprintf(text, sizeof text, "a write failed on a live link; hung up after %us", secs);
      break;
  }
  const size_t used = strlen(text);
  if (used) {
    snprintf(text + used, sizeof text - used, ", longest silence %u.%u s", (unsigned)(gap / 1000),
             (unsigned)(gap % 1000 / 100));
  }
  snprintf(g_why, sizeof g_why, "%s", text);
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.link_rssi = 0;
    if (lasted > g_stats.longest_session_ms) g_stats.longest_session_ms = lasted;
    if (end == End::Asked) return;
    memcpy(g_stats.last_disconnect, text, sizeof text);
    if (end == End::Dropped) {
      uint32_t &by = reason == 0x208 ? g_stats.drops_timeout : reason == 0x213 ? g_stats.drops_closed : g_stats.drops_other;
      by++;
    }
    if (end == End::Desynchronised) g_stats.drops_desync++;
    if (end != End::WriteFailed) g_stats.drops++;
  }
  logerror("mesh", "session ended: %s", text);
}

void flipped(End end, uint32_t since_auth) {
  char ended_after[32];
  const char *why = g_kex_why;
  if (end == End::Dropped || end == End::Desynchronised || end == End::WriteFailed) {
    snprintf(ended_after, sizeof ended_after, "session ended after %us", (unsigned)(since_auth / 1000));
    why = ended_after;
  }
  const KexForm next = g_policy.form();
  note_form();
  logline("mesh", "the key exchange in %s did not lead to a lasting session: %s; the next attempt sends %s",
          form_bytes(next == KexForm::App ? KexForm::Library : KexForm::App), why, form_bytes(next));
}

void after_nodes(const Attempt &a) {
  int16_t unit;
  NodePolicy::Outcome o;
  uint8_t misses;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    unit = g_nodes.target().unit;
    o = g_nodes.after_attempt(a, millis());
    misses = g_nodes.sticky_misses();
    g_stats.node_failures = g_nodes.node_failures();
  }
  if (o.kept) {
    char what[32] = "the network address";
    if (unit >= 0) snprintf(what, sizeof what, "unit %d's own address", unit);
    logline("mesh", "%s kept: it carried a lasting session, and %u of %u dials in a row have not linked", what,
            misses, kProvenMisses);
  }
  if (o.cooled) logline("mesh", "unit %d's own address cooled for %u min: %s", unit, (unsigned)(kCoolMs / 60000), g_why);
  if (o.fell_back) logline("mesh", "%u node attempts failed: back to the network address", kFallbackAfter);
}

// The last lasting session's target, kept in NVS for the next boot: from one spot only some units
// link at all, and the strongest advertisements are not always among them.
constexpr char kPrefs[] = "mesh";
constexpr char kLastKey[] = "last";
constexpr uint8_t kLastVersion = 1;
Via g_saved{};
bool g_has_saved = false;

void describe(const Via &v, char *out, size_t cap) {
  if (v.unit < 0) {
    snprintf(out, cap, "the network address");
  } else {
    snprintf(out, cap, "unit %d's own address", v.unit);
  }
}

void load_last() {
  Preferences prefs;
  if (!prefs.begin(kPrefs, true)) return;  // never written: the namespace does not exist yet
  uint8_t b[10];
  const size_t n = prefs.getBytes(kLastKey, b, sizeof b);
  prefs.end();
  if (n != sizeof b || b[0] != kLastVersion) return;
  Via v{};
  memcpy(v.addr, b + 1, 6);
  v.type = b[7];
  v.unit = static_cast<int16_t>(b[8] | (b[9] << 8));
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_nodes.remember(v, millis());
  }
  g_saved = v;
  g_has_saved = true;
  char what[32];
  describe(v, what, sizeof what);
  logline("mesh", "last lasting session from an earlier boot: %s, dialled first once heard", what);
}

void save_last() {
  Via v;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    if (!g_nodes.last_lasting(v)) return;
  }
  if (g_has_saved && memcmp(v.addr, g_saved.addr, 6) == 0 && v.type == g_saved.type && v.unit == g_saved.unit) return;
  uint8_t b[10] = {kLastVersion};
  memcpy(b + 1, v.addr, 6);
  b[7] = v.type;
  b[8] = static_cast<uint8_t>(v.unit & 0xFF);
  b[9] = static_cast<uint8_t>((v.unit >> 8) & 0xFF);
  Preferences prefs;
  const bool ok = prefs.begin(kPrefs, false) && prefs.putBytes(kLastKey, b, sizeof b) == sizeof b;
  prefs.end();
  char what[32];
  describe(v, what, sizeof what);
  if (!ok) {
    logerror("mesh", "could not keep %s for later boots", what);
    return;
  }
  g_saved = v;
  g_has_saved = true;
  logline("mesh", "kept %s for later boots", what);
}

uint32_t set_stretch(uint8_t stretch) {
  std::lock_guard<std::mutex> hold(g_stats_lock);
  g_watch.stretch = stretch;
  g_watch.at = millis();
  return g_watch.at;
}

constexpr uint32_t kWatchSideMs = 5000;

// Listens for ms, or while the client stays connected when linked is given, up to ms.
uint32_t listen(uint32_t ms, bool while_connected) {
  const uint32_t at = millis();
  while (!elapsed(millis(), at, ms) && !g_pause && (!while_connected || g_client->isConnected())) {
    beat();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  return millis() - at;
}

void run_watch(const Probe &p, const NimBLEAddress &target, ProbeResult &r) {
  NimBLEScan *s = NimBLEDevice::getScan();
  s->setInterval(kScanIntervalMs);
  s->setWindow(kScanIntervalMs - 10);
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_watch = Watch{};
    memcpy(g_watch.addr, p.addr, 6);
    for (int32_t &f : g_watch.first_ms) f = -1;
  }
  g_watching = true;
  // Before: how often it advertises.
  set_stretch(1);
  if (s->start(kWatchSideMs + 1000, false, true)) {
    r.span_ms[0] = listen(kWatchSideMs, false);
  }
  release_scan();
  set_stretch(0);
  // The request, then everything until it links or fails.
  g_client->setConnectRetries(0);
  g_client->setConnectionParams(p.interval_min, p.interval_max, p.latency, p.timeout, p.scan_interval, p.scan_window);
  g_connect_fail = 0;  // NimBLE never clears its last error, and an asynchronous failure does not set it
  const uint32_t start = millis();
  if (g_client->connect(target, true, true, false)) {
    while (!g_client->isConnected() && !elapsed(millis(), start, kConnectTimeoutMs + 3000) && !g_pause &&
           g_connect_fail == 0) {
      beat();
      vTaskDelay(pdMS_TO_TICKS(2));
    }
  } else {
    g_connect_fail = g_client->getLastError();
  }
  r.requested = g_client->isConnected();
  r.request_ms = millis() - start;
  if (r.requested) {
    set_stretch(2);
    const uint32_t six = 7u * p.interval_max * 125 / 100 + 2000;  // six intervals and a margin
    const bool scanning = s->start(six + kWatchSideMs + 2000, false, true);
    r.window_ms = r.span_ms[1] = listen(six, true);
    r.connected = r.held = g_client->isConnected();
    if (r.connected) {
      const NimBLEConnInfo info = g_client->getConnInfo();
      r.interval = info.getConnInterval();
      r.latency = info.getConnLatency();
      r.timeout = info.getConnTimeout();
    } else {
      r.error = g_connect_fail > 0 ? g_connect_fail.load() : g_disconnect_reason.load();
    }
    set_stretch(3);
    if (scanning) r.span_ms[2] = listen(kWatchSideMs, false);
    release_scan();
  } else {
    r.error = g_connect_fail;
    if (g_connect_fail == 0) {
      // Still initiating at the deadline: cancelled, and the client is back to disconnected only
      // when NimBLE's connect event for the cancel has come.
      ble_gap_conn_cancel();
      const uint32_t at = millis();
      while (g_connect_fail == 0 && !elapsed(millis(), at, 2000)) {
        beat();
        vTaskDelay(pdMS_TO_TICKS(10));
      }
    }
  }
  set_stretch(0);
  g_watching = false;
  std::lock_guard<std::mutex> hold(g_stats_lock);
  memcpy(r.heard, g_watch.heard, sizeof r.heard);
  memcpy(r.first_ms, g_watch.first_ms, sizeof r.first_ms);
}

void run_probe() {
  Probe p;
  uint32_t id;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    p = g_probe.asked;
    id = g_probe.id;
    g_probe.running = true;
  }
  set_phase(Phase::Connecting);
  ble_addr_t raw{};
  raw.type = p.type;
  memcpy(raw.val, p.addr, 6);
  const NimBLEAddress target(raw);
  char address[18];
  format_address(p.addr, address);
  g_link_lost = false;
  g_disconnect_reason = 0;
  ProbeResult r{};
  r.id = id;
  r.done = true;
  r.asked = p;
  memcpy(r.address, address, sizeof address);
  if (p.watch) {
    run_watch(p, target, r);
    hang_up();
    g_client->setConnectRetries(kConnectRetries);
    {
      std::lock_guard<std::mutex> hold(g_stats_lock);
      g_probe = r;
    }
    g_probe_waiting = false;
    char during[24] = "none";
    if (r.first_ms[1] >= 0) snprintf(during, sizeof during, "first at %d ms", (int)r.first_ms[1]);
    if (!r.requested) {
      logline("mesh", "probe %u watch: %s interval %u: %u adverts in %u ms before; no link reported as made, failed (0x%x) "
              "after %u ms: %s", (unsigned)id, address, p.interval_max, r.heard[0], (unsigned)r.span_ms[0], r.error,
              (unsigned)r.request_ms, error_name(r.error));
    } else {
      logline("mesh",
              "probe %u watch: %s interval %u: %u adverts in %u ms before; request after %u ms; %s after %u ms with %u "
              "adverts (%s); %u adverts in %u ms after (first at %d ms)",
              (unsigned)id, address, p.interval_max, r.heard[0], (unsigned)r.span_ms[0], (unsigned)r.request_ms,
              r.connected ? "linked" : "no link", (unsigned)r.window_ms, r.heard[1], during, r.heard[2],
              (unsigned)r.span_ms[2], (int)r.first_ms[2]);
    }
    return;
  }
  const uint8_t repeat = p.repeat ? p.repeat : 1;
  bool connected = false;
  uint32_t ms = 0;
  const bool coex = g_radio.coex_ble;
  if (coex) prefer_ble(true);
  const bool wifi_off = p.wifi_off && net::radio_off();
  if (wifi_off) {
    const uint32_t at = millis();
    while (!elapsed(millis(), at, 500)) {
      beat();
      vTaskDelay(pdMS_TO_TICKS(20));
    }
  }
  for (uint8_t i = 0; i < repeat && !g_pause; i++) {
    g_link_lost = false;
    g_disconnect_reason = 0;
    g_client->setConnectRetries(p.retries);
    g_client->setConnectionParams(p.interval_min, p.interval_max, p.latency, p.timeout, p.scan_interval, p.scan_window);
    const uint32_t start = millis();
    const bool linked = g_client->connect(target, true, false, false);
    ms = millis() - start;
    r.tries++;
    char outcome = 'L';
    if (linked) {
      connected = true;
      r.links++;
      const NimBLEConnInfo info = g_client->getConnInfo();
      r.interval = info.getConnInterval();
      r.latency = info.getConnLatency();
      r.timeout = info.getConnTimeout();
      const uint32_t at = millis();
      while (!elapsed(millis(), at, p.hold_ms) && g_client->isConnected() && !g_pause) {
        beat();
        vTaskDelay(pdMS_TO_TICKS(50));
      }
      r.held = g_client->isConnected();
      if (!r.held) {
        r.error = g_disconnect_reason;
        outcome = 'd';
      }
    } else {
      r.error = g_client->getLastError();
      outcome = r.error == BLE_HS_HCI_ERR(BLE_ERR_CONN_ESTABLISHMENT) ? 'x' : r.error == BLE_HS_ETIMEOUT ? 't' : '?';
    }
    if (i < sizeof r.outcomes - 1) r.outcomes[i] = outcome;
    hang_up();
    const uint32_t gap = millis();
    while (!elapsed(millis(), gap, 200)) {
      beat();
      vTaskDelay(pdMS_TO_TICKS(20));
    }
  }
  if (coex) prefer_ble(false);
  if (wifi_off && !net::radio_on()) logerror("mesh", "Wi-Fi did not start again after a probe");
  r.connected = connected;
  r.ms = ms;
  g_client->setConnectRetries(kConnectRetries);
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_probe = r;
  }
  g_probe_waiting = false;
  if (repeat > 1) {
    logline("mesh", "probe %u: %s interval %u-%u, timeout %u, %u redials%s: %u of %u dials linked [%s]; last error 0x%x",
            (unsigned)id, address, p.interval_min, p.interval_max, p.timeout, p.retries,
            wifi_off ? ", Wi-Fi off" : p.wifi_off ? ", Wi-Fi would not stop" : "", r.links, r.tries, r.outcomes, r.error);
  } else if (!connected) {
    logline("mesh", "probe %u: %s type %u, interval %u-%u, timeout %u, scan %u/%u, %u redials: no link (0x%x) after %ums: %s",
            (unsigned)id, address, p.type, p.interval_min, p.interval_max, p.timeout, p.scan_interval, p.scan_window,
            p.retries, r.error, (unsigned)ms, error_name(r.error));
  } else if (r.held) {
    logline("mesh", "probe %u: %s linked in %ums at %u.%02u ms, latency %u, timeout %u ms; held %u ms", (unsigned)id,
            address, (unsigned)ms, r.interval * 125 / 100, r.interval * 125 % 100, r.latency, r.timeout * 10u,
            p.hold_ms);
  } else {
    logline("mesh", "probe %u: %s linked in %ums at %u.%02u ms, then dropped (0x%x): %s", (unsigned)id, address,
            (unsigned)ms, r.interval * 125 / 100, r.interval * 125 % 100, r.error, error_name(r.error));
  }
}

void task(void *) {
  for (;;) {
    beat();
    if (g_pause) {
      hang_up();
      set_phase(Phase::Paused);  // after: paused means the radio is released
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    if (g_probe_waiting) {
      run_probe();
      continue;
    }
    if (!g_sessions) {
      // Nothing to end while paused: left set, the flag returns idle() at once and this task spins
      // above the loop task on its core, which then never runs.
      g_reconnect = false;
      set_phase(Phase::Idle);
      idle(1000);
      continue;
    }
    g_reconnect = false;
    g_via_unit = kNoUnit;
    g_why[0] = '\0';
    Choice c;
    {
      std::lock_guard<std::mutex> hold(g_stats_lock);
      c = g_nodes.choose(g_adv, millis());
    }
    // The first scan after boot runs in full, and so does one the page asks for.
    const bool listen = g_survey.exchange(false);
    const bool active = listen && g_survey_active.exchange(false);
    const bool rescan = listen || !c.any ||
                        (c.why != Why::Asked && (g_timed_out || (g_failures_in_row > 0 && g_failures_in_row % kRescanAfter == 0)));
    g_reply_written = false;
    g_never_linked = false;
    g_lasting = false;
    End end = End::Failed;
    if ((!rescan || scan(listen || !g_scanned, active)) && !g_pause && choose_target(c) && connect(c.via) && handshake(end) &&
        settle(end, c.why == Why::Asked) && gate(end, c.why == Why::Asked)) {
      end = serve();
      if (g_surveying) end_survey();
      ended(end);
      g_confirm.end_session([](const Sent &s) { entry_gone(s, true); });
    }
    const uint32_t since_auth = millis() - g_back_at;
    const bool link_lost = g_link_lost;
    g_timed_out = link_lost && g_disconnect_reason == 0x208;
    hang_up();
    const Attempt attempt{g_reply_written, end, g_lasting, link_lost, g_timed_out, g_policy.locked(), g_never_linked};
    after_nodes(attempt);
    if (g_policy.after_attempt(attempt)) flipped(end, since_auth);
    const bool backoff = backs_off(end, g_lasting);
    if (backoff && g_failures_in_row < 255) g_failures_in_row++;
    if (!backoff || g_pause) continue;
    set_phase(Phase::Backoff);
    const size_t steps = sizeof kBackoffMs / sizeof kBackoffMs[0];
    idle(kBackoffMs[g_failures_in_row < steps ? g_failures_in_row : steps - 1]);
  }
}

}  // namespace

const char *phase_name(Phase p) {
  switch (p) {
    case Phase::Idle: return "idle";
    case Phase::Scanning: return "scanning";
    case Phase::Connecting: return "connecting";
    case Phase::Handshake: return "handshake";
    case Phase::Settling: return "reading the state burst";
    case Phase::Ready: return "ready";
    case Phase::Backoff: return "waiting to retry";
    case Phase::Paused: return "paused";
  }
  return "?";
}

void begin(Network *network, const uint8_t address[6]) {
  static bool failed = false;  // once: the loop asks again on every pass while the mesh is not started
  if (failed) return;
  const uint32_t heap = ESP.getFreeHeap();
  if (!NimBLEDevice::init("casambi-controller")) {
    failed = true;
    logerror("mesh", "Bluetooth did not start (heap %u, largest block %u): no session until a reboot", (unsigned)heap,
             (unsigned)ESP.getMaxAllocHeap());
    return;
  }
  logline("mesh", "Bluetooth started: heap %u -> %u, largest block %u", (unsigned)heap, (unsigned)ESP.getFreeHeap(),
          (unsigned)ESP.getMaxAllocHeap());
  if (g_controller.hooked) {
    logline("mesh", "controller: sleep clock accuracy %u ppm, channel assessment %s", g_controller.sca_ppm,
            g_controller.chan_assess ? "on" : "off");
  } else {
    logerror("mesh", "controller settings not applied: this build's NimBLE has no hook (build again)");
  }
  g_net = network;
  memcpy(g_address, address, 6);
  // Once: the network cannot change without a reboot, and the policy runs under g_stats_lock.
  UnitSet lights{};
  {
    std::lock_guard<std::mutex> hold(g_model);
    for (uint8_t i = 0; i < network->nunits; i++) {
      const uint8_t id = network->units[i].device_id;
      if (is_light(*network, id, -1)) lights.add(id);
    }
  }
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    memcpy(g_net_id, address, 6);
    g_nodes.set_lights(lights);
  }
  g_loop_beat = millis();  // called from the loop, possibly after a long cloud fetch
  g_pending.observe(on_pending_gone);
  g_confirm.observe(on_settled);
  g_rx = xQueueCreate(kRxDepth, sizeof(Rx));
  g_cmd = xQueueCreate(kCmdDepth, sizeof(Command));
  NimBLEDevice::setPower(kTxPowerDbm);
  NimBLEDevice::setMTU(kMtu);
  NimBLEScan *s = NimBLEDevice::getScan();
  s->setScanCallbacks(&g_scan_callbacks, true);  // every advertisement: the RSSI stays current
  s->setActiveScan(false);
  // Every report is read in onResult. Kept, every advertiser in range stayed in the heap until the
  // scan ended: beside WiFi and a web reply, the host ran out of memory (abort in
  // NimBLEAdvertisedDevice's constructor).
  s->setMaxResults(0);
  if (const int rc = ble_gap_event_listener_register(&g_gap_listener, on_gap, nullptr)) {
    logerror("mesh", "scan responses will not be counted: listener refused (%d)", rc);
  }
  g_client = NimBLEDevice::createClient();
  g_client->setClientCallbacks(&g_client_callbacks, false);
  g_client->setConnectTimeout(kConnectTimeoutMs);
  g_client->setConnectRetries(kConnectRetries);
  load_last();
  xTaskCreatePinnedToCore(task, "mesh", kStackBytes, nullptr, kPriority, &g_task, kCore);
  logline("mesh", "started: interval %u-%ums, supervision %ums asked, tx %d dBm", kIntervalMin * 5 / 4,
          kIntervalMax * 5 / 4, kSupervision * 10, kTxPowerDbm);
}

bool started() { return g_task != nullptr; }

bool submit(Command c, uint32_t *ticket) {
  c.ticket = next_ticket();
  if (ticket) *ticket = c.ticket;
  journal([&](CommandJournal &j) { j.received(c, c.at_ms); });
  const char *why = !g_cmd                              ? "no network loaded yet"
                    : xQueueSend(g_cmd, &c, 0) != pdTRUE ? "command queue full"
                                                         : nullptr;
  if (!why) return true;
  logerror("mesh", "%s; command dropped", why);
  journal_finish(c.ticket, Outcome::Refused);
  return false;
}

bool command(uint32_t ticket, JournalEntry &out) {
  std::lock_guard<std::mutex> hold(g_journal_lock);
  const JournalEntry *e = g_journal.find(ticket);
  if (!e) return false;
  out = *e;
  return true;
}

uint8_t commands(JournalEntry *out, uint8_t cap) {
  std::lock_guard<std::mutex> hold(g_journal_lock);
  const uint8_t n = g_journal.count() < cap ? g_journal.count() : cap;
  for (uint8_t i = 0; i < n; i++) out[i] = g_journal.at(static_cast<uint8_t>(g_journal.count() - n + i));
  return n;
}

void reconnect() { g_reconnect = true; }

void survey(bool active) {
  g_survey_active = active;
  g_survey = true;
}

Probe probe_defaults() {
  Probe p{};
  p.interval_min = kIntervalMin;
  p.interval_max = kIntervalMax;
  p.latency = kLatency;
  p.timeout = kSupervision;
  p.scan_interval = 16;  // NimBLEClient's own
  p.scan_window = 16;
  p.retries = 0;
  p.hold_ms = 3000;
  p.repeat = 1;
  return p;
}

Radio radio() { return g_radio; }

constexpr char kCtrlKey[] = "ctrl";  // {version, sca index, channel assessment}

Controller controller() { return g_controller; }

// From NimBLE-Arduino's init, just before the controller starts (nimble_cpp_controller_config).
void configure_controller(esp_bt_controller_config_t *cfg) {
  g_controller.hooked = true;
  uint8_t b[3] = {};
  size_t n = 0;
  Preferences prefs;
  if (prefs.begin(kPrefs, true)) {
    n = prefs.getBytes(kCtrlKey, b, sizeof b);
    prefs.end();
  }
  if (n == sizeof b && b[0] == 1) {
    cfg->ble_sca = b[1];
    cfg->ble_chan_ass_en = b[2];
  }
  g_controller.sca_ppm = cfg->ble_sca == ESP_BLE_SCA_500PPM ? 500 : 250;
  g_controller.chan_assess = cfg->ble_chan_ass_en != 0;
  g_controller.next_sca_ppm = g_controller.sca_ppm;
  g_controller.next_chan_assess = g_controller.chan_assess;
}

bool set_controller(uint16_t sca_ppm, bool chan_assess, char *why, size_t cap) {
  if (sca_ppm != 500 && sca_ppm != 250) {
    snprintf(why, cap, "sca must be 500 or 250 ppm");
    return false;
  }
  const uint8_t b[3] = {1, static_cast<uint8_t>(sca_ppm == 500 ? ESP_BLE_SCA_500PPM : ESP_BLE_SCA_250PPM),
                        static_cast<uint8_t>(chan_assess)};
  Preferences prefs;
  const bool ok = prefs.begin(kPrefs, false) && prefs.putBytes(kCtrlKey, b, sizeof b) == sizeof b;
  prefs.end();
  if (!ok) {
    snprintf(why, cap, "could not write NVS");
    return false;
  }
  g_controller.next_sca_ppm = sca_ppm;
  g_controller.next_chan_assess = chan_assess;
  logline("mesh", "controller for the next boot: sleep clock accuracy %u ppm, channel assessment %s", sca_ppm,
          chan_assess ? "on" : "off");
  return true;
}

int8_t level_dbm(esp_ble_power_type_t type) {
  const esp_power_level_t l = esp_ble_tx_power_get(type);
  return l >= ESP_PWR_LVL_N12 && l <= ESP_PWR_LVL_P9 ? static_cast<int8_t>(-12 + 3 * static_cast<int>(l)) : -128;
}

TxPower tx_power() {
  return {level_dbm(ESP_BLE_PWR_TYPE_DEFAULT), level_dbm(ESP_BLE_PWR_TYPE_ADV), level_dbm(ESP_BLE_PWR_TYPE_SCAN),
          level_dbm(ESP_BLE_PWR_TYPE_CONN_HDL0)};
}

bool set_radio(const Radio &r, char *why, size_t cap) {
  if (r.bt_sleep != g_radio.bt_sleep) {
    const esp_err_t e = r.bt_sleep ? esp_bt_sleep_enable() : esp_bt_sleep_disable();
    if (e != ESP_OK) {
      snprintf(why, cap, "Bluetooth modem sleep %s: %s", r.bt_sleep ? "on" : "off", esp_err_to_name(e));
      return false;
    }
    g_radio.bt_sleep = r.bt_sleep;
  }
  // Applied only while a probe dials (prefer_ble): held on, it starved Wi-Fi off the network and the
  // board could not rejoin.
  g_radio.coex_ble = r.coex_ble;
  if (r.sessions != g_radio.sessions) {
    g_sessions = r.sessions;
    if (!r.sessions) g_reconnect = true;  // ends the session up
    g_radio.sessions = r.sessions;
  }
  logline("mesh", "radio: Bluetooth modem sleep %s, coexistence %s, sessions %s", g_radio.bt_sleep ? "on" : "off",
          g_radio.coex_ble ? "prefers BLE during probe dials" : "balanced", g_radio.sessions ? "dialled" : "paused");
  return true;
}

uint8_t answerers(Answerer *out, uint8_t cap) {
  uint8_t n = 0;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    for (const AnswerSlot &a : g_answerers) {
      if (!a.used || n == cap) continue;
      Answerer &o = out[n++];
      format_address(a.addr, o.address);
      o.type = a.type;
      o.rssi = a.rssi;
      o.answers = a.answers;
      o.company = a.company;
      memcpy(o.name, a.name, sizeof o.name);
    }
  }
  for (uint8_t i = 1; i < n; i++) {  // strongest first
    for (uint8_t j = i; j > 0 && out[j].rssi > out[j - 1].rssi; j--) {
      const Answerer t = out[j];
      out[j] = out[j - 1];
      out[j - 1] = t;
    }
  }
  return n;
}

bool advert_address(int16_t unit, uint8_t addr[6], uint8_t &type) {
  std::lock_guard<std::mutex> hold(g_stats_lock);
  for (const AdvSlot &a : g_adv) {
    if (!a.used || (unit < 0 ? !a.network : (a.network || a.unit != unit))) continue;
    memcpy(addr, a.addr, 6);
    type = a.addr_type;
    return true;
  }
  return false;
}

bool probe(const Probe &p, uint32_t &id) {
  std::lock_guard<std::mutex> hold(g_stats_lock);
  if (g_probe_waiting) return false;
  static uint32_t next = 0;
  g_probe = ProbeResult{};
  g_probe.id = id = ++next;
  g_probe.asked = p;
  format_address(p.addr, g_probe.address);
  g_probe_waiting = true;
  return true;
}

ProbeResult probe_result() {
  std::lock_guard<std::mutex> hold(g_stats_lock);
  return g_probe;
}

bool connect_via(int16_t unit) {
  std::lock_guard<std::mutex> hold(g_stats_lock);
  if (!g_nodes.ask(g_adv, unit)) return false;
  g_stats.node_failures = 0;
  g_reconnect = true;  // under the lock: ordered against choose_target()'s dial
  return true;
}

void pause() { g_pause = true; }

bool take_refresh_request() { return g_refresh.exchange(false); }

Settings settings() {
  return {kIntervalMin * 5 / 4,
          kIntervalMax * 5 / 4,
          kSupervision * 10,
          kMtu,
          kTxPowerDbm,
          kScanMs,
          kSurveyMs,
          kConnectTimeoutMs,
          kStepTimeoutMs,
          kBackoffMs[sizeof kBackoffMs / sizeof kBackoffMs[0] - 1],
          kLoopStuckMs,
          kStackBytes};
}

Stats stats() {
  Stats s;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    s = g_stats;
  }
  // Every stamp is loaded before the clock is read: the mesh task can preempt this one and stamp
  // a later time, and the age would wrap to some 49 days.
  const bool ready = g_ready;
  const uint32_t since = g_ready_since, valid_rx = g_last_valid_rx;
  const uint32_t now = millis();
  s.session_ms = ready ? now - since : 0;
  s.valid_rx_age_ms = ready ? now - valid_rx : 0;
  return s;
}

uint8_t advertisers(Advertiser *out, uint8_t cap) {
  uint8_t n = 0;
  std::lock_guard<std::mutex> hold(g_stats_lock);
  const uint32_t now = millis();
  for (const AdvSlot &s : g_adv) {
    if (!s.used || n == cap) continue;
    Advertiser &a = out[n++];
    memcpy(a.address, s.text, sizeof a.address);
    a.address[sizeof a.address - 1] = '\0';
    a.rssi = s.rssi;
    a.unit = s.unit;
    a.len = s.len;
    a.protocol = s.protocol;
    a.network = s.network;
    a.connectable = s.connectable;
    a.candidate = g_nodes.candidate(s, now);
    a.distrusted = !s.network && g_nodes.distrusted(s.unit);
    a.cooling_ms = s.network ? 0 : g_nodes.cool_left_ms(s.unit, now);
    a.age_ms = now - s.seen;
    a.scan_responses = s.scan_responses;
  }
  for (uint8_t i = 1; i < n; i++) {  // strongest first
    for (uint8_t j = i; j > 0 && out[j].rssi > out[j - 1].rssi; j--) {
      const Advertiser t = out[j];
      out[j] = out[j - 1];
      out[j - 1] = t;
    }
  }
  return n;
}

bool ready() { return g_ready; }

bool settling() { return g_settling; }

uint32_t heartbeat_age_ms() {
  const uint32_t last = g_heartbeat;  // before millis(): a beat landing between them wraps the age
  return millis() - last;
}

uint64_t take_changed() { return g_changed.exchange(0); }

void loop_beat() { g_loop_beat = millis(); }

// ESP-IDF's FreeRTOS counts stack in bytes.
uint32_t stack_free() { return g_task ? uxTaskGetStackHighWaterMark(g_task) : 0; }

ModelLock::ModelLock() { g_model.lock(); }
ModelLock::~ModelLock() { g_model.unlock(); }

}  // namespace casambi::mesh

// NimBLE-Arduino calls this just before it starts the controller; tools/nimble_controller_hook.py
// adds the call and a weak empty default.
extern "C" void nimble_cpp_controller_config(esp_bt_controller_config_t *cfg) {
  casambi::mesh::configure_controller(cfg);
}

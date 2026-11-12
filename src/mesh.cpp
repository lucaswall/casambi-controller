#include "mesh.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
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
#include "connect_policy.h"
#include "ecdh.h"
#include "log.h"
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
constexpr uint32_t kSwitchLogEveryMs = 1000;
constexpr size_t kRxMax = 244;  // a notification's payload at an MTU of 247
constexpr UBaseType_t kRxDepth = 24;
constexpr UBaseType_t kCmdDepth = kPendingCommands;
constexpr uint8_t kDesyncAfter = 8;  // packets in a row failing their MAC: the keys no longer match
constexpr uint32_t kStackBytes = 12288;
// The main loop restarts the board when this task stops, and this task does the same for the loop.
// Longer than the slowest thing the loop does on purpose: a cloud fetch, 90 s and the overrun of
// its last request at most (cloud.cpp).
constexpr uint32_t kLoopStuckMs = 180000;
// Above the loop task's 1 so a busy web request cannot starve the session; it blocks on its
// queues almost all the time. Core 1, away from the WiFi and Bluetooth host tasks on core 0.
constexpr UBaseType_t kPriority = 2;
constexpr BaseType_t kCore = 1;

struct Rx {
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
bool g_switch_logged = false;
uint32_t g_switch_logged_at = 0;

void beat() {
  g_heartbeat = millis();
  const uint32_t last = g_loop_beat;  // before millis(), as in heartbeat_age_ms()
  const uint32_t stuck = millis() - last;
  // Not while paused: an OTA upload holds the loop as long as it takes, and ends in a reboot.
  if (!g_pause && static_cast<int32_t>(stuck) > static_cast<int32_t>(kLoopStuckMs)) {
    logerror("mesh", "the main loop has not run for %us; restarting", (unsigned)(stuck / 1000));
    delay(500);
    ESP.restart();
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

class ClientCallbacks : public NimBLEClientCallbacks {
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

void on_notify(NimBLERemoteCharacteristic *, uint8_t *data, size_t len, bool) {
  Rx rx;
  rx.len = static_cast<uint16_t>(len < kRxMax ? len : kRxMax);
  memcpy(rx.data, data, rx.len);
  if (xQueueSend(g_rx, &rx, 0) != pdTRUE) g_rx_overflow++;
}

// Every command goes through g_pending: the latest per light replaces one still waiting (a
// slider drag sends dozens), and the queue cannot fill during an outage.
void absorb_commands() {
  Command c;
  while (xQueueReceive(g_cmd, &c, 0) == pdTRUE) g_pending.push(c);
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
  while (!elapsed(millis(), start, ms) && !g_pause && !g_reconnect) {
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
}

// stop() from this task can land while onResult runs on the host task, holding a device that
// clearResults() deletes; the wait lets that callback finish.
void release_scan() {
  NimBLEScan *s = NimBLEDevice::getScan();
  if (s->isScanning()) s->stop();
  beat();
  vTaskDelay(pdMS_TO_TICKS(100));
  s->clearResults();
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
bool scan(bool full) {
  set_phase(Phase::Scanning);
  NimBLEScan *s = NimBLEDevice::getScan();
  s->setInterval(kScanIntervalMs);
  s->setWindow(kScanWindowMs);
  if (!s->start(kScanMs, false, true)) return fail("the scan would not start");
  if (full) logline("mesh", "listening for every advertiser for %us", (unsigned)(kScanMs / 1000));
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

void start_survey() {
  NimBLEScan *s = NimBLEDevice::getScan();
  s->setInterval(kSurveyIntervalMs);
  s->setWindow(kSurveyWindowMs);
  if (!s->start(kSurveyMs, false, true)) {
    logerror("mesh", "the survey scan would not start");
    return;
  }
  set_surveying(true);
  logline("mesh", "listening for every advertiser for %us, beside the session", (unsigned)(kSurveyMs / 1000));
}

void end_survey() {
  release_scan();
  set_surveying(false);
  note_network_id();
}

bool write(const uint8_t *data, size_t len) {
  const bool response = g_chr->canWrite();
  for (uint8_t i = 0; i < kTries && !g_link_lost; i++) {
    if (i) {
      beat();
      vTaskDelay(pdMS_TO_TICKS(kRetryMs));
    }
    if (g_chr->writeValue(data, len, response)) return true;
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
  // body says whether the key was taken. Only 06 fails: casambi-bt reads none of it.
  if (n < 0) return fail_after_reply("the answer did not verify", "the authentication answer did not verify");
  int16_t role = -1;
  const AuthAnswer verdict = auth_answer(body, n, role);
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.auth_bytes = static_cast<int16_t>(n);
    g_stats.auth_code = n >= 1 ? body[0] : -1;
    g_stats.auth_role = role;
  }
  const bool ask_cloud = g_policy.on_auth(verdict);
  if (verdict == AuthAnswer::Refused) {
    end = End::Refused;
    g_kex_why = "refused the key";
    fail("the network refused key %u: the stored network may be out of date", g_net->key_id);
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
  g_bad_in_row = 0;
  g_reported = 0;
  g_first_report_ms = -1;
  char byte1[32] = "";
  if (role >= 0) snprintf(byte1, sizeof byte1, ", byte 1 = %d (role, inferred)", role);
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
  if (n == 0 || m == 0 || len == 0 || !write(sealed, len)) return false;
  g_out_counter++;
  // Not casambi-bt's per-session count: the app reads origin >> 8 as the sender (rankjie fork).
  g_origin = next_origin(g_origin);
  std::lock_guard<std::mutex> hold(g_stats_lock);
  g_stats.packets_out++;
  return true;
}

// False only when the link failed under it; a command naming nothing known is logged and spent.
bool execute(const Command &c) {
  Action a{};
  int index = -1;
  {
    std::lock_guard<std::mutex> hold(g_model);
    if (c.kind == Command::Kind::Scene) {
      if (g_net->scene_index(c.id) < 0) {
        logerror("mesh", "no scene %u in this network", c.id);
        return true;
      }
      a = plan_scene(c.id);
    } else {
      index = g_net->unit_index(c.id);
      const FixtureType *t = index >= 0 ? g_net->type_of(g_net->units[index]) : nullptr;
      if (t) a = plan_light(g_net->units[index], *t, c.channel, c.light);
      if (!a.valid) {
        logerror("mesh", "unit %u channel %d is not a light this network has", c.id, c.channel);
        return true;
      }
    }
  }
  if (!send(a)) return false;
  if (a.state && index >= 0) {
    std::lock_guard<std::mutex> hold(g_model);
    Unit &u = g_net->units[index];
    apply_sent_state(u, *g_net->type_of(u), a);
    g_changed.fetch_or(uint64_t{1} << index);
  }
  char level[16] = "";
  if (c.light.brightness >= 0) snprintf(level, sizeof level, " at %d", c.light.brightness);
  if (c.kind == Command::Kind::Scene) {
    logline("mesh", "scene %u", c.id);
  } else if (c.channel >= 0) {
    logline("mesh", "unit %u channel %d %s%s", c.id, c.channel + 1, c.light.on ? "on" : "off", level);
  } else {
    logline("mesh", "unit %u %s%s", c.id, c.light.on ? "on" : "off", level);
  }
  return true;
}

// Logged for a capture: the decoder casambi-bt has was confirmed on EnOcean switches, not on a
// Casambi one. Unit ids and opcodes, no key material.
void log_switch_packet(const uint8_t *body, int n) {
  if (g_switch_logged && !elapsed(millis(), g_switch_logged_at, kSwitchLogEveryMs)) return;
  g_switch_logged = true;
  g_switch_logged_at = millis();
  constexpr int kPerLine = 96;
  char hex[2 * kPerLine + 1];
  for (int at = 0; at < n; at += kPerLine) {
    const int m = n - at < kPerLine ? n - at : kPerLine;
    for (int i = 0; i < m; i++) snprintf(hex + 2 * i, 3, "%02x", body[at + i]);
    logline("mesh", "switch packet, %d bytes, from %d: %s", n, at, hex);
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
  if (body[0] == static_cast<uint8_t>(Packet::SwitchEvent)) log_switch_packet(body, n);
  if (body[0] != static_cast<uint8_t>(Packet::UnitState)) return;  // config echoes
  const uint32_t now = millis();
  if (g_first_report_ms < 0) g_first_report_ms = static_cast<int32_t>(now - g_back_at);
  g_report_at = now;
  std::lock_guard<std::mutex> hold(g_model);
  const bool whole = parse_unit_states(body + 1, static_cast<size_t>(n - 1), [now](const UnitReport &r) {
    const int i = g_net->unit_index(r.id);
    if (i < 0) return;
    if (!(g_reported >> i & 1)) {
      g_reported |= uint64_t{1} << i;
      g_burst_ms = now - g_back_at;
    }
    Unit &u = g_net->units[i];
    uint8_t raw[kMaxState] = {0};
    memcpy(raw, r.state, r.state_len < kMaxState ? r.state_len : kMaxState);
    const bool changed = !u.reported || u.online != r.online || u.on != r.on || memcmp(u.raw, raw, kMaxState) != 0;
    memcpy(u.raw, raw, kMaxState);
    u.online = r.online;
    u.on = r.on;
    u.reported = true;
    if (changed) g_changed.fetch_or(uint64_t{1} << i);
  });
  if (!whole) logerror("mesh", "a unit state packet ended mid-entry (%d bytes)", n);
}

void log_side_counters() {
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
  const uint8_t n = g_net->nunits;
  const uint64_t all = n >= 64 ? ~uint64_t{0} : (uint64_t{1} << n) - 1;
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
bool settle(End &end) {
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
    const bool roll = may_roll(g_rolls, g_pending.count() != 0, g_was_dropped, now - g_dropped_at);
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
bool gate(End &end) {
  const int rssi = g_client->getRssi();
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.settled_rssi = rssi;
  }
  const bool held = g_pending.count() != 0;
  const uint32_t since_drop = millis() - g_dropped_at;
  if (should_roll(rssi, g_rolls, held, g_was_dropped, since_drop)) {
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
  if (held) {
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
  logline("mesh", "ready: interval %ums, timeout %ums, mtu %u, rolls %u%s", (unsigned)(s.interval_us / 1000),
          (unsigned)s.supervision_ms, s.mtu, g_rolls, back);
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
      if (!g_policy.locked()) {
        g_policy.on_lasting();
        note_form();
        logline("mesh", "key exchange locked to %s after a lasting session", form_bytes(g_policy.form()));
      }
    }
    if (g_survey.exchange(false) && !g_surveying) start_survey();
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
      g_pending.requeue(c);
      return g_link_lost ? End::Dropped : End::WriteFailed;
    }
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
  snprintf(g_why, sizeof g_why, "%s", text);
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.link_rssi = 0;
    if (lasted > g_stats.longest_session_ms) g_stats.longest_session_ms = lasted;
    if (end == End::Asked) return;
    memcpy(g_stats.last_disconnect, text, sizeof text);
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
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    unit = g_nodes.target().unit;
    o = g_nodes.after_attempt(a, millis());
    g_stats.node_failures = g_nodes.node_failures();
  }
  if (o.cooled) logline("mesh", "unit %d's own address cooled for %u min: %s", unit, (unsigned)(kCoolMs / 60000), g_why);
  if (o.fell_back) logline("mesh", "%u node attempts failed: back to the network address", kFallbackAfter);
}

void task(void *) {
  for (;;) {
    beat();
    if (g_pause) {
      set_phase(Phase::Paused);
      hang_up();
      vTaskDelay(pdMS_TO_TICKS(1000));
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
    const bool rescan = listen || !c.any ||
                        (c.why != Why::Asked && (g_timed_out || (g_failures_in_row > 0 && g_failures_in_row % kRescanAfter == 0)));
    g_reply_written = false;
    g_lasting = false;
    End end = End::Failed;
    if ((!rescan || scan(listen || !g_scanned)) && choose_target(c) && connect(c.via) && handshake(end) && settle(end) &&
        gate(end)) {
      end = serve();
      if (g_surveying) end_survey();
      ended(end);
    }
    const uint32_t since_auth = millis() - g_back_at;
    const bool link_lost = g_link_lost;
    g_timed_out = link_lost && g_disconnect_reason == 0x208;
    hang_up();
    const Attempt attempt{g_reply_written, end, g_lasting, link_lost, g_timed_out, g_policy.locked()};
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
  g_rx = xQueueCreate(kRxDepth, sizeof(Rx));
  g_cmd = xQueueCreate(kCmdDepth, sizeof(Command));
  NimBLEDevice::init("casambi-controller");
  NimBLEDevice::setPower(kTxPowerDbm);
  NimBLEDevice::setMTU(kMtu);
  NimBLEScan *s = NimBLEDevice::getScan();
  s->setScanCallbacks(&g_scan_callbacks, true);  // every advertisement: the RSSI stays current
  s->setActiveScan(false);
  g_client = NimBLEDevice::createClient();
  g_client->setClientCallbacks(&g_client_callbacks, false);
  g_client->setConnectTimeout(kConnectTimeoutMs);
  xTaskCreatePinnedToCore(task, "mesh", kStackBytes, nullptr, kPriority, &g_task, kCore);
  logline("mesh", "started: interval %u-%ums, supervision %ums asked, tx %d dBm", kIntervalMin * 5 / 4,
          kIntervalMax * 5 / 4, kSupervision * 10, kTxPowerDbm);
}

bool started() { return g_task != nullptr; }

bool submit(const Command &c) {
  if (!g_cmd) {
    logerror("mesh", "no network loaded yet; command dropped");
    return false;
  }
  if (xQueueSend(g_cmd, &c, 0) != pdTRUE) {
    logerror("mesh", "command queue full; command dropped");
    return false;
  }
  return true;
}

void reconnect() { g_reconnect = true; }

void survey() { g_survey = true; }

bool connect_via(int16_t unit) {
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    if (!g_nodes.ask(g_adv, unit)) return false;
    g_stats.node_failures = 0;
  }
  g_reconnect = true;
  return true;
}

void pause() { g_pause = true; }

bool take_refresh_request() { return g_refresh.exchange(false); }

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

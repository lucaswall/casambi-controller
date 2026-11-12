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
#include "ecdh.h"
#include "log.h"
#include "timing.h"

namespace casambi::mesh {
namespace {

// The network advertises several times a second; six seconds finds it through interference.
constexpr uint32_t kScanMs = 6000;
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
// A session shorter than this counts as a failed attempt: a gateway that accepts the session and
// then ends it would otherwise be redialled at once, forever, and never rescanned.
constexpr uint32_t kStableMs = 30000;
// The gateway reports every unit right after authentication; held commands wait for it.
constexpr uint32_t kSettleMaxMs = 1000;
constexpr uint32_t kSettleQuietMs = 150;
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
std::atomic<bool> g_target_seen{false};
std::atomic<int> g_disconnect_reason{0};
std::atomic<uint32_t> g_rx_overflow{0};
std::atomic<bool> g_ready{false};
QueueHandle_t g_rx = nullptr;
QueueHandle_t g_cmd = nullptr;
TaskHandle_t g_task = nullptr;

std::mutex g_stats_lock;  // g_stats, g_adv, g_target
Stats g_stats{};
AdvSlot g_adv[kMaxAdvertisers];
NimBLEAddress g_target;
bool g_have_target = false;

NimBLEClient *g_client = nullptr;
NimBLERemoteCharacteristic *g_chr = nullptr;
DeviceInfo g_info{};
uint8_t g_key[16];
uint32_t g_out_counter = 0;
uint32_t g_in_counter = 0;
bool g_logged_replay = false;
uint8_t g_origin = 1;
PendingCommands g_pending;
uint8_t g_failures_in_row = 0;
uint8_t g_bad_in_row = 0;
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

// Logged outside g_stats_lock: the scan and connection callbacks on the NimBLE host task wait
// for it, and a console line takes milliseconds.
bool fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
bool fail(const char *fmt, ...) {
  char text[sizeof g_stats.last_failure];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(text, sizeof text, fmt, ap);
  va_end(ap);
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    memcpy(g_stats.last_failure, text, sizeof text);
    g_stats.failures++;
  }
  logerror("mesh", "attempt failed: %s", text);
  if (g_failures_in_row < 255) g_failures_in_row++;
  return false;
}

class ScanCallbacks : public NimBLEScanCallbacks {
  // Everything is read from d before the lock: release_scan() frees d once the scan stops.
  void onResult(const NimBLEAdvertisedDevice *d) override {
    const NimBLEAddress address = d->getAddress();
    const bool exact = is_network_address(address.getVal(), g_address);
    const std::string md = d->haveManufacturerData() ? d->getManufacturerData() : std::string();
    int16_t unit = -1;
    const bool casambi = parse_advert(reinterpret_cast<const uint8_t *>(md.data()), md.size(), g_address, unit);
    if (!exact && !casambi) return;
    const int8_t rssi = d->getRSSI();
    const bool connectable = d->isConnectable();
    const std::string text = address.toString();
    const uint32_t now = millis();
    std::lock_guard<std::mutex> hold(g_stats_lock);
    if (AdvSlot *slot = slot_for(g_adv, text.c_str(), now)) {
      snprintf(slot->text, sizeof slot->text, "%s", text.c_str());
      slot->rssi = rssi;
      slot->unit = unit;
      slot->network = exact;
      slot->connectable = connectable;
      slot->used = true;
      slot->seen = now;
    }
    if (exact) {  // the configured address, as casambi-bt connects: never a payload match (see parse_advert)
      g_stats.gateway_rssi = rssi;
      if (connectable) {
        g_target = address;
        g_have_target = true;
        g_target_seen = true;
      }
    }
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

// full: listen for the whole scan, so the page lists every advertiser, rather than stopping at
// the network's address.
bool scan(bool full) {
  set_phase(Phase::Scanning);
  g_target_seen = false;
  NimBLEScan *s = NimBLEDevice::getScan();
  s->setInterval(kScanIntervalMs);
  s->setWindow(kScanWindowMs);
  if (!s->start(kScanMs, false, true)) return fail("the scan would not start");
  if (full) logline("mesh", "listening for every advertiser for %us", (unsigned)(kScanMs / 1000));
  g_scanned = true;
  while (s->isScanning() && (full || !g_target_seen) && !g_pause) {
    beat();
    absorb_commands();
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  release_scan();
  if (!g_target_seen) return fail("the network's address was not heard in a %us scan", (unsigned)(kScanMs / 1000));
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

bool connect() {
  set_phase(Phase::Connecting);
  NimBLEAddress target;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.attempts++;
    target = g_target;
  }
  g_link_lost = false;
  g_disconnect_reason = 0;
  xQueueReset(g_rx);
  // The last session may have taken the gateway's interval.
  g_client->setConnectionParams(kIntervalMin, kIntervalMax, kLatency, kSupervision);
  const uint32_t start = millis();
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

bool handshake() {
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
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.gateway_unit = g_info.unit;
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
  uint8_t answer[kKeyExchangeLen];
  key_exchange_response(ox, oy, answer);
  if (!write(answer, sizeof answer)) return fail("writing our public key");
  if (!wait_rx(rx)) return fail("the gateway did not answer the key exchange");
  if (!is_key_exchange_ack(rx.data, rx.len)) {
    return fail("the gateway refused the key exchange: type %02x, %u bytes", rx.data[0], rx.len);
  }

  uint8_t digest[32], packet[kAuthPacketLen], nonce[16], sealed[kAuthPacketLen + kMacLen];
  auth_digest(g_net->key, g_net->key_len, g_info.nonce, g_key, digest);
  auth_packet(g_net->key_id, digest, packet);
  outgoing_nonce(g_info.nonce, 1, nonce);
  encrypt_then_mac(g_key, nonce, packet, sizeof packet, sealed, sizeof sealed);
  if (!write(sealed, sizeof sealed)) return fail("writing the authentication");
  if (!wait_rx(rx)) return fail("the gateway did not answer the authentication");
  uint8_t body[kRxMax];
  incoming_nonce(g_info.nonce, rx.data, nonce);
  const int n = rx.len < kHeaderLen + kMacLen ? -1 : decrypt_and_verify(g_key, nonce, rx.data, rx.len, body, sizeof body);
  // The MAC is keyed on the session key alone, so it verifies whatever network key was sent; the
  // body says whether the key was taken. Only 06 fails: casambi-bt reads none of it.
  if (n < 0) return fail("the authentication answer did not verify");
  int16_t role = -1;
  const AuthAnswer verdict = auth_answer(body, n, role);
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.auth_bytes = static_cast<int16_t>(n);
    g_stats.auth_code = n >= 1 ? body[0] : -1;
    g_stats.auth_role = role;
  }
  if (verdict == AuthAnswer::Refused) {
    return fail("the network refused key %u: the stored network may be out of date; fetch it again", g_net->key_id);
  }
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
  char byte1[32] = "";
  if (role >= 0) snprintf(byte1, sizeof byte1, ", byte 1 = %d (role, inferred)", role);
  logline("mesh", "handshake with unit %u in %ums: version byte %02x, authentication answer %s, %d bytes%s",
          g_info.unit, (unsigned)(millis() - start), first.data()[1], code, n, byte1);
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
  std::lock_guard<std::mutex> hold(g_model);
  const bool whole = parse_unit_states(body + 1, static_cast<size_t>(n - 1), [](const UnitReport &r) {
    const int i = g_net->unit_index(r.id);
    if (i < 0) return;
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

// Asked: pause or reconnect. WriteFailed is this controller hanging up a live link: not a drop.
enum class End : uint8_t { Asked, Dropped, Desynchronised, WriteFailed };

End serve() {
  set_phase(Phase::Ready);
  g_ready_since = millis();
  g_last_valid_rx = g_ready_since.load();  // the authentication answer
  g_bad_in_row = 0;
  const int rssi = g_client->getRssi();
  Stats s;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.sessions++;
    // Before ready: the bridge state Home Assistant gets on the link's up edge carries it.
    g_stats.link_rssi = rssi;
    if (g_was_dropped) g_stats.last_reconnect_ms = millis() - g_dropped_at;
    s = g_stats;
  }
  g_ready = true;
  logline("mesh", "ready: interval %ums, timeout %ums, mtu %u%s", (unsigned)(s.interval_us / 1000),
          (unsigned)s.supervision_ms, s.mtu, g_was_dropped ? ", after a drop" : "");
  if (g_was_dropped) logline("mesh", "back %ums after the drop", (unsigned)s.last_reconnect_ms);
  g_was_dropped = false;
  // A held channel command builds on its unit's state, so that report goes first.
  Rx rx;
  const uint32_t settle = millis();
  while (!g_link_lost && !elapsed(millis(), settle, kSettleMaxMs) &&
         xQueueReceive(g_rx, &rx, pdMS_TO_TICKS(kSettleQuietMs)) == pdTRUE) {
    beat();
    handle(rx);
  }
  g_last_rssi = 0;
  for (;;) {
    beat();
    log_side_counters();
    if (g_link_lost) return End::Dropped;
    if (g_pause || g_reconnect) return End::Asked;
    if (g_bad_in_row >= kDesyncAfter) return End::Desynchronised;
    if (g_failures_in_row && elapsed(millis(), g_ready_since, kStableMs)) g_failures_in_row = 0;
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
    if (!g_link_lost && g_pending.pop(millis(), g_ready_since, c) && !execute(c)) {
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
    case End::Asked:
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
    bool have_target;
    {
      std::lock_guard<std::mutex> hold(g_stats_lock);
      have_target = g_have_target;
    }
    // The first scan after boot runs in full, and so does one the page asks for.
    const bool asked = g_survey.exchange(false);
    const bool rescan = asked || !have_target || (g_failures_in_row > 0 && g_failures_in_row % kRescanAfter == 0);
    bool backoff = true;
    if ((!rescan || scan(asked || !g_scanned)) && connect() && handshake()) {
      const End end = serve();
      if (g_surveying) end_survey();
      ended(end);
      backoff = end != End::Asked && !elapsed(millis(), g_ready_since, kStableMs);
      if (backoff && g_failures_in_row < 255) g_failures_in_row++;
    }
    hang_up();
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
    case Phase::Ready: return "ready";
    case Phase::Backoff: return "waiting to retry";
    case Phase::Paused: return "paused";
  }
  return "?";
}

void begin(Network *network, const uint8_t address[6]) {
  g_net = network;
  memcpy(g_address, address, 6);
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

void pause() { g_pause = true; }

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
    a.network = s.network;
    a.connectable = s.connectable;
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

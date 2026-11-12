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

#include "casambi_crypto.h"
#include "casambi_protocol.h"
#include "ecdh.h"
#include "log.h"
#include "timing.h"

namespace casambi::mesh {
namespace {

// The network advertises several times a second; six seconds finds it through interference.
constexpr uint32_t kScanMs = 6000;
constexpr uint32_t kConnectTimeoutMs = 8000;
// Each handshake step. casambi-bt allows 15 s; a healthy gateway answers in well under one.
constexpr uint32_t kStepTimeoutMs = 10000;
// What the controller asks for, in the units the controller speaks (1.25 ms, 1.25 ms, events,
// 10 ms). The gateway's own preference is a 1 s supervision timeout, so one second of lost
// packets ends the session; on a weak link in a busy 2.4 GHz band that is what made the lights
// drop every few minutes. Four seconds rides out a burst of interference.
constexpr uint16_t kIntervalMin = 24;   // 30 ms
constexpr uint16_t kIntervalMax = 40;   // 50 ms
constexpr uint16_t kLatency = 0;
constexpr uint16_t kSupervision = 400;  // 4 s
// A gateway request for a shorter timeout than this is refused and the session keeps ours.
constexpr uint16_t kMinSupervision = 200;  // 2 s
constexpr int8_t kTxPowerDbm = 9;          // the ESP32's maximum
constexpr uint16_t kMtu = 247;
constexpr uint32_t kBackoffMs[] = {0, 500, 1000, 2000, 4000, 8000, 15000};
constexpr uint8_t kRescanAfter = 3;  // consecutive failures before an attempt scans first
constexpr uint32_t kRssiEveryMs = 10000;
constexpr uint32_t kAdvertiserTtlMs = 300000;
constexpr uint32_t kWriteRetryMs = 200;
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
// Above the loop task's 1 so a busy web request cannot starve the session; it blocks on its
// queues almost all the time. Core 1, away from the WiFi and Bluetooth host tasks on core 0.
constexpr UBaseType_t kPriority = 2;
constexpr BaseType_t kCore = 1;

struct Rx {
  uint16_t len;
  uint8_t data[kRxMax];
};

struct AdvSlot {
  char text[18];
  int8_t rssi;
  int16_t unit;
  bool network;
  bool used;
  uint32_t seen;
};

Network *g_net = nullptr;
uint8_t g_address[6];
std::mutex g_model;
std::atomic<uint64_t> g_changed{0};
std::atomic<uint32_t> g_heartbeat{0};
std::atomic<bool> g_reconnect{false};
std::atomic<bool> g_pause{false};
std::atomic<bool> g_link_lost{false};
std::atomic<bool> g_target_seen{false};
std::atomic<int> g_disconnect_reason{0};
std::atomic<uint32_t> g_refused{0};
std::atomic<uint32_t> g_refused_timeout{0};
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
uint16_t g_origin = 1;
PendingCommands g_pending;
uint8_t g_failures_in_row = 0;
uint8_t g_bad_in_row = 0;
std::atomic<uint32_t> g_ready_since{0};
std::atomic<uint32_t> g_last_valid_rx{0};
uint32_t g_dropped_at = 0;
bool g_was_dropped = false;
uint32_t g_last_rssi = 0;
uint32_t g_logged_refusals = 0;
uint32_t g_logged_overflow = 0;

void beat() { g_heartbeat = millis(); }

void set_phase(Phase p) {
  std::lock_guard<std::mutex> hold(g_stats_lock);
  g_stats.phase = p;
}

// NimBLE reports HCI disconnect reasons offset by 0x200.
const char *reason_name(int reason) {
  switch (reason >= 0x200 && reason < 0x300 ? reason - 0x200 : -1) {
    case 0x08: return "supervision timeout: the radio lost the gateway";
    case 0x13: return "the gateway closed the connection";
    case 0x16: return "closed by this controller";
    case 0x22: return "link-layer response timeout";
    case 0x3b: return "connection parameters refused";
    case 0x3d: return "message integrity failure";
    case 0x3e: return "the connection was never established";
    default: return "other";
  }
}

void note(char *field, const char *fmt, va_list ap) {
  std::lock_guard<std::mutex> hold(g_stats_lock);
  vsnprintf(field, sizeof g_stats.last_failure, fmt, ap);
}

bool fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
bool fail(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  note(g_stats.last_failure, fmt, ap);
  va_end(ap);
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.failures++;
    logerror("mesh", "attempt failed: %s", g_stats.last_failure);
  }
  if (g_failures_in_row < 255) g_failures_in_row++;
  return false;
}

class ScanCallbacks : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice *d) override {
    if (!d->haveManufacturerData()) return;
    const std::string md = d->getManufacturerData();
    Advert a{};
    if (!parse_advert(reinterpret_cast<const uint8_t *>(md.data()), md.size(), g_address, a)) return;
    const std::string text = d->getAddress().toString();
    std::lock_guard<std::mutex> hold(g_stats_lock);
    AdvSlot *slot = nullptr;
    for (AdvSlot &s : g_adv) {
      if (s.used && text == s.text) slot = &s;
    }
    if (!slot) {
      for (AdvSlot &s : g_adv) {
        if (!slot && (!s.used || elapsed(millis(), s.seen, kAdvertiserTtlMs))) slot = &s;
      }
    }
    if (slot) {
      snprintf(slot->text, sizeof slot->text, "%s", text.c_str());
      slot->rssi = d->getRSSI();
      slot->unit = a.unit;
      slot->network = a.network;
      slot->used = true;
      slot->seen = millis();
    }
    if (a.network) {
      g_stats.gateway_rssi = d->getRSSI();
      if (d->isConnectable()) {
        g_target = d->getAddress();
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

  bool onConnParamsUpdateRequest(NimBLEClient *, const ble_gap_upd_params *p) override {
    if (p->supervision_timeout >= kMinSupervision) return true;
    g_refused_timeout = p->supervision_timeout;
    g_refused++;
    return false;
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
  std::lock_guard<std::mutex> hold(g_stats_lock);
  g_stats.pending = g_pending.count();
  g_stats.pending_dropped = g_pending.dropped();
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
  if (g_client->isConnected()) g_client->disconnect();
  // On a bad link the disconnect can take a whole supervision timeout, and NimBLE refuses the next
  // connect until it lands, even one an earlier call stopped waiting for.
  const uint32_t start = millis(), limit = kSupervision * 10u + 1000u;
  while (g_client->getConnHandle() != BLE_HS_CONN_HANDLE_NONE && !elapsed(millis(), start, limit)) {
    beat();
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  g_chr = nullptr;
}

bool scan() {
  set_phase(Phase::Scanning);
  g_target_seen = false;
  NimBLEScan *s = NimBLEDevice::getScan();
  if (!s->start(kScanMs, false, true)) return fail("the scan would not start");
  while (s->isScanning() && !g_target_seen && !g_pause) {
    beat();
    absorb_commands();
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  if (s->isScanning()) s->stop();
  s->clearResults();
  if (!g_target_seen) return fail("the network's address was not heard in a %us scan", (unsigned)(kScanMs / 1000));
  return true;
}

bool write(const uint8_t *data, size_t len) {
  const bool response = g_chr->canWrite();
  if (g_chr->writeValue(data, len, response)) return true;
  if (g_link_lost) return false;
  vTaskDelay(pdMS_TO_TICKS(kWriteRetryMs));
  return !g_link_lost && g_chr->writeValue(data, len, response);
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
  const uint32_t start = millis();
  if (!g_client->connect(target, true, false, true)) {
    return fail("connect to %s: error %d after %ums", target.toString().c_str(), g_client->getLastError(),
                (unsigned)(millis() - start));
  }
  NimBLERemoteService *svc = g_client->getService(NimBLEUUID(kServiceUuid));
  g_chr = svc ? svc->getCharacteristic(NimBLEUUID(kAuthCharUuid)) : nullptr;
  if (!g_chr) {
    for (NimBLERemoteService *s : g_client->getServices(true)) {
      if ((g_chr = s->getCharacteristic(NimBLEUUID(kAuthCharUuid))) != nullptr) break;
    }
  }
  if (!g_chr) return fail("connected, but the gateway has no Casambi characteristic");
  const NimBLEConnInfo info = g_client->getConnInfo();
  std::lock_guard<std::mutex> hold(g_stats_lock);
  g_stats.interval_us = info.getConnInterval() * 1250u;
  g_stats.supervision_ms = info.getConnTimeout() * 10u;
  g_stats.mtu = info.getMTU();
  return true;
}

bool handshake() {
  set_phase(Phase::Handshake);
  const uint32_t start = millis();
  NimBLEAttValue first = g_chr->readValue();
  if (first.size() == 0) return fail("the first read of the gateway returned nothing");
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
  if (rx.len < kHeaderLen + kMacLen || decrypt_and_verify(g_key, nonce, rx.data, rx.len, body, sizeof body) < 0) {
    return fail("authentication refused: is the stored network key current?");
  }
  g_out_counter = 2;
  g_origin = 1;
  logline("mesh", "handshake with unit %u in %ums", g_info.unit, (unsigned)(millis() - start));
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
  g_origin++;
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

void handle(const Rx &rx) {
  uint8_t nonce[16], body[kRxMax];
  int n = -1;
  if (rx.len >= kHeaderLen + kMacLen) {
    incoming_nonce(g_info.nonce, rx.data, nonce);
    n = decrypt_and_verify(g_key, nonce, rx.data, rx.len, body, sizeof body);
  }
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.packets_in++;
    if (n < 1) g_stats.bad_packets++;
  }
  if (n < 1) {
    if (g_bad_in_row < 255) g_bad_in_row++;
    return;
  }
  g_bad_in_row = 0;
  g_last_valid_rx = millis();
  if (body[0] != static_cast<uint8_t>(Packet::UnitState)) return;  // switch events, config echoes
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
  const uint32_t refused = g_refused;
  if (refused != g_logged_refusals) {
    g_logged_refusals = refused;
    logline("mesh", "refused the gateway's request for a %ums supervision timeout (%u so far)",
            (unsigned)(g_refused_timeout * 10), (unsigned)refused);
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.refused_param_requests = refused;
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
  g_ready = true;
  {
    std::lock_guard<std::mutex> hold(g_stats_lock);
    g_stats.sessions++;
    if (g_was_dropped) g_stats.last_reconnect_ms = millis() - g_dropped_at;
    logline("mesh", "ready: interval %ums, timeout %ums, mtu %u%s", (unsigned)(g_stats.interval_us / 1000),
            (unsigned)g_stats.supervision_ms, g_stats.mtu, g_was_dropped ? ", after a drop" : "");
    if (g_was_dropped) logline("mesh", "back %ums after the drop", (unsigned)g_stats.last_reconnect_ms);
  }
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
    absorb_commands();
    // One command per pass, notifications drained between them: the gateway answers each with
    // unit states, and a burst written back to back would overflow g_rx.
    if (xQueueReceive(g_rx, &rx, g_pending.count() ? 0 : pdMS_TO_TICKS(20)) == pdTRUE) {
      handle(rx);
      while (xQueueReceive(g_rx, &rx, 0) == pdTRUE) handle(rx);
    }
    Command c;
    if (!g_link_lost && g_pending.pop(millis(), c) && !execute(c)) {
      g_pending.push(c);
      return g_link_lost ? End::Dropped : End::WriteFailed;
    }
    if (elapsed(millis(), g_last_rssi, kRssiEveryMs)) {
      g_last_rssi = millis();
      const int rssi = g_client->getRssi();
      std::lock_guard<std::mutex> hold(g_stats_lock);
      g_stats.link_rssi = rssi;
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
  std::lock_guard<std::mutex> hold(g_stats_lock);
  g_stats.link_rssi = 0;
  if (lasted > g_stats.longest_session_ms) g_stats.longest_session_ms = lasted;
  char *text = g_stats.last_disconnect;
  const size_t cap = sizeof g_stats.last_disconnect;
  switch (end) {
    case End::Asked:
      return;
    case End::Dropped:
      snprintf(text, cap, "%s (0x%x) after %us", reason_name(reason), reason, secs);
      break;
    case End::Desynchronised:
      snprintf(text, cap, "session desynchronised: %u bad MACs in a row, after %us", (unsigned)kDesyncAfter, secs);
      break;
    case End::WriteFailed:
      snprintf(text, cap, "a write failed on a live link; hung up after %us", secs);
      break;
  }
  if (end != End::WriteFailed) g_stats.drops++;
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
    const bool rescan = !have_target || (g_failures_in_row > 0 && g_failures_in_row % kRescanAfter == 0);
    bool backoff = true;
    if ((!rescan || scan()) && connect() && handshake()) {
      const End end = serve();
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
  g_stats.gateway_unit = -1;
  g_rx = xQueueCreate(kRxDepth, sizeof(Rx));
  g_cmd = xQueueCreate(kCmdDepth, sizeof(Command));
  NimBLEDevice::init("casambi-controller");
  NimBLEDevice::setPower(kTxPowerDbm);
  NimBLEDevice::setMTU(kMtu);
  NimBLEScan *s = NimBLEDevice::getScan();
  s->setScanCallbacks(&g_scan_callbacks, true);  // every advertisement: the RSSI stays current
  s->setActiveScan(false);
  s->setInterval(100);
  s->setWindow(50);  // half the time: WiFi shares the radio
  g_client = NimBLEDevice::createClient();
  g_client->setClientCallbacks(&g_client_callbacks, false);
  g_client->setConnectionParams(kIntervalMin, kIntervalMax, kLatency, kSupervision);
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
    if (!s.used || elapsed(now, s.seen, kAdvertiserTtlMs) || n == cap) continue;
    Advertiser &a = out[n++];
    memcpy(a.address, s.text, sizeof a.address);
    a.address[sizeof a.address - 1] = '\0';
    a.rssi = s.rssi;
    a.unit = s.unit;
    a.network = s.network;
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

ModelLock::ModelLock() { g_model.lock(); }
ModelLock::~ModelLock() { g_model.unlock(); }

}  // namespace casambi::mesh

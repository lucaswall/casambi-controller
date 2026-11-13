// casambi-controller: a Casambi lighting network on Home Assistant, from an ESP32 placed among the
// lights. The network document (keys, units, scenes) comes from the Casambi cloud once and lives
// in flash; after that the board needs only its WiFi and the Bluetooth mesh.
//
// The mesh session runs in its own task (src/mesh.cpp). This loop runs WiFi and OTA, the web page,
// MQTT, the daily cloud check, and a watchdog over that task, which watches this loop in turn.

#include <Arduino.h>
#include <esp_ota_ops.h>
#include <esp_bt.h>
#include <esp_system.h>

#include <cstring>
#include <memory>
#include <new>

#include "build_info.h"
#include "casambi_protocol.h"
#include "cloud.h"
#include "cloud_schedule.h"
#include "ecdh.h"
#include "ha_mqtt.h"
#include "log.h"
#include "mesh.h"
#include "net.h"
#include "network_doc.h"
#include "restart.h"
#include "secrets.h"
#include "store.h"
#include "timing.h"
#include "web.h"

using namespace casambi;

// The name on DHCP and mDNS: http://casambi-controller.local/ and `make ota`.
static constexpr char kHostname[] = "casambi-controller";
// The on-board LED of the Wemos ESP32 boards and most ESP32 DevKits, lit when high. Steady: the
// mesh session is up. Slow blink: WiFi is up, the mesh is not. Fast blink: no WiFi.
static constexpr uint8_t kLed = 2;
static constexpr uint32_t kSlowBlinkMs = 1000;
static constexpr uint32_t kFastBlinkMs = 200;
// A mesh task that has not gone round its loop in this long is stuck in something that will not
// return; every blocking call it makes is bounded well below this.
static constexpr uint32_t kMeshStuckMs = 120000;
// An OTA image is on probation this long: time for the first scan, connection and handshake.
static constexpr uint32_t kProbationMs = 60000;

// The model, shared with the mesh task. Static: ~15 KB, and it lives as long as the program.
static Network network;
static bool network_loaded = false;
static uint8_t address[6];
static bool address_ok = false;

static char cloud_text[176] = "not fetched yet";
static CloudSchedule schedule;
static bool cloud_asked = false;
// A refused key asks the cloud at most this often: each fetch holds this loop for up to 90 s.
static constexpr uint32_t kAutoRefreshMs = 60UL * 60 * 1000;
static bool refresh_taken = false;
static uint32_t refresh_taken_at = 0;

static bool p256_ok = false;
static bool image_kept = false;

static uint32_t last_toggle = 0;
static bool led_on = false;

static const char *reset_reason() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:   return "power-on";
    case ESP_RST_EXT:       return "external";
    case ESP_RST_SW:        return "software";
    case ESP_RST_PANIC:     return "PANIC";
    case ESP_RST_INT_WDT:   return "INT WATCHDOG";
    case ESP_RST_TASK_WDT:  return "TASK WATCHDOG";
    case ESP_RST_WDT:       return "OTHER WATCHDOG";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    case ESP_RST_BROWNOUT:  return "BROWNOUT";
    case ESP_RST_SDIO:      return "sdio";
    default:                return "unknown";
  }
}

// The Bluetooth session is ended first, so the unit frees its slot now rather than after a
// supervision timeout. hang_up() waits at most the longest supervision timeout plus a second.
static constexpr uint32_t kHangUpWaitMs = 8000;
// Long enough for the API's reply to leave before the radio goes.
static constexpr uint32_t kRebootDelayMs = 500;
static bool reboot_asked = false;
static uint32_t reboot_asked_at = 0;

[[noreturn]] static void reboot_cleanly(const char *why) {
  mesh::pause();
  const uint32_t start = millis();
  while (mesh::started() && mesh::stats().phase != mesh::Phase::Paused && !elapsed(millis(), start, kHangUpWaitMs)) {
    mesh::loop_beat();
    delay(20);
  }
  restart::now(why);
}

static const char *cloud_status() { return cloud_text; }
// Signed before the choice: a uint32_t branch would turn the -1 into 4294967295.
static int64_t cloud_age_s() { return schedule.done ? static_cast<int64_t>((millis() - schedule.ok_at) / 1000) : -1; }
static void refresh_network() { cloud_asked = true; }

static bool use_network(const JsonDocument &doc) {
  if (const char *bad = load_network(doc.as<JsonVariantConst>(), network)) {
    logerror("network", "network unusable: %s", bad);
    return false;
  }
  logline("network", "\"%s\" revision %u: %u units, %u fixture types, %u scenes, %u groups", network.name,
          (unsigned)network.revision, network.nunits, network.ntypes, network.nscenes, network.ngroups);
  if (network.groups_skipped) {
    logerror("network", "%u groups skipped: past %u, or an id outside 1-255 or taken", network.groups_skipped,
             kMaxGroups);
  }
  if (network.protocol > kMaxTestedProtocol) {
    logerror("network", "protocol %u is newer than any tested (%u)", network.protocol, kMaxTestedProtocol);
  }
  return true;
}

// True when the stored document predates what this firmware reads from the cloud.
static bool stale_doc = false;

static bool load_stored() {
  JsonDocument doc;
  if (!store::load(doc) || !use_network(doc)) return false;
  stale_doc = !doc_current(doc.as<JsonVariantConst>());
  return true;
}

// A cloud check that needs the heap Bluetooth would hold: this boot checks first. Bounded, so a
// WiFi or cloud outage cannot keep the lights' link down.
static bool hold_mesh = false;
static constexpr uint32_t kHoldMeshMs = 120000;

static void start_mesh() {
  if (hold_mesh || !address_ok || !network_loaded || mesh::started()) return;
  mesh::begin(&network, address);
}

static void release_mesh(const char *why) {
  if (!hold_mesh) return;
  hold_mesh = false;
  logline("boot", "starting Bluetooth: %s", why);
  start_mesh();
}

static void cloud_failed(const char *why) {
  schedule.failed(millis(), network_loaded);
  snprintf(cloud_text, sizeof cloud_text, "failed: %s", why);
  logerror("cloud", "%s", why);
  release_mesh("the cloud check failed; the stored network is used");
}

// Before the reboot: after it only the new revision is at hand, and what left cannot be seen in it.
static void retract_gone(const JsonDocument &doc) {
  std::unique_ptr<Network> fresh(new (std::nothrow) Network);
  if (!fresh) {
    logerror("cloud", "no memory to compare the networks: entities that left stay in Home Assistant");
    return;
  }
  if (!load_network(doc.as<JsonVariantConst>(), *fresh)) ha_mqtt::retract(*fresh);
}

// Blocks for a few seconds of HTTPS. A changed network is only ever picked up by a reboot: the
// mesh task and MQTT hold pointers into the model, and a fresh start re-announces everything.
// What a TLS session needs beside everything else: two 16 KB record buffers and the handshake.
// Measured on the board: a fetch that started below these starved the heap.
static constexpr uint32_t kTlsFreeMin = 55000;
static constexpr uint32_t kTlsBlockMin = 20000;
// Arduino-ESP32 3.3's NetworkManager::hostByName clears lwIP's DNS cache without the TCPIP core lock
// on its first call after an address appears. With SNTP's own lookup still pending, that lookup's
// callback then runs on this task and lwIP asserts ("Required to lock TCPIP core functionality",
// udp_new_ip_type): seen on the board, a fetch-first boot that panicked. The first HTTPS request
// waits for NTP to answer, when no lookup is pending, or this long after WiFi came up.
static constexpr uint32_t kDnsSettleMs = 15000;

static void check_cloud() {
  // Before an OTA image is kept, the reboot a changed network takes would roll the image back.
  if (network_loaded && !image_kept && !hold_mesh) return;
  // After net::loop() has seen WiFi up: OTA, mDNS and the clock start there, not hours later.
  if (!net::ota_ready() || !net::connected() || !address_ok || !schedule.due(millis(), cloud_asked, network_loaded)) return;
  if (!net::clock_trusted() && net::up_ms() < kDnsSettleMs) return;
  // Beside Bluetooth only with the heap a TLS session needs. A check that must happen reboots to
  // run before Bluetooth starts; a routine one waits for that or for a boot.
  if (mesh::started() && (ESP.getFreeHeap() < kTlsFreeMin || ESP.getMaxAllocHeap() < kTlsBlockMin)) {
    const unsigned free_kb = ESP.getFreeHeap() / 1024, block_kb = ESP.getMaxAllocHeap() / 1024;
    if (cloud_asked) {
      logline("cloud", "%u KB free, largest block %u KB beside Bluetooth: rebooting to check before it starts", free_kb,
              block_kb);
      restart::fetch_first_next_boot();
      reboot_cleanly("a cloud check needs the memory Bluetooth holds");
    }
    schedule.postpone(millis());
    snprintf(cloud_text, sizeof cloud_text,
             "routine check skipped: %u KB free, largest block %u KB beside Bluetooth; Fetch reboots to check",
             free_kb, block_kb);
    logline("cloud", "%s", cloud_text);
    return;
  }
  cloud_asked = false;
  logline("cloud", "checking the network (holding revision %u)", (unsigned)network.revision);
  const uint32_t started = millis();
  // Without Bluetooth yet, WiFi need not doze: each TLS round trip would wait for a beacon.
  const bool awake = !mesh::started();
  if (awake) net::modem_sleep(false);
  JsonDocument doc;
  char why[160] = "";
  // Revision 0 asks for the whole network: a stale document would otherwise stay UPTODATE.
  const cloud::Result r = cloud::fetch(CASAMBI_ADDRESS, CASAMBI_PASSWORD, network_loaded && !stale_doc ? network.revision : 0,
                                       network_loaded ? network.id : "", doc, why, sizeof why);
  if (awake) net::modem_sleep(true);
  // The fetch is the deepest the loop task's 8 KB stack goes, and TLS needs one large block.
  logline("cloud", "took %u ms; largest free block %u B, loop stack never below %u B free",
          (unsigned)(millis() - started), (unsigned)ESP.getMaxAllocHeap(), (unsigned)uxTaskGetStackHighWaterMark(nullptr));
  if (r == cloud::Result::Failed) {
    cloud_failed(why);
    return;
  }
  if (r == cloud::Result::Unchanged) {
    schedule.succeeded(millis());
    snprintf(cloud_text, sizeof cloud_text, "up to date at revision %u", (unsigned)network.revision);
    logline("cloud", "%s", cloud_text);
    release_mesh("the stored network is up to date");
    return;
  }
  doc["format"] = kDocFormat;
  const bool stored = store::save(doc);
  if (network_loaded) {
    if (!stored) {
      cloud_failed("the new network could not be stored");
      return;
    }
    retract_gone(doc);
    if (stale_doc && (doc["network"]["revision"] | 0u) == network.revision) {
      logline("cloud", "stored the whole network again in this firmware's format; rebooting to load it");
      reboot_cleanly("the stored network was refreshed for this firmware");
    }
    logline("cloud", "the network changed; rebooting to load it");
    reboot_cleanly("the network changed in the cloud");
  }
  // From RAM, not from flash: a flash that would not take it need not keep the mesh from starting.
  network_loaded = use_network(doc);
  if (!network_loaded) {
    cloud_failed("the fetched network did not load");
    return;
  }
  schedule.succeeded(millis());
  snprintf(cloud_text, sizeof cloud_text,
           stored ? "fetched revision %u" : "fetched revision %u, but storing it failed: it is fetched again after a reboot",
           (unsigned)network.revision);
  start_mesh();
  ha_mqtt::announce_again();
}

// Casambi revokes keys on any password or role change, and the cloud then has the new ones. The
// request waits in the mesh task until its hour is up rather than being dropped.
static void refresh_on_refusal() {
  if (refresh_taken && !elapsed(millis(), refresh_taken_at, kAutoRefreshMs)) return;
  if (!mesh::take_refresh_request()) return;
  refresh_taken = true;
  refresh_taken_at = millis();
  cloud_asked = true;
}

// The core accepts every OTA image before setup() unless told to wait. Waiting, the bootloader
// goes back to the previous image if this one restarts before it is kept.
extern "C" bool verifyRollbackLater() { return true; }

static void keep_running_image(const char *why) {
  image_kept = true;
  esp_ota_img_states_t state;
  if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
      state == ESP_OTA_IMG_PENDING_VERIFY) {
    esp_ota_mark_app_valid_cancel_rollback();
    logline("ota", "the new image is kept (%s); no rollback from here", why);
  }
}

// Kept once it can take the next OTA, its handshake crypto works, and it has lasted.
static void keep_image() {
  if (image_kept || !p256_ok || !net::ota_ready() || millis() < kProbationMs) return;
  keep_running_image("it has lasted");
}

// An upload overwrites the other slot, the image a rollback would go back to, so the running one
// becomes the fallback; it has just shown it can take an OTA. Runs before any flash is written.
static void ota_starting() {
  if (!image_kept) keep_running_image("an OTA is starting");
  mesh::pause();
}

static bool on_probation() {
  esp_ota_img_states_t state;
  return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
         state == ESP_OTA_IMG_PENDING_VERIFY;
}

// Asked for over the web API. An image still on probation is kept first when it would be kept
// anyway but for its 60 s: whoever asked expects this image back, and it is answering requests.
static const char *ask_reboot() {
  reboot_asked = true;
  reboot_asked_at = millis();
  if (on_probation() && !(p256_ok && net::ota_ready())) {
    return "rebooting; this image is on probation and has not passed its checks, so the previous one comes back";
  }
  return "rebooting into this image";
}

static void reboot_if_asked() {
  if (!reboot_asked || !elapsed(millis(), reboot_asked_at, kRebootDelayMs)) return;
  if (!image_kept && on_probation() && p256_ok && net::ota_ready()) keep_running_image("a reboot was asked for");
  logline("boot", "rebooting: asked for over the web API");
  reboot_cleanly("asked for over the web API");
}

static web::BootFacts boot_facts() { return {p256_ok, image_kept, network_loaded, address_ok}; }

static void led() {
  const uint32_t now = millis();
  if (mesh::ready()) {
    digitalWrite(kLed, HIGH);
  } else if (elapsed(now, last_toggle, net::connected() ? kSlowBlinkMs : kFastBlinkMs)) {
    last_toggle = now;
    led_on = !led_on;
    digitalWrite(kLed, led_on ? HIGH : LOW);
  }
}

void setup() {
  restart::begin();
  // Only BLE is used: the controller's Classic memory goes back to the heap, which TLS needs.
  const uint32_t heap_before = ESP.getFreeHeap();
  const esp_err_t classic = esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);
  Serial.begin(115200);
  pinMode(kLed, OUTPUT);
  digitalWrite(kLed, LOW);
  Serial.println();
  Serial.println(F("=== casambi-controller ==="));
  logline("boot", "build %s, host %s", build_stamp(), kHostname);
  logline("boot", "%s rev %d, flash %u, heap %u, reset reason: %s%s%s%s, boot %u since power-on", ESP.getChipModel(),
          ESP.getChipRevision(), (unsigned)ESP.getFlashChipSize(), (unsigned)ESP.getFreeHeap(), reset_reason(),
          *restart::cause() ? " (" : "", restart::cause(), *restart::cause() ? ")" : "", (unsigned)restart::boots());
  logline("boot", "Classic Bluetooth memory: %s, heap %u -> %u", classic == ESP_OK ? "released" : esp_err_to_name(classic),
          (unsigned)heap_before, (unsigned)ESP.getFreeHeap());
  p256_ok = ecdh::self_test();
  if (p256_ok) {
    logline("boot", "P-256 self-test passed");
  } else {
    logerror("boot", "P-256 self-test FAILED: the handshake cannot work on this build");
  }

  address_ok = parse_address(CASAMBI_ADDRESS, address);
  if (!address_ok) logerror("boot", "CASAMBI_ADDRESS in secrets.h is not a Bluetooth address");
  store::begin();
  network_loaded = load_stored();
  if (!network_loaded) logline("boot", "no stored network: fetching it from the cloud once WiFi is up");
  if (network_loaded && stale_doc) {
    logline("boot", "the stored network predates this firmware's format %u: fetching the whole network once",
            (unsigned)kDocFormat);
    cloud_asked = true;
  }
  if (network_loaded && restart::fetch_first()) {
    hold_mesh = true;
    cloud_asked = true;
    logline("boot", "checking the cloud before Bluetooth starts, %u s at most", (unsigned)(kHoldMeshMs / 1000));
  }
  if (network_loaded) {
    snprintf(cloud_text, sizeof cloud_text, "using the stored revision %u; cloud not checked yet",
             (unsigned)network.revision);
  }

  net::begin(kHostname, WIFI_SSID, WIFI_PASSWORD, OTA_PASSWORD, ota_starting);
  web::begin(kHostname, build_stamp(), &network,
             {reset_reason, cloud_status, cloud_age_s, refresh_network, ask_reboot, boot_facts});
  ha_mqtt::begin(MQTT_HOST, MQTT_PORT, MQTT_USER, MQTT_PASSWORD, build_stamp(), kHostname, &network);
  start_mesh();
}

void loop() {
  mesh::loop_beat();
  net::loop();  // before web: OTA starts mDNS, which the web server then advertises on
  web::loop();
  ha_mqtt::loop();
  refresh_on_refusal();
  check_cloud();
  if (hold_mesh && millis() > kHoldMeshMs) release_mesh("the cloud check did not run in time");
  keep_image();
  reboot_if_asked();
  led();
  const uint32_t stuck = mesh::heartbeat_age_ms();
  // Signed: a beat newer than the clock read is a negative age, not a stuck task.
  if (mesh::started() && static_cast<int32_t>(stuck) > static_cast<int32_t>(kMeshStuckMs)) {
    logerror("boot", "the mesh task has not run for %us; restarting", (unsigned)(stuck / 1000));
    restart::now("the mesh task stalled");
  }
}

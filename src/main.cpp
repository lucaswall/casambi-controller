// casambi-controller: a Casambi lighting network on Home Assistant, from an ESP32 placed among the
// lights. The network document (keys, units, scenes) comes from the Casambi cloud once and lives
// in flash; after that the board needs only its WiFi and the Bluetooth mesh.
//
// The mesh session runs in its own task (src/mesh.cpp). This loop runs WiFi and OTA, the web page,
// MQTT, the daily cloud check, and a watchdog over that task.

#include <Arduino.h>
#include <esp_system.h>

#include <cstring>
#include <memory>

#include "build_info.h"
#include "casambi_protocol.h"
#include "cloud.h"
#include "ecdh.h"
#include "ha_mqtt.h"
#include "log.h"
#include "mesh.h"
#include "net.h"
#include "network_doc.h"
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
static constexpr uint32_t kCloudEveryMs = 24UL * 60 * 60 * 1000;
static constexpr uint32_t kCloudRetryMs = 60000;
// A mesh task that has not gone round its loop in this long is stuck in something that will not
// return; every blocking call it makes is bounded well below this.
static constexpr uint32_t kMeshStuckMs = 120000;

// The model, shared with the mesh task. Static: ~11 KB, and it lives as long as the program.
static Network network;
static bool network_loaded = false;
static uint8_t address[6];
static bool address_ok = false;

static char cloud_text[112] = "not fetched yet";
static uint32_t cloud_at = 0;
static bool cloud_done = false;
static bool cloud_asked = false;
static uint32_t cloud_last_try = 0;
static bool cloud_tried = false;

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

static const char *cloud_status() { return cloud_text; }
static int64_t cloud_age_s() { return cloud_done ? (millis() - cloud_at) / 1000 : -1; }
static void refresh_network() { cloud_asked = true; }

static bool load_from_store() {
  JsonDocument doc;
  if (!store::load(doc)) return false;
  if (const char *bad = load_network(doc.as<JsonVariantConst>(), network)) {
    logerror("network", "stored network unusable: %s", bad);
    return false;
  }
  logline("network", "\"%s\" revision %u: %u units, %u fixture types, %u scenes", network.name,
          (unsigned)network.revision, network.nunits, network.ntypes, network.nscenes);
  if (network.protocol > kMaxTestedProtocol) {
    logerror("network", "protocol %u is newer than any tested (%u)", network.protocol, kMaxTestedProtocol);
  }
  return true;
}

static void start_mesh() {
  if (!address_ok || !network_loaded || mesh::started()) return;
  mesh::begin(&network, address);
}

// Blocks for a few seconds of HTTPS. A changed network is only ever picked up by a reboot: the
// mesh task and MQTT hold pointers into the model, and a fresh start re-announces everything.
static void check_cloud() {
  const bool due = cloud_asked || !cloud_tried ||
                   (!network_loaded && elapsed(millis(), cloud_last_try, kCloudRetryMs)) ||
                   (cloud_done && elapsed(millis(), cloud_at, kCloudEveryMs)) ||
                   (!cloud_done && elapsed(millis(), cloud_last_try, kCloudRetryMs));
  if (!due || !net::connected() || !net::clock_trusted() || !address_ok) return;
  cloud_asked = false;
  cloud_tried = true;
  cloud_last_try = millis();
  logline("cloud", "checking the network (holding revision %u)", (unsigned)network.revision);
  JsonDocument doc;
  char why[96] = "";
  const cloud::Result r = cloud::fetch(CASAMBI_ADDRESS, CASAMBI_PASSWORD, network_loaded ? network.revision : 0, doc,
                                       why, sizeof why);
  if (r == cloud::Result::Failed) {
    snprintf(cloud_text, sizeof cloud_text, "failed: %s", why);
    logerror("cloud", "%s", why);
    return;
  }
  cloud_done = true;
  cloud_at = millis();
  if (r == cloud::Result::Unchanged) {
    snprintf(cloud_text, sizeof cloud_text, "up to date at revision %u", (unsigned)network.revision);
    logline("cloud", "%s", cloud_text);
    return;
  }
  if (!store::save(doc)) {
    snprintf(cloud_text, sizeof cloud_text, "failed: the new network could not be stored");
    return;
  }
  if (network_loaded) {
    logline("cloud", "the network changed; rebooting to load it");
    delay(500);
    ESP.restart();
  }
  network_loaded = load_from_store();
  snprintf(cloud_text, sizeof cloud_text, network_loaded ? "fetched revision %u" : "fetched, but it did not load",
           (unsigned)network.revision);
  if (network_loaded) {
    start_mesh();
    ha_mqtt::announce_again();
  }
}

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
  Serial.begin(115200);
  pinMode(kLed, OUTPUT);
  digitalWrite(kLed, LOW);
  Serial.println();
  Serial.println(F("=== casambi-controller ==="));
  logline("boot", "build %s, host %s", build_stamp(), kHostname);
  logline("boot", "%s rev %d, flash %u, heap %u, reset reason: %s", ESP.getChipModel(), ESP.getChipRevision(),
          (unsigned)ESP.getFlashChipSize(), (unsigned)ESP.getFreeHeap(), reset_reason());
  if (ecdh::self_test()) {
    logline("boot", "P-256 self-test passed");
  } else {
    logerror("boot", "P-256 self-test FAILED: the handshake cannot work on this build");
  }

  address_ok = parse_address(CASAMBI_ADDRESS, address);
  if (!address_ok) logerror("boot", "CASAMBI_ADDRESS in secrets.h is not a Bluetooth address");
  store::begin();
  network_loaded = load_from_store();
  if (!network_loaded) logline("boot", "no stored network: fetching it from the cloud once WiFi is up");
  if (network_loaded) {
    snprintf(cloud_text, sizeof cloud_text, "using the stored revision %u; cloud not checked yet",
             (unsigned)network.revision);
  }

  net::begin(kHostname, WIFI_SSID, WIFI_PASSWORD, OTA_PASSWORD, [] { mesh::pause(); });
  web::begin(kHostname, build_stamp(), &network, {reset_reason, cloud_status, cloud_age_s, refresh_network});
  ha_mqtt::begin(MQTT_HOST, MQTT_PORT, MQTT_USER, MQTT_PASSWORD, build_stamp(), &network);
  start_mesh();
}

void loop() {
  net::loop();  // before web: OTA starts mDNS, which the web server then advertises on
  web::loop();
  ha_mqtt::loop();
  check_cloud();
  led();
  const uint32_t stuck = mesh::heartbeat_age_ms();
  // Signed: a beat newer than the clock read is a negative age, not a stuck task.
  if (mesh::started() && static_cast<int32_t>(stuck) > static_cast<int32_t>(kMeshStuckMs)) {
    logerror("boot", "the mesh task has not run for %us; restarting", (unsigned)(stuck / 1000));
    delay(500);
    ESP.restart();
  }
}

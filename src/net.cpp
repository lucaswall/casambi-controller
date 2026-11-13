#include "net.h"

#include <Arduino.h>
#include <ArduinoOTA.h>
#include <WiFi.h>
#include <esp_wifi.h>

#include <atomic>
#include <ctime>

#include "log.h"
#include "restart.h"

namespace casambi::net {
namespace {

constexpr const char *kNtpPrimary = "pool.ntp.org";
constexpr const char *kNtpSecondary = "time.google.com";
// Any time after the firmware was written: before NTP answers the clock reads 1970.
constexpr time_t kEpochSane = 1767225600;  // 2026-01-01
// At its final spot the board is reached only over WiFi, so a link that never comes back must not
// strand it: the station is kicked every kKickMs while down, and the board restarts after
// kRestartMs. Seen on hardware: the link dropped and auto-reconnect had not restored it 20 minutes later.
constexpr uint32_t kKickMs = 90 * 1000;
constexpr uint32_t kRestartMs = 10 * 60 * 1000;

const char *g_hostname = "";
const char *g_ota_password = "";
void (*g_on_ota_start)() = nullptr;
bool g_ota_ready = false;
bool g_ota_started = false;
bool g_was_up = false;
bool g_clock_logged = false;
char g_ip[16] = "";
std::atomic<uint32_t> g_down_since{0};  // millis() when the link was lost, or boot; meaningless while up
std::atomic<bool> g_stopped{false};     // radio_off(): down on purpose, for a test
uint32_t g_last_kick = 0;
uint32_t g_kicks = 0;
bool g_sntp_started = false;

void watch_down() {
  if (g_stopped) return;
  const uint32_t now = millis();
  const uint32_t down = now - g_down_since;
  if (down >= kRestartMs) {
    logerror("wifi", "down for %us; restarting", static_cast<unsigned>(down / 1000));
    restart::now("WiFi stayed down for 10 minutes");
  }
  if (down >= kKickMs && now - g_last_kick >= kKickMs) {
    g_last_kick = now;
    ++g_kicks;
    logerror("wifi", "down for %us; asking the station to reconnect (kick %u)", static_cast<unsigned>(down / 1000),
             static_cast<unsigned>(g_kicks));
    WiFi.reconnect();
  }
}

// Arduino-ESP32 3.3's NetworkManager::hostByName clears lwIP's DNS cache without the TCPIP core
// lock on its first call after the board gets an address. A lookup still pending then (SNTP's) has
// its callback run on the calling task, and lwIP asserts in udp_new_ip_type ("Required to lock
// TCPIP core functionality"): two fetch-first boots panicked so on the board. So the first lookup
// runs before SNTP exists, with nothing pending, and SNTP starts after it and keeps re-syncing.
void start_sntp() {
  IPAddress ignored;
  WiFi.hostByName(kNtpPrimary, ignored);
  configTime(0, 0, kNtpPrimary, kNtpSecondary);
  g_sntp_started = true;
}

void arm_ota() {
  ArduinoOTA.setHostname(g_hostname);
  ArduinoOTA.setPassword(g_ota_password);
  ArduinoOTA.onStart([] {
    logline("ota", "start");
    g_ota_started = true;
    if (g_on_ota_start) g_on_ota_start();
  });
  ArduinoOTA.onEnd([] {
    logline("ota", "done, rebooting");
    restart::note("an OTA update");  // ArduinoOTA restarts by itself
  });
  // Once started, the mesh is paused for good, so a failed upload reboots (the new image is never
  // activated). Not before: a wrong password from any host on the LAN must not reboot the board.
  ArduinoOTA.onError([](ota_error_t e) {
    logerror("ota", "error %u%s", static_cast<unsigned>(e), g_ota_started ? ", rebooting" : "");
    if (!g_ota_started) return;
    restart::now("an OTA upload failed");
  });
  ArduinoOTA.begin();  // also starts mDNS as <hostname>.local
  g_ota_ready = true;
  logline("ota", "ready at %s.local", g_hostname);
}

}  // namespace

void begin(const char *hostname, const char *ssid, const char *password, const char *ota_password,
           void (*on_ota_start)()) {
  g_hostname = hostname;
  g_ota_password = ota_password;
  g_on_ota_start = on_ota_start;
  g_down_since = millis();
  WiFi.persistent(false);  // credentials come from secrets.h; nothing to keep in NVS
  WiFi.setHostname(hostname);  // before mode(): the core applies it when the interface starts
  WiFi.mode(WIFI_STA);
  // Modem sleep stays on: ESP-IDF requires it while Bluetooth shares the radio.
  WiFi.setSleep(true);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid, password);
  logline("wifi", "connecting as %s", hostname);
}

void loop() {
  const bool up = connected();
  if (up != g_was_up) {
    g_was_up = up;
    if (up) {
      if (!g_sntp_started) start_sntp();
      snprintf(g_ip, sizeof g_ip, "%s", WiFi.localIP().toString().c_str());
      logline("wifi", "up, ip %s, rssi %d dBm, channel %d, BSSID %s", g_ip, static_cast<int>(WiFi.RSSI()),
              static_cast<int>(WiFi.channel()), WiFi.BSSIDstr().c_str());
    } else {
      g_ip[0] = '\0';
      g_down_since = millis();
      // The station reconnects on its own; mDNS and the OTA listener come back with it.
      logerror("wifi", "lost, reconnecting");
    }
  }
  if (!up) watch_down();
  if (up && !g_ota_ready) arm_ota();
  if (g_ota_ready) ArduinoOTA.handle();
  if (!g_clock_logged && clock_trusted()) {
    g_clock_logged = true;
    logline("clock", "NTP answered, unix %lld", static_cast<long long>(time(nullptr)));
  }
}

bool connected() { return WiFi.status() == WL_CONNECTED; }

// RSSI reads as a positive nonsense value while unassociated.
int32_t rssi() { return connected() ? WiFi.RSSI() : 0; }

const char *ip() { return g_ip; }

bool clock_trusted() { return time(nullptr) >= kEpochSane; }

bool ota_ready() { return g_ota_ready; }

void modem_sleep(bool on) { WiFi.setSleep(on); }

uint32_t down_ms() { return connected() ? 0 : millis() - g_down_since; }

uint32_t kicks() { return g_kicks; }


bool radio_off() {
  g_stopped = true;
  return esp_wifi_stop() == ESP_OK;
}

bool radio_on() {
  g_down_since = millis();
  g_stopped = false;
  return esp_wifi_start() == ESP_OK && esp_wifi_connect() == ESP_OK;
}

}  // namespace casambi::net

#pragma once
// WiFi, OTA and the wall clock together: OTA and NTP both need the link. The clock is for times
// shown to people; TLS does not wait for it, since this build's mbedTLS never checks dates.

#include <cstdint>

namespace casambi::net {

// hostname names the board on DHCP and mDNS (<hostname>.local) and must outlive the program.
// on_ota_start runs once an upload begins, before flash is written; a reboot follows either way.
void begin(const char *hostname, const char *ssid, const char *password, const char *ota_password,
           void (*on_ota_start)());
void loop();

bool connected();
int32_t rssi();
const char *ip();  // "" while down
bool clock_trusted();  // NTP has answered since boot
bool ota_ready();
// For tests only: the Wi-Fi radio stopped (esp_wifi_stop) and started again, reconnecting. From any
// task; the board is unreachable in between. False: the IDF call failed.
bool radio_off();
bool radio_on();
// Off only while Bluetooth is not running: ESP-IDF requires modem sleep once it shares the radio.
void modem_sleep(bool on);      // the OTA listener is up

}  // namespace casambi::net

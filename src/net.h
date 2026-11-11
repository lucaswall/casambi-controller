#pragma once
// WiFi, OTA and the wall clock together: OTA and NTP both need the link, and the clock exists
// for one reason — the cloud's TLS certificate cannot be checked against 1970.

#include <cstdint>

namespace casambi::net {

// hostname names the board on DHCP and mDNS (<hostname>.local) and must outlive the program.
// on_ota_start runs once an upload begins, before flash is written.
void begin(const char *hostname, const char *ssid, const char *password, const char *ota_password,
           void (*on_ota_start)());
void loop();

bool connected();
int32_t rssi();
const char *ip();  // "" while down
bool clock_trusted();

}  // namespace casambi::net

#pragma once
// Every restart the firmware does on purpose goes through here, so the next boot can say why:
// esp_reset_reason() says only "software". The reason is kept in RTC memory, which a software
// restart keeps and a power cut clears.

#include <cstdint>

namespace casambi::restart {

void begin();  // at boot, before anything reports the reason

// Why this boot's software restart was asked for; "" when it was not one of ours (power-on, a
// crash, a watchdog, the reset button).
const char *cause();

// Boots since the board was last powered on: a crash loop shows here.
uint32_t boots();

// A number drawn at boot: the API's log numbering restarts with every boot, and a reader that
// passes this back learns that it has.
uint32_t boot_id();

// The next boot checks the cloud before Bluetooth starts: a TLS session does not fit beside it.
void fetch_first_next_boot();
bool fetch_first();  // this boot was asked to

// Stores why for the next boot without restarting: ArduinoOTA restarts by itself after an upload.
void note(const char *why);

// Stores why and restarts; the caller has logged it. One that holds the Bluetooth session ends it first.
[[noreturn]] void now(const char *why);

}  // namespace casambi::restart

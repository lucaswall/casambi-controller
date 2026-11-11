#pragma once
// The controller's own web page: the link, every light with its controls, the scenes, what the
// radio hears, the log. Opened from a phone standing under the lights, so it is self-contained
// and works with Home Assistant down.

#include <cstdint>

#include "casambi_model.h"

namespace casambi::web {

struct Hooks {
  const char *(*reset_reason)();
  const char *(*cloud_status)();  // the last network fetch, in words
  int64_t (*cloud_age_s)();       // since it, -1 for never
  void (*refresh_network)();      // ask for a fetch on the next loop
};

// Serving starts by itself once WiFi is up, after OTA has started mDNS.
void begin(const char *hostname, const char *build, const Network *network, Hooks hooks);
void loop();

}  // namespace casambi::web

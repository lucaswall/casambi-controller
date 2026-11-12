#pragma once
// The network as Home Assistant devices over MQTT discovery: lights, channels, scenes and the
// bridge's link diagnostics; commands come back on the set topics (include/topics.h).

#include <cstdint>

#include "casambi_model.h"

namespace casambi::ha_mqtt {

// An empty host leaves MQTT off; hostname is the board's own. All must outlive the program.
void begin(const char *host, uint16_t port, const char *user, const char *password, const char *build,
           const char *hostname, const Network *network);
void loop();
// The network was (re)loaded: discovery and states go out again on the next loop.
void announce_again();
// Removes from Home Assistant the lights and scenes that fresh, the revision about to load, lacks.
void retract(const Network &fresh);

const char *state();      // "connected", "off", or why the last attempt failed
int64_t publish_age_s();  // -1 before the first publish
uint32_t reconnects();    // connections after the first

}  // namespace casambi::ha_mqtt

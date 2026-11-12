#pragma once
// Every route the web server answers, for GET /api and for the test that holds the OpenAPI spec
// (openapi.h) and src/web.cpp to the same list. docs/api.md is the reference.

namespace casambi::web {

struct ApiRoute {
  const char *method;
  const char *path;
  const char *summary;
};

inline constexpr ApiRoute kApiRoutes[] = {
    {"GET", "/", "the controller's page, for a person"},
    {"GET", "/api", "this index"},
    {"GET", "/openapi.json", "the OpenAPI 3.0 description of every endpoint"},
    {"GET", "/api/status", "live state: link, radio, network, lights, groups, scenes, device"},
    {"GET", "/api/units", "every unit's raw state, flags, battery and overheat"},
    {"GET", "/api/network", "units with their fixtures and controls, groups with members, scenes"},
    {"GET", "/api/commands", "recent commands and what became of each; ?ticket=N for one"},
    {"GET", "/api/log", "the log as JSON; ?since=N for newer lines, ?errors=1 for the fault ring"},
    {"GET", "/api/debug", "everything in one document, for a bug report"},
    {"GET", "/api/clock", "the board's clocks in microseconds and the chip temperature, for measuring the crystal"},
    {"GET", "/log", "the log as text"},
    {"GET", "/errors", "the fault ring as text"},
    {"POST", "/api/light", "switch or dim a light: id, state=on|off, brightness 0-255, ch"},
    {"POST", "/api/group", "switch or dim a group: id or all, state, brightness"},
    {"POST", "/api/scene", "recall a scene: id"},
    {"POST", "/api/reconnect", "end the Bluetooth session and start over"},
    {"POST", "/api/connect", "dial a unit's own address once: via=<unit id>|network"},
    {"POST", "/api/survey", "listen for every advertiser for a few seconds; active=1 counts scan responses"},
    {"POST", "/api/probe", "link-layer test: dial an address with given parameters, then hang up"},
    {"POST", "/api/radio", "test settings: bt_sleep, coex_ble, sessions (0 or 1); not kept across boots"},
    {"POST", "/api/refresh", "fetch the network from the Casambi cloud"},
    {"POST", "/api/reboot", "reboot, ending the Bluetooth session cleanly first"},
};

inline constexpr unsigned kApiRouteCount = sizeof kApiRoutes / sizeof kApiRoutes[0];

}  // namespace casambi::web

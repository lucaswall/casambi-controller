// Discovery documents, light states and light commands as Home Assistant reads and sends them.

#include <unity.h>

#include <ArduinoJson.h>

#include <cstring>
#include <string>

#include "ha_discovery.h"

using namespace casambi;

void setUp() {}
void tearDown() {}

static FixtureType ted() {
  FixtureType t{};
  t.id = 526;
  snprintf(t.model, sizeof t.model, "CBU-TED");
  t.state_len = 2;
  t.controls = 2;
  t.control[0] = {ControlType::Overheat, 0, 2, 0, true};
  t.control[1] = {ControlType::Dimmer, 2, 8, 255, false};
  return t;
}

static FixtureType xpress() {  // fixture 239: a battery byte and a revision
  FixtureType t{};
  t.id = 239;
  snprintf(t.model, sizeof t.model, "Xpress");
  t.state_len = 3;
  t.controls = 2;
  t.control[0] = {ControlType::Battery, 0, 8, 0, true};
  t.control[1] = {ControlType::Other, 8, 16, 0, true};
  return t;
}

static FixtureType two_channel() {
  FixtureType t{};
  t.id = 4031;
  snprintf(t.model, sizeof t.model, "CBU-PWM4 2xDIM");
  t.state_len = 2;
  t.controls = 2;
  t.control[0] = {ControlType::Dimmer, 0, 8, 255, false};
  t.control[1] = {ControlType::Dimmer, 8, 8, 255, false};
  return t;
}

static FixtureType relay() {
  FixtureType t{};
  t.id = 5678;
  snprintf(t.model, sizeof t.model, "CBU-ASD RELAY");
  t.state_len = 1;
  t.controls = 1;
  t.control[0] = {ControlType::OnOff, 0, 1, 1, false};
  return t;
}

static Unit unit(uint8_t id, const char *name, uint8_t b0, uint8_t b1, bool on = true) {
  Unit u{};
  u.device_id = id;
  snprintf(u.uuid, sizeof u.uuid, "01234567-89ab-cdef-0123-456789abcdef");
  snprintf(u.name, sizeof u.name, "%s", name);
  snprintf(u.firmware, sizeof u.firmware, "12800");
  u.raw[0] = b0;
  u.raw[1] = b1;
  u.reported = true;
  u.heard = true;
  u.online = true;
  u.on = on;
  return u;
}

static const ha::Bridge kBridge{"build", "bridge-test"};

static JsonDocument parsed(const char *text) {
  JsonDocument doc;
  TEST_ASSERT_FALSE(deserializeJson(doc, text));
  return doc;
}

void test_dimmer_light_config() {
  char out[1536];
  TEST_ASSERT_GREATER_THAN(0, ha::light_config(unit(12, "Ceiling \"1\"", 0, 0), ted(), -1, kBridge, out, sizeof out));
  JsonDocument d = parsed(out);
  TEST_ASSERT_TRUE(d["name"].isNull());
  TEST_ASSERT_NOT_NULL(strstr(out, "\"name\":null"));
  TEST_ASSERT_EQUAL_STRING("casambi_0123456789abcdef0123456789abcdef", d["unique_id"]);
  TEST_ASSERT_EQUAL_STRING("json", d["schema"]);
  TEST_ASSERT_EQUAL_STRING("casambi/light/12/set", d["command_topic"]);
  TEST_ASSERT_EQUAL_STRING("casambi/light/12/state", d["state_topic"]);
  TEST_ASSERT_EQUAL_STRING("brightness", d["supported_color_modes"][0]);
  TEST_ASSERT_FALSE(d["flash"] | true);
  TEST_ASSERT_FALSE(d["transition"] | true);
  TEST_ASSERT_EQUAL_STRING("all", d["availability_mode"]);
  TEST_ASSERT_EQUAL(3, d["availability"].size());
  TEST_ASSERT_EQUAL_STRING("casambi/bridge/mesh", d["availability"][1]["topic"]);
  TEST_ASSERT_EQUAL_STRING("casambi/light/12/state", d["availability"][2]["topic"]);
  TEST_ASSERT_EQUAL_STRING("casambi-controller", d["origin"]["name"]);
  TEST_ASSERT_EQUAL_STRING("build", d["origin"]["sw_version"]);
  TEST_ASSERT_EQUAL_STRING("Ceiling \"1\"", d["device"]["name"]);
  TEST_ASSERT_EQUAL_STRING("CBU-TED", d["device"]["model"]);
  TEST_ASSERT_EQUAL_STRING("casambi_bridge", d["device"]["via_device"]);
}

void test_channel_and_switch_configs() {
  char out[1536];
  TEST_ASSERT_GREATER_THAN(0, ha::light_config(unit(3, "Strip", 0, 0), two_channel(), 1, kBridge, out, sizeof out));
  JsonDocument d = parsed(out);
  TEST_ASSERT_EQUAL_STRING("Channel 2", d["name"]);
  TEST_ASSERT_EQUAL_STRING("casambi_0123456789abcdef0123456789abcdef_ch1", d["unique_id"]);
  TEST_ASSERT_EQUAL_STRING("casambi/light/3c1/set", d["command_topic"]);
  TEST_ASSERT_EQUAL_STRING("casambi_0123456789abcdef0123456789abcdef", d["device"]["identifiers"][0]);
  TEST_ASSERT_GREATER_THAN(0, ha::light_config(unit(4, "Pump", 0, 0), relay(), -1, kBridge, out, sizeof out));
  TEST_ASSERT_EQUAL_STRING("onoff", parsed(out)["supported_color_modes"][0]);
}

// Home Assistant keys nothing on these bytes, but a change to them is a change to every light it
// has: the shared helpers must leave them as they were.
void test_existing_configs_are_byte_identical() {
  char out[1536];
  ha::light_config(unit(12, "Ceiling \"1\"", 0, 0), ted(), -1, kBridge, out, sizeof out);
  TEST_ASSERT_EQUAL_STRING(
      R"({"name":null,"unique_id":"casambi_0123456789abcdef0123456789abcdef","schema":"json","command_topic":"casambi/light/12/set","state_topic":"casambi/light/12/state","supported_color_modes":["brightness"],"flash":false,"transition":false,"availability":[{"topic":"casambi/bridge/availability"},{"topic":"casambi/bridge/mesh"},{"topic":"casambi/light/12/state","value_template":"{{ 'online' if value_json.online else 'offline' }}"}],"availability_mode":"all","device":{"identifiers":["casambi_0123456789abcdef0123456789abcdef"],"name":"Ceiling \"1\"","manufacturer":"Casambi","model":"CBU-TED","sw_version":"12800","via_device":"casambi_bridge"},"origin":{"name":"casambi-controller","sw_version":"build"}})",
      out);
  ha::light_config(unit(3, "Strip", 0, 0), two_channel(), 1, kBridge, out, sizeof out);
  TEST_ASSERT_EQUAL_STRING(
      R"({"name":"Channel 2","unique_id":"casambi_0123456789abcdef0123456789abcdef_ch1","schema":"json","command_topic":"casambi/light/3c1/set","state_topic":"casambi/light/3c1/state","supported_color_modes":["brightness"],"flash":false,"transition":false,"availability":[{"topic":"casambi/bridge/availability"},{"topic":"casambi/bridge/mesh"},{"topic":"casambi/light/3c1/state","value_template":"{{ 'online' if value_json.online else 'offline' }}"}],"availability_mode":"all","device":{"identifiers":["casambi_0123456789abcdef0123456789abcdef"],"name":"Strip","manufacturer":"Casambi","model":"CBU-PWM4 2xDIM","sw_version":"12800","via_device":"casambi_bridge"},"origin":{"name":"casambi-controller","sw_version":"build"}})",
      out);
  ha::light_config(unit(4, "Pump", 0, 0), relay(), -1, kBridge, out, sizeof out);
  TEST_ASSERT_EQUAL_STRING(
      R"({"name":null,"unique_id":"casambi_0123456789abcdef0123456789abcdef","schema":"json","command_topic":"casambi/light/4/set","state_topic":"casambi/light/4/state","supported_color_modes":["onoff"],"flash":false,"transition":false,"availability":[{"topic":"casambi/bridge/availability"},{"topic":"casambi/bridge/mesh"},{"topic":"casambi/light/4/state","value_template":"{{ 'online' if value_json.online else 'offline' }}"}],"availability_mode":"all","device":{"identifiers":["casambi_0123456789abcdef0123456789abcdef"],"name":"Pump","manufacturer":"Casambi","model":"CBU-ASD RELAY","sw_version":"12800","via_device":"casambi_bridge"},"origin":{"name":"casambi-controller","sw_version":"build"}})",
      out);
  ha::scene_config(Scene{11, "Evening"}, kBridge, out, sizeof out);
  TEST_ASSERT_EQUAL_STRING(
      R"({"name":"Evening","unique_id":"casambi_scene_11","command_topic":"casambi/scene/11/set","payload_on":"ON","availability":[{"topic":"casambi/bridge/availability"},{"topic":"casambi/bridge/mesh"}],"availability_mode":"all","device":{"identifiers":["casambi_bridge"],"name":"Casambi Bridge","manufacturer":"casambi-controller","model":"ESP32","sw_version":"build","configuration_url":"http://bridge-test.local/"},"origin":{"name":"casambi-controller","sw_version":"build"}})",
      out);
}

// The Xpress reports itself offline in every public record (casambi-bt-hass#33, #94): its battery
// must stay available regardless.
void test_battery_sensor_config() {
  char out[1536];
  TEST_ASSERT_GREATER_THAN(0, ha::reading_config(unit(33, "Switch", 0, 0), xpress(), ControlType::Battery, kBridge,
                                                  out, sizeof out));
  JsonDocument d = parsed(out);
  TEST_ASSERT_EQUAL_STRING("Battery", d["name"]);
  TEST_ASSERT_EQUAL_STRING("casambi_0123456789abcdef0123456789abcdef_battery", d["unique_id"]);
  TEST_ASSERT_EQUAL_STRING("casambi/unit/33/state", d["state_topic"]);
  TEST_ASSERT_EQUAL_STRING("{{ value_json.battery }}", d["value_template"]);
  TEST_ASSERT_EQUAL_STRING("battery", d["device_class"]);
  TEST_ASSERT_EQUAL_STRING("%", d["unit_of_measurement"]);
  TEST_ASSERT_EQUAL_STRING("measurement", d["state_class"]);
  TEST_ASSERT_EQUAL_STRING("diagnostic", d["entity_category"]);
  TEST_ASSERT_EQUAL(2, d["availability"].size());
  TEST_ASSERT_EQUAL_STRING("casambi/bridge/availability", d["availability"][0]["topic"]);
  TEST_ASSERT_EQUAL_STRING("casambi/bridge/mesh", d["availability"][1]["topic"]);
  TEST_ASSERT_EQUAL_STRING("all", d["availability_mode"]);
  TEST_ASSERT_EQUAL_STRING("casambi_0123456789abcdef0123456789abcdef", d["device"]["identifiers"][0]);
  TEST_ASSERT_EQUAL_STRING("Switch", d["device"]["name"]);
  TEST_ASSERT_EQUAL_STRING("Xpress", d["device"]["model"]);
  TEST_ASSERT_EQUAL_STRING("casambi_bridge", d["device"]["via_device"]);
  TEST_ASSERT_EQUAL_STRING("sensor", ha::reading_component(ControlType::Battery));
}

void test_overheat_sensor_config() {
  char out[1536];
  TEST_ASSERT_GREATER_THAN(0, ha::reading_config(unit(12, "Ceiling", 0, 0), ted(), ControlType::Overheat, kBridge,
                                                  out, sizeof out));
  JsonDocument d = parsed(out);
  TEST_ASSERT_EQUAL_STRING("Overheat", d["name"]);
  TEST_ASSERT_EQUAL_STRING("casambi_0123456789abcdef0123456789abcdef_overheat", d["unique_id"]);
  TEST_ASSERT_EQUAL_STRING("casambi/unit/12/state", d["state_topic"]);
  TEST_ASSERT_EQUAL_STRING("casambi/unit/12/state", d["json_attributes_topic"]);
  TEST_ASSERT_EQUAL_STRING("problem", d["device_class"]);
  TEST_ASSERT_EQUAL_STRING("diagnostic", d["entity_category"]);
  TEST_ASSERT_TRUE(d["unit_of_measurement"].isNull());
  TEST_ASSERT_EQUAL(3, d["availability"].size());
  TEST_ASSERT_EQUAL_STRING("casambi/unit/12/state", d["availability"][2]["topic"]);
  TEST_ASSERT_NOT_NULL(strstr(d["availability"][2]["value_template"] | "", "value_json.online"));
  TEST_ASSERT_EQUAL_STRING("Ceiling", d["device"]["name"]);
  TEST_ASSERT_EQUAL_STRING("binary_sensor", ha::reading_component(ControlType::Overheat));
}

void test_unit_states_carry_the_readings_the_fixture_has() {
  char out[128];
  Unit sw = unit(33, "Switch", 0x63, 0x00);
  sw.raw[2] = 0x09;
  sw.online = false;
  TEST_ASSERT_GREATER_THAN(0, ha::unit_state(sw, xpress(), out, sizeof out));
  TEST_ASSERT_EQUAL_STRING(R"({"battery":99,"battery_raw":99,"online":false})", out);
  sw.raw[0] = 0;  // no reading
  ha::unit_state(sw, xpress(), out, sizeof out);
  TEST_ASSERT_EQUAL_STRING(R"({"battery":null,"battery_raw":0,"online":false})", out);
  TEST_ASSERT_GREATER_THAN(0, ha::unit_state(unit(12, "Ceiling", 0x22, 0x03), ted(), out, sizeof out));
  TEST_ASSERT_EQUAL_STRING(R"({"overheat":2,"online":true})", out);
  TEST_ASSERT_EQUAL_UINT(0, ha::unit_state(unit(3, "Strip", 0x10, 0x20), two_channel(), out, sizeof out));
  Unit echoed = unit(12, "Ceiling", 0x22, 0x03);
  echoed.heard = false;  // a sent state's echo, or nothing since boot: the retained value stands
  TEST_ASSERT_EQUAL_UINT(0, ha::unit_state(echoed, ted(), out, sizeof out));
}

void test_a_buffer_too_small_writes_nothing() {
  char out[64];
  TEST_ASSERT_EQUAL_UINT(0, ha::light_config(unit(12, "Ceiling", 0, 0), ted(), -1, kBridge, out, sizeof out));
}

void test_scene_link_and_sensor_configs() {
  char out[1024];
  Scene s{11, "Evening"};
  TEST_ASSERT_GREATER_THAN(0, ha::scene_config(s, kBridge, out, sizeof out));
  JsonDocument d = parsed(out);
  TEST_ASSERT_EQUAL_STRING("casambi_scene_11", d["unique_id"]);
  TEST_ASSERT_EQUAL_STRING("casambi/scene/11/set", d["command_topic"]);
  TEST_ASSERT_EQUAL_STRING("ON", d["payload_on"]);
  TEST_ASSERT_EQUAL_STRING("casambi/bridge/mesh", d["availability"][1]["topic"]);
  TEST_ASSERT_EQUAL_STRING("casambi_bridge", d["device"]["identifiers"][0]);
  TEST_ASSERT_EQUAL_STRING("http://bridge-test.local/", d["device"]["configuration_url"]);
  TEST_ASSERT_EQUAL_STRING("casambi-controller", d["origin"]["name"]);
  TEST_ASSERT_GREATER_THAN(0, ha::link_config(kBridge, out, sizeof out));
  d = parsed(out);
  TEST_ASSERT_EQUAL_STRING("connectivity", d["device_class"]);
  TEST_ASSERT_EQUAL_STRING("casambi/bridge/link", d["state_topic"]);
  TEST_ASSERT_EQUAL_STRING("casambi-controller", d["origin"]["name"]);
  for (const ha::BridgeSensor &b : ha::kBridgeSensors) {
    TEST_ASSERT_GREATER_THAN(0, ha::bridge_sensor_config(b, kBridge, out, sizeof out));
    d = parsed(out);
    TEST_ASSERT_EQUAL_STRING("casambi/bridge/state", d["state_topic"]);
    TEST_ASSERT_EQUAL_STRING("casambi-controller", d["origin"]["name"]);
    // A point in time: a unit or a state class would make Home Assistant expect a number.
    if (strcmp(b.key, "uptime") == 0 || strcmp(b.key, "link_since") == 0) {
      TEST_ASSERT_EQUAL_STRING(strcmp(b.key, "uptime") == 0 ? "uptime" : "timestamp", d["device_class"]);
      TEST_ASSERT_TRUE(d["unit_of_measurement"].isNull());
      TEST_ASSERT_TRUE(d["state_class"].isNull());
    }
  }
}

void test_serving_unit_sensor_config() {
  char out[1024];
  const ha::BridgeSensor *serving = nullptr;
  for (const ha::BridgeSensor &b : ha::kBridgeSensors) {
    if (strcmp(b.key, "gateway_unit") == 0) serving = &b;
  }
  TEST_ASSERT_NOT_NULL(serving);
  TEST_ASSERT_GREATER_THAN(0, ha::bridge_sensor_config(*serving, kBridge, out, sizeof out));
  JsonDocument d = parsed(out);
  TEST_ASSERT_EQUAL_STRING("Serving unit", d["name"]);
  TEST_ASSERT_EQUAL_STRING("casambi_bridge_gateway_unit", d["unique_id"]);
  TEST_ASSERT_EQUAL_STRING("{{ value_json.gateway_unit }}", d["value_template"]);
  TEST_ASSERT_EQUAL_STRING("diagnostic", d["entity_category"]);
  TEST_ASSERT_TRUE(d["unit_of_measurement"].isNull());
  TEST_ASSERT_TRUE(d["state_class"].isNull());
}

void test_bridge_state_says_null_for_what_is_unknown() {
  ha::BridgeState s{};
  s.drops = 3;
  s.wifi_rssi = -60;
  s.revision = 160;
  char out[ha::kBridgeStateBytes];
  TEST_ASSERT_GREATER_THAN(0, ha::bridge_state(s, out, sizeof out));
  JsonDocument d = parsed(out);
  TEST_ASSERT_NOT_NULL(strstr(out, "\"gateway_unit\":null"));
  TEST_ASSERT_NOT_NULL(strstr(out, "\"gateway_rssi\":null"));
  TEST_ASSERT_NOT_NULL(strstr(out, "\"link_since\":null"));
  TEST_ASSERT_NOT_NULL(strstr(out, "\"uptime\":null"));
  TEST_ASSERT_EQUAL(3, d["drops"]);
  TEST_ASSERT_EQUAL(160, d["revision"]);
}

// A truncated document would make every bridge sensor unknown.
void test_the_largest_bridge_state_fits() {
  const std::string name(kNameLen - 1, '"');  // every byte escaped
  ha::BridgeState s{-128, 0xFFFFFFFFu, 0xFFFFFFFFu, 4102444800, -128, 4102444800, 0xFFFFFFFFu, name.c_str()};
  char out[ha::kBridgeStateBytes];
  TEST_ASSERT_GREATER_THAN(0, ha::bridge_state(s, out, sizeof out));
  JsonDocument d = parsed(out);
  TEST_ASSERT_EQUAL_STRING(name.c_str(), d["gateway_unit"]);
  TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFFu, d["revision"].as<uint32_t>());
  TEST_ASSERT_EQUAL_STRING("2100-01-01T00:00:00Z", d["uptime"]);
  char small[64];
  TEST_ASSERT_EQUAL_UINT(0, ha::bridge_state(s, small, sizeof small));  // refused, never cut
}

void test_times_for_timestamp_sensors() {
  JsonDocument d;
  ha::set_time(d, "boot", true, 1700000000);
  ha::set_time(d, "since", false, 1700000000);
  char out[96];
  serializeJson(d, out, sizeof out);
  TEST_ASSERT_EQUAL_STRING(R"({"boot":"2023-11-14T22:13:20Z","since":null})", out);
}

void test_light_states() {
  char out[256];
  ha::light_state(unit(12, "Ceiling", 0x22, 0x03), ted(), -1, out, sizeof out);
  JsonDocument d = parsed(out);
  TEST_ASSERT_EQUAL_STRING("ON", d["state"]);
  TEST_ASSERT_EQUAL(200, d["brightness"]);
  TEST_ASSERT_EQUAL_STRING("brightness", d["color_mode"]);
  TEST_ASSERT_TRUE(d["online"]);
  ha::light_state(unit(12, "Ceiling", 0x22, 0x03, false), ted(), -1, out, sizeof out);
  TEST_ASSERT_EQUAL_STRING("OFF", parsed(out)["state"]);
  ha::light_state(unit(3, "Strip", 0x00, 0x80, false), two_channel(), 1, out, sizeof out);
  d = parsed(out);
  TEST_ASSERT_EQUAL_STRING("ON", d["state"]);
  TEST_ASSERT_EQUAL(128, d["brightness"]);
  ha::light_state(unit(3, "Strip", 0x80, 0x00), two_channel(), 1, out, sizeof out);
  d = parsed(out);
  TEST_ASSERT_EQUAL_STRING("OFF", d["state"]);
  TEST_ASSERT_EQUAL(0, d["brightness"]);
  ha::light_state(unit(4, "Pump", 0x01, 0), relay(), -1, out, sizeof out);
  d = parsed(out);
  TEST_ASSERT_EQUAL_STRING("ON", d["state"]);
  TEST_ASSERT_EQUAL_STRING("onoff", d["color_mode"]);
  TEST_ASSERT_FALSE(d["brightness"].is<int>());
  ha::light_state(unit(4, "Pump", 0x00, 0), relay(), -1, out, sizeof out);
  TEST_ASSERT_EQUAL_STRING("OFF", parsed(out)["state"]);
  Unit gone = unit(12, "Ceiling", 0x22, 0x03);
  gone.online = false;
  ha::light_state(gone, ted(), -1, out, sizeof out);
  TEST_ASSERT_FALSE(parsed(out)["online"]);
}

void test_light_commands() {
  LightCommand c{};
  const char *on = R"({"state":"ON","brightness":120,"transition":2})";
  TEST_ASSERT_TRUE(ha::parse_light_command(on, strlen(on), c));
  TEST_ASSERT_TRUE(c.on);
  TEST_ASSERT_EQUAL_INT16(120, c.brightness);
  const char *off = R"({"state":"OFF"})";
  TEST_ASSERT_TRUE(ha::parse_light_command(off, strlen(off), c));
  TEST_ASSERT_FALSE(c.on);
  TEST_ASSERT_EQUAL_INT16(-1, c.brightness);
  const char *bad[] = {R"({"brightness":10})", R"({"state":"on"})", R"({"state":"ON","brightness":300})", "ON", ""};
  for (const char *b : bad) TEST_ASSERT_FALSE_MESSAGE(ha::parse_light_command(b, strlen(b), c), b);
}

void test_mesh_hold() {
  ha::MeshHold h;
  TEST_ASSERT_FALSE(h.online(false, 0));  // no session yet: nothing would be sent soon
  TEST_ASSERT_TRUE(h.online(true, 1000));
  TEST_ASSERT_TRUE(h.online(false, 2000));
  TEST_ASSERT_TRUE(h.online(false, 2000 + casambi::kPendingMaxAgeMs - 1));
  TEST_ASSERT_FALSE(h.online(false, 2000 + casambi::kPendingMaxAgeMs));
  TEST_ASSERT_FALSE(h.online(false, 2000 + 0xFFFFF000u));  // stays down when the clock comes round
  TEST_ASSERT_TRUE(h.online(true, 5000));
  TEST_ASSERT_TRUE(h.online(false, 0xFFFFFF00u));  // a drop across the millis() rollover
  TEST_ASSERT_TRUE(h.online(false, 0x00001000u));
  TEST_ASSERT_FALSE(h.online(false, 0xFFFFFF00u + casambi::kPendingMaxAgeMs));
}

void test_link_since() {
  ha::LinkSince l;
  TEST_ASSERT_EQUAL_INT64(0, l.update(false, true, 0, 0, 1000));
  TEST_ASSERT_EQUAL_INT64(0, l.update(true, false, 1, 5000, 1000));  // the clock is not set yet
  TEST_ASSERT_EQUAL_INT64(995, l.update(true, true, 1, 5000, 1000));
  TEST_ASSERT_EQUAL_INT64(995, l.update(true, true, 1, 65999, 1061));  // not 996: the clocks' rounding
  TEST_ASSERT_EQUAL_INT64(1998, l.update(true, true, 2, 2000, 2000));  // a new session
  TEST_ASSERT_EQUAL_INT64(0, l.update(false, true, 2, 0, 2010));
  TEST_ASSERT_EQUAL_INT64(2017, l.update(true, true, 2, 3000, 2020));
}

static Network g_old, g_fresh;

static void add_unit(Network &n, const char *uuid, const FixtureType &t) {
  Unit u = unit(static_cast<uint8_t>(n.nunits + 1), "Unit", 0, 0);
  snprintf(u.uuid, sizeof u.uuid, "%s", uuid);
  u.type = static_cast<int8_t>(n.ntypes);
  n.types[n.ntypes++] = t;
  n.units[n.nunits++] = u;
}

static uint64_t bit(uint8_t i) { return uint64_t{1} << i; }

static Network g_house;

// Units 1-5: a TED on at 200, a TED off, a 2xDIM at 16 and 128, a relay on, an Xpress.
static void house() {
  g_house = Network{};
  add_unit(g_house, "00000000-0000-4000-8000-000000000001", ted());
  add_unit(g_house, "00000000-0000-4000-8000-000000000002", ted());
  add_unit(g_house, "00000000-0000-4000-8000-000000000003", two_channel());
  add_unit(g_house, "00000000-0000-4000-8000-000000000004", relay());
  add_unit(g_house, "00000000-0000-4000-8000-000000000005", xpress());
  const uint8_t raw[5][2] = {{0x22, 0x03}, {0x22, 0x03}, {0x10, 0x80}, {0x01, 0}, {0x63, 0}};
  for (uint8_t i = 0; i < 5; i++) memcpy(g_house.units[i].raw, raw[i], 2);
  g_house.units[1].on = false;
  g_house.units[4].online = false;
  g_house.groups[0] = Group{3, "Hall", bit(0) | bit(1)};
  g_house.groups[1] = Group{7, "Pumps", bit(3) | bit(4)};
  g_house.ngroups = 2;
}

void test_group_and_all_configs() {
  house();
  char out[1536];
  TEST_ASSERT_GREATER_THAN(0, ha::group_config(g_house, 0, kBridge, out, sizeof out));
  JsonDocument d = parsed(out);
  TEST_ASSERT_EQUAL_STRING("Hall", d["name"]);
  TEST_ASSERT_EQUAL_STRING("casambi_group_3", d["unique_id"]);
  TEST_ASSERT_EQUAL_STRING("json", d["schema"]);
  TEST_ASSERT_EQUAL_STRING("casambi/group/3/set", d["command_topic"]);
  TEST_ASSERT_EQUAL_STRING("casambi/group/3/state", d["state_topic"]);
  TEST_ASSERT_EQUAL_STRING("brightness", d["supported_color_modes"][0]);
  TEST_ASSERT_FALSE(d["flash"] | true);
  TEST_ASSERT_FALSE(d["transition"] | true);
  TEST_ASSERT_EQUAL(3, d["availability"].size());
  TEST_ASSERT_EQUAL_STRING("casambi/bridge/mesh", d["availability"][1]["topic"]);
  TEST_ASSERT_EQUAL_STRING("casambi/group/3/state", d["availability"][2]["topic"]);
  TEST_ASSERT_EQUAL_STRING("all", d["availability_mode"]);
  TEST_ASSERT_EQUAL_STRING("casambi_bridge", d["device"]["identifiers"][0]);
  ha::group_config(g_house, 1, kBridge, out, sizeof out);
  TEST_ASSERT_EQUAL_STRING("onoff", parsed(out)["supported_color_modes"][0]);  // a relay and a switch
  TEST_ASSERT_GREATER_THAN(0, ha::group_config(g_house, -1, kBridge, out, sizeof out));
  d = parsed(out);
  TEST_ASSERT_EQUAL_STRING("All lights", d["name"]);
  TEST_ASSERT_EQUAL_STRING("casambi_bridge_all", d["unique_id"]);
  TEST_ASSERT_EQUAL_STRING("casambi/all/set", d["command_topic"]);
  TEST_ASSERT_EQUAL_STRING("casambi/all/state", d["state_topic"]);
  TEST_ASSERT_EQUAL_STRING("casambi/all/state", d["availability"][2]["topic"]);
  TEST_ASSERT_EQUAL_STRING("brightness", d["supported_color_modes"][0]);
}

// Home Assistant's own group light: on when any member is, at the mean level of those that are,
// available when any member is.
void test_group_states_aggregate_their_members() {
  house();
  char out[128];
  TEST_ASSERT_GREATER_THAN(0, ha::group_state(g_house, 0, out, sizeof out));
  TEST_ASSERT_EQUAL_STRING(R"({"state":"ON","brightness":200,"color_mode":"brightness","online":true})", out);
  // The TED at 200, the 2xDIM's higher channel (128), the relay as 255; not the switch.
  ha::group_state(g_house, -1, out, sizeof out);
  TEST_ASSERT_EQUAL(194, parsed(out)["brightness"]);
  ha::group_state(g_house, 1, out, sizeof out);
  TEST_ASSERT_EQUAL_STRING(R"({"state":"ON","color_mode":"onoff","online":true})", out);

  for (uint8_t i = 0; i < 5; i++) g_house.units[i].on = false;
  g_house.units[2].raw[0] = g_house.units[2].raw[1] = 0;
  ha::group_state(g_house, -1, out, sizeof out);
  TEST_ASSERT_EQUAL_STRING(R"({"state":"OFF","color_mode":"brightness","online":true})", out);

  g_house.units[0].online = false;
  ha::group_state(g_house, 0, out, sizeof out);
  TEST_ASSERT_TRUE(parsed(out)["online"]);
  g_house.units[1].online = false;
  ha::group_state(g_house, 0, out, sizeof out);
  TEST_ASSERT_FALSE(parsed(out)["online"]);

  g_house.units[0].reported = g_house.units[1].reported = false;  // nothing since boot: the retained state stands
  TEST_ASSERT_EQUAL_UINT(0, ha::group_state(g_house, 0, out, sizeof out));
}

static std::string gone_from(const Network &old, const Network &fresh) {
  std::string gone;
  ha::each_gone(old, fresh, [&](const char *component, const char *uid, const char *state) {
    gone += std::string(component) + " " + uid + " " + (state ? state : "-") + "\n";
  });
  return gone;
}

void test_what_left_the_network() {
  g_old = Network{};
  g_fresh = Network{};
  add_unit(g_old, "00000000-0000-4000-8000-00000000000a", ted());
  add_unit(g_old, "00000000-0000-4000-8000-00000000000b", two_channel());
  add_unit(g_old, "00000000-0000-4000-8000-00000000000c", relay());
  add_unit(g_old, "00000000-0000-4000-8000-00000000000d", xpress());
  g_old.scenes[g_old.nscenes++] = Scene{1, "Kept"};
  g_old.scenes[g_old.nscenes++] = Scene{2, "Gone"};
  g_old.groups[g_old.ngroups++] = Group{1, "Kept", 1};
  g_old.groups[g_old.ngroups++] = Group{2, "Gone", 1};
  add_unit(g_fresh, "00000000-0000-4000-8000-00000000000A", ted());  // the same uuid, other case
  add_unit(g_fresh, "00000000-0000-4000-8000-00000000000b", ted());  // reprofiled to one dimmer
  g_fresh.scenes[g_fresh.nscenes++] = Scene{1, "Kept"};
  g_fresh.groups[g_fresh.ngroups++] = Group{1, "Kept", 1};
  TEST_ASSERT_EQUAL_STRING(
      "light casambi_0000000000004000800000000000000b_ch0 casambi/light/2c0/state\n"
      "light casambi_0000000000004000800000000000000b_ch1 casambi/light/2c1/state\n"
      "light casambi_0000000000004000800000000000000c casambi/light/3/state\n"
      "sensor casambi_0000000000004000800000000000000d_battery casambi/unit/4/state\n"
      "scene casambi_scene_2 -\n"
      "light casambi_group_2 casambi/group/2/state\n",
      gone_from(g_old, g_fresh).c_str());
  TEST_ASSERT_EQUAL_STRING("", gone_from(g_old, g_old).c_str());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_dimmer_light_config);
  RUN_TEST(test_channel_and_switch_configs);
  RUN_TEST(test_existing_configs_are_byte_identical);
  RUN_TEST(test_battery_sensor_config);
  RUN_TEST(test_overheat_sensor_config);
  RUN_TEST(test_unit_states_carry_the_readings_the_fixture_has);
  RUN_TEST(test_a_buffer_too_small_writes_nothing);
  RUN_TEST(test_scene_link_and_sensor_configs);
  RUN_TEST(test_serving_unit_sensor_config);
  RUN_TEST(test_bridge_state_says_null_for_what_is_unknown);
  RUN_TEST(test_the_largest_bridge_state_fits);
  RUN_TEST(test_times_for_timestamp_sensors);
  RUN_TEST(test_light_states);
  RUN_TEST(test_light_commands);
  RUN_TEST(test_mesh_hold);
  RUN_TEST(test_link_since);
  RUN_TEST(test_group_and_all_configs);
  RUN_TEST(test_group_states_aggregate_their_members);
  RUN_TEST(test_what_left_the_network);
  return UNITY_END();
}

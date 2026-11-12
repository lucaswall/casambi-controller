// Discovery documents, light states and light commands as Home Assistant reads and sends them.

#include <unity.h>

#include <ArduinoJson.h>

#include <cstring>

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
  t.control[0] = {ControlType::Other, 0, 2, 0, true};
  t.control[1] = {ControlType::Dimmer, 2, 8, 255, false};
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

void test_what_left_the_network() {
  g_old = Network{};
  g_fresh = Network{};
  add_unit(g_old, "00000000-0000-4000-8000-00000000000a", ted());
  add_unit(g_old, "00000000-0000-4000-8000-00000000000b", two_channel());
  add_unit(g_old, "00000000-0000-4000-8000-00000000000c", relay());
  g_old.scenes[g_old.nscenes++] = Scene{1, "Kept"};
  g_old.scenes[g_old.nscenes++] = Scene{2, "Gone"};
  add_unit(g_fresh, "00000000-0000-4000-8000-00000000000A", ted());   // the same uuid, other case
  add_unit(g_fresh, "00000000-0000-4000-8000-00000000000b", ted());   // reprofiled to one dimmer
  g_fresh.scenes[g_fresh.nscenes++] = Scene{1, "Kept"};
  char gone[160] = "";
  ha::each_gone(
      g_old, g_fresh,
      [&](const Unit &u, int ch) {
        char one[24];
        snprintf(one, sizeof one, "%c%d ", u.uuid[35], ch);
        strncat(gone, one, sizeof gone - strlen(gone) - 1);
      },
      [&](uint8_t id) {
        char one[24];
        snprintf(one, sizeof one, "s%u ", id);
        strncat(gone, one, sizeof gone - strlen(gone) - 1);
      });
  TEST_ASSERT_EQUAL_STRING("b0 b1 c-1 s2 ", gone);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_dimmer_light_config);
  RUN_TEST(test_channel_and_switch_configs);
  RUN_TEST(test_a_buffer_too_small_writes_nothing);
  RUN_TEST(test_scene_link_and_sensor_configs);
  RUN_TEST(test_times_for_timestamp_sensors);
  RUN_TEST(test_light_states);
  RUN_TEST(test_light_commands);
  RUN_TEST(test_mesh_hold);
  RUN_TEST(test_link_since);
  RUN_TEST(test_what_left_the_network);
  return UNITY_END();
}

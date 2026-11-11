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

static JsonDocument parsed(const char *text) {
  JsonDocument doc;
  TEST_ASSERT_FALSE(deserializeJson(doc, text));
  return doc;
}

void test_dimmer_light_config() {
  char out[1536];
  TEST_ASSERT_GREATER_THAN(0, ha::light_config(unit(12, "Ceiling \"1\"", 0, 0), ted(), -1, out, sizeof out));
  JsonDocument d = parsed(out);
  TEST_ASSERT_TRUE(d["name"].isNull());
  TEST_ASSERT_NOT_NULL(strstr(out, "\"name\":null"));
  TEST_ASSERT_EQUAL_STRING("casambi_0123456789abcdef0123456789abcdef", d["unique_id"]);
  TEST_ASSERT_EQUAL_STRING("json", d["schema"]);
  TEST_ASSERT_EQUAL_STRING("casambi/light/12/set", d["command_topic"]);
  TEST_ASSERT_EQUAL_STRING("casambi/light/12/state", d["state_topic"]);
  TEST_ASSERT_EQUAL_STRING("brightness", d["supported_color_modes"][0]);
  TEST_ASSERT_EQUAL_STRING("all", d["availability_mode"]);
  TEST_ASSERT_EQUAL(3, d["availability"].size());
  TEST_ASSERT_EQUAL_STRING("casambi/light/12/state", d["availability"][2]["topic"]);
  TEST_ASSERT_EQUAL_STRING("Ceiling \"1\"", d["device"]["name"]);
  TEST_ASSERT_EQUAL_STRING("CBU-TED", d["device"]["model"]);
  TEST_ASSERT_EQUAL_STRING("casambi_bridge", d["device"]["via_device"]);
}

void test_channel_and_switch_configs() {
  char out[1536];
  TEST_ASSERT_GREATER_THAN(0, ha::light_config(unit(3, "Strip", 0, 0), two_channel(), 1, out, sizeof out));
  JsonDocument d = parsed(out);
  TEST_ASSERT_EQUAL_STRING("Channel 2", d["name"]);
  TEST_ASSERT_EQUAL_STRING("casambi_0123456789abcdef0123456789abcdef_ch1", d["unique_id"]);
  TEST_ASSERT_EQUAL_STRING("casambi/light/3c1/set", d["command_topic"]);
  TEST_ASSERT_EQUAL_STRING("casambi_0123456789abcdef0123456789abcdef", d["device"]["identifiers"][0]);
  TEST_ASSERT_GREATER_THAN(0, ha::light_config(unit(4, "Pump", 0, 0), relay(), -1, out, sizeof out));
  TEST_ASSERT_EQUAL_STRING("onoff", parsed(out)["supported_color_modes"][0]);
}

void test_a_buffer_too_small_writes_nothing() {
  char out[64];
  TEST_ASSERT_EQUAL_UINT(0, ha::light_config(unit(12, "Ceiling", 0, 0), ted(), -1, out, sizeof out));
}

void test_scene_link_and_sensor_configs() {
  char out[1024];
  Scene s{11, "Evening"};
  TEST_ASSERT_GREATER_THAN(0, ha::scene_config(s, "build", out, sizeof out));
  JsonDocument d = parsed(out);
  TEST_ASSERT_EQUAL_STRING("casambi_scene_11", d["unique_id"]);
  TEST_ASSERT_EQUAL_STRING("casambi/scene/11/set", d["command_topic"]);
  TEST_ASSERT_EQUAL_STRING("ON", d["payload_on"]);
  TEST_ASSERT_EQUAL_STRING("casambi_bridge", d["device"]["identifiers"][0]);
  TEST_ASSERT_GREATER_THAN(0, ha::link_config("build", out, sizeof out));
  TEST_ASSERT_EQUAL_STRING("connectivity", parsed(out)["device_class"]);
  for (const ha::BridgeSensor &b : ha::kBridgeSensors) {
    TEST_ASSERT_GREATER_THAN(0, ha::bridge_sensor_config(b, "build", out, sizeof out));
    JsonDocument s2 = parsed(out);
    TEST_ASSERT_EQUAL_STRING("casambi/bridge/state", s2["state_topic"]);
  }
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
  ha::light_state(unit(4, "Pump", 0x01, 0), relay(), -1, out, sizeof out);
  d = parsed(out);
  TEST_ASSERT_EQUAL_STRING("onoff", d["color_mode"]);
  TEST_ASSERT_FALSE(d["brightness"].is<int>());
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

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_dimmer_light_config);
  RUN_TEST(test_channel_and_switch_configs);
  RUN_TEST(test_a_buffer_too_small_writes_nothing);
  RUN_TEST(test_scene_link_and_sensor_configs);
  RUN_TEST(test_light_states);
  RUN_TEST(test_light_commands);
  return UNITY_END();
}

// Not a description of the code: these strings are what Home Assistant keys its entities,
// automations and dashboards on. A failure here means a change would orphan them.

#include <unity.h>

#include "topics.h"

using namespace casambi::topics;

void setUp() {}
void tearDown() {}

void test_fixed_topics() {
  TEST_ASSERT_EQUAL_STRING("casambi/bridge/availability", kAvailability);
  TEST_ASSERT_EQUAL_STRING("casambi/bridge/link", kLink);
  TEST_ASSERT_EQUAL_STRING("casambi/bridge/mesh", kMesh);
  TEST_ASSERT_EQUAL_STRING("casambi/bridge/state", kBridgeState);
  TEST_ASSERT_EQUAL_STRING("casambi/light/+/set", kLightSetFilter);
  TEST_ASSERT_EQUAL_STRING("casambi/scene/+/set", kSceneSetFilter);
  TEST_ASSERT_EQUAL_STRING("homeassistant/status", kHaStatus);
  TEST_ASSERT_EQUAL_STRING("casambi_bridge", kBridgeId);
  TEST_ASSERT_EQUAL_STRING("casambi/group/+/set", kGroupSetFilter);
  TEST_ASSERT_EQUAL_STRING("casambi/all/set", kAllSet);
}

void test_unit_and_group_topics() {
  char t[48];
  unit_topic(33, "state", t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("casambi/unit/33/state", t);
  group_topic(3, "set", t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("casambi/group/3/set", t);
  group_topic(3, "state", t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("casambi/group/3/state", t);
  group_topic(-1, "set", t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("casambi/all/set", t);
  group_topic(-1, "state", t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("casambi/all/state", t);
}

void test_unit_sensor_group_and_bridge_ids() {
  char uid[64];
  unit_sensor_uid("01234567-89AB-cdef-0123-456789abcdef", "battery", uid, sizeof uid);
  TEST_ASSERT_EQUAL_STRING("casambi_0123456789abcdef0123456789abcdef_battery", uid);
  unit_sensor_uid("01234567-89ab-cdef-0123-456789abcdef", "overheat", uid, sizeof uid);
  TEST_ASSERT_EQUAL_STRING("casambi_0123456789abcdef0123456789abcdef_overheat", uid);
  group_uid(3, uid, sizeof uid);
  TEST_ASSERT_EQUAL_STRING("casambi_group_3", uid);
  group_uid(-1, uid, sizeof uid);
  TEST_ASSERT_EQUAL_STRING("casambi_bridge_all", uid);
  bridge_uid("gateway_unit", uid, sizeof uid);
  TEST_ASSERT_EQUAL_STRING("casambi_bridge_gateway_unit", uid);
}

void test_parsing_group_command_topics() {
  int group = 0;
  TEST_ASSERT_TRUE(parse_group_set("casambi/group/3/set", group));
  TEST_ASSERT_EQUAL_INT(3, group);
  TEST_ASSERT_TRUE(parse_group_set("casambi/all/set", group));
  TEST_ASSERT_EQUAL_INT(-1, group);
  const char *bad[] = {"casambi/group//set", "casambi/group/256/set", "casambi/group/03/set", "casambi/group/3/state",
                       "casambi/all/state", "casambi/light/3/set", "casambi/all/set/x", "casambi/group/all/set"};
  for (const char *t : bad) TEST_ASSERT_FALSE_MESSAGE(parse_group_set(t, group), t);
}

void test_light_topics() {
  char t[48];
  light_topic(12, -1, "state", t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("casambi/light/12/state", t);
  light_topic(3, 1, "set", t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("casambi/light/3c1/set", t);
  scene_topic(11, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("casambi/scene/11/set", t);
}

void test_unique_ids() {
  char uid[64];
  unit_uid("01234567-89AB-cdef-0123-456789abcdef", -1, uid, sizeof uid);
  TEST_ASSERT_EQUAL_STRING("casambi_0123456789abcdef0123456789abcdef", uid);
  unit_uid("01234567-89ab-cdef-0123-456789abcdef", 1, uid, sizeof uid);
  TEST_ASSERT_EQUAL_STRING("casambi_0123456789abcdef0123456789abcdef_ch1", uid);
  scene_uid(11, uid, sizeof uid);
  TEST_ASSERT_EQUAL_STRING("casambi_scene_11", uid);
  bridge_uid("link", uid, sizeof uid);
  TEST_ASSERT_EQUAL_STRING("casambi_bridge_link", uid);
  discovery_topic("light", "casambi_x", uid, sizeof uid);
  TEST_ASSERT_EQUAL_STRING("homeassistant/light/casambi_x/config", uid);
}

void test_parsing_command_topics() {
  uint8_t id = 0;
  int ch = 9;
  TEST_ASSERT_TRUE(parse_light_set("casambi/light/12/set", id, ch));
  TEST_ASSERT_EQUAL_UINT8(12, id);
  TEST_ASSERT_EQUAL_INT(-1, ch);
  TEST_ASSERT_TRUE(parse_light_set("casambi/light/3c1/set", id, ch));
  TEST_ASSERT_EQUAL_UINT8(3, id);
  TEST_ASSERT_EQUAL_INT(1, ch);
  TEST_ASSERT_TRUE(parse_scene_set("casambi/scene/11/set", id));
  TEST_ASSERT_EQUAL_UINT8(11, id);
}

void test_malformed_command_topics() {
  uint8_t id = 0;
  int ch = 0;
  const char *bad[] = {"casambi/light//set", "casambi/light/256/set", "casambi/light/012/set",
                       "casambi/light/1x/set", "casambi/light/12/state", "casambi/light/3c/set",
                       "casambi/light/3c8/set", "casambi/light/c1/set", "other/light/1/set",
                       "casambi/light/1/set/extra", "casambi/light/-1/set"};
  for (const char *t : bad) TEST_ASSERT_FALSE_MESSAGE(parse_light_set(t, id, ch), t);
  TEST_ASSERT_FALSE(parse_scene_set("casambi/scene/x/set", id));
  TEST_ASSERT_FALSE(parse_scene_set("casambi/light/1/set", id));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_fixed_topics);
  RUN_TEST(test_light_topics);
  RUN_TEST(test_unit_and_group_topics);
  RUN_TEST(test_unique_ids);
  RUN_TEST(test_unit_sensor_group_and_bridge_ids);
  RUN_TEST(test_parsing_command_topics);
  RUN_TEST(test_parsing_group_command_topics);
  RUN_TEST(test_malformed_command_topics);
  return UNITY_END();
}

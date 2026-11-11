// Commands held across a link drop: short-lived, latest per light, never unbounded.

#include <unity.h>

#include "command_queue.h"

using namespace casambi;

void setUp() {}
void tearDown() {}

static Command light(uint8_t id, int8_t ch, bool on, uint32_t at) {
  return Command{Command::Kind::Light, id, ch, {on, -1}, at};
}

static Command scene(uint8_t id, uint32_t at) { return Command{Command::Kind::Scene, id, -1, {true, -1}, at}; }

void test_arrival_order_is_kept() {
  PendingCommands q;
  q.push(light(1, -1, true, 100));
  q.push(scene(11, 110));
  q.push(light(2, -1, false, 120));
  Command c{};
  TEST_ASSERT_TRUE(q.pop(200, c));
  TEST_ASSERT_EQUAL_UINT8(1, c.id);
  TEST_ASSERT_TRUE(q.pop(200, c));
  TEST_ASSERT_EQUAL(Command::Kind::Scene, c.kind);
  TEST_ASSERT_TRUE(q.pop(200, c));
  TEST_ASSERT_EQUAL_UINT8(2, c.id);
  TEST_ASSERT_FALSE(q.pop(200, c));
}

void test_the_latest_command_per_light_replaces_the_earlier() {
  PendingCommands q;
  q.push(light(1, -1, true, 100));
  q.push(light(1, 0, true, 105));  // a channel is a different light
  q.push(light(1, -1, false, 110));
  TEST_ASSERT_EQUAL_UINT8(2, q.count());
  Command c{};
  TEST_ASSERT_TRUE(q.pop(200, c));
  TEST_ASSERT_EQUAL_INT8(0, c.channel);
  TEST_ASSERT_TRUE(q.pop(200, c));
  TEST_ASSERT_FALSE(c.light.on);
}

void test_repeated_scenes_are_all_kept() {
  PendingCommands q;
  q.push(scene(11, 100));
  q.push(scene(11, 101));
  TEST_ASSERT_EQUAL_UINT8(2, q.count());
}

void test_stale_commands_are_dropped() {
  PendingCommands q;
  q.push(light(1, -1, true, 1000));
  q.push(light(2, -1, true, 9000));
  Command c{};
  TEST_ASSERT_TRUE(q.pop(1000 + kPendingMaxAgeMs + 1, c));
  TEST_ASSERT_EQUAL_UINT8(2, c.id);
  TEST_ASSERT_EQUAL_UINT32(1, q.dropped());
}

void test_ages_survive_the_millis_rollover() {
  PendingCommands q;
  q.push(light(1, -1, true, 0xFFFFF000u));
  Command c{};
  TEST_ASSERT_TRUE(q.pop(0x00000100u, c));
}

void test_full_queue_drops_the_oldest() {
  PendingCommands q;
  for (uint8_t i = 0; i < kPendingCommands + 3; i++) q.push(light(i, -1, true, 100));
  TEST_ASSERT_EQUAL_UINT8(kPendingCommands, q.count());
  Command c{};
  TEST_ASSERT_TRUE(q.pop(200, c));
  TEST_ASSERT_EQUAL_UINT8(3, c.id);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_arrival_order_is_kept);
  RUN_TEST(test_the_latest_command_per_light_replaces_the_earlier);
  RUN_TEST(test_repeated_scenes_are_all_kept);
  RUN_TEST(test_stale_commands_are_dropped);
  RUN_TEST(test_ages_survive_the_millis_rollover);
  RUN_TEST(test_full_queue_drops_the_oldest);
  return UNITY_END();
}

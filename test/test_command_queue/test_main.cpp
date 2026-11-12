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
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_UINT8(1, c.id);
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL(Command::Kind::Scene, c.kind);
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_UINT8(2, c.id);
  TEST_ASSERT_FALSE(q.pop(200, 200, c));
}

void test_the_latest_command_per_light_replaces_the_earlier() {
  PendingCommands q;
  q.push(light(1, -1, true, 100));
  q.push(light(1, 0, true, 105));  // a channel is a different light
  q.push(light(1, -1, false, 110));
  TEST_ASSERT_EQUAL_UINT8(2, q.count());
  Command c{};
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_INT8(0, c.channel);
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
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
  const uint32_t now = 1000 + kPendingMaxAgeMs + 1;
  TEST_ASSERT_TRUE(q.pop(now, now, c));
  TEST_ASSERT_EQUAL_UINT8(2, c.id);
  TEST_ASSERT_EQUAL_UINT32(1, q.dropped());
}

// The mesh passes the authentication answer as `back`: the wait for the state burst (up to 4 s)
// and the commands ahead of it must not eat into a held command's 15 s.
void test_a_held_command_is_judged_when_the_link_came_back() {
  PendingCommands q;
  q.push(light(1, -1, true, 1000));
  Command c{};
  const uint32_t back = 1000 + 14000;
  TEST_ASSERT_TRUE(q.pop(back + 4500, back, c));
  TEST_ASSERT_EQUAL_UINT8(1, c.id);

  q.push(light(2, -1, true, 1000));
  const uint32_t late = 1000 + kPendingMaxAgeMs + 1;
  TEST_ASSERT_FALSE(q.pop(late, late, c));
  TEST_ASSERT_EQUAL_UINT32(1, q.dropped());
}

void test_a_command_that_arrived_after_the_link_came_back_is_judged_now() {
  PendingCommands q;
  q.push(light(1, -1, true, 5000));
  Command c{};
  TEST_ASSERT_FALSE(q.pop(5000 + kPendingMaxAgeMs + 1, 1000, c));
  const uint32_t month = 30u * 24 * 3600 * 1000;  // a session past half the millis() range
  q.push(light(2, -1, true, 1000 + month));
  TEST_ASSERT_TRUE(q.pop(1000 + month + 10, 1000, c));
}

// A scene then a light command for one of its lights: a failed write must not swap them.
void test_a_failed_command_goes_back_ahead_of_newer_ones() {
  PendingCommands q;
  q.push(scene(11, 100));
  q.push(light(5, -1, false, 110));
  Command c{};
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  q.requeue(c);
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL(Command::Kind::Scene, c.kind);
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_UINT8(5, c.id);
  TEST_ASSERT_FALSE(c.light.on);
}

void test_requeue_into_a_full_queue_drops_the_oldest() {
  PendingCommands q;
  for (uint8_t i = 0; i < kPendingCommands; i++) q.push(light(i, -1, true, 100));
  q.requeue(light(99, -1, true, 90));
  TEST_ASSERT_EQUAL_UINT8(kPendingCommands, q.count());
  TEST_ASSERT_EQUAL_UINT32(1, q.dropped());
  Command c{};
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_UINT8(0, c.id);
}

void test_ages_survive_the_millis_rollover() {
  PendingCommands q;
  q.push(light(1, -1, true, 0xFFFFF000u));
  Command c{};
  TEST_ASSERT_TRUE(q.pop(0x00000100u, 0x00000100u, c));
}

void test_full_queue_drops_the_oldest_and_counts_it() {
  PendingCommands q;
  for (uint8_t i = 0; i < kPendingCommands + 3; i++) q.push(light(i, -1, true, 100));
  TEST_ASSERT_EQUAL_UINT8(kPendingCommands, q.count());
  TEST_ASSERT_EQUAL_UINT32(3, q.dropped());
  Command c{};
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_UINT8(3, c.id);
}

// Home Assistant sends an area or "all lights" call as one command per light, back to back.
void test_a_whole_house_burst_fits() {
  PendingCommands q;
  for (uint8_t i = 0; i < 29; i++) q.push(light(i, -1, false, 100 + i));
  Command c{};
  for (uint8_t i = 0; i < 29; i++) {
    TEST_ASSERT_TRUE(q.pop(200, 200, c));
    TEST_ASSERT_EQUAL_UINT8(i, c.id);
  }
  TEST_ASSERT_FALSE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_UINT32(0, q.dropped());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_arrival_order_is_kept);
  RUN_TEST(test_the_latest_command_per_light_replaces_the_earlier);
  RUN_TEST(test_repeated_scenes_are_all_kept);
  RUN_TEST(test_stale_commands_are_dropped);
  RUN_TEST(test_a_held_command_is_judged_when_the_link_came_back);
  RUN_TEST(test_a_command_that_arrived_after_the_link_came_back_is_judged_now);
  RUN_TEST(test_a_failed_command_goes_back_ahead_of_newer_ones);
  RUN_TEST(test_requeue_into_a_full_queue_drops_the_oldest);
  RUN_TEST(test_ages_survive_the_millis_rollover);
  RUN_TEST(test_full_queue_drops_the_oldest_and_counts_it);
  RUN_TEST(test_a_whole_house_burst_fits);
  return UNITY_END();
}

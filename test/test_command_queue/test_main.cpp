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

static Command group(uint8_t id, bool on, uint32_t at) { return Command{Command::Kind::Group, id, -1, {on, -1}, at}; }

static Command all(bool on, uint32_t at) { return Command{Command::Kind::All, 0, -1, {on, -1}, at}; }

// A command that covers no unit's waiting commands.
static uint32_t push(PendingCommands &q, const Command &c) {
  return q.push(c, [](uint8_t) { return false; });
}

static bool unit_1_or_2(uint8_t id) { return id == 1 || id == 2; }

void test_arrival_order_is_kept() {
  PendingCommands q;
  push(q, light(1, -1, true, 100));
  push(q, scene(11, 110));
  push(q, light(2, -1, false, 120));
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
  push(q, light(1, -1, true, 100));
  push(q, light(1, 0, true, 105));  // a channel is a different light
  push(q, light(1, -1, false, 110));
  TEST_ASSERT_EQUAL_UINT8(2, q.count());
  Command c{};
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_INT8(0, c.channel);
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_FALSE(c.light.on);
}

void test_repeated_scenes_are_all_kept() {
  PendingCommands q;
  push(q, scene(11, 100));
  push(q, scene(11, 101));
  TEST_ASSERT_EQUAL_UINT8(2, q.count());
}

// It would override them when it runs, after a wave of writes it makes needless.
void test_a_group_command_replaces_its_members_waiting_commands() {
  PendingCommands q;
  push(q, light(1, -1, true, 100));
  push(q, light(2, 0, true, 101));  // a member's channel
  push(q, light(3, -1, true, 102));
  push(q, scene(11, 103));
  push(q, group(6, true, 104));
  q.push(group(5, false, 110), unit_1_or_2);
  TEST_ASSERT_EQUAL_UINT8(4, q.count());
  Command c{};
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_UINT8(3, c.id);
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL(Command::Kind::Scene, c.kind);
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_UINT8(6, c.id);
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL(Command::Kind::Group, c.kind);
  TEST_ASSERT_EQUAL_UINT8(5, c.id);
}

void test_the_latest_command_per_group_and_for_all_replaces_the_earlier() {
  PendingCommands q;
  q.push(group(5, true, 100), unit_1_or_2);
  q.push(group(6, true, 101), unit_1_or_2);
  q.push(group(5, false, 102), unit_1_or_2);
  q.push(all(true, 103), unit_1_or_2);
  q.push(all(false, 104), unit_1_or_2);
  TEST_ASSERT_EQUAL_UINT8(3, q.count());
  Command c{};
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_UINT8(6, c.id);
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_UINT8(5, c.id);
  TEST_ASSERT_FALSE(c.light.on);
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL(Command::Kind::All, c.kind);
  TEST_ASSERT_FALSE(c.light.on);
}

void test_all_replaces_every_waiting_light_command() {
  PendingCommands q;
  push(q, light(1, -1, true, 100));
  push(q, light(9, 1, true, 101));
  push(q, scene(11, 102));
  push(q, group(5, true, 103));
  q.push(all(false, 110), [](uint8_t) { return true; });
  TEST_ASSERT_EQUAL_UINT8(3, q.count());
  Command c{};
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL(Command::Kind::Scene, c.kind);
}

// The mesh compares them to tell a newer command for a unit from an older one.
void test_each_command_taken_gets_a_higher_seq() {
  PendingCommands q;
  const uint32_t first = push(q, light(1, -1, true, 100));
  const uint32_t second = push(q, scene(11, 101));
  TEST_ASSERT_GREATER_THAN_UINT32(first, second);
  Command c{};
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_UINT32(first, c.seq);
  q.requeue(c);
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_UINT32(first, c.seq);
  TEST_ASSERT_GREATER_THAN_UINT32(second, push(q, light(1, -1, false, 102)));
}

void test_stale_commands_are_dropped() {
  PendingCommands q;
  push(q, light(1, -1, true, 1000));
  push(q, light(2, -1, true, 9000));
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
  push(q, light(1, -1, true, 1000));
  Command c{};
  const uint32_t back = 1000 + 14000;
  TEST_ASSERT_TRUE(q.pop(back + 4500, back, c));
  TEST_ASSERT_EQUAL_UINT8(1, c.id);

  push(q, light(2, -1, true, 1000));
  const uint32_t late = 1000 + kPendingMaxAgeMs + 1;
  TEST_ASSERT_FALSE(q.pop(late, late, c));
  TEST_ASSERT_EQUAL_UINT32(1, q.dropped());
}

void test_a_command_that_arrived_after_the_link_came_back_is_judged_now() {
  PendingCommands q;
  push(q, light(1, -1, true, 5000));
  Command c{};
  TEST_ASSERT_FALSE(q.pop(5000 + kPendingMaxAgeMs + 1, 1000, c));
  const uint32_t month = 30u * 24 * 3600 * 1000;  // a session past half the millis() range
  push(q, light(2, -1, true, 1000 + month));
  TEST_ASSERT_TRUE(q.pop(1000 + month + 10, 1000, c));
}

// A scene then a light command for one of its lights: a failed write must not swap them.
void test_a_failed_command_goes_back_ahead_of_newer_ones() {
  PendingCommands q;
  push(q, scene(11, 100));
  push(q, light(5, -1, false, 110));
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
  for (uint8_t i = 0; i < kPendingCommands; i++) push(q, light(i, -1, true, 100));
  q.requeue(light(99, -1, true, 90));
  TEST_ASSERT_EQUAL_UINT8(kPendingCommands, q.count());
  TEST_ASSERT_EQUAL_UINT32(1, q.dropped());
  Command c{};
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_UINT8(0, c.id);
}

void test_ages_survive_the_millis_rollover() {
  PendingCommands q;
  push(q, light(1, -1, true, 0xFFFFF000u));
  Command c{};
  TEST_ASSERT_TRUE(q.pop(0x00000100u, 0x00000100u, c));
}

void test_full_queue_drops_the_oldest_and_counts_it() {
  PendingCommands q;
  for (uint8_t i = 0; i < kPendingCommands + 3; i++) push(q, light(i, -1, true, 100));
  TEST_ASSERT_EQUAL_UINT8(kPendingCommands, q.count());
  TEST_ASSERT_EQUAL_UINT32(3, q.dropped());
  Command c{};
  TEST_ASSERT_TRUE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_UINT8(3, c.id);
}

// Home Assistant sends an area or "all lights" call as one command per light, back to back.
void test_a_whole_house_burst_fits() {
  PendingCommands q;
  for (uint8_t i = 0; i < 29; i++) push(q, light(i, -1, false, 100 + i));
  Command c{};
  for (uint8_t i = 0; i < 29; i++) {
    TEST_ASSERT_TRUE(q.pop(200, 200, c));
    TEST_ASSERT_EQUAL_UINT8(i, c.id);
  }
  TEST_ASSERT_FALSE(q.pop(200, 200, c));
  TEST_ASSERT_EQUAL_UINT32(0, q.dropped());
}

// What the agent API's command journal is told when a command leaves unsent.
static Gone g_why[8];
static uint32_t g_ticket[8];
static uint8_t g_gone = 0;
static void note_gone(const Command &c, Gone why) {
  if (g_gone < 8) {
    g_why[g_gone] = why;
    g_ticket[g_gone] = c.ticket;
  }
  g_gone++;
}

static Command ticketed(Command c, uint32_t ticket) {
  c.ticket = ticket;
  return c;
}

void test_the_observer_hears_a_superseded_command() {
  g_gone = 0;
  PendingCommands q;
  q.observe(note_gone);
  push(q, ticketed(light(1, -1, true, 0), 11));
  push(q, ticketed(light(1, -1, false, 10), 12));
  TEST_ASSERT_EQUAL_UINT8(1, g_gone);
  TEST_ASSERT_EQUAL(Gone::Superseded, g_why[0]);
  TEST_ASSERT_EQUAL_UINT32(11, g_ticket[0]);
}

void test_the_observer_hears_a_member_a_group_command_covers() {
  g_gone = 0;
  PendingCommands q;
  q.observe(note_gone);
  push(q, ticketed(light(2, -1, true, 0), 21));
  q.push(ticketed(group(1, false, 5), 22), unit_1_or_2);
  TEST_ASSERT_EQUAL_UINT8(1, g_gone);
  TEST_ASSERT_EQUAL(Gone::Superseded, g_why[0]);
  TEST_ASSERT_EQUAL_UINT32(21, g_ticket[0]);
}

void test_the_observer_hears_an_expired_and_an_overflowed_command() {
  g_gone = 0;
  PendingCommands q;
  q.observe(note_gone);
  push(q, ticketed(scene(1, 0), 31));
  Command out;
  TEST_ASSERT_FALSE(q.pop(kPendingMaxAgeMs + 1, kPendingMaxAgeMs + 1, out));
  TEST_ASSERT_EQUAL_UINT8(1, g_gone);
  TEST_ASSERT_EQUAL(Gone::Expired, g_why[0]);
  TEST_ASSERT_EQUAL_UINT32(31, g_ticket[0]);
  g_gone = 0;
  for (uint8_t i = 0; i <= kPendingCommands; i++) push(q, ticketed(scene(1, 100), 100u + i));
  TEST_ASSERT_EQUAL_UINT8(1, g_gone);
  TEST_ASSERT_EQUAL(Gone::Overflow, g_why[0]);
  TEST_ASSERT_EQUAL_UINT32(100, g_ticket[0]);
}

// With the link down, a held command expires on time, and the observer hears it.
void test_prune_drops_what_has_waited_past_its_time() {
  g_gone = 0;
  PendingCommands q;
  q.observe(note_gone);
  push(q, ticketed(light(1, -1, true, 0), 41));
  push(q, ticketed(light(2, -1, true, 10000), 42));
  q.prune(kPendingMaxAgeMs - 1);
  TEST_ASSERT_EQUAL_UINT8(2, q.count());
  q.prune(kPendingMaxAgeMs);  // the same edge pop() uses
  TEST_ASSERT_EQUAL_UINT8(1, q.count());
  TEST_ASSERT_EQUAL_UINT8(1, g_gone);
  TEST_ASSERT_EQUAL(Gone::Expired, g_why[0]);
  TEST_ASSERT_EQUAL_UINT32(41, g_ticket[0]);
  TEST_ASSERT_EQUAL_UINT32(1, q.dropped());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_arrival_order_is_kept);
  RUN_TEST(test_the_latest_command_per_light_replaces_the_earlier);
  RUN_TEST(test_repeated_scenes_are_all_kept);
  RUN_TEST(test_a_group_command_replaces_its_members_waiting_commands);
  RUN_TEST(test_the_latest_command_per_group_and_for_all_replaces_the_earlier);
  RUN_TEST(test_all_replaces_every_waiting_light_command);
  RUN_TEST(test_each_command_taken_gets_a_higher_seq);
  RUN_TEST(test_stale_commands_are_dropped);
  RUN_TEST(test_a_held_command_is_judged_when_the_link_came_back);
  RUN_TEST(test_a_command_that_arrived_after_the_link_came_back_is_judged_now);
  RUN_TEST(test_a_failed_command_goes_back_ahead_of_newer_ones);
  RUN_TEST(test_requeue_into_a_full_queue_drops_the_oldest);
  RUN_TEST(test_ages_survive_the_millis_rollover);
  RUN_TEST(test_full_queue_drops_the_oldest_and_counts_it);
  RUN_TEST(test_a_whole_house_burst_fits);
  RUN_TEST(test_the_observer_hears_a_superseded_command);
  RUN_TEST(test_the_observer_hears_a_member_a_group_command_covers);
  RUN_TEST(test_the_observer_hears_an_expired_and_an_overflowed_command);
  RUN_TEST(test_prune_drops_what_has_waited_past_its_time);
  return UNITY_END();
}

// Light commands checked against the target's next matching state report.

#include <unity.h>

#include <vector>

#include "confirm.h"

using namespace casambi;

void setUp() {}
void tearDown() {}

static const Expect kOn{Expect::Kind::On, {}};
static const Expect kOff{Expect::Kind::Off, {}};

static Command light(uint8_t id, bool on) { return Command{Command::Kind::Light, id, -1, {on, -1}, 0}; }

static Command group(uint8_t id, uint32_t seq) { return Command{Command::Kind::Group, id, -1, {false, -1}, 0, seq}; }

static uint64_t bit(uint8_t i) { return uint64_t{1} << i; }

static void none(const Sent &) {}

// A report whose unit now shows `shows`.
static int32_t report(Confirmations &c, uint8_t index, uint32_t at, Expect::Kind shows) {
  return c.on_report(index, at, [shows](const Expect &e) { return e.kind == shows; });
}

void test_a_matching_report_confirms_with_its_latency() {
  Confirmations c;
  c.on_sent(bit(3), 0, 1000, kOn, light(4, true), none);
  TEST_ASSERT_EQUAL_INT32(120, report(c, 3, 1120, Expect::Kind::On));
  TEST_ASSERT_EQUAL_UINT8(0, c.count());
  TEST_ASSERT_EQUAL_UINT32(1, c.counts().confirmed);
  TEST_ASSERT_EQUAL_UINT32(120, c.counts().last_latency_ms);
  TEST_ASSERT_EQUAL_UINT32(120, c.counts().max_latency_ms);
}

void test_a_report_stamped_before_the_send_is_ignored() {
  Confirmations c;
  c.on_sent(bit(3), bit(5), 1000, kOn, light(4, true), none);
  TEST_ASSERT_EQUAL_INT32(-1, report(c, 3, 999, Expect::Kind::On));
  TEST_ASSERT_EQUAL_INT32(-1, report(c, 3, 1000, Expect::Kind::On));
  report(c, 5, 1000, Expect::Kind::On);
  TEST_ASSERT_EQUAL_UINT8(1, c.count());
  TEST_ASSERT_EQUAL_UINT32(0, c.counts().confirmed);
  TEST_ASSERT_EQUAL_UINT32(0, c.counts().noop_reported);
}

void test_a_report_of_another_state_leaves_the_entry() {
  Confirmations c;
  c.on_sent(bit(3), 0, 1000, kOff, light(4, false), none);
  TEST_ASSERT_EQUAL_INT32(-1, report(c, 3, 1050, Expect::Kind::On));
  TEST_ASSERT_EQUAL_INT32(-1, report(c, 4, 1060, Expect::Kind::Off));  // another unit
  TEST_ASSERT_EQUAL_UINT8(1, c.count());
  TEST_ASSERT_TRUE(c.awaited(3));
  TEST_ASSERT_FALSE(c.awaited(4));
  TEST_ASSERT_EQUAL_INT32(300, report(c, 3, 1300, Expect::Kind::Off));
}

void test_a_noop_clears_on_any_report() {
  Confirmations c;
  c.on_sent(0, bit(7), 1000, kOn, light(8, true), none);
  TEST_ASSERT_FALSE(c.awaited(7));
  TEST_ASSERT_EQUAL_INT32(-1, report(c, 7, 1040, Expect::Kind::Off));
  TEST_ASSERT_EQUAL_UINT8(0, c.count());
  TEST_ASSERT_EQUAL_UINT32(1, c.counts().noop_reported);
  TEST_ASSERT_EQUAL_UINT32(0, c.counts().confirmed);
}

void test_expiry_hands_over_what_is_left() {
  Confirmations c;
  c.on_sent(bit(3), 0, 1000, kOn, light(4, true), none);
  c.on_sent(0, bit(5), 1100, kOn, light(6, true), none);
  std::vector<Sent> gone;
  const auto keep = [&](const Sent &s) { gone.push_back(s); };
  c.expire(2999, keep);
  TEST_ASSERT_EQUAL_UINT(0, gone.size());
  c.expire(3000, keep);
  TEST_ASSERT_EQUAL_UINT(1, gone.size());
  TEST_ASSERT_EQUAL_HEX64(bit(3), gone[0].expect);
  TEST_ASSERT_EQUAL_UINT8(4, gone[0].cmd.id);
  TEST_ASSERT_EQUAL_UINT8(1, c.count());
  TEST_ASSERT_EQUAL_UINT32(1, c.counts().unconfirmed);
  c.expire(3100, keep);
  TEST_ASSERT_EQUAL_UINT(2, gone.size());
  TEST_ASSERT_EQUAL_HEX64(bit(5), gone[1].noop);
  TEST_ASSERT_EQUAL_UINT32(1, c.counts().noop_silent);
  TEST_ASSERT_EQUAL_UINT8(0, c.count());
}

void test_ages_survive_the_clock_rollover() {
  Confirmations c;
  const uint32_t sent = 0xFFFFFF00u;
  c.on_sent(bit(1), 0, sent, kOn, light(2, true), none);
  int expired = 0;
  c.expire(sent + 1999, [&](const Sent &) { expired++; });
  TEST_ASSERT_EQUAL_INT(0, expired);
  TEST_ASSERT_EQUAL_INT32(0x180, report(c, 1, sent + 0x180, Expect::Kind::On));  // past zero
  c.on_sent(bit(1), 0, sent, kOn, light(2, true), none);
  c.expire(sent + 2000, [&](const Sent &) { expired++; });
  TEST_ASSERT_EQUAL_INT(1, expired);
}

// Handed over, not lost: its unit's local echo must not pass for a report once nothing awaits it.
void test_a_ninth_entry_hands_over_the_oldest() {
  Confirmations c;
  std::vector<Sent> gone;
  for (uint8_t i = 0; i < 9; i++) {
    c.on_sent(bit(i), 0, 1000 + i, kOn, light(static_cast<uint8_t>(i + 1), true), [&](const Sent &s) { gone.push_back(s); });
  }
  TEST_ASSERT_EQUAL_UINT8(kConfirmSlots, c.count());
  TEST_ASSERT_EQUAL_UINT32(1, c.counts().dropped);
  TEST_ASSERT_EQUAL_UINT(1, gone.size());
  TEST_ASSERT_EQUAL_HEX64(bit(0), gone[0].expect);
  TEST_ASSERT_FALSE(c.awaited(0));
  TEST_ASSERT_TRUE(c.awaited(8));
}

void test_a_newer_command_replaces_the_older_expectation() {
  Confirmations c;
  c.on_sent(bit(3), 0, 1000, kOn, light(4, true), none);
  c.on_sent(bit(3), 0, 1030, kOff, light(4, false), none);
  TEST_ASSERT_EQUAL_UINT8(1, c.count());
  TEST_ASSERT_EQUAL_INT32(70, report(c, 3, 1100, Expect::Kind::Off));
  TEST_ASSERT_EQUAL_UINT32(1, c.counts().confirmed);
  int expired = 0;
  c.expire(5000, [&](const Sent &) { expired++; });
  TEST_ASSERT_EQUAL_INT(0, expired);
  TEST_ASSERT_EQUAL_UINT32(0, c.counts().unconfirmed);
}

// A group entry carries the fallback for its members: never pushed out unseen.
void test_a_full_table_drops_a_single_unit_entry_before_any_group() {
  Confirmations c;
  c.on_sent(bit(0), 0, 1000, kOff, group(1, 1), none);
  for (uint8_t i = 1; i < kConfirmSlots; i++) c.on_sent(bit(i), 0, 1000 + i, kOn, light(i, true), none);
  std::vector<Sent> gone;
  c.on_sent(bit(9), 0, 1100, kOn, light(9, true), [&](const Sent &s) { gone.push_back(s); });
  TEST_ASSERT_EQUAL_UINT8(kConfirmSlots, c.count());
  TEST_ASSERT_EQUAL_UINT32(1, c.counts().dropped);
  TEST_ASSERT_EQUAL_UINT(1, gone.size());
  TEST_ASSERT_EQUAL(Command::Kind::Light, gone[0].cmd.kind);
  TEST_ASSERT_EQUAL_HEX64(bit(1), gone[0].expect);
  TEST_ASSERT_TRUE(c.awaited(0));
  TEST_ASSERT_FALSE(c.awaited(1));
  TEST_ASSERT_TRUE(c.awaited(9));
}

void test_a_table_of_groups_expires_its_oldest_at_once() {
  Confirmations c;
  for (uint8_t i = 0; i < kConfirmSlots; i++) c.on_sent(bit(i), 0, 1000 + i, kOff, group(i + 1, i + 1), none);
  std::vector<Sent> early;
  c.on_sent(bit(9), 0, 1100, kOn, light(9, true), [&](const Sent &s) { early.push_back(s); });
  TEST_ASSERT_EQUAL_UINT(1, early.size());
  TEST_ASSERT_EQUAL_UINT8(1, early[0].cmd.id);
  TEST_ASSERT_EQUAL_HEX64(bit(0), early[0].expect);
  TEST_ASSERT_EQUAL_UINT8(kConfirmSlots, c.count());
  TEST_ASSERT_EQUAL_UINT32(0, c.counts().dropped);
  TEST_ASSERT_EQUAL_UINT32(1, c.counts().unconfirmed);
}

// Group entries carry their members' fallback; a unit entry, an echo nothing confirmed.
void test_a_session_end_hands_over_every_entry() {
  Confirmations c;
  c.on_sent(bit(3), 0, 1000, kOn, light(4, true), none);
  c.on_sent(bit(5), bit(6), 1000, kOff, group(2, 9), none);
  std::vector<Sent> gone;
  c.end_session([&](const Sent &s) { gone.push_back(s); });
  TEST_ASSERT_EQUAL_UINT8(0, c.count());
  TEST_ASSERT_EQUAL_UINT(2, gone.size());
  TEST_ASSERT_EQUAL(Command::Kind::Light, gone[0].cmd.kind);
  TEST_ASSERT_EQUAL_HEX64(bit(3), gone[0].expect);
  TEST_ASSERT_EQUAL(Command::Kind::Group, gone[1].cmd.kind);
  TEST_ASSERT_EQUAL_HEX64(bit(5), gone[1].expect);
  TEST_ASSERT_EQUAL_UINT8(2, gone[1].tracked);
  TEST_ASSERT_EQUAL_UINT32(1, c.counts().unconfirmed);
  int expired = 0;
  c.expire(9000, [&](const Sent &) { expired++; });
  TEST_ASSERT_EQUAL_INT(0, expired);
}

// touch[i]: the seq of the last command taken that names units[i], alone or in a group.
void test_the_fallback_leaves_members_to_newer_commands_and_scenes() {
  uint32_t touch[kMaxUnits] = {};
  touch[0] = 5;
  touch[1] = 7;  // a newer command for unit index 1
  touch[2] = 5;
  const uint64_t left = bit(0) | bit(1) | bit(2);
  TEST_ASSERT_EQUAL_HEX64(bit(0) | bit(2), fallback_members(left, 5, touch, 3));
  TEST_ASSERT_EQUAL_HEX64(0, fallback_members(left, 5, touch, 6));  // a scene taken since
  TEST_ASSERT_EQUAL_HEX64(bit(2), fallback_members(bit(2), 5, touch, 5));
}

static FixtureType dimmer() {
  FixtureType t{};
  t.state_len = 1;
  t.controls = 1;
  t.control[0] = {ControlType::Dimmer, 0, 8, 255, false};
  return t;
}

static Unit heard_unit(uint8_t level, bool online = true) {
  Unit u{};
  u.reported = u.heard = true;
  u.online = online;
  u.on = level != 0;
  u.raw[0] = level;
  return u;
}

void test_what_is_tracked_and_how() {
  const FixtureType t = dimmer();
  TEST_ASSERT_EQUAL(Track::None, track(heard_unit(0x80, false), t, kOn, false));
  TEST_ASSERT_EQUAL(Track::Noop, track(heard_unit(0x80), t, kOn, false));
  TEST_ASSERT_EQUAL(Track::Expect, track(heard_unit(0x00), t, kOn, false));
  TEST_ASSERT_EQUAL(Track::Expect, track(heard_unit(0x80), t, kOn, true));  // its state may be an echo
  Unit u = heard_unit(0x80);
  u.unconfirmed = true;
  TEST_ASSERT_EQUAL(Track::Expect, track(u, t, kOn, false));
  Unit echoed{};  // a sent state applied locally, never reported: offline or not is unknown
  echoed.reported = true;
  echoed.on = true;
  echoed.raw[0] = 0x80;
  TEST_ASSERT_EQUAL(Track::Expect, track(echoed, t, kOn, false));
}

// What the agent API's command journal is told: a command whose units all reported, and one a
// newer command took over.
static std::vector<std::pair<Settled, uint32_t>> g_settled;
static void note_settled(const Sent &, Settled how, uint32_t latency) { g_settled.push_back({how, latency}); }

void test_the_observer_hears_a_confirmation_with_its_latency() {
  g_settled.clear();
  Confirmations c;
  c.observe(note_settled);
  c.on_sent(bit(3), 0, 1000, kOn, light(4, true), none);
  report(c, 3, 1075, Expect::Kind::On);
  TEST_ASSERT_EQUAL_UINT32(1, g_settled.size());
  TEST_ASSERT_EQUAL(Settled::Confirmed, g_settled[0].first);
  TEST_ASSERT_EQUAL_UINT32(75, g_settled[0].second);
}

void test_the_observer_hears_an_entry_a_newer_command_took_over() {
  g_settled.clear();
  Confirmations c;
  c.observe(note_settled);
  c.on_sent(bit(3), 0, 1000, kOn, light(4, true), none);
  c.on_sent(bit(3), 0, 1100, kOff, light(4, false), none);
  TEST_ASSERT_EQUAL_UINT32(1, g_settled.size());
  TEST_ASSERT_EQUAL(Settled::Replaced, g_settled[0].first);
  TEST_ASSERT_EQUAL_UINT8(1, c.count());
}

// The reviewer's case: a group with an already-on member; a newer command takes the one it awaited.
// The entry still watches the already-on member, but nothing left can confirm it.
void test_a_group_whose_awaited_member_is_taken_over_is_replaced_at_once() {
  g_settled.clear();
  Confirmations c;
  c.observe(note_settled);
  c.on_sent(bit(1), bit(2), 1000, kOn, group(1, 5), none);
  c.on_sent(bit(1), 0, 1100, kOff, light(1, false), none);
  TEST_ASSERT_EQUAL_UINT32(1, g_settled.size());
  TEST_ASSERT_EQUAL(Settled::Replaced, g_settled[0].first);
  report(c, 2, 1200, Expect::Kind::On);  // the already-on member reports: no second word
  TEST_ASSERT_EQUAL_UINT32(1, g_settled.size());
}

// Some members taken over, the rest reporting: replaced, and not counted as confirmed.
void test_a_group_partly_taken_over_then_reported_is_replaced() {
  g_settled.clear();
  Confirmations c;
  c.observe(note_settled);
  c.on_sent(bit(1) | bit(2), 0, 1000, kOn, group(1, 5), none);
  c.on_sent(bit(1), 0, 1100, kOff, light(1, false), none);
  TEST_ASSERT_EQUAL_UINT32(0, g_settled.size());
  report(c, 2, 1150, Expect::Kind::On);
  TEST_ASSERT_EQUAL_UINT32(1, g_settled.size());
  TEST_ASSERT_EQUAL(Settled::Replaced, g_settled[0].first);
  TEST_ASSERT_EQUAL_UINT32(0, c.counts().confirmed);
}

void test_a_partial_report_tells_the_observer_nothing() {
  g_settled.clear();
  Confirmations c;
  c.observe(note_settled);
  c.on_sent(bit(1) | bit(2), 0, 1000, kOn, group(1, 5), none);
  report(c, 1, 1050, Expect::Kind::On);
  TEST_ASSERT_EQUAL_UINT32(0, g_settled.size());
  report(c, 2, 1090, Expect::Kind::On);
  TEST_ASSERT_EQUAL_UINT32(1, g_settled.size());
  TEST_ASSERT_EQUAL_UINT32(90, g_settled[0].second);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_a_matching_report_confirms_with_its_latency);
  RUN_TEST(test_a_report_stamped_before_the_send_is_ignored);
  RUN_TEST(test_a_report_of_another_state_leaves_the_entry);
  RUN_TEST(test_a_noop_clears_on_any_report);
  RUN_TEST(test_expiry_hands_over_what_is_left);
  RUN_TEST(test_ages_survive_the_clock_rollover);
  RUN_TEST(test_a_ninth_entry_hands_over_the_oldest);
  RUN_TEST(test_a_newer_command_replaces_the_older_expectation);
  RUN_TEST(test_a_full_table_drops_a_single_unit_entry_before_any_group);
  RUN_TEST(test_a_table_of_groups_expires_its_oldest_at_once);
  RUN_TEST(test_a_session_end_hands_over_every_entry);
  RUN_TEST(test_the_fallback_leaves_members_to_newer_commands_and_scenes);
  RUN_TEST(test_what_is_tracked_and_how);
  RUN_TEST(test_the_observer_hears_a_confirmation_with_its_latency);
  RUN_TEST(test_the_observer_hears_an_entry_a_newer_command_took_over);
  RUN_TEST(test_a_partial_report_tells_the_observer_nothing);
  RUN_TEST(test_a_group_whose_awaited_member_is_taken_over_is_replaced_at_once);
  RUN_TEST(test_a_group_partly_taken_over_then_reported_is_replaced);
  return UNITY_END();
}

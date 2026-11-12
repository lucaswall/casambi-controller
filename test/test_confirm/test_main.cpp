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

static uint64_t bit(uint8_t i) { return uint64_t{1} << i; }

// A report whose unit now shows `shows`.
static int32_t report(Confirmations &c, uint8_t index, uint32_t at, Expect::Kind shows) {
  return c.on_report(index, at, [shows](const Expect &e) { return e.kind == shows; });
}

void test_a_matching_report_confirms_with_its_latency() {
  Confirmations c;
  c.on_sent(bit(3), 0, 1000, kOn, light(4, true));
  TEST_ASSERT_EQUAL_INT32(120, report(c, 3, 1120, Expect::Kind::On));
  TEST_ASSERT_EQUAL_UINT8(0, c.count());
  TEST_ASSERT_EQUAL_UINT32(1, c.counts().confirmed);
  TEST_ASSERT_EQUAL_UINT32(120, c.counts().last_latency_ms);
  TEST_ASSERT_EQUAL_UINT32(120, c.counts().max_latency_ms);
}

void test_a_report_stamped_before_the_send_is_ignored() {
  Confirmations c;
  c.on_sent(bit(3), bit(5), 1000, kOn, light(4, true));
  TEST_ASSERT_EQUAL_INT32(-1, report(c, 3, 999, Expect::Kind::On));
  TEST_ASSERT_EQUAL_INT32(-1, report(c, 3, 1000, Expect::Kind::On));
  report(c, 5, 1000, Expect::Kind::On);
  TEST_ASSERT_EQUAL_UINT8(1, c.count());
  TEST_ASSERT_EQUAL_UINT32(0, c.counts().confirmed);
  TEST_ASSERT_EQUAL_UINT32(0, c.counts().noop_reported);
}

void test_a_report_of_another_state_leaves_the_entry() {
  Confirmations c;
  c.on_sent(bit(3), 0, 1000, kOff, light(4, false));
  TEST_ASSERT_EQUAL_INT32(-1, report(c, 3, 1050, Expect::Kind::On));
  TEST_ASSERT_EQUAL_INT32(-1, report(c, 4, 1060, Expect::Kind::Off));  // another unit
  TEST_ASSERT_EQUAL_UINT8(1, c.count());
  TEST_ASSERT_TRUE(c.awaited(3));
  TEST_ASSERT_FALSE(c.awaited(4));
  TEST_ASSERT_EQUAL_INT32(300, report(c, 3, 1300, Expect::Kind::Off));
}

void test_a_noop_clears_on_any_report() {
  Confirmations c;
  c.on_sent(0, bit(7), 1000, kOn, light(8, true));
  TEST_ASSERT_FALSE(c.awaited(7));
  TEST_ASSERT_EQUAL_INT32(-1, report(c, 7, 1040, Expect::Kind::Off));
  TEST_ASSERT_EQUAL_UINT8(0, c.count());
  TEST_ASSERT_EQUAL_UINT32(1, c.counts().noop_reported);
  TEST_ASSERT_EQUAL_UINT32(0, c.counts().confirmed);
}

void test_expiry_hands_over_what_is_left() {
  Confirmations c;
  c.on_sent(bit(3), 0, 1000, kOn, light(4, true));
  c.on_sent(0, bit(5), 1100, kOn, light(6, true));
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
  c.on_sent(bit(1), 0, sent, kOn, light(2, true));
  int expired = 0;
  c.expire(sent + 1999, [&](const Sent &) { expired++; });
  TEST_ASSERT_EQUAL_INT(0, expired);
  TEST_ASSERT_EQUAL_INT32(0x180, report(c, 1, sent + 0x180, Expect::Kind::On));  // past zero
  c.on_sent(bit(1), 0, sent, kOn, light(2, true));
  c.expire(sent + 2000, [&](const Sent &) { expired++; });
  TEST_ASSERT_EQUAL_INT(1, expired);
}

void test_a_ninth_entry_drops_the_oldest() {
  Confirmations c;
  for (uint8_t i = 0; i < 9; i++) c.on_sent(bit(i), 0, 1000 + i, kOn, light(static_cast<uint8_t>(i + 1), true));
  TEST_ASSERT_EQUAL_UINT8(kConfirmSlots, c.count());
  TEST_ASSERT_EQUAL_UINT32(1, c.counts().dropped);
  TEST_ASSERT_FALSE(c.awaited(0));
  TEST_ASSERT_TRUE(c.awaited(8));
}

void test_a_newer_command_replaces_the_older_expectation() {
  Confirmations c;
  c.on_sent(bit(3), 0, 1000, kOn, light(4, true));
  c.on_sent(bit(3), 0, 1030, kOff, light(4, false));
  TEST_ASSERT_EQUAL_UINT8(1, c.count());
  TEST_ASSERT_EQUAL_INT32(70, report(c, 3, 1100, Expect::Kind::Off));
  TEST_ASSERT_EQUAL_UINT32(1, c.counts().confirmed);
  int expired = 0;
  c.expire(5000, [&](const Sent &) { expired++; });
  TEST_ASSERT_EQUAL_INT(0, expired);
  TEST_ASSERT_EQUAL_UINT32(0, c.counts().unconfirmed);
}

void test_clear_empties_the_table() {
  Confirmations c;
  c.on_sent(bit(3), 0, 1000, kOn, light(4, true));
  c.on_sent(0, bit(5), 1000, kOn, light(6, true));
  c.clear();
  TEST_ASSERT_EQUAL_UINT8(0, c.count());
  int expired = 0;
  c.expire(9000, [&](const Sent &) { expired++; });
  TEST_ASSERT_EQUAL_INT(0, expired);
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

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_a_matching_report_confirms_with_its_latency);
  RUN_TEST(test_a_report_stamped_before_the_send_is_ignored);
  RUN_TEST(test_a_report_of_another_state_leaves_the_entry);
  RUN_TEST(test_a_noop_clears_on_any_report);
  RUN_TEST(test_expiry_hands_over_what_is_left);
  RUN_TEST(test_ages_survive_the_clock_rollover);
  RUN_TEST(test_a_ninth_entry_drops_the_oldest);
  RUN_TEST(test_a_newer_command_replaces_the_older_expectation);
  RUN_TEST(test_clear_empties_the_table);
  RUN_TEST(test_what_is_tracked_and_how);
  return UNITY_END();
}

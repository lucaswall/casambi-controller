// Which address each attempt dials and what its ending leads to. The settle exits come from the
// state-packet timing in casambi-bt-hass#33 and #94, the RSSI gate from akumap/esp32-casambi's
// config.h, the choice of address from the rules under "The network" in docs/protocol.md.

#include <unity.h>

#include "connect_policy.h"

using namespace casambi;

static AdvSlot table[8];
static NodePolicy nodes;
static const uint32_t kNow = 100000;

void setUp() { memset(table, 0, sizeof table); }
void tearDown() {}

static const End kEveryEnd[] = {End::Failed,  End::Refused,        End::Rolled,     End::Asked,
                                End::Dropped, End::Desynchronised, End::WriteFailed};

static KexForm form_after(End end, bool reply_written) {
  LinkPolicy p;
  p.after_attempt({reply_written, end});
  return p.form();
}

void test_the_app_form_is_tried_first() {
  LinkPolicy p;
  TEST_ASSERT_EQUAL(KexForm::App, p.form());
  TEST_ASSERT_FALSE(p.locked());
}

// Failed covers a type-3 refusal, no answer within a step and a link drop, after the reply.
// Dropped, Desynchronised and WriteFailed here are sessions that ended before kStableMs.
void test_any_failure_after_the_reply_flips_the_form() {
  TEST_ASSERT_EQUAL(KexForm::Library, form_after(End::Failed, true));
  TEST_ASSERT_EQUAL(KexForm::Library, form_after(End::Refused, true));
  TEST_ASSERT_EQUAL(KexForm::Library, form_after(End::Dropped, true));
  TEST_ASSERT_EQUAL(KexForm::Library, form_after(End::Desynchronised, true));
  TEST_ASSERT_EQUAL(KexForm::Library, form_after(End::WriteFailed, true));
}

void test_a_failure_before_the_reply_flips_nothing() {
  for (End e : kEveryEnd) TEST_ASSERT_EQUAL(KexForm::App, form_after(e, false));
}

void test_asked_and_rolled_flip_nothing() {
  TEST_ASSERT_EQUAL(KexForm::App, form_after(End::Asked, true));
  TEST_ASSERT_EQUAL(KexForm::App, form_after(End::Rolled, true));
}

void test_the_form_alternates_until_a_session_lasts_then_locks() {
  LinkPolicy p;
  TEST_ASSERT_TRUE(p.after_attempt({true, End::Failed}));
  TEST_ASSERT_EQUAL(KexForm::Library, p.form());
  TEST_ASSERT_TRUE(p.after_attempt({true, End::Dropped}));
  TEST_ASSERT_EQUAL(KexForm::App, p.form());
  p.on_lasting();
  TEST_ASSERT_TRUE(p.locked());
  for (End e : kEveryEnd) TEST_ASSERT_FALSE(p.after_attempt({true, e}));
  TEST_ASSERT_EQUAL(KexForm::App, p.form());
}

void test_a_refused_key_flips_first_and_asks_the_cloud_second() {
  LinkPolicy p;
  TEST_ASSERT_FALSE(p.on_auth(AuthAnswer::Refused));
  TEST_ASSERT_TRUE(p.after_attempt({true, End::Refused}));
  TEST_ASSERT_TRUE(p.on_auth(AuthAnswer::Refused));
  TEST_ASSERT_TRUE(p.on_auth(AuthAnswer::Refused));
  TEST_ASSERT_FALSE(p.on_auth(AuthAnswer::Accepted));
  TEST_ASSERT_FALSE(p.on_auth(AuthAnswer::Refused));
}

void test_an_unexpected_answer_neither_counts_nor_resets() {
  LinkPolicy p;
  TEST_ASSERT_FALSE(p.on_auth(AuthAnswer::Unexpected));
  TEST_ASSERT_FALSE(p.on_auth(AuthAnswer::Unexpected));
  TEST_ASSERT_FALSE(p.on_auth(AuthAnswer::Refused));
  TEST_ASSERT_FALSE(p.on_auth(AuthAnswer::Unexpected));
  TEST_ASSERT_TRUE(p.on_auth(AuthAnswer::Refused));
}

void test_only_failures_and_short_sessions_back_off() {
  TEST_ASSERT_TRUE(backs_off(End::Failed, false));
  TEST_ASSERT_TRUE(backs_off(End::Refused, false));
  TEST_ASSERT_TRUE(backs_off(End::Dropped, false));
  TEST_ASSERT_TRUE(backs_off(End::Desynchronised, false));
  TEST_ASSERT_TRUE(backs_off(End::WriteFailed, false));
  TEST_ASSERT_FALSE(backs_off(End::Dropped, true));
  TEST_ASSERT_FALSE(backs_off(End::Asked, false));
  TEST_ASSERT_FALSE(backs_off(End::Rolled, false));
}

void test_the_settle_ends_at_4_s_whatever_happened() {
  TEST_ASSERT_TRUE(settle_done(4000, kSettleMinMs, false, false, 0));
  TEST_ASSERT_FALSE(settle_done(3999, 0, false, false, 3999));
}

void test_the_minimum_holds_an_early_end_back() {
  TEST_ASSERT_FALSE(settle_done(1999, kSettleMinMs, true, true, 1500));
  TEST_ASSERT_TRUE(settle_done(2000, kSettleMinMs, true, true, 0));
  TEST_ASSERT_TRUE(settle_done(2000, kSettleMinMs, false, true, 600));
}

// casambi-bt-hass#33: a 375 ms gap inside one burst.
void test_600_ms_of_quiet_after_a_report_ends_it() {
  TEST_ASSERT_TRUE(settle_done(900, 0, false, true, 600));
  TEST_ASSERT_FALSE(settle_done(900, 0, false, true, 599));
  TEST_ASSERT_FALSE(settle_done(900, 0, false, true, 375));
}

void test_every_unit_reported_ends_it_at_once() {
  TEST_ASSERT_TRUE(settle_done(350, 0, true, true, 0));
}

void test_the_roll_gate() {
  TEST_ASSERT_TRUE(should_roll(-86, 0, false, false, false, 0));
  TEST_ASSERT_FALSE(should_roll(-85, 0, false, false, false, 0));
  TEST_ASSERT_FALSE(should_roll(0, 0, false, false, false, 0));
  TEST_ASSERT_TRUE(should_roll(-97, 1, false, false, false, 0));
  TEST_ASSERT_FALSE(should_roll(-97, 2, false, false, false, 0));
  TEST_ASSERT_FALSE(should_roll(-97, 0, true, false, false, 0));
}

// Connect via: the address asked for is the comparison, whatever its signal.
void test_an_attempt_asked_from_the_page_never_rolls() {
  TEST_ASSERT_FALSE(should_roll(-97, 0, false, true, false, 0));
  TEST_ASSERT_FALSE(should_roll(-97, 0, false, true, true, 0));
}

void test_rolls_stop_8_s_after_a_drop() {
  TEST_ASSERT_TRUE(should_roll(-90, 0, false, false, true, 7999));
  TEST_ASSERT_FALSE(should_roll(-90, 0, false, false, true, 8000));
  TEST_ASSERT_TRUE(should_roll(-90, 0, false, false, false, 0xFFFFFFFFu));
}

// The settle waits its 2 s only while the gate could still roll.
void test_a_roll_is_possible_only_while_should_roll_could_say_yes() {
  TEST_ASSERT_TRUE(may_roll(1, false, false, true, 7999));
  TEST_ASSERT_FALSE(may_roll(2, false, false, false, 0));
  TEST_ASSERT_FALSE(may_roll(0, true, false, false, 0));
  TEST_ASSERT_FALSE(may_roll(0, false, true, false, 0));
  TEST_ASSERT_FALSE(may_roll(0, false, false, true, 8000));
}

// --- which address to dial ----------------------------------------------------------------------

static void lights_for_units_1_to_20() {
  UnitSet lights{};
  for (uint8_t u = 1; u <= 20; u++) lights.add(u);
  nodes = NodePolicy{};
  nodes.set_lights(lights);
}

// A unit's own advertisement, heard twice and just now, at 00:00:5e:00:53:<unit>.
static AdvSlot &node(int row, uint8_t unit, int8_t rssi) {
  AdvSlot &s = table[row];
  s = AdvSlot{};
  snprintf(s.text, sizeof s.text, "00:00:5e:00:53:%02x", unit);
  const uint8_t addr[6] = {unit, 0x53, 0x00, 0x5e, 0x00, 0x00};
  memcpy(s.addr, addr, 6);
  s.rssi = rssi;
  s.samples = 2;
  s.unit = unit;
  s.len = 23;
  s.protocol = 11;
  s.connectable = true;
  s.used = true;
  s.seen = kNow;
  return s;
}

static AdvSlot &network(int row, int8_t rssi) {
  AdvSlot &s = node(row, 0xff, rssi);
  s.network = true;
  s.unit = -1;
  s.len = 7;
  s.protocol = 0;
  return s;
}

static Choice choose(uint32_t now = kNow) { return nodes.choose(table, now); }

static Attempt failed(End end) { return Attempt{false, end, false, false, false, false}; }

// Dials what choose() picks and ends the attempt that way.
static NodePolicy::Outcome attempt(const Attempt &a, uint32_t now = kNow) {
  nodes.dial(choose(now));
  return nodes.after_attempt(a, now);
}

static void lasting_session_through(uint32_t now = kNow) {
  nodes.dial(choose(now));
  nodes.on_lasting();
  nodes.after_attempt({true, End::Dropped, true, true, false, true}, now);
}

void test_what_makes_a_node_a_candidate() {
  lights_for_units_1_to_20();
  TEST_ASSERT_TRUE(nodes.candidate(node(0, 7, -60), kNow));
  TEST_ASSERT_FALSE(nodes.candidate(node(0, 7, -60), kNow + kFreshMs + 1));
  node(0, 7, -60).len = 22;
  TEST_ASSERT_FALSE(nodes.candidate(table[0], kNow));
  node(0, 7, -60).protocol = 9;
  TEST_ASSERT_FALSE(nodes.candidate(table[0], kNow));
  node(0, 7, -60).samples = 1;
  TEST_ASSERT_FALSE(nodes.candidate(table[0], kNow));
  node(0, 7, -60).connectable = false;
  TEST_ASSERT_FALSE(nodes.candidate(table[0], kNow));
  TEST_ASSERT_FALSE(nodes.candidate(node(0, 21, -60), kNow));  // no light: the battery switch
  AdvSlot &echo = node(0, 7, -60);  // the network's short form from another address (a TV)
  echo.unit = -1;
  echo.len = 7;
  TEST_ASSERT_FALSE(nodes.candidate(echo, kNow));

  node(0, 7, -60);
  attempt(failed(End::Failed));
  TEST_ASSERT_FALSE(nodes.candidate(table[0], kNow));
  TEST_ASSERT_TRUE(nodes.candidate(node(1, 8, -70), kNow));
  nodes.dial(choose());
  TEST_ASSERT_TRUE(nodes.on_node_info(9));
  TEST_ASSERT_TRUE(nodes.distrusted(8));
  TEST_ASSERT_FALSE(nodes.candidate(table[1], kNow));
}

void test_the_network_row_needs_only_to_be_current_and_connectable() {
  lights_for_units_1_to_20();
  TEST_ASSERT_TRUE(nodes.candidate(network(0, -80), kNow));
  TEST_ASSERT_FALSE(nodes.candidate(table[0], kNow + kFreshMs + 1));
  network(0, -80).connectable = false;
  TEST_ASSERT_FALSE(nodes.candidate(table[0], kNow));
}

void test_the_page_beats_everything_once() {
  lights_for_units_1_to_20();
  network(0, -80);
  node(1, 7, -90).seen = kNow - 600000;  // stale
  node(2, 8, -60);
  attempt(failed(End::Failed));  // unit 8 cooled
  TEST_ASSERT_TRUE(nodes.ask(table, 8));
  Choice c = choose();
  TEST_ASSERT_TRUE(c.any);
  TEST_ASSERT_EQUAL(Why::Asked, c.why);
  TEST_ASSERT_EQUAL_INT16(8, c.via.unit);
  TEST_ASSERT_TRUE(nodes.ask(table, 7));
  TEST_ASSERT_EQUAL_INT16(7, choose().via.unit);
  nodes.dial(choose());
  TEST_ASSERT_NOT_EQUAL(Why::Asked, choose().why);
  TEST_ASSERT_TRUE(nodes.ask(table, -1));
  TEST_ASSERT_EQUAL_INT16(-1, choose().via.unit);
  TEST_ASSERT_FALSE(nodes.ask(table, 9));
  node(3, 9, -60).len = 22;
  TEST_ASSERT_FALSE(nodes.ask(table, 9));
}

void test_two_failed_node_attempts_go_back_to_the_network_address() {
  lights_for_units_1_to_20();
  network(0, -80);
  node(1, 7, -60);
  node(2, 8, -62);
  TEST_ASSERT_FALSE(attempt(failed(End::Failed)).fell_back);
  TEST_ASSERT_EQUAL_INT16(8, choose().via.unit);
  TEST_ASSERT_TRUE(attempt(failed(End::Failed)).fell_back);
  node(3, 9, -40);
  const Choice c = choose();
  TEST_ASSERT_EQUAL(Why::Fallback, c.why);
  TEST_ASSERT_EQUAL_INT16(-1, c.via.unit);
}

void test_a_fallback_never_waits_for_an_unheard_network_address() {
  lights_for_units_1_to_20();
  node(1, 7, -60);
  node(2, 8, -62);
  attempt(failed(End::Failed));
  attempt(failed(End::Failed));
  TEST_ASSERT_EQUAL_UINT8(2, nodes.node_failures());
  TEST_ASSERT_FALSE(choose().any);
  node(3, 9, -70);
  TEST_ASSERT_EQUAL_INT16(9, choose().via.unit);
}

void test_the_last_lasting_target_is_dialled_unheard_until_a_timeout() {
  lights_for_units_1_to_20();
  node(1, 7, -60);
  lasting_session_through();
  const uint32_t later = kNow + 3600000;  // an hour on: nothing is current
  Choice c = choose(later);
  TEST_ASSERT_TRUE(c.any);
  TEST_ASSERT_EQUAL(Why::Sticky, c.why);
  TEST_ASSERT_EQUAL_INT16(7, c.via.unit);
  nodes.dial(c);
  nodes.after_attempt({true, End::Dropped, true, true, true, true}, later);  // 0x208
  TEST_ASSERT_FALSE(choose(later + 1000).any);
  TEST_ASSERT_FALSE(nodes.sticky_back(table, later + 1000));
  table[1].seen = later + 500;
  TEST_ASSERT_TRUE(nodes.sticky_back(table, later + 1000));
  TEST_ASSERT_EQUAL(Why::Sticky, choose(later + 1000).why);
}

void test_a_fresh_candidate_6_db_above_a_fresh_last_target_wins() {
  lights_for_units_1_to_20();
  node(1, 7, -70);
  lasting_session_through();
  node(2, 8, -65);
  TEST_ASSERT_EQUAL(Why::Sticky, choose().why);
  node(2, 8, -64);
  const Choice c = choose();
  TEST_ASSERT_EQUAL(Why::Stronger, c.why);
  TEST_ASSERT_EQUAL_INT16(8, c.via.unit);
  TEST_ASSERT_EQUAL_UINT8(6, c.db);
  table[1].seen = kNow - kFreshMs - 1;  // the last target unheard: kept
  TEST_ASSERT_EQUAL(Why::Sticky, choose().why);
}

void test_the_network_address_needs_6_db_over_the_strongest_node() {
  lights_for_units_1_to_20();
  network(0, -65);
  node(1, 7, -70);
  node(2, 8, -75);
  Choice c = choose();
  TEST_ASSERT_EQUAL(Why::Strongest, c.why);
  TEST_ASSERT_EQUAL_INT16(7, c.via.unit);
  TEST_ASSERT_EQUAL_UINT8(2, c.nodes);
  TEST_ASSERT_EQUAL_INT8(-65, c.network_rssi);
  network(0, -64);
  c = choose();
  TEST_ASSERT_EQUAL(Why::NetworkStronger, c.why);
  TEST_ASSERT_EQUAL_INT16(-1, c.via.unit);
}

void test_no_node_gives_the_network_address_and_nothing_a_scan() {
  lights_for_units_1_to_20();
  TEST_ASSERT_FALSE(choose().any);
  node(1, 21, -50);  // not a light
  TEST_ASSERT_FALSE(choose().any);
  network(0, -80);
  const Choice c = choose();
  TEST_ASSERT_EQUAL(Why::NoNode, c.why);
  TEST_ASSERT_EQUAL_INT16(-1, c.via.unit);
}

void test_what_cools_and_counts() {
  lights_for_units_1_to_20();
  node(1, 7, -60);
  NodePolicy::Outcome o = attempt(failed(End::Refused));  // 06: the network's refusal
  TEST_ASSERT_FALSE(o.cooled);
  TEST_ASSERT_EQUAL_UINT8(0, nodes.node_failures());
  o = attempt({true, End::Failed, false, false, false, false});  // a key exchange, form unlocked
  TEST_ASSERT_FALSE(o.cooled);
  TEST_ASSERT_EQUAL_UINT8(1, nodes.node_failures());
  o = attempt({true, End::Failed, false, true, false, false});  // the link dropped in it
  TEST_ASSERT_TRUE(o.cooled);

  lights_for_units_1_to_20();
  TEST_ASSERT_TRUE(attempt({true, End::Failed, false, false, false, true}).cooled);  // form locked

  lights_for_units_1_to_20();
  o = attempt(failed(End::Asked));
  TEST_ASSERT_FALSE(o.cooled);
  TEST_ASSERT_EQUAL_UINT8(0, nodes.node_failures());
  TEST_ASSERT_EQUAL(Why::Strongest, choose().why);  // not made the last target
  o = attempt(failed(End::Rolled));
  TEST_ASSERT_TRUE(o.cooled);
  TEST_ASSERT_EQUAL_UINT8(0, nodes.node_failures());

  lights_for_units_1_to_20();
  o = attempt({true, End::Dropped, false, true, false, true});  // ready, under 30 s
  TEST_ASSERT_TRUE(o.cooled);
  TEST_ASSERT_EQUAL_UINT8(1, nodes.node_failures());
  table[1].seen = kNow + kCoolMs;
  lasting_session_through(kNow + kCoolMs);
  TEST_ASSERT_EQUAL_UINT8(0, nodes.node_failures());
  TEST_ASSERT_EQUAL(Why::Sticky, choose(kNow + kCoolMs).why);
}

void test_a_failed_network_attempt_in_the_fallback_tries_the_nodes_again() {
  lights_for_units_1_to_20();
  network(0, -80);
  node(1, 7, -60);
  node(2, 8, -62);
  node(3, 9, -64);
  attempt(failed(End::Failed));
  attempt(failed(End::Failed));
  TEST_ASSERT_EQUAL(Why::Fallback, choose().why);
  attempt(failed(End::Rolled));
  TEST_ASSERT_EQUAL(Why::Fallback, choose().why);
  attempt(failed(End::Failed));
  TEST_ASSERT_EQUAL_UINT8(0, nodes.node_failures());
  TEST_ASSERT_EQUAL_INT16(9, choose().via.unit);
}

void test_a_failure_through_the_last_target_ends_its_claim() {
  lights_for_units_1_to_20();
  network(0, -80);
  lasting_session_through();  // through the network address, which is never cooled
  TEST_ASSERT_EQUAL(Why::Sticky, choose().why);
  attempt(failed(End::Failed));
  TEST_ASSERT_EQUAL(Why::NoNode, choose().why);
}

static const Attempt kNeverLinked{false, End::Failed, false, false, false, true, true};

void test_a_proven_target_survives_two_dials_that_never_link() {
  lights_for_units_1_to_20();
  node(1, 7, -60);
  lasting_session_through();
  for (uint8_t i = 1; i < kProvenMisses; i++) {
    const NodePolicy::Outcome o = attempt(kNeverLinked);
    TEST_ASSERT_TRUE(o.kept);
    TEST_ASSERT_FALSE(o.cooled);
    TEST_ASSERT_EQUAL_UINT8(0, nodes.node_failures());
    TEST_ASSERT_EQUAL_UINT8(i, nodes.sticky_misses());
    TEST_ASSERT_EQUAL(Why::Sticky, choose().why);
  }
  const NodePolicy::Outcome o = attempt(kNeverLinked);
  TEST_ASSERT_FALSE(o.kept);
  TEST_ASSERT_TRUE(o.cooled);
  TEST_ASSERT_EQUAL_UINT8(1, nodes.node_failures());
  TEST_ASSERT_EQUAL_UINT8(0, nodes.sticky_misses());
  TEST_ASSERT_FALSE(choose().any);  // its only node cooled, no network address heard
}

void test_a_dial_that_never_links_cools_a_unit_not_yet_proven() {
  lights_for_units_1_to_20();
  node(1, 7, -60);
  const NodePolicy::Outcome o = attempt(kNeverLinked);
  TEST_ASSERT_FALSE(o.kept);
  TEST_ASSERT_TRUE(o.cooled);
}

void test_a_lasting_session_clears_the_misses() {
  lights_for_units_1_to_20();
  node(1, 7, -60);
  lasting_session_through();
  attempt(kNeverLinked);
  attempt(kNeverLinked);
  lasting_session_through();
  TEST_ASSERT_EQUAL_UINT8(0, nodes.sticky_misses());
  TEST_ASSERT_TRUE(attempt(kNeverLinked).kept);
  TEST_ASSERT_TRUE(attempt(kNeverLinked).kept);
  TEST_ASSERT_EQUAL(Why::Sticky, choose().why);
}

void test_any_other_failure_through_a_proven_target_ends_its_claim() {
  lights_for_units_1_to_20();
  node(1, 7, -60);
  lasting_session_through();
  TEST_ASSERT_TRUE(attempt(kNeverLinked).kept);
  const NodePolicy::Outcome o = attempt(failed(End::Failed));  // linked, then failed later on
  TEST_ASSERT_FALSE(o.kept);
  TEST_ASSERT_TRUE(o.cooled);
  TEST_ASSERT_EQUAL_UINT8(0, nodes.sticky_misses());
}

void test_a_target_from_an_earlier_boot_is_dialled_once_heard() {
  lights_for_units_1_to_20();
  node(1, 7, -60);
  node(2, 8, -63);  // within 6 dB of the strongest: a remembered target is not outshouted
  Via v{};
  memcpy(v.addr, table[2].addr, 6);
  v.unit = 8;
  nodes.remember(v, kNow);
  TEST_ASSERT_EQUAL(Why::Strongest, choose(kNow + 100).why);  // not heard since the boot
  TEST_ASSERT_EQUAL_INT16(7, choose(kNow + 100).via.unit);
  table[2].seen = kNow + 200;
  const Choice c = choose(kNow + 300);
  TEST_ASSERT_EQUAL(Why::Sticky, c.why);
  TEST_ASSERT_EQUAL_INT16(8, c.via.unit);
  TEST_ASSERT_TRUE(attempt(kNeverLinked, kNow + 300).kept);
  Via out{};
  TEST_ASSERT_TRUE(nodes.last_lasting(out));
  TEST_ASSERT_EQUAL_INT16(8, out.unit);
}

void test_a_cool_down_ends_across_the_clock_rollover() {
  lights_for_units_1_to_20();
  const uint32_t at = UINT32_MAX - 1000;
  node(1, 7, -60).seen = at;
  attempt(failed(End::Failed), at);
  TEST_ASSERT_EQUAL_UINT32(kCoolMs, nodes.cool_left_ms(7, at));
  table[1].seen = at + kCoolMs - 1;
  TEST_ASSERT_EQUAL_UINT32(1, nodes.cool_left_ms(7, at + kCoolMs - 1));
  TEST_ASSERT_FALSE(nodes.candidate(table[1], at + kCoolMs - 1));
  table[1].seen = at + kCoolMs;
  TEST_ASSERT_TRUE(nodes.candidate(table[1], at + kCoolMs));
}

// Rolls cool without counting, so nine of them reach the list alone.
void test_a_full_cool_down_list_gives_up_the_one_ending_first() {
  lights_for_units_1_to_20();
  for (uint8_t u = 1; u <= 9; u++) {
    node(1, u, -60).seen = kNow + u;
    attempt(failed(End::Rolled), kNow + u);
  }
  TEST_ASSERT_EQUAL_UINT32(0, nodes.cool_left_ms(1, kNow + 9));
  TEST_ASSERT_EQUAL_UINT32(kCoolMs - 7, nodes.cool_left_ms(2, kNow + 9));
  TEST_ASSERT_EQUAL_UINT32(kCoolMs, nodes.cool_left_ms(9, kNow + 9));
}

void test_a_unit_answering_for_another_is_distrusted() {
  lights_for_units_1_to_20();
  node(1, 7, -60);
  nodes.dial(choose());
  TEST_ASSERT_FALSE(nodes.on_node_info(7));
  TEST_ASSERT_FALSE(nodes.distrusted(7));
  TEST_ASSERT_TRUE(nodes.on_node_info(12));
  TEST_ASSERT_TRUE(nodes.distrusted(7));
  TEST_ASSERT_FALSE(nodes.distrusted(12));
  network(0, -80);
  nodes.dial(choose());
  TEST_ASSERT_FALSE(nodes.on_node_info(12));  // any unit may serve the network address
}

void test_the_reasons_read_as_the_log_says_them() {
  char text[64];
  Choice c{};
  c.why = Why::Strongest;
  c.nodes = 5;
  reason_text(c, text, sizeof text);
  TEST_ASSERT_EQUAL_STRING("strongest of 5 nodes", text);
  c.why = Why::NetworkStronger;
  c.db = 7;
  reason_text(c, text, sizeof text);
  TEST_ASSERT_EQUAL_STRING("network address 7 dB stronger", text);
  c.why = Why::Fallback;
  reason_text(c, text, sizeof text);
  TEST_ASSERT_EQUAL_STRING("2 attempts through units' own addresses failed", text);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_the_app_form_is_tried_first);
  RUN_TEST(test_any_failure_after_the_reply_flips_the_form);
  RUN_TEST(test_a_failure_before_the_reply_flips_nothing);
  RUN_TEST(test_asked_and_rolled_flip_nothing);
  RUN_TEST(test_the_form_alternates_until_a_session_lasts_then_locks);
  RUN_TEST(test_a_refused_key_flips_first_and_asks_the_cloud_second);
  RUN_TEST(test_an_unexpected_answer_neither_counts_nor_resets);
  RUN_TEST(test_only_failures_and_short_sessions_back_off);
  RUN_TEST(test_the_settle_ends_at_4_s_whatever_happened);
  RUN_TEST(test_the_minimum_holds_an_early_end_back);
  RUN_TEST(test_600_ms_of_quiet_after_a_report_ends_it);
  RUN_TEST(test_every_unit_reported_ends_it_at_once);
  RUN_TEST(test_the_roll_gate);
  RUN_TEST(test_an_attempt_asked_from_the_page_never_rolls);
  RUN_TEST(test_rolls_stop_8_s_after_a_drop);
  RUN_TEST(test_a_roll_is_possible_only_while_should_roll_could_say_yes);
  RUN_TEST(test_what_makes_a_node_a_candidate);
  RUN_TEST(test_the_network_row_needs_only_to_be_current_and_connectable);
  RUN_TEST(test_the_page_beats_everything_once);
  RUN_TEST(test_two_failed_node_attempts_go_back_to_the_network_address);
  RUN_TEST(test_a_fallback_never_waits_for_an_unheard_network_address);
  RUN_TEST(test_the_last_lasting_target_is_dialled_unheard_until_a_timeout);
  RUN_TEST(test_a_fresh_candidate_6_db_above_a_fresh_last_target_wins);
  RUN_TEST(test_the_network_address_needs_6_db_over_the_strongest_node);
  RUN_TEST(test_no_node_gives_the_network_address_and_nothing_a_scan);
  RUN_TEST(test_what_cools_and_counts);
  RUN_TEST(test_a_failed_network_attempt_in_the_fallback_tries_the_nodes_again);
  RUN_TEST(test_a_failure_through_the_last_target_ends_its_claim);
  RUN_TEST(test_a_proven_target_survives_two_dials_that_never_link);
  RUN_TEST(test_a_dial_that_never_links_cools_a_unit_not_yet_proven);
  RUN_TEST(test_a_lasting_session_clears_the_misses);
  RUN_TEST(test_any_other_failure_through_a_proven_target_ends_its_claim);
  RUN_TEST(test_a_target_from_an_earlier_boot_is_dialled_once_heard);
  RUN_TEST(test_a_cool_down_ends_across_the_clock_rollover);
  RUN_TEST(test_a_full_cool_down_list_gives_up_the_one_ending_first);
  RUN_TEST(test_a_unit_answering_for_another_is_distrusted);
  RUN_TEST(test_the_reasons_read_as_the_log_says_them);
  return UNITY_END();
}

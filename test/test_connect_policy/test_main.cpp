// What each attempt's ending leads to. The settle exits come from the state-packet timing in
// casambi-bt-hass#33 and #94, the RSSI gate from akumap/esp32-casambi's config.h.

#include <unity.h>

#include "connect_policy.h"

using namespace casambi;

void setUp() {}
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
  TEST_ASSERT_TRUE(should_roll(-86, 0, false, false, 0));
  TEST_ASSERT_FALSE(should_roll(-85, 0, false, false, 0));
  TEST_ASSERT_FALSE(should_roll(0, 0, false, false, 0));
  TEST_ASSERT_TRUE(should_roll(-97, 1, false, false, 0));
  TEST_ASSERT_FALSE(should_roll(-97, 2, false, false, 0));
  TEST_ASSERT_FALSE(should_roll(-97, 0, true, false, 0));
}

void test_rolls_stop_8_s_after_a_drop() {
  TEST_ASSERT_TRUE(should_roll(-90, 0, false, true, 7999));
  TEST_ASSERT_FALSE(should_roll(-90, 0, false, true, 8000));
  TEST_ASSERT_TRUE(should_roll(-90, 0, false, false, 0xFFFFFFFFu));
}

// The settle waits its 2 s only while the gate could still roll.
void test_a_roll_is_possible_only_while_should_roll_could_say_yes() {
  TEST_ASSERT_TRUE(may_roll(1, false, true, 7999));
  TEST_ASSERT_FALSE(may_roll(2, false, false, 0));
  TEST_ASSERT_FALSE(may_roll(0, true, false, 0));
  TEST_ASSERT_FALSE(may_roll(0, false, true, 8000));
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
  RUN_TEST(test_rolls_stop_8_s_after_a_drop);
  RUN_TEST(test_a_roll_is_possible_only_while_should_roll_could_say_yes);
  return UNITY_END();
}

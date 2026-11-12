#include <unity.h>

#include "cloud_schedule.h"

using namespace casambi;

void setUp() {}
void tearDown() {}

using S = CloudSchedule;

void test_the_first_check_runs_at_once() {
  S s;
  TEST_ASSERT_TRUE(s.due(0, false, false));
  TEST_ASSERT_TRUE(s.due(0, false, true));
}

void test_after_a_success_the_next_check_is_a_day_later() {
  S s;
  s.succeeded(5000);
  TEST_ASSERT_FALSE(s.due(5000 + S::kEveryMs - 1, false, true));
  TEST_ASSERT_TRUE(s.due(5000 + S::kEveryMs, false, true));
}

void test_a_failed_daily_check_backs_off_up_to_hours() {
  S s;
  s.succeeded(0);
  uint32_t now = S::kEveryMs;
  const uint32_t waits[] = {60000, 120000, 240000, 480000, 960000};
  for (uint32_t w : waits) {
    s.failed(now, true);
    TEST_ASSERT_EQUAL_UINT32(w, s.wait_ms);
    TEST_ASSERT_FALSE(s.due(now + w - 1, false, true));
    TEST_ASSERT_TRUE(s.due(now + w, false, true));
    now += w;
  }
  for (int i = 0; i < 20; i++) s.failed(now, true);
  TEST_ASSERT_EQUAL_UINT32(S::kMaxWaitMs, s.wait_ms);
}

void test_without_a_network_the_wait_stops_growing_sooner() {
  S s;
  for (int i = 0; i < 20; i++) s.failed(0, false);
  TEST_ASSERT_EQUAL_UINT32(S::kMaxWaitBareMs, s.wait_ms);
  TEST_ASSERT_TRUE(s.due(S::kMaxWaitBareMs, false, false));
}

void test_a_success_ends_the_backoff() {
  S s;
  for (int i = 0; i < 5; i++) s.failed(0, true);
  s.succeeded(1000);
  TEST_ASSERT_FALSE(s.failing);
  TEST_ASSERT_EQUAL_UINT32(S::kRetryMs, s.wait_ms);
  TEST_ASSERT_FALSE(s.due(1000 + S::kRetryMs, false, true));
  s.failed(2000, true);
  TEST_ASSERT_EQUAL_UINT32(S::kRetryMs, s.wait_ms);
}

void test_the_wait_counts_from_the_end_of_an_attempt() {
  S s;
  s.failed(45000, false);  // an attempt that started at 0 and took 45 s
  TEST_ASSERT_FALSE(s.due(60000, false, false));
  TEST_ASSERT_TRUE(s.due(45000 + S::kRetryMs, false, false));
}

void test_asking_skips_the_backoff_but_not_the_spacing() {
  S s;
  for (int i = 0; i < 10; i++) s.failed(0, true);
  TEST_ASSERT_FALSE(s.due(S::kAskedMs - 1, true, true));
  TEST_ASSERT_TRUE(s.due(S::kAskedMs, true, true));
  s.succeeded(0);
  TEST_ASSERT_TRUE(s.due(S::kAskedMs, true, true));
}

void test_the_daily_check_survives_the_millis_rollover() {
  S s;
  s.succeeded(UINT32_MAX - 1000);
  TEST_ASSERT_FALSE(s.due(5000, false, true));
  TEST_ASSERT_TRUE(s.due(S::kEveryMs - 1001, false, true));
}

// Skipped by choice (no heap beside Bluetooth): not a failure, and the next try is a full period on.
void test_a_postponed_check_waits_a_full_period() {
  CloudSchedule s;
  s.succeeded(0);
  s.postpone(1000);
  TEST_ASSERT_FALSE(s.failing);
  TEST_ASSERT_FALSE(s.due(1000 + CloudSchedule::kEveryMs - 1, false, true));
  TEST_ASSERT_TRUE(s.due(1000 + CloudSchedule::kEveryMs, false, true));
  TEST_ASSERT_TRUE(s.due(1000 + CloudSchedule::kAskedMs, true, true));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_the_first_check_runs_at_once);
  RUN_TEST(test_after_a_success_the_next_check_is_a_day_later);
  RUN_TEST(test_a_failed_daily_check_backs_off_up_to_hours);
  RUN_TEST(test_without_a_network_the_wait_stops_growing_sooner);
  RUN_TEST(test_a_success_ends_the_backoff);
  RUN_TEST(test_the_wait_counts_from_the_end_of_an_attempt);
  RUN_TEST(test_asking_skips_the_backoff_but_not_the_spacing);
  RUN_TEST(test_the_daily_check_survives_the_millis_rollover);
  RUN_TEST(test_a_postponed_check_waits_a_full_period);
  return UNITY_END();
}

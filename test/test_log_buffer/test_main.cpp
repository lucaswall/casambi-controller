// The recent console lines the status page serves once the controller is out of USB reach.

#include <unity.h>

#include <cstdio>
#include <cstring>

#include "log_buffer.h"

using namespace casambi;

void setUp(void) {}
void tearDown(void) {}

static const char *rendered(const LogBuffer &log, uint8_t index) {
  static char out[LOG_LINE_LEN + 24];
  log.render(index, out, sizeof(out));
  return out;
}

// Oldest first, so the boot banner reads at the top.
static void keeps_insertion_order(void) {
  LogBuffer log;
  log.push(0, "first");
  log.push(1, "second");
  TEST_ASSERT_EQUAL_UINT8(2, log.count());
  TEST_ASSERT_NOT_NULL(strstr(rendered(log, 0), "first"));
  TEST_ASSERT_NOT_NULL(strstr(rendered(log, 1), "second"));
}

static void stamps_each_line_with_uptime(void) {
  LogBuffer log;
  log.push(0, "boot");
  log.push(3725, "later");  // 1 h 02 m 05 s
  TEST_ASSERT_EQUAL_STRING("[00:00:00] boot", rendered(log, 0));
  TEST_ASSERT_EQUAL_STRING("[01:02:05] later", rendered(log, 1));
}

// A reconnect loop repeats one line; without collapsing it evicts everything worth reading.
static void collapses_consecutive_repeats(void) {
  LogBuffer log;
  for (uint16_t i = 0; i < 50; i++) log.push(i * 5, "wifi: lost");
  TEST_ASSERT_EQUAL_UINT8(1, log.count());
  TEST_ASSERT_NOT_NULL(strstr(rendered(log, 0), "(x50)"));
}

static void only_collapses_when_adjacent(void) {
  LogBuffer log;
  log.push(0, "alpha");
  log.push(1, "beta");
  log.push(2, "alpha");
  TEST_ASSERT_EQUAL_UINT8(3, log.count());
}

// When it last happened beats when it started.
static void repeat_shows_the_most_recent_time(void) {
  LogBuffer log;
  log.push(0, "retrying");
  log.push(61, "retrying");
  TEST_ASSERT_EQUAL_STRING("[00:01:01] retrying (x2)", rendered(log, 0));
}

static void drops_the_oldest_when_full(void) {
  LogBuffer log;
  char line[16];
  for (uint16_t i = 0; i < LOG_LINES + 5; i++) {
    snprintf(line, sizeof(line), "line%u", i);
    log.push(i, line);
  }
  TEST_ASSERT_EQUAL_UINT8(LOG_LINES, log.count());
  TEST_ASSERT_EQUAL_STRING("[00:00:05] line5", rendered(log, 0));
  TEST_ASSERT_EQUAL_STRING("[00:01:08] line68", rendered(log, LOG_LINES - 1));
}

// Pin the exact truncated text: an unterminated store would still "fit".
static void truncates_long_messages(void) {
  LogBuffer log;
  char huge[LOG_LINE_LEN * 2];
  memset(huge, 'x', sizeof(huge) - 1);
  huge[sizeof(huge) - 1] = '\0';
  log.push(0, huge);

  char expected[LOG_LINE_LEN + 24];
  memset(expected, 'x', sizeof(expected));
  memcpy(expected, "[00:00:00] ", 11);
  expected[11 + LOG_LINE_LEN - 1] = '\0';
  TEST_ASSERT_EQUAL_STRING(expected, rendered(log, 0));
}

static void collapse_compares_the_whole_message(void) {
  LogBuffer log;
  log.push(0, "panel   refresh: idle after 28250 ms");
  log.push(1, "panel   refresh: idle after 46440 ms");
  TEST_ASSERT_EQUAL_UINT8(2, log.count());
}

static void the_repeat_counter_saturates(void) {
  LogBuffer log;
  for (uint32_t i = 0; i < 70000; i++) log.push(i, "same");
  TEST_ASSERT_NOT_NULL(strstr(rendered(log, 0), "(x65535)"));
}

static void out_of_range_is_empty(void) {
  LogBuffer log;
  log.push(0, "only");
  TEST_ASSERT_EQUAL_STRING("", rendered(log, 1));
  TEST_ASSERT_EQUAL_STRING("", rendered(log, 200));
}

// The error ring is the same ring at a smaller depth.
static void error_ring_has_its_own_depth(void) {
  ErrorBuffer errors;
  char line[16];
  for (uint16_t i = 0; i < ERROR_LINES + 3; i++) {
    snprintf(line, sizeof(line), "fault%u", i);
    errors.push(i, line);
  }
  TEST_ASSERT_EQUAL_UINT8(ERROR_LINES, errors.count());
}

// The API's since= reads only what is new: every line, and every repeat, gets a larger seq.
static void every_line_and_repeat_gets_a_larger_seq(void) {
  LogBuffer log;
  LogView v;
  log.push(0, "a");
  log.push(0, "b");
  TEST_ASSERT_TRUE(log.view(0, v));
  TEST_ASSERT_EQUAL_UINT32(1, v.seq);
  TEST_ASSERT_EQUAL_STRING("a", v.message);
  TEST_ASSERT_TRUE(log.view(1, v));
  TEST_ASSERT_EQUAL_UINT32(2, v.seq);
  log.push(5, "b");
  TEST_ASSERT_TRUE(log.view(1, v));
  TEST_ASSERT_EQUAL_UINT32(3, v.seq);
  TEST_ASSERT_EQUAL_UINT16(2, v.repeats);
  TEST_ASSERT_EQUAL_UINT32(5, v.seconds);
  TEST_ASSERT_EQUAL_UINT32(3, log.last_seq());
  TEST_ASSERT_FALSE(log.view(2, v));
}

// A reader below evicted_seq() has missed lines; one at or above it has not.
static void eviction_is_reported_by_seq(void) {
  ErrorBuffer ring;
  char line[16];
  TEST_ASSERT_EQUAL_UINT32(0, ring.evicted_seq());
  for (uint16_t i = 0; i < ERROR_LINES; i++) {
    snprintf(line, sizeof(line), "f%u", i);
    ring.push(i, line);
  }
  TEST_ASSERT_EQUAL_UINT32(0, ring.evicted_seq());
  ring.push(99, "one more");
  TEST_ASSERT_EQUAL_UINT32(1, ring.evicted_seq());
  LogView v;
  TEST_ASSERT_TRUE(ring.view(0, v));
  TEST_ASSERT_EQUAL_UINT32(2, v.seq);
}

// Stepping by seq: a repeat that moved its line forward is read again, with its new count.
static void after_steps_through_by_seq(void) {
  LogBuffer log;
  LogView v;
  log.push(0, "a");
  log.push(1, "b");
  TEST_ASSERT_TRUE(log.after(0, v));
  TEST_ASSERT_EQUAL_STRING("a", v.message);
  TEST_ASSERT_TRUE(log.after(v.seq, v));
  TEST_ASSERT_EQUAL_STRING("b", v.message);
  const uint32_t read = v.seq;
  TEST_ASSERT_FALSE(log.after(read, v));
  log.push(2, "b");
  TEST_ASSERT_TRUE(log.after(read, v));
  TEST_ASSERT_EQUAL_STRING("b", v.message);
  TEST_ASSERT_EQUAL_UINT16(2, v.repeats);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(keeps_insertion_order);
  RUN_TEST(stamps_each_line_with_uptime);
  RUN_TEST(collapses_consecutive_repeats);
  RUN_TEST(only_collapses_when_adjacent);
  RUN_TEST(repeat_shows_the_most_recent_time);
  RUN_TEST(drops_the_oldest_when_full);
  RUN_TEST(truncates_long_messages);
  RUN_TEST(collapse_compares_the_whole_message);
  RUN_TEST(the_repeat_counter_saturates);
  RUN_TEST(out_of_range_is_empty);
  RUN_TEST(error_ring_has_its_own_depth);
  RUN_TEST(every_line_and_repeat_gets_a_larger_seq);
  RUN_TEST(eviction_is_reported_by_seq);
  RUN_TEST(after_steps_through_by_seq);
  return UNITY_END();
}

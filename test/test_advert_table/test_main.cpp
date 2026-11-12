#include <unity.h>

#include <cstdio>
#include <cstring>

#include "advert_table.h"

using namespace casambi;

static AdvSlot table[3];

void setUp() { memset(table, 0, sizeof table); }
void tearDown() {}

static AdvSlot *heard(const char *address, bool network, uint32_t now, int8_t rssi = -60) {
  AdvSlot *s = slot_for(table, address, now);
  if (s) {
    note_rssi(*s, rssi, now);
    s->network = network;
  }
  return s;
}

void test_an_address_keeps_its_slot() {
  AdvSlot *a = heard("00:00:5e:00:53:02", false, 10);
  AdvSlot *b = heard("00:00:5e:00:53:03", false, 20);
  TEST_ASSERT_TRUE(a != b);
  TEST_ASSERT_EQUAL_PTR(a, heard("00:00:5e:00:53:02", false, 30));
  TEST_ASSERT_EQUAL_UINT8(2, a->samples);
  TEST_ASSERT_FALSE(table[2].used);
}

void test_a_full_table_gives_up_its_oldest_unit_never_the_network() {
  AdvSlot *net = heard("00:00:5e:00:53:01", true, 100);
  AdvSlot *a = heard("00:00:5e:00:53:02", false, 200);
  AdvSlot *b = heard("00:00:5e:00:53:03", false, 300);
  TEST_ASSERT_EQUAL_PTR(a, heard("00:00:5e:00:53:04", false, 400));
  TEST_ASSERT_EQUAL_STRING("00:00:5e:00:53:04", a->text);
  TEST_ASSERT_EQUAL_UINT8(1, a->samples);
  TEST_ASSERT_EQUAL_PTR(net, heard("00:00:5e:00:53:01", true, 500));
  TEST_ASSERT_EQUAL_PTR(b, heard("00:00:5e:00:53:05", false, 600));
}

// The unit heard just after the rollover reads 49, below the one heard before it.
void test_ages_compare_across_the_clock_rollover() {
  const uint32_t before = UINT32_MAX - 50;
  heard("00:00:5e:00:53:01", true, 0);
  AdvSlot *old = heard("00:00:5e:00:53:02", false, before);
  heard("00:00:5e:00:53:03", false, before + 100);
  TEST_ASSERT_EQUAL_PTR(old, heard("00:00:5e:00:53:04", false, before + 200));
}

void test_the_signal_is_smoothed_and_starts_over_when_stale() {
  AdvSlot *a = heard("00:00:5e:00:53:02", false, 1000, -60);
  heard("00:00:5e:00:53:02", false, 1100, -70);
  TEST_ASSERT_EQUAL_INT8(-63, a->rssi);
  TEST_ASSERT_EQUAL_UINT8(2, a->samples);
  heard("00:00:5e:00:53:02", false, 1100 + kFreshMs, -80);  // 30 s: still current
  TEST_ASSERT_EQUAL_INT8(-67, a->rssi);
  heard("00:00:5e:00:53:02", false, 1100 + kFreshMs + 31000, -90);
  TEST_ASSERT_EQUAL_INT8(-90, a->rssi);
  TEST_ASSERT_EQUAL_UINT8(1, a->samples);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_an_address_keeps_its_slot);
  RUN_TEST(test_a_full_table_gives_up_its_oldest_unit_never_the_network);
  RUN_TEST(test_ages_compare_across_the_clock_rollover);
  RUN_TEST(test_the_signal_is_smoothed_and_starts_over_when_stale);
  return UNITY_END();
}

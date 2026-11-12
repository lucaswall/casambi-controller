// Type-7 invocation frames. The expected fields are what casambi-bt 0.4.0b5's
// parse_invocation_stream returns for the same bytes; the first frame is a PTM215B press from
// casambi-bt#51.

#include <unity.h>

#include <cstdio>
#include <vector>

#include "invocation.h"

using namespace casambi;

void setUp() {}
void tearDown() {}

static size_t unhex(const char *hex, uint8_t *out) {
  size_t n = 0;
  for (; hex[2 * n] && hex[2 * n + 1]; n++) {
    unsigned v = 0;
    sscanf(hex + 2 * n, "%2x", &v);
    out[n] = static_cast<uint8_t>(v);
  }
  return n;
}

// Frames point into their body, so every body is kept for the whole run.
static std::vector<Frame> frames(const char *hex, bool &whole) {
  static std::vector<std::vector<uint8_t>> bodies;
  bodies.emplace_back(128);
  const size_t n = unhex(hex, bodies.back().data());
  std::vector<Frame> out;
  whole = parse_invocations(bodies.back().data(), n, [&](const Frame &f) { out.push_back(f); });
  return out;
}

static void assert_press(const Frame &f) {
  TEST_ASSERT_EQUAL_HEX16(0x0804, f.flags);
  TEST_ASSERT_EQUAL_UINT8(1, f.lifetime);
  TEST_ASSERT_EQUAL_HEX8(0x1d, f.opcode);
  TEST_ASSERT_EQUAL_HEX16(0x15b0, f.origin);
  TEST_ASSERT_EQUAL_HEX16(0x1506, f.target);
  TEST_ASSERT_EQUAL_UINT16(1, f.age);
  TEST_ASSERT_EQUAL_UINT8(4, f.len);
  const uint8_t payload[] = {0xf9, 0x00, 0x00, 0x00};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(payload, f.payload, 4);
}

void test_one_frame() {
  bool whole = false;
  const std::vector<Frame> f = frames("08041d15b015060001f9000000", whole);
  TEST_ASSERT_TRUE(whole);
  TEST_ASSERT_EQUAL_UINT(1, f.size());
  assert_press(f[0]);
  TEST_ASSERT_EQUAL_INT16(-1, f[0].handle);
  TEST_ASSERT_FALSE(is_client_frame(f[0]));
}

void test_two_frames_back_to_back() {
  bool whole = false;
  const std::vector<Frame> f = frames("08041d15b015060001f900000008041e15b215060002f9000000", whole);
  TEST_ASSERT_TRUE(whole);
  TEST_ASSERT_EQUAL_UINT(2, f.size());
  assert_press(f[0]);
  TEST_ASSERT_EQUAL_HEX8(0x1e, f[1].opcode);
  TEST_ASSERT_EQUAL_HEX16(0x15b2, f[1].origin);
  TEST_ASSERT_EQUAL_UINT16(2, f[1].age);
}

void test_the_handle_flag_adds_a_byte() {
  bool whole = false;
  const std::vector<Frame> f = frames("0a041d15b015060001aaf9000000", whole);
  TEST_ASSERT_TRUE(whole);
  TEST_ASSERT_EQUAL_UINT(1, f.size());
  TEST_ASSERT_EQUAL_INT16(0xaa, f[0].handle);
  TEST_ASSERT_EQUAL_UINT8(1, f[0].lifetime);
  TEST_ASSERT_EQUAL_HEX8(0xf9, f[0].payload[0]);
}

void test_fewer_than_nine_bytes_are_no_frame() {
  bool whole = false;
  TEST_ASSERT_EQUAL_UINT(0, frames("08041d15b0150600", whole).size());
  TEST_ASSERT_TRUE(whole);
  TEST_ASSERT_EQUAL_UINT(1, frames("08041d15b015060001f9000000080420", whole).size());
  TEST_ASSERT_TRUE(whole);
}

void test_a_frame_past_the_end_stops_the_stream() {
  bool whole = true;
  std::vector<Frame> f = frames("08041d15b015060001f900000008041e15b215060002f900", whole);
  TEST_ASSERT_FALSE(whole);
  TEST_ASSERT_EQUAL_UINT(1, f.size());
  assert_press(f[0]);
  f = frames("0a041d15b015060001", whole);  // the handle is missing
  TEST_ASSERT_FALSE(whole);
  TEST_ASSERT_EQUAL_UINT(0, f.size());
}

// An operation this board sends: origin 0x0001.
void test_an_origin_without_a_unit_is_a_client() {
  bool whole = false;
  const std::vector<Frame> f = frames("28010100010c01000080", whole);
  TEST_ASSERT_EQUAL_UINT(1, f.size());
  TEST_ASSERT_TRUE(is_client_frame(f[0]));
  TEST_ASSERT_EQUAL_UINT8(5, f[0].lifetime);
}

void test_copies_are_recognised() {
  bool whole = false;
  const std::vector<Frame> first = frames("08041d15b015060001f9000000", whole);
  const std::vector<Frame> aged = frames("08041d15b015060087f9000000", whole);
  const std::vector<Frame> other = frames("08041d15b215060001f9000000", whole);
  const std::vector<Frame> changed = frames("08041d15b015060001f8000000", whole);
  CopyFilter c;
  TEST_ASSERT_FALSE(c.copy(first[0], 1000));
  TEST_ASSERT_TRUE(c.copy(aged[0], 2350));
  TEST_ASSERT_FALSE(c.copy(other[0], 2400));
  TEST_ASSERT_FALSE(c.copy(changed[0], 2450));
  TEST_ASSERT_FALSE(c.copy(first[0], 6100));  // 5.1 s after the first
  TEST_ASSERT_TRUE(c.copy(aged[0], 6200));

  CopyFilter wrap;
  TEST_ASSERT_FALSE(wrap.copy(first[0], 0xFFFFFC00u));
  TEST_ASSERT_TRUE(wrap.copy(aged[0], 0xFFFFFC00u + 1350));
  TEST_ASSERT_FALSE(wrap.copy(aged[0], 0xFFFFFC00u + 5100));
}

void test_a_long_lifetime_widens_the_window() {
  uint8_t body[16];
  const size_t n = unhex("78041d15b015060001f9000000", body);  // lifetime 15: 30 s
  Frame f{};
  parse_invocations(body, n, [&](const Frame &x) { f = x; });
  TEST_ASSERT_EQUAL_UINT8(15, f.lifetime);
  CopyFilter c;
  TEST_ASSERT_FALSE(c.copy(f, 0));
  TEST_ASSERT_TRUE(c.copy(f, 29999));
  TEST_ASSERT_FALSE(c.copy(f, 30000));
}

void test_a_full_filter_forgets_the_oldest() {
  uint8_t body[16];
  const size_t n = unhex("08041d15b015060001f9000000", body);
  Frame f{};
  parse_invocations(body, n, [&](const Frame &x) { f = x; });
  CopyFilter c;
  for (uint16_t i = 0; i < 17; i++) {
    f.origin = static_cast<uint16_t>(0x1500 | i);
    TEST_ASSERT_FALSE(c.copy(f, 1000 + i));
  }
  f.origin = 0x1500;  // the oldest, pushed out by the seventeenth
  TEST_ASSERT_FALSE(c.copy(f, 1100));
  f.origin = 0x1510;
  TEST_ASSERT_TRUE(c.copy(f, 1101));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_one_frame);
  RUN_TEST(test_two_frames_back_to_back);
  RUN_TEST(test_the_handle_flag_adds_a_byte);
  RUN_TEST(test_fewer_than_nine_bytes_are_no_frame);
  RUN_TEST(test_a_frame_past_the_end_stops_the_stream);
  RUN_TEST(test_an_origin_without_a_unit_is_a_client);
  RUN_TEST(test_copies_are_recognised);
  RUN_TEST(test_a_long_lifetime_widens_the_window);
  RUN_TEST(test_a_full_filter_forgets_the_oldest);
  return UNITY_END();
}

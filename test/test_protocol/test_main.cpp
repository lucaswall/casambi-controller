// Framing against casambi-bt 0.4.0b5: the expected bytes come from its OperationsContextEvolution,
// its key-exchange packing and its _parseUnitStates, run on the same inputs; the app's key-exchange
// form from the rankjie fork's packing (_client.py, struct ">B32s32sBB").

#include <unity.h>

#include <cstdio>
#include <cstring>
#include <vector>

#include "casambi_protocol.h"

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

static void assert_hex(const char *expected, const uint8_t *got, size_t len) {
  uint8_t want[256];
  const size_t n = unhex(expected, want);
  TEST_ASSERT_EQUAL_UINT(n, len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, got, n);
}

void test_first_response_fields() {
  uint8_t r[23];
  unhex("010b5d002a0003a0a1a2a3a4a5a6a7a8a9aaabacadaeaf", r);
  DeviceInfo info{};
  TEST_ASSERT_TRUE(parse_first_response(r, sizeof r, 11, info));
  TEST_ASSERT_EQUAL_UINT8(0x5d, info.mtu);
  TEST_ASSERT_EQUAL_UINT16(0x002a, info.unit);
  TEST_ASSERT_EQUAL_UINT16(0x0003, info.flags);
  TEST_ASSERT_EQUAL_HEX8(0xa0, info.nonce[0]);
  TEST_ASSERT_EQUAL_HEX8(0xaf, info.nonce[15]);
}

void test_first_response_version_rules() {
  uint8_t r[25];
  unhex("012b5d002a0003a0a1a2a3a4a5a6a7a8a9aaabacadaeaf0001", r);
  DeviceInfo info{};
  TEST_ASSERT_TRUE(parse_first_response(r, 23, 11, info));  // the 0x2B protocol 11 answers
  TEST_ASSERT_TRUE(parse_first_response(r, 23, 10, info));
  TEST_ASSERT_TRUE(parse_first_response(r, sizeof r, 11, info));  // two trailing bytes
  r[1] = 0x2c;  // flags 0x20 | protocol 12: a later Evolution firmware
  TEST_ASSERT_TRUE(parse_first_response(r, sizeof r, 11, info));
  r[1] = 0x0a;
  TEST_ASSERT_TRUE(parse_first_response(r, sizeof r, 11, info));
  r[1] = 0x09;  // Classic
  TEST_ASSERT_FALSE(parse_first_response(r, sizeof r, 11, info));
  r[1] = 0x0b;
  r[0] = 0x02;
  TEST_ASSERT_FALSE(parse_first_response(r, sizeof r, 11, info));
  r[0] = 0x01;
  TEST_ASSERT_FALSE(parse_first_response(r, 22, 11, info));
}

void test_device_pubkey_and_our_response() {
  uint8_t note[65], x[32], y[32];
  unhex("02edd48202b8e566df6c6ddf2b152c4f3aa2699e99968f27283944b6f017e617"
        "0294576e30657c89f252965958c75ff4565a76a85aa83cda2d2d7197cbeb7d4a19", note);
  TEST_ASSERT_TRUE(parse_device_pubkey(note, sizeof note, x, y));
  TEST_ASSERT_EQUAL_HEX8(0x02, x[0]);  // little-endian on the wire, big-endian out
  TEST_ASSERT_EQUAL_HEX8(0xed, x[31]);
  TEST_ASSERT_FALSE(parse_device_pubkey(note, 64, x, y));
  note[0] = 0x03;
  TEST_ASSERT_FALSE(parse_device_pubkey(note, sizeof note, x, y));

  uint8_t ox[32], oy[32], out[kKeyExchangeMax];
  unhex("d65a93977caa3d1b081852ff57a79e465f1660577304baead505dd3a48589cf3", ox);
  unhex("50185e895372df6221ea3a137557e473fddb6755f05bd507c3c533fce9c91285", oy);
  size_t n = key_exchange_response(ox, oy, KexForm::Library, out);
  TEST_ASSERT_EQUAL_UINT(66, n);
  assert_hex("02f39c58483add05d5eaba04735760165f469ea757ff5218081b3daa7c97935ad6"
             "8512c9e9fc33c5c307d55bf05567dbfd73e45775133aea2162df7253895e185001",
             out, n);
  n = key_exchange_response(ox, oy, KexForm::App, out);
  TEST_ASSERT_EQUAL_UINT(67, n);
  assert_hex("02f39c58483add05d5eaba04735760165f469ea757ff5218081b3daa7c97935ad6"
             "8512c9e9fc33c5c307d55bf05567dbfd73e45775133aea2162df7253895e18500d01",
             out, n);
}

// The official app 3.21.1 takes any type-3 notification as the ack.
void test_key_exchange_ack() {
  const uint8_t ack[] = {0x03}, longer[] = {0x03, 0x01}, other[] = {0x05};
  TEST_ASSERT_TRUE(is_key_exchange_ack(ack, 1));
  TEST_ASSERT_TRUE(is_key_exchange_ack(longer, 2));
  TEST_ASSERT_FALSE(is_key_exchange_ack(other, 1));
  TEST_ASSERT_FALSE(is_key_exchange_ack(ack, 0));
}

void test_auth_packet_layout() {
  uint8_t digest[32], out[kAuthPacketLen];
  unhex("0ad17c9e6f51cf39ad089fab14b11a58c6c1a87925b4aa559f3b7819942808c9", digest);
  auth_packet(2, digest, out);
  assert_hex("0100000004020ad17c9e6f51cf39ad089fab14b11a58c6c1a87925b4aa559f3b7819942808c9", out, sizeof out);
}

// Every public decrypted answer is 05 03 and 32 bytes (casambi-bt-hass#33, #41, #53, #94, #146,
// casambi-bt#9). The official app 3.21.1: byte 1 is the access role, 0 denied; 06 is unit state.
void test_auth_answers() {
  uint8_t body[kAuthAnswerLen] = {0x05, 0x03};
  int16_t role = 0;
  TEST_ASSERT_EQUAL(AuthAnswer::Accepted, auth_answer(body, kAuthAnswerLen, role));
  TEST_ASSERT_EQUAL_INT16(3, role);
  TEST_ASSERT_EQUAL_STRING("admin", access_name(role));
  TEST_ASSERT_EQUAL(AuthAnswer::Accepted, auth_answer(body, 1, role));
  TEST_ASSERT_EQUAL_INT16(-1, role);
  TEST_ASSERT_NULL(access_name(role));
  body[1] = 0x01;
  TEST_ASSERT_EQUAL(AuthAnswer::Accepted, auth_answer(body, kAuthAnswerLen, role));
  TEST_ASSERT_EQUAL_STRING("user", access_name(role));
  body[1] = 0x00;
  TEST_ASSERT_EQUAL(AuthAnswer::Refused, auth_answer(body, 2, role));
  TEST_ASSERT_EQUAL_INT16(0, role);
  TEST_ASSERT_EQUAL_STRING("denied", access_name(role));
  body[0] = 0x06;
  TEST_ASSERT_EQUAL(AuthAnswer::Unexpected, auth_answer(body, kAuthAnswerLen, role));
  body[0] = 0x07;
  TEST_ASSERT_EQUAL(AuthAnswer::Unexpected, auth_answer(body, kAuthAnswerLen, role));
  TEST_ASSERT_EQUAL(AuthAnswer::Unexpected, auth_answer(body, 0, role));
}

// The condition byte and priority as the official app 3.21.1 names them.
void test_condition_and_priority_names() {
  TEST_ASSERT_NULL(condition_name(-1));
  TEST_ASSERT_FALSE(condition_problem(-1));
  TEST_ASSERT_EQUAL_STRING("ok", condition_name(0x80));
  TEST_ASSERT_FALSE(condition_problem(0x80));
  TEST_ASSERT_EQUAL_STRING("ok", condition_name(0xB0));  // info bits 5-4 ignored
  TEST_ASSERT_EQUAL_STRING("overheated", condition_name(0x81));
  TEST_ASSERT_TRUE(condition_problem(0x81));
  TEST_ASSERT_TRUE(condition_problem(0x91));
  TEST_ASSERT_EQUAL_STRING("configuration failure", condition_name(0x85));
  TEST_ASSERT_EQUAL_STRING("startup state", condition_name(0x87));
  TEST_ASSERT_FALSE(condition_problem(0x87));
  TEST_ASSERT_FALSE(condition_problem(0x88));
  TEST_ASSERT_EQUAL_STRING("open circuit", condition_name(0x8B));
  TEST_ASSERT_TRUE(condition_problem(0x8B));
  TEST_ASSERT_FALSE(condition_problem(0x8C));
  TEST_ASSERT_EQUAL_STRING("power failure", condition_name(0x40));
  TEST_ASSERT_TRUE(condition_problem(0x40));
  TEST_ASSERT_EQUAL_STRING("ok", condition_name(0xA0));
  TEST_ASSERT_FALSE(condition_problem(0xA0));
  TEST_ASSERT_EQUAL_STRING("vendor error", condition_name(0xA3));
  TEST_ASSERT_TRUE(condition_problem(0xA3));
  TEST_ASSERT_EQUAL_STRING("offline", condition_name(0xFE));
  TEST_ASSERT_FALSE(condition_problem(0xFE));
  TEST_ASSERT_FALSE(condition_problem(0xC1));  // test mode
  TEST_ASSERT_EQUAL_STRING("manual", priority_name(3));
  TEST_ASSERT_EQUAL_STRING("startup", priority_name(15));
  TEST_ASSERT_NULL(priority_name(7));
}

// The app reads origin >> 8 as the emitting unit, so the high byte stays 0.
void test_origin_wraps_below_any_unit_id() {
  uint8_t o = 1;
  for (int i = 0; i < 300; i++) {
    o = next_origin(o);
    TEST_ASSERT_NOT_EQUAL(0, o);
  }
  TEST_ASSERT_EQUAL_UINT8(1, next_origin(255));
  uint8_t out[16];
  const uint8_t level[] = {0x80};
  TEST_ASSERT_EQUAL_UINT(10, operation(255, OpCode::SetLevel, {TargetKind::Unit, 12}, level, 1, out, sizeof out));
  TEST_ASSERT_EQUAL_HEX8(0x00, out[3]);
  TEST_ASSERT_EQUAL_HEX8(0xff, out[4]);
}

void test_operations_match_the_library() {
  uint8_t out[32];
  const uint8_t level[] = {0x80}, on[] = {0xff, 0x05}, scene[] = {0xff}, off[] = {0x00};
  size_t n = operation(1, OpCode::SetLevel, {TargetKind::Unit, 12}, level, 1, out, sizeof out);
  assert_hex("28010100010c01000080", out, n);
  n = operation(2, OpCode::SetLevel, {TargetKind::Unit, 12}, on, 2, out, sizeof out);
  assert_hex("28020100020c010000ff05", out, n);
  n = operation(3, OpCode::SetLevel, {TargetKind::Scene, 11}, scene, 1, out, sizeof out);
  assert_hex("28010100030b040000ff", out, n);
  n = operation(4, OpCode::SetLevel, {TargetKind::All, 0}, off, 1, out, sizeof out);
  assert_hex("28010100040000000000", out, n);
}

// casambi-bt's _getTarget: a Group is id << 8 | 2, and None, every unit, is 0.
void test_group_and_all_targets_match_the_library() {
  TEST_ASSERT_EQUAL_HEX16(0x0302, (Target{TargetKind::Group, 3}.code()));
  TEST_ASSERT_EQUAL_HEX16(0x0000, (Target{TargetKind::All, 0}.code()));
  uint8_t out[32];
  const uint8_t off[] = {0x00}, on[] = {0xff, 0x05};
  size_t n = operation(1, OpCode::SetLevel, {TargetKind::Group, 3}, off, 1, out, sizeof out);
  assert_hex("28010100010302000000", out, n);
  n = operation(1, OpCode::SetLevel, {TargetKind::All, 0}, on, 2, out, sizeof out);
  assert_hex("280201000100000000ff05", out, n);
}

void test_set_state_opcode_and_limits() {
  uint8_t out[80], payload[64] = {0x22, 0x03};
  const size_t n = operation(0x1234, OpCode::SetState, {TargetKind::Unit, 7}, payload, 2, out, sizeof out);
  assert_hex("2802301234070100002203", out, n);
  TEST_ASSERT_EQUAL_UINT(0, operation(1, OpCode::SetState, {TargetKind::Unit, 7}, payload, 64, out, sizeof out));
  TEST_ASSERT_EQUAL_UINT(0, operation(1, OpCode::SetState, {TargetKind::Unit, 7}, payload, 2, out, 10));
}

void test_data_packet_framing() {
  uint8_t op[10], out[32];
  unhex("28010100010c01000080", op);
  const size_t n = data_packet(2, op, sizeof op, out, sizeof out);
  assert_hex("020000000728010100010c01000080", out, n);
  TEST_ASSERT_EQUAL_UINT(0, data_packet(2, op, sizeof op, out, 14));
}

void test_the_packet_counter_reads_back() {
  uint8_t op[10], out[32];
  unhex("28010100010c01000080", op);
  data_packet(0x12345678, op, sizeof op, out, sizeof out);
  TEST_ASSERT_EQUAL_HEX32(0x12345678, le32(out));
}

struct Seen {
  uint8_t id;
  bool online, on;
  std::vector<uint8_t> state;
};

void test_unit_states_match_the_library() {
  uint8_t blob[64];
  const size_t len = unhex("0c0310c801140200ff051f00aabbcc330743004400090300", blob);
  std::vector<Seen> seen;
  const bool whole = parse_unit_states(blob, len, [&](const UnitReport &r) {
    seen.push_back({r.id, r.online, r.on, std::vector<uint8_t>(r.state, r.state + r.state_len)});
  });
  TEST_ASSERT_TRUE(whole);
  TEST_ASSERT_EQUAL_UINT(4, seen.size());
  TEST_ASSERT_EQUAL_UINT8(12, seen[0].id);
  TEST_ASSERT_TRUE(seen[0].online && seen[0].on);
  TEST_ASSERT_EQUAL_UINT(2, seen[0].state.size());
  TEST_ASSERT_EQUAL_HEX8(0xc8, seen[0].state[0]);
  TEST_ASSERT_EQUAL_HEX8(0x01, seen[0].state[1]);
  TEST_ASSERT_EQUAL_UINT8(20, seen[1].id);
  TEST_ASSERT_TRUE(seen[1].online);
  TEST_ASSERT_FALSE(seen[1].on);
  TEST_ASSERT_EQUAL_HEX8(0xff, seen[1].state[0]);
  TEST_ASSERT_EQUAL_UINT8(5, seen[2].id);  // three optional bytes skipped
  TEST_ASSERT_EQUAL_HEX8(0x33, seen[2].state[0]);
  TEST_ASSERT_EQUAL_UINT8(7, seen[3].id);  // one padding byte skipped
  TEST_ASSERT_EQUAL_HEX8(0x44, seen[3].state[0]);
}

static void assert_report(const UnitReport &r, uint8_t id, uint8_t flags, uint8_t priority, int16_t con, int16_t sid,
                          uint8_t extra, const char *state) {
  TEST_ASSERT_EQUAL_UINT8(id, r.id);
  TEST_ASSERT_EQUAL_HEX8(flags, r.flags);
  TEST_ASSERT_EQUAL_UINT8(priority, r.priority);
  TEST_ASSERT_EQUAL_INT16(con, r.con);
  TEST_ASSERT_EQUAL_INT16(sid, r.sid);
  TEST_ASSERT_EQUAL_HEX8(extra, r.extra);
  assert_hex(state, r.state, r.state_len);
}

// Bodies from casambi-bt-hass#41 and #94; the expected fields are the rankjie fork's
// _parseUnitStates output on the same bytes.
void test_unit_state_optional_bytes() {
  uint8_t blob[64];
  std::vector<UnitReport> seen;
  const auto keep = [&](const UnitReport &r) { seen.push_back(r); };
  size_t len = unhex("011f0380040a00081f13800408081c", blob);
  TEST_ASSERT_TRUE(parse_unit_states(blob, len, keep));
  TEST_ASSERT_EQUAL_UINT(2, seen.size());
  assert_report(seen[0], 1, 0x1f, 3, 0x80, 4, 0x0a, "00");
  assert_report(seen[1], 8, 0x1f, 3, 0x80, 4, 0x08, "081c");
  seen.clear();
  len = unhex("011b130180ff00", blob);
  TEST_ASSERT_TRUE(parse_unit_states(blob, len, keep));
  TEST_ASSERT_EQUAL_UINT(1, seen.size());
  assert_report(seen[0], 1, 0x1b, 3, -1, 1, 0x80, "ff00");
  seen.clear();
  len = unhex("0c0300c8", blob);
  TEST_ASSERT_TRUE(parse_unit_states(blob, len, keep));
  assert_report(seen[0], 12, 0x03, 0, -1, -1, 0xff, "c8");
}

void test_a_state_running_past_the_end_is_refused() {
  const uint8_t blob[] = {0x0c, 0x03, 0x00, 0xc8, 0x05, 0x03, 0x30, 0x01};  // second wants 4 bytes
  int emitted = 0;
  TEST_ASSERT_FALSE(parse_unit_states(blob, sizeof blob, [&](const UnitReport &) { emitted++; }));
  TEST_ASSERT_EQUAL_INT(1, emitted);
}

void test_short_bodies_emit_nothing() {
  const uint8_t blob[] = {0x0c, 0x03, 0x00};
  int emitted = 0;
  TEST_ASSERT_TRUE(parse_unit_states(blob, sizeof blob, [&](const UnitReport &) { emitted++; }));
  TEST_ASSERT_TRUE(parse_unit_states(blob, 0, [&](const UnitReport &) { emitted++; }));
  TEST_ASSERT_EQUAL_INT(0, emitted);
}

void test_addresses_parse_in_either_form() {
  uint8_t a[6];
  // RFC 7042's documentation range, so no real address ever sits in the tree.
  TEST_ASSERT_TRUE(parse_address("00:00:5E:00:53:Af", a));
  TEST_ASSERT_EQUAL_HEX8(0x5E, a[2]);
  TEST_ASSERT_EQUAL_HEX8(0xAF, a[5]);
  TEST_ASSERT_TRUE(parse_address("00005e0053af", a));
  TEST_ASSERT_EQUAL_HEX8(0x53, a[4]);
  TEST_ASSERT_FALSE(parse_address("00:00:5e:00:53", a));
  TEST_ASSERT_FALSE(parse_address("00:00:5e:00:53:af:00", a));
  TEST_ASSERT_FALSE(parse_address("00:00:5e:00:53:ag", a));
  TEST_ASSERT_FALSE(parse_address("", a));
}

// The layouts the rankjie fork's select_gateway reads (from the official app's ip.s), run on these
// payloads: it picks the 23-byte node, refuses protocol 9, 22 bytes, another id, and a 22-byte
// short form, and takes a 21-byte one.
void test_adverts_tell_the_network_from_its_units() {
  const uint8_t net[6] = {0x00, 0x00, 0x5E, 0x00, 0x53, 0x01};
  uint8_t md[32];
  AdvertInfo a{};
  size_t n = unhex("c30300005e0053010b", md);  // the short form: the network id and the protocol
  TEST_ASSERT_TRUE(parse_advert(md, n, net, a));
  TEST_ASSERT_EQUAL_INT16(-1, a.unit);
  TEST_ASSERT_EQUAL_UINT8(7, a.len);
  n = unhex("c303a1a2a3a4a5a6a7a8a9aaabac00005e005301072b0000f2", md);
  TEST_ASSERT_TRUE(parse_advert(md, n, net, a));
  TEST_ASSERT_EQUAL_INT16(7, a.unit);
  TEST_ASSERT_EQUAL_UINT8(23, a.len);
  TEST_ASSERT_EQUAL_UINT8(11, a.protocol);
  md[2 + 19] = 0x09;
  TEST_ASSERT_TRUE(parse_advert(md, n, net, a));
  TEST_ASSERT_EQUAL_UINT8(9, a.protocol);
  TEST_ASSERT_TRUE(parse_advert(md, n - 1, net, a));
  TEST_ASSERT_EQUAL_UINT8(22, a.len);
  TEST_ASSERT_EQUAL_INT16(7, a.unit);
  n = unhex("c303a1a2a3a4a5a6a7a8a9aaabac00005e005301", md);  // cut before the unit id
  TEST_ASSERT_FALSE(parse_advert(md, n, net, a));
  n = unhex("c303a1a2a3a4a5a6a7a8a9aaabac010203040506072b0000f2", md);  // another network's node
  TEST_ASSERT_FALSE(parse_advert(md, n, net, a));
  n = unhex("c3030102030405060b", md);
  TEST_ASSERT_FALSE(parse_advert(md, n, net, a));
  n = unhex("4c0000005e0053010b", md);  // another company
  TEST_ASSERT_FALSE(parse_advert(md, n, net, a));
}

void test_the_network_id_comes_from_the_short_form() {
  uint8_t md[32], id[6] = {0};
  const uint8_t want[6] = {0x00, 0x00, 0x5E, 0x00, 0x53, 0x01};
  size_t n = unhex("c30300005e0053010b", md);
  TEST_ASSERT_TRUE(network_id_from(md, n, id));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, id, 6);
  n = unhex("c30300005e00530100000000000000000000000000000000", md);  // 22 bytes: a node's length
  TEST_ASSERT_FALSE(network_id_from(md, n, id));
  TEST_ASSERT_TRUE(network_id_from(md, n - 1, id));
  TEST_ASSERT_FALSE(network_id_from(md, 8, id));  // 6 bytes
  n = unhex("4c0000005e0053010b", md);
  TEST_ASSERT_FALSE(network_id_from(md, n, id));
}

void test_the_network_is_recognised_by_its_address() {
  const uint8_t net[6] = {0x00, 0x00, 0x5E, 0x00, 0x53, 0x01};  // as written: first byte first
  const uint8_t radio[6] = {0x01, 0x53, 0x00, 0x5E, 0x00, 0x00};  // as NimBLE holds it
  const uint8_t other[6] = {0x02, 0x53, 0x00, 0x5E, 0x00, 0x00};
  TEST_ASSERT_TRUE(is_network_address(radio, net));
  TEST_ASSERT_FALSE(is_network_address(net, net));
  TEST_ASSERT_FALSE(is_network_address(other, net));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_first_response_fields);
  RUN_TEST(test_first_response_version_rules);
  RUN_TEST(test_device_pubkey_and_our_response);
  RUN_TEST(test_key_exchange_ack);
  RUN_TEST(test_auth_packet_layout);
  RUN_TEST(test_auth_answers);
  RUN_TEST(test_condition_and_priority_names);
  RUN_TEST(test_origin_wraps_below_any_unit_id);
  RUN_TEST(test_operations_match_the_library);
  RUN_TEST(test_group_and_all_targets_match_the_library);
  RUN_TEST(test_set_state_opcode_and_limits);
  RUN_TEST(test_data_packet_framing);
  RUN_TEST(test_the_packet_counter_reads_back);
  RUN_TEST(test_unit_states_match_the_library);
  RUN_TEST(test_unit_state_optional_bytes);
  RUN_TEST(test_a_state_running_past_the_end_is_refused);
  RUN_TEST(test_short_bodies_emit_nothing);
  RUN_TEST(test_addresses_parse_in_either_form);
  RUN_TEST(test_adverts_tell_the_network_from_its_units);
  RUN_TEST(test_the_network_id_comes_from_the_short_form);
  RUN_TEST(test_the_network_is_recognised_by_its_address);
  return UNITY_END();
}

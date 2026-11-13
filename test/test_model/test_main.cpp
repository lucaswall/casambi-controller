// State bits and light commands. The CBU-TED expectations come from casambi-bt 0.4.0b5's
// setStateFromBytes/getStateAsBytes on the same fixture definition; the fixture layouts are the
// published Casambi ones for each model.

#include <unity.h>

#include <cmath>
#include <cstring>
#include <initializer_list>

#include "casambi_model.h"

using namespace casambi;

void setUp() {}
void tearDown() {}

static FixtureType ted() {  // CBU-TED: a 2-bit read-only overheat flag, then an 8-bit dimmer
  FixtureType t{};
  t.id = 526;
  t.state_len = 2;
  t.controls = 2;
  t.control[0] = {ControlType::Overheat, 0, 2, 0, true};
  t.control[1] = {ControlType::Dimmer, 2, 8, 255, false};
  return t;
}

static FixtureType two_channel() {  // CBU-PWM4 2xDIM
  FixtureType t{};
  t.id = 4031;
  t.state_len = 2;
  t.controls = 2;
  t.control[0] = {ControlType::Dimmer, 0, 8, 255, false};
  t.control[1] = {ControlType::Dimmer, 8, 8, 255, false};
  return t;
}

static FixtureType relay() {  // CBU-ASD RELAY
  FixtureType t{};
  t.id = 5678;
  t.state_len = 1;
  t.controls = 1;
  t.control[0] = {ControlType::OnOff, 0, 1, 1, false};
  return t;
}

static FixtureType battery_switch() {  // Xpress: battery and revision, nothing to light
  FixtureType t{};
  t.id = 239;
  t.state_len = 3;
  t.controls = 2;
  t.control[0] = {ControlType::Battery, 0, 8, 0, true};
  t.control[1] = {ControlType::Other, 8, 16, 0, true};
  return t;
}

static Unit unit(uint8_t id, std::initializer_list<uint8_t> raw, bool on = true) {
  Unit u{};
  u.device_id = id;
  u.type = 0;
  u.reported = true;
  u.heard = true;
  u.online = true;
  u.on = on;
  uint8_t i = 0;
  for (uint8_t b : raw) u.raw[i++] = b;
  return u;
}

void test_bits_read_and_write_across_a_byte_boundary() {
  const uint8_t raw[2] = {0x02, 0x01};
  TEST_ASSERT_EQUAL_UINT32(64, get_bits(raw, 2, 2, 8));  // the library's ted_parsed_dimmer
  TEST_ASSERT_EQUAL_UINT32(2, get_bits(raw, 2, 0, 2));
  uint8_t out[2] = {0x02, 0x01};
  set_bits(out, 2, 2, 8, 200);
  TEST_ASSERT_EQUAL_HEX8(0x22, out[0]);  // the library's ted_state_dimmer200: 2203
  TEST_ASSERT_EQUAL_HEX8(0x03, out[1]);
}

void test_bits_never_write_past_the_state() {
  uint8_t raw[3] = {0, 0, 0xAA};
  set_bits(raw, 2, 12, 8, 0xFF);
  TEST_ASSERT_EQUAL_HEX8(0xF0, raw[1]);
  TEST_ASSERT_EQUAL_HEX8(0xAA, raw[2]);
  TEST_ASSERT_EQUAL_UINT32(0x0F, get_bits(raw, 2, 12, 8));
}

void test_light_kinds() {
  TEST_ASSERT_EQUAL(LightKind::Dimmer, light_kind(ted()));
  TEST_ASSERT_EQUAL(LightKind::Channels, light_kind(two_channel()));
  TEST_ASSERT_EQUAL(LightKind::OnOff, light_kind(relay()));
  TEST_ASSERT_EQUAL(LightKind::None, light_kind(battery_switch()));
}

void test_default_state_from_the_fixture() {
  uint8_t out[kMaxState];
  default_state(two_channel(), out);
  TEST_ASSERT_EQUAL_HEX8(0xFF, out[0]);  // the library's defaults_2xdim: ffff
  TEST_ASSERT_EQUAL_HEX8(0xFF, out[1]);
  default_state(ted(), out);
  TEST_ASSERT_EQUAL_UINT32(255, get_bits(out, 2, 2, 8));
  TEST_ASSERT_EQUAL_UINT32(0, get_bits(out, 2, 0, 2));
}

// The rankjie fork's rule: round to the nearest step of the other scale.
static uint64_t nearest(uint64_t v, uint64_t from_max, uint64_t to_max) { return (v * to_max + from_max / 2) / from_max; }

void test_brightness_scales_to_the_nearest_step() {
  for (uint8_t length = 1; length <= 16; length++) {
    const uint64_t max = (uint64_t{1} << length) - 1;
    for (uint64_t v = 0; v <= max; v++) {
      TEST_ASSERT_EQUAL_UINT8(nearest(v, max, 255), to_brightness(static_cast<uint32_t>(v), length));
    }
    for (uint32_t b = 0; b < 256; b++) {
      TEST_ASSERT_EQUAL_UINT32(nearest(b, 255, max), from_brightness(static_cast<uint8_t>(b), length));
    }
  }
  for (uint32_t v = 0; v < 256; v++) {
    TEST_ASSERT_EQUAL_UINT8(v, to_brightness(v, 8));
    TEST_ASSERT_EQUAL_UINT32(v, from_brightness(static_cast<uint8_t>(v), 8));
  }
  TEST_ASSERT_EQUAL_UINT8(255, to_brightness(65535, 16));
  TEST_ASSERT_EQUAL_UINT8(0, to_brightness(0, 16));
  TEST_ASSERT_EQUAL_UINT32(65535, from_brightness(255, 16));
  TEST_ASSERT_EQUAL_UINT8(255, to_brightness(15, 4));
  TEST_ASSERT_EQUAL_UINT8(136, to_brightness(8, 4));
  TEST_ASSERT_EQUAL_UINT32(15, from_brightness(255, 4));
  TEST_ASSERT_EQUAL_UINT8(255, to_brightness(1, 1));
  TEST_ASSERT_EQUAL_UINT32(1, from_brightness(128, 1));
  TEST_ASSERT_EQUAL_UINT32(0, from_brightness(127, 1));
  TEST_ASSERT_EQUAL_UINT8(255, to_brightness(0xFFFFFFFF, 32));
  TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFF, from_brightness(255, 32));
}

void test_is_on_needs_the_flag_and_a_level() {
  const FixtureType t = ted();
  TEST_ASSERT_TRUE(unit_is_on(unit(1, {0x22, 0x03}), t));
  TEST_ASSERT_FALSE(unit_is_on(unit(1, {0x22, 0x03}, false), t));
  TEST_ASSERT_FALSE(unit_is_on(unit(1, {0x02, 0x00}), t));
  TEST_ASSERT_TRUE(unit_is_on(unit(1, {0x01}), relay()));
  TEST_ASSERT_FALSE(unit_is_on(unit(1, {0x00}), relay()));
  // Several dimmers: any one lit, as each channel's light reads, not one chosen channel.
  TEST_ASSERT_TRUE(unit_is_on(unit(3, {0x00, 0x20}), two_channel()));
  TEST_ASSERT_TRUE(unit_is_on(unit(3, {0x20, 0x00}), two_channel()));
  TEST_ASSERT_FALSE(unit_is_on(unit(3, {0x00, 0x00}), two_channel()));
  TEST_ASSERT_FALSE(unit_is_on(unit(3, {0x00, 0x20}, false), two_channel()));
  TEST_ASSERT_TRUE(unit_is_on(unit(9, {0x63, 0, 0}), battery_switch()));  // nothing to light: the flag
}

// The official app 3.21.1 zeroes the bits below the first writable control in every SetState;
// the tracked state keeps the unit's own overheat value until it reports again.
void test_brightness_zeroes_read_only_bits() {
  const FixtureType t = ted();
  Unit u = unit(12, {0x02, 0x01});
  const Action a = plan_light(u, t, -1, {true, 200});
  TEST_ASSERT_TRUE(a.valid && a.state);
  TEST_ASSERT_EQUAL(OpCode::SetState, a.op);
  TEST_ASSERT_EQUAL_UINT8(12, a.target.id);
  TEST_ASSERT_EQUAL_UINT8(2, a.len);
  TEST_ASSERT_EQUAL_HEX8(0x20, a.payload[0]);
  TEST_ASSERT_EQUAL_HEX8(0x03, a.payload[1]);
  apply_sent_state(u, t, a);
  TEST_ASSERT_EQUAL_INT(2, overheat_raw(u, t));
  TEST_ASSERT_EQUAL_UINT(200, to_brightness(get_bits(u.raw, t.state_len, 2, 8), 8));
  TEST_ASSERT_EQUAL_UINT16(2, read_only_prefix(t));
  TEST_ASSERT_EQUAL_UINT16(0, read_only_prefix(two_channel()));
}

void test_on_without_brightness_restores_the_last_level() {
  const Action a = plan_light(unit(12, {0x02, 0x00}, false), ted(), -1, {true, -1});
  TEST_ASSERT_EQUAL(OpCode::SetLevel, a.op);
  TEST_ASSERT_EQUAL_UINT8(2, a.len);
  TEST_ASSERT_EQUAL_HEX8(0xFF, a.payload[0]);
  TEST_ASSERT_EQUAL_HEX8(0x05, a.payload[1]);
  TEST_ASSERT_FALSE(a.state);
}

void test_off_is_level_zero_for_a_dimmer_and_state_for_a_switch() {
  Action a = plan_light(unit(12, {0x22, 0x03}), ted(), -1, {false, -1});
  TEST_ASSERT_EQUAL(OpCode::SetLevel, a.op);
  TEST_ASSERT_EQUAL_UINT8(1, a.len);
  TEST_ASSERT_EQUAL_HEX8(0x00, a.payload[0]);
  a = plan_light(unit(12, {0x22, 0x03}), ted(), -1, {true, 0});
  TEST_ASSERT_EQUAL(OpCode::SetLevel, a.op);
  TEST_ASSERT_EQUAL_HEX8(0x00, a.payload[0]);
  a = plan_light(unit(4, {0x01}), relay(), -1, {false, -1});
  TEST_ASSERT_EQUAL(OpCode::SetState, a.op);
  TEST_ASSERT_EQUAL_HEX8(0x00, a.payload[0]);
  a = plan_light(unit(4, {0x00}, false), relay(), -1, {true, 128});
  TEST_ASSERT_EQUAL(OpCode::SetLevel, a.op);  // a switch has no level to set: plain turn-on
}

void test_a_channel_changes_only_its_own_bits() {
  const FixtureType t = two_channel();
  Action a = plan_light(unit(3, {0x10, 0x20}), t, 1, {true, 0x80});
  TEST_ASSERT_EQUAL(OpCode::SetState, a.op);
  TEST_ASSERT_EQUAL_HEX8(0x10, a.payload[0]);
  TEST_ASSERT_EQUAL_HEX8(0x80, a.payload[1]);
  a = plan_light(unit(3, {0x10, 0x20}), t, 0, {false, -1});
  TEST_ASSERT_EQUAL_HEX8(0x00, a.payload[0]);
  TEST_ASSERT_EQUAL_HEX8(0x20, a.payload[1]);
}

void test_a_channel_turned_on_keeps_its_level_or_goes_full() {
  const FixtureType t = two_channel();
  Action a = plan_light(unit(3, {0x40, 0x00}), t, 0, {true, -1});
  TEST_ASSERT_EQUAL_HEX8(0x40, a.payload[0]);
  a = plan_light(unit(3, {0x40, 0x00}), t, 1, {true, -1});
  TEST_ASSERT_EQUAL_HEX8(0xFF, a.payload[1]);
  TEST_ASSERT_FALSE(plan_light(unit(3, {0, 0}), t, 2, {true, -1}).valid);
}

// casambi-bt's setControlValue starts from zeros; getStateAsBytes fills unset controls with defaults.
void test_a_channel_never_reported_starts_from_zeros() {
  Unit u = unit(3, {0, 0});
  u.reported = false;
  const Action a = plan_light(u, two_channel(), 0, {true, 0x10});
  TEST_ASSERT_EQUAL_HEX8(0x10, a.payload[0]);
  TEST_ASSERT_EQUAL_HEX8(0x00, a.payload[1]);
}

void test_a_whole_unit_never_reported_starts_from_its_defaults() {
  FixtureType t = ted();
  t.control[0].def = 1;
  Unit u = unit(12, {0, 0});
  u.reported = false;
  const Action a = plan_light(u, t, -1, {true, 200});
  TEST_ASSERT_EQUAL_HEX8(0x20, a.payload[0]);  // the read-only default is not sent: zeroed, as the app does
  TEST_ASSERT_EQUAL_HEX8(0x03, a.payload[1]);
}

void test_consecutive_channel_commands_build_on_each_other() {
  const FixtureType t = two_channel();
  Unit u = unit(3, {0x00, 0x00}, false);
  apply_sent_state(u, t, plan_light(u, t, 0, {true, 0x30}));
  TEST_ASSERT_TRUE(u.on);
  apply_sent_state(u, t, plan_light(u, t, 1, {true, 0x60}));
  TEST_ASSERT_EQUAL_HEX8(0x30, u.raw[0]);
  TEST_ASSERT_EQUAL_HEX8(0x60, u.raw[1]);
  apply_sent_state(u, t, plan_light(u, t, 0, {false, -1}));
  apply_sent_state(u, t, plan_light(u, t, 1, {false, -1}));
  TEST_ASSERT_FALSE(u.on);
}

void test_level_commands_leave_the_local_state_alone() {
  const FixtureType t = ted();
  Unit u = unit(12, {0x22, 0x03});
  apply_sent_state(u, t, plan_light(u, t, -1, {false, -1}));
  TEST_ASSERT_TRUE(u.on);
  TEST_ASSERT_EQUAL_HEX8(0x22, u.raw[0]);
}

// The integration makes no light of it, so neither a level nor a state goes to it.
void test_a_unit_with_nothing_to_light_gets_no_command() {
  const Unit u = unit(9, {0x50, 0x01, 0x00});
  TEST_ASSERT_FALSE(plan_light(u, battery_switch(), -1, {true, -1}).valid);
  TEST_ASSERT_FALSE(plan_light(u, battery_switch(), -1, {true, 128}).valid);
  TEST_ASSERT_FALSE(plan_light(u, battery_switch(), -1, {false, -1}).valid);
}

// Checked before the page says sent: exactly what plan_light will make a command of.
void test_is_light_names_what_a_command_can_reach() {
  static Network n{};
  n.types[0] = ted();
  n.types[1] = two_channel();
  n.types[2] = relay();
  n.types[3] = battery_switch();
  n.ntypes = 4;
  for (uint8_t i = 0; i < 5; i++) {
    n.units[i] = unit(static_cast<uint8_t>(i + 1), {});
    n.units[i].type = static_cast<int8_t>(i < 4 ? i : -1);  // unit 5: a type the cloud did not have
  }
  n.nunits = 5;
  TEST_ASSERT_FALSE(is_light(n, 9, -1));
  TEST_ASSERT_FALSE(is_light(n, 5, -1));
  TEST_ASSERT_FALSE(is_light(n, 4, -1));
  TEST_ASSERT_TRUE(is_light(n, 1, -1));
  TEST_ASSERT_TRUE(is_light(n, 1, 0));
  TEST_ASSERT_FALSE(is_light(n, 1, 1));
  TEST_ASSERT_TRUE(is_light(n, 2, -1));
  TEST_ASSERT_TRUE(is_light(n, 2, 1));
  TEST_ASSERT_FALSE(is_light(n, 2, 2));
  TEST_ASSERT_TRUE(is_light(n, 3, -1));
  TEST_ASSERT_FALSE(is_light(n, 3, 0));
  for (uint8_t i = 0; i < 4; i++) {
    for (int ch = -1; ch < 3; ch++) {
      const Unit &u = n.units[i];
      TEST_ASSERT_EQUAL(plan_light(u, *n.type_of(u), ch, {true, -1}).valid, is_light(n, u.device_id, ch));
    }
  }
}

// The rankjie fork's battery_percentage (Android 3.21 mf3.C2): floor((203 - v) / 34 * 10 + 0.5)
// into the app's curve, v clamped to 169..203.
static int app_battery(uint32_t raw) {
  static const int curve[] = {100, 96, 88, 79, 68, 57, 46, 35, 24, 12, 1};
  const double v = raw < 169 ? 169 : raw > 203 ? 203 : raw;
  return curve[static_cast<int>(std::floor((203 - v) / 34 * 10 + 0.5))];
}

void test_battery_percent_follows_the_app() {
  TEST_ASSERT_EQUAL_INT(-1, battery_percent(0));
  for (uint32_t raw : {1u, 57u, 99u, 100u}) TEST_ASSERT_EQUAL_INT(raw, battery_percent(raw));
  for (uint32_t raw = 101; raw < 256; raw++) TEST_ASSERT_EQUAL_INT(app_battery(raw), battery_percent(raw));
  TEST_ASSERT_EQUAL_INT(1, battery_percent(101));
  TEST_ASSERT_EQUAL_INT(1, battery_percent(169));
  TEST_ASSERT_EQUAL_INT(57, battery_percent(186));
  TEST_ASSERT_EQUAL_INT(100, battery_percent(203));
  TEST_ASSERT_EQUAL_INT(100, battery_percent(250));
}

void test_read_only_controls_read_back() {
  TEST_ASSERT_EQUAL_INT(2, overheat_raw(unit(12, {0x22, 0x03}), ted()));
  TEST_ASSERT_EQUAL_INT(1, overheat_raw(unit(12, {0x21, 0x03}), ted()));
  TEST_ASSERT_EQUAL_INT(-1, battery_raw(unit(12, {0x22, 0x03}), ted()));
  TEST_ASSERT_EQUAL_INT(0xBA, battery_raw(unit(9, {0xBA, 0x01, 0x00}), battery_switch()));
  TEST_ASSERT_EQUAL_INT(-1, overheat_raw(unit(9, {0xBA, 0x01, 0x00}), battery_switch()));
  Unit u = unit(12, {0x22, 0x03});
  u.heard = false;  // an echo of a sent state is not a reading
  TEST_ASSERT_EQUAL_INT(-1, overheat_raw(u, ted()));
}

void test_what_a_command_should_leave_reported() {
  const FixtureType t = ted();
  Expect e = expect_of(plan_light(unit(12, {0x22, 0x03}), t, -1, {false, -1}));
  TEST_ASSERT_EQUAL(Expect::Kind::Off, e.kind);
  e = expect_of(plan_light(unit(12, {0x02, 0x00}, false), t, -1, {true, -1}));
  TEST_ASSERT_EQUAL(Expect::Kind::On, e.kind);
  e = expect_of(plan_light(unit(12, {0x02, 0x00}), t, -1, {true, 200}));
  TEST_ASSERT_EQUAL(Expect::Kind::State, e.kind);
  TEST_ASSERT_EQUAL_HEX8(0x20, e.state[0]);  // read-only bits are not compared (reached())
  TEST_ASSERT_EQUAL_HEX8(0x03, e.state[1]);
}

void test_reached_off_and_on() {
  const Expect off{Expect::Kind::Off, {}}, on{Expect::Kind::On, {}};
  TEST_ASSERT_TRUE(reached(unit(12, {0x02, 0x00}, false), ted(), off));
  TEST_ASSERT_FALSE(reached(unit(12, {0x02, 0x00}, false), ted(), on));
  TEST_ASSERT_TRUE(reached(unit(12, {0x22, 0x03}), ted(), on));
  TEST_ASSERT_FALSE(reached(unit(12, {0x22, 0x03}), ted(), off));
  TEST_ASSERT_TRUE(reached(unit(4, {0x01}), relay(), on));
  TEST_ASSERT_TRUE(reached(unit(4, {0x00}), relay(), off));
  TEST_ASSERT_FALSE(reached(unit(4, {0x00}), relay(), on));
}

void test_reached_a_state_compares_every_light_control() {
  const FixtureType two = two_channel();
  const Expect e = expect_of(plan_light(unit(3, {0x10, 0x20}), two, 1, {true, 0x80}));
  TEST_ASSERT_FALSE(reached(unit(3, {0x10, 0x20}), two, e));
  TEST_ASSERT_TRUE(reached(unit(3, {0x10, 0x80}), two, e));
  TEST_ASSERT_FALSE(reached(unit(3, {0x11, 0x80}), two, e));
  const Expect dim = expect_of(plan_light(unit(12, {0x02, 0x01}), ted(), -1, {true, 200}));
  TEST_ASSERT_TRUE(reached(unit(12, {0x21, 0x03}), ted(), dim));  // the overheat bits moved
  TEST_ASSERT_FALSE(reached(unit(12, {0x22, 0x02}), ted(), dim));
}

// casambi-bt's setLevel and turnOn on a Group, or on None (every unit), as casambi-bt-hass's group
// lights call them.
void test_a_group_or_every_unit_is_one_level_operation() {
  Action a = plan_group(TargetKind::Group, 3, {true, -1});
  TEST_ASSERT_TRUE(a.valid);
  TEST_ASSERT_FALSE(a.state);
  TEST_ASSERT_EQUAL(OpCode::SetLevel, a.op);
  TEST_ASSERT_EQUAL_UINT16(0x0302, a.target.code());
  TEST_ASSERT_EQUAL_UINT8(2, a.len);
  TEST_ASSERT_EQUAL_HEX8(0xFF, a.payload[0]);
  TEST_ASSERT_EQUAL_HEX8(0x05, a.payload[1]);
  TEST_ASSERT_EQUAL(Expect::Kind::On, expect_of(a).kind);
  a = plan_group(TargetKind::Group, 3, {true, 128});
  TEST_ASSERT_EQUAL_UINT8(1, a.len);
  TEST_ASSERT_EQUAL_HEX8(0x80, a.payload[0]);
  const Expect level = expect_of(a);
  TEST_ASSERT_EQUAL(Expect::Kind::Level, level.kind);
  TEST_ASSERT_EQUAL_UINT8(128, level.level);
  a = plan_group(TargetKind::All, 0, {false, -1});
  TEST_ASSERT_EQUAL_UINT16(0, a.target.code());
  TEST_ASSERT_EQUAL_UINT8(1, a.len);
  TEST_ASSERT_EQUAL_HEX8(0x00, a.payload[0]);
  TEST_ASSERT_EQUAL(Expect::Kind::Off, expect_of(a).kind);
  a = plan_group(TargetKind::All, 0, {true, 0});
  TEST_ASSERT_EQUAL_HEX8(0x00, a.payload[0]);
  TEST_ASSERT_EQUAL(Expect::Kind::Off, expect_of(a).kind);
}

static Unit ted_at(uint8_t level, bool on = true) {
  Unit u = unit(12, {0x02, 0x00}, on);  // overheat 2
  set_bits(u.raw, 2, 2, 8, level);
  return u;
}

void test_reached_a_level_within_two_steps() {
  const Expect e = expect_of(plan_group(TargetKind::Group, 3, {true, 200}));
  for (uint8_t level : {198, 199, 200, 201, 202}) TEST_ASSERT_TRUE(reached(ted_at(level), ted(), e));
  TEST_ASSERT_FALSE(reached(ted_at(197), ted(), e));
  TEST_ASSERT_FALSE(reached(ted_at(203), ted(), e));
  TEST_ASSERT_FALSE(reached(ted_at(200, false), ted(), e));
  // Without exactly one dimmer there is no single level to compare: on is enough.
  TEST_ASSERT_TRUE(reached(unit(3, {0x10, 0x20}), two_channel(), e));
  TEST_ASSERT_FALSE(reached(unit(3, {0x10, 0x20}, false), two_channel(), e));
  TEST_ASSERT_TRUE(reached(unit(4, {0x01}), relay(), e));
}

void test_scene_recall() {
  const Action a = plan_scene(11);
  TEST_ASSERT_EQUAL(OpCode::SetLevel, a.op);
  TEST_ASSERT_EQUAL(TargetKind::Scene, a.target.kind);
  TEST_ASSERT_EQUAL_UINT16(0x0b04, a.target.code());
  TEST_ASSERT_EQUAL_HEX8(0xFF, a.payload[0]);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_bits_read_and_write_across_a_byte_boundary);
  RUN_TEST(test_bits_never_write_past_the_state);
  RUN_TEST(test_light_kinds);
  RUN_TEST(test_default_state_from_the_fixture);
  RUN_TEST(test_brightness_scales_to_the_nearest_step);
  RUN_TEST(test_is_on_needs_the_flag_and_a_level);
  RUN_TEST(test_brightness_zeroes_read_only_bits);
  RUN_TEST(test_on_without_brightness_restores_the_last_level);
  RUN_TEST(test_off_is_level_zero_for_a_dimmer_and_state_for_a_switch);
  RUN_TEST(test_a_channel_changes_only_its_own_bits);
  RUN_TEST(test_a_channel_turned_on_keeps_its_level_or_goes_full);
  RUN_TEST(test_a_channel_never_reported_starts_from_zeros);
  RUN_TEST(test_a_whole_unit_never_reported_starts_from_its_defaults);
  RUN_TEST(test_consecutive_channel_commands_build_on_each_other);
  RUN_TEST(test_level_commands_leave_the_local_state_alone);
  RUN_TEST(test_a_unit_with_nothing_to_light_gets_no_command);
  RUN_TEST(test_is_light_names_what_a_command_can_reach);
  RUN_TEST(test_scene_recall);
  RUN_TEST(test_battery_percent_follows_the_app);
  RUN_TEST(test_read_only_controls_read_back);
  RUN_TEST(test_what_a_command_should_leave_reported);
  RUN_TEST(test_reached_off_and_on);
  RUN_TEST(test_reached_a_state_compares_every_light_control);
  RUN_TEST(test_a_group_or_every_unit_is_one_level_operation);
  RUN_TEST(test_reached_a_level_within_two_steps);
  return UNITY_END();
}

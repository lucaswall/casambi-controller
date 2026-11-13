// The network document, from a synthetic cloud answer shaped like the real one (field names and
// nesting from api.casambi.com's network PUT and fixture GET). No real network's data is here.

#include <unity.h>

#include <ArduinoJson.h>

#include <cstring>
#include <string>

#include "network_doc.h"

using namespace casambi;

void setUp() {}
void tearDown() {}

static const char *kCloud = R"({
  "status": "FETCHED", "revision": 160, "role": 3,
  "network": {
    "id": "abcdefghijklmnopqrstuvwxyz012345", "name": "Test", "revision": 160, "protocolVersion": 11,
    "uuid": "000000000000", "grade": 1, "photos": [{"big": "blob"}],
    "grid": {"cells": [{"cells": [{"cells": [{"cells": [{"layers": [[1]]}]}]}]},
      {"type": 2, "groupID": 3, "name": "Hall", "position": 1, "cells": [
        {"type": 1, "unit": 12, "position": 0}, {"type": 1, "unit": 99},
        {"type": 3, "cells": [{"type": 1, "unit": 33}]}, {"type": 1, "unit": 3}]},
      {"type": 2, "groupID": 7, "name": "Garden", "cells": [{"type": 1, "unit": 33}]}]},
    "keyStore": {"revision": 4, "nextKeyID": 4, "keys": [
      {"id": 3, "type": 0, "role": 1, "name": "visitor", "key": "00112233445566778899aabbccddeeff"},
      {"id": 2, "type": 0, "role": 3, "name": "manager", "key": "303132333435363738393a3b3c3d3e3f"},
      {"id": 5, "type": 0, "role": 3, "name": "second manager", "key": "ffffffffffffffffffffffffffffffff"}]},
    "units": [
      {"deviceID": 12, "uuid": "01234567-89ab-cdef-0123-456789abcdef", "name": "Ceiling", "type": 526,
       "firmware": 12800, "address": "aabbccddeeff", "position": 3, "settings": {"x": 1}},
      {"deviceID": 3, "uuid": "11111111-2222-3333-4444-555555555555", "name": "Strip \"two\"", "type": 4031,
       "firmware": 12800, "address": "a1a2a3a4a5a6"},
      {"deviceID": 33, "uuid": "99999999-8888-7777-6666-555555555555", "name": "Switch", "type": 239,
       "firmware": 9985}],
    "scenes": [{"sceneID": 11, "name": "Evening", "units": [{"unit": 12}], "icon": 4},
               {"sceneID": 2, "name": "Morning"}]
  }
})";

static const char *kTed = R"({"id": 526, "model": "CBU-TED", "vendor": "Casambi", "stateLength": 2,
  "controls": [{"type": "overheat", "offset": 0, "length": 2, "default": 0, "readonly": true},
               {"type": "dimmer", "offset": 2, "length": 8, "default": 255, "readonly": false}]})";

static const char *kTwo = R"({"id": 4031, "model": "CBU-PWM4 2xDIM", "stateLength": 2,
  "controls": [{"type": "dimmer", "offset": 0, "length": 8, "default": 255, "readonly": false},
               {"type": "dimmer", "offset": 8, "length": 8, "default": 255, "readonly": false}]})";

// Fixture 200005 cut to 16 bits is 3397, a dimmer.
static const char *kDimmer3397 = R"({"id": 3397, "model": "a dimmer", "stateLength": 1,
  "controls": [{"type": "dimmer", "offset": 0, "length": 8, "default": 255, "readonly": false}]})";

static const char *kEnOcean = R"({"id": 200005, "model": "EnOcean PTM215B/PTM216B", "stateLength": 3,
  "controls": [{"type": "pushButtonState", "offset": 0, "length": 8, "default": 0, "readonly": true},
               {"type": "revision", "offset": 8, "length": 16, "default": 0, "readonly": true}]})";

static void add_fixture(JsonDocument &doc, const char *fixture) {
  JsonDocument ff, one;
  fixture_filter(ff);
  TEST_ASSERT_FALSE(deserializeJson(one, fixture, DeserializationOption::Filter(ff)));
  doc["fixtures"].add(one);
}

// What src/cloud.cpp stores: the filtered network answer with the fixtures added beside it.
static void stored(JsonDocument &doc, bool with_fixtures = true) {
  JsonDocument filter;
  network_filter(filter);
  TEST_ASSERT_FALSE(deserializeJson(doc, kCloud, DeserializationOption::Filter(filter),
                                    DeserializationOption::NestingLimit(kCloudNesting)));
  if (!with_fixtures) return;
  for (const char *f : {kTed, kTwo}) add_fixture(doc, f);
}

static Network net;

void test_filter_keeps_only_what_is_used() {
  JsonDocument doc;
  stored(doc, false);
  std::string out;
  serializeJson(doc, out);
  TEST_ASSERT_NULL(strstr(out.c_str(), "photos"));
  TEST_ASSERT_NULL(strstr(out.c_str(), "settings"));
  TEST_ASSERT_NULL(strstr(out.c_str(), "address"));
  TEST_ASSERT_NULL(strstr(out.c_str(), "icon"));
  TEST_ASSERT_NULL(strstr(out.c_str(), "position"));
  TEST_ASSERT_NOT_NULL(strstr(out.c_str(), "\"groupID\":3"));
  TEST_ASSERT_NOT_NULL(strstr(out.c_str(), "\"keyStore\""));
  TEST_ASSERT_NOT_NULL(strstr(out.c_str(), "\"status\":\"FETCHED\""));
}

void test_loads_network_units_scenes_and_types() {
  JsonDocument doc;
  stored(doc);
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  TEST_ASSERT_EQUAL_STRING("abcdefghijklmnopqrstuvwxyz012345", net.id);
  TEST_ASSERT_EQUAL_UINT32(160, net.revision);
  TEST_ASSERT_EQUAL_UINT8(11, net.protocol);
  TEST_ASSERT_EQUAL_UINT8(3, net.nunits);
  TEST_ASSERT_EQUAL_UINT8(2, net.ntypes);
  TEST_ASSERT_EQUAL_UINT8(2, net.nscenes);
  const Unit &ceiling = net.units[net.unit_index(12)];
  TEST_ASSERT_EQUAL_STRING("Ceiling", ceiling.name);
  TEST_ASSERT_EQUAL_STRING("12800", ceiling.firmware);
  TEST_ASSERT_EQUAL_STRING("CBU-TED", net.type_of(ceiling)->model);
  TEST_ASSERT_EQUAL(LightKind::Dimmer, light_kind(*net.type_of(ceiling)));
  TEST_ASSERT_EQUAL(LightKind::Channels, light_kind(*net.type_of(net.units[net.unit_index(3)])));
  TEST_ASSERT_NULL(net.type_of(net.units[net.unit_index(33)]));
  TEST_ASSERT_EQUAL_STRING("Strip \"two\"", net.units[net.unit_index(3)].name);
  TEST_ASSERT_EQUAL_STRING("Evening", net.scenes[net.scene_index(11)].name);
  TEST_ASSERT_EQUAL_INT(-1, net.unit_index(99));
}

void test_highest_role_key_first_of_equals() {
  JsonDocument doc;
  stored(doc);
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  TEST_ASSERT_EQUAL_UINT8(2, net.key_id);
  TEST_ASSERT_EQUAL_UINT8(16, net.key_len);
  TEST_ASSERT_EQUAL_HEX8(0x30, net.key[0]);
  TEST_ASSERT_EQUAL_HEX8(0x3f, net.key[15]);
}

void test_fixture_controls() {
  JsonDocument doc;
  stored(doc);
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  const FixtureType &t = net.types[0];
  TEST_ASSERT_EQUAL_UINT32(526, t.id);
  TEST_ASSERT_EQUAL_UINT8(2, t.state_len);
  TEST_ASSERT_EQUAL(ControlType::Overheat, t.control[0].type);
  TEST_ASSERT_TRUE(t.control[0].readonly);
  TEST_ASSERT_EQUAL(ControlType::Dimmer, t.control[1].type);
  TEST_ASSERT_EQUAL_UINT16(2, t.control[1].offset);
  TEST_ASSERT_EQUAL_UINT32(255, t.control[1].def);
}

// The official app 3.21.1: readOnlyLength sets the read-only prefix when present; a control
// without an offset follows the one before it.
void test_read_only_length_and_offsets_by_order() {
  JsonDocument doc;
  stored(doc);
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  TEST_ASSERT_EQUAL_INT16(-1, net.types[0].read_only_len);
  TEST_ASSERT_EQUAL_UINT16(2, read_only_prefix(net.types[0]));

  JsonDocument f;
  TEST_ASSERT_FALSE(deserializeJson(f, R"({"id": 7, "model": "X", "stateLength": 2, "readOnlyLength": 4,
    "controls": [{"type": "overheat", "length": 2, "readonly": true},
                 {"type": "dimmer", "length": 8}]})"));
  FixtureType t{};
  TEST_ASSERT_TRUE(doc_detail::parse_fixture(f.as<JsonObjectConst>(), t));
  TEST_ASSERT_EQUAL_UINT16(0, t.control[0].offset);
  TEST_ASSERT_EQUAL_UINT16(2, t.control[1].offset);
  TEST_ASSERT_EQUAL_INT16(4, t.read_only_len);
  TEST_ASSERT_EQUAL_UINT16(4, read_only_prefix(t));
  f["readOnlyLength"] = 99;  // never past the state
  TEST_ASSERT_TRUE(doc_detail::parse_fixture(f.as<JsonObjectConst>(), t));
  TEST_ASSERT_EQUAL_UINT16(16, read_only_prefix(t));
}

// The official app 3.21.1 lists only scenes that are neither hidden nor a site's.
void test_hidden_and_site_scenes_are_left_out() {
  JsonDocument doc;
  stored(doc);
  doc["network"]["scenes"][0]["hidden"] = true;
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  TEST_ASSERT_EQUAL_UINT8(1, net.nscenes);
  TEST_ASSERT_EQUAL_STRING("Morning", net.scenes[0].name);
  doc["network"]["scenes"][0]["hidden"] = false;
  doc["network"]["scenes"][1]["siteSceneID"] = 4;
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  TEST_ASSERT_EQUAL_UINT8(1, net.nscenes);
  TEST_ASSERT_EQUAL_STRING("Evening", net.scenes[0].name);
}

void test_missing_fixture_types_are_listed_once() {
  JsonDocument doc;
  stored(doc, false);
  uint32_t ids[8];
  const uint8_t n = missing_fixtures(doc.as<JsonVariantConst>(), ids, 8);
  TEST_ASSERT_EQUAL_UINT8(3, n);
  TEST_ASSERT_EQUAL_UINT32(526, ids[0]);
  TEST_ASSERT_EQUAL_UINT32(4031, ids[1]);
  TEST_ASSERT_EQUAL_UINT32(239, ids[2]);
  stored(doc);
  TEST_ASSERT_EQUAL_UINT8(1, missing_fixtures(doc.as<JsonVariantConst>(), ids, 8));
}

// An EnOcean switch is type 200005 (casambi-bt#42); held in 16 bits it would be a dimmer.
void test_fixture_ids_above_16_bits_stay_whole() {
  JsonDocument doc;
  stored(doc);
  doc["network"]["units"][2]["type"] = 200005;
  uint32_t ids[8];
  TEST_ASSERT_EQUAL_UINT8(1, missing_fixtures(doc.as<JsonVariantConst>(), ids, 8));
  TEST_ASSERT_EQUAL_UINT32(200005, ids[0]);

  add_fixture(doc, kDimmer3397);
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  const Unit &sw = net.units[net.unit_index(33)];
  TEST_ASSERT_EQUAL_UINT32(200005, sw.type_id);
  TEST_ASSERT_NULL(net.type_of(sw));
  TEST_ASSERT_FALSE(is_light(net, 33, -1));

  add_fixture(doc, kEnOcean);
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  TEST_ASSERT_EQUAL_UINT32(200005, net.type_of(net.units[net.unit_index(33)])->id);
  TEST_ASSERT_EQUAL(LightKind::None, light_kind(*net.type_of(net.units[net.unit_index(33)])));
  TEST_ASSERT_EQUAL_UINT8(0, missing_fixtures(doc.as<JsonVariantConst>(), ids, 8));

  doc["network"]["units"][2]["type"] = "200005";  // a string is not an id
  TEST_ASSERT_EQUAL_UINT8(0, missing_fixtures(doc.as<JsonVariantConst>(), ids, 8));
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  TEST_ASSERT_EQUAL_UINT32(0, net.units[net.unit_index(33)].type_id);
}

static uint64_t bit_of(uint8_t unit) { return uint64_t{1} << net.unit_index(unit); }

// casambi-bt's reading: top-level cells of type 2 are groups, their type-1 cells name units.
void test_groups_keep_only_their_known_units() {
  JsonDocument doc;
  stored(doc);
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  TEST_ASSERT_EQUAL_UINT8(2, net.ngroups);
  TEST_ASSERT_EQUAL_UINT8(0, net.groups_skipped);
  const Group &hall = net.groups[net.group_index(3)];
  TEST_ASSERT_EQUAL_STRING("Hall", hall.name);
  TEST_ASSERT_EQUAL_HEX64(bit_of(12) | bit_of(3), hall.members);  // not 99, unknown, nor 33, nested
  TEST_ASSERT_EQUAL_HEX64(bit_of(33), net.groups[net.group_index(7)].members);
  TEST_ASSERT_EQUAL_INT(-1, net.group_index(4));
}

static JsonObject add_group(JsonDocument &doc, int id) {
  JsonObject g = doc["network"]["grid"]["cells"].add<JsonObject>();
  g["type"] = 2;
  g["groupID"] = id;
  g["name"] = "Group";
  JsonObject member = g["cells"].add<JsonObject>();
  member["type"] = 1;
  member["unit"] = 12;
  return g;
}

void test_groups_that_do_not_fit_are_skipped_not_fatal() {
  JsonDocument doc;
  stored(doc);
  doc["network"]["grid"]["cells"].clear();
  for (int id = 1; id <= kMaxGroups + 1; id++) add_group(doc, id);
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  TEST_ASSERT_EQUAL_UINT8(kMaxGroups, net.ngroups);
  TEST_ASSERT_EQUAL_UINT8(1, net.groups_skipped);
  TEST_ASSERT_EQUAL_INT(-1, net.group_index(kMaxGroups + 1));

  doc["network"]["grid"]["cells"].clear();
  add_group(doc, 0);
  add_group(doc, 256);
  add_group(doc, 5);
  add_group(doc, 5);  // a second entity with the same unique id
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  TEST_ASSERT_EQUAL_UINT8(1, net.ngroups);
  TEST_ASSERT_EQUAL_UINT8(5, net.groups[0].id);
  TEST_ASSERT_EQUAL_UINT8(3, net.groups_skipped);
}

void test_no_grid_means_no_groups() {
  JsonDocument doc;
  stored(doc);
  doc["network"].remove("grid");
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  TEST_ASSERT_EQUAL_UINT8(0, net.ngroups);
  TEST_ASSERT_EQUAL_UINT8(3, net.nunits);
}

void test_refusals() {
  JsonDocument doc;
  stored(doc);
  doc["network"]["protocolVersion"] = 9;
  TEST_ASSERT_NOT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  stored(doc);
  doc["network"]["keyStore"]["keys"].clear();
  TEST_ASSERT_NOT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  stored(doc);
  doc["network"]["keyStore"]["keys"][1]["key"] = "30313x";
  TEST_ASSERT_NOT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  stored(doc);
  doc["fixtures"][0]["controls"][1]["offset"] = 12;  // 12 + 8 bits overruns a 2-byte state
  TEST_ASSERT_NOT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  stored(doc);
  doc["network"]["units"][0]["deviceID"] = 300;
  TEST_ASSERT_NOT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  JsonDocument empty;
  TEST_ASSERT_NOT_NULL(load_network(empty.as<JsonVariantConst>(), net));
}

void test_the_stored_form_round_trips() {
  JsonDocument doc;
  stored(doc);
  std::string text;
  serializeJson(doc, text);
  JsonDocument back;
  TEST_ASSERT_FALSE(deserializeJson(back, text));
  TEST_ASSERT_NULL(load_network(back.as<JsonVariantConst>(), net));
  TEST_ASSERT_EQUAL_UINT8(3, net.nunits);
  TEST_ASSERT_LESS_THAN(1500, text.size());
}

void test_a_document_without_the_current_format_is_stale() {
  JsonDocument doc;
  stored(doc);
  TEST_ASSERT_FALSE(doc_current(doc.as<JsonVariantConst>()));
  doc["format"] = kDocFormat - 1;
  TEST_ASSERT_FALSE(doc_current(doc.as<JsonVariantConst>()));
  doc["format"] = kDocFormat;
  TEST_ASSERT_TRUE(doc_current(doc.as<JsonVariantConst>()));
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));  // the mark does not disturb loading
}

void test_a_deep_branch_the_filter_drops_still_counts() {
  JsonDocument filter, doc;
  network_filter(filter);
  TEST_ASSERT_EQUAL(DeserializationError::TooDeep,
                    deserializeJson(doc, kCloud, DeserializationOption::Filter(filter)).code());
  stored(doc, false);
}

void test_long_names_are_cut_between_characters() {
  JsonDocument doc;
  stored(doc);
  const std::string a45(45, 'a'), a46(46, 'a'), a47(47, 'a');
  doc["network"]["units"][0]["name"] = a47 + "\xC3\xB3n";               // a 2-byte character across the cut
  doc["network"]["units"][1]["name"] = a47 + "\xE2\x82\xAC";           // 3 bytes
  doc["network"]["scenes"][0]["name"] = a45 + "\xF0\x9F\x98\x80" "b";  // 4 bytes
  doc["network"]["scenes"][1]["name"] = a46 + "\xC3\xB3";               // fits exactly
  doc["network"]["grid"]["cells"][1]["name"] = a47 + "\xE2\x82\xAC";
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  TEST_ASSERT_EQUAL_STRING(a47.c_str(), net.units[0].name);
  TEST_ASSERT_EQUAL_STRING(a47.c_str(), net.units[1].name);
  TEST_ASSERT_EQUAL_STRING(a45.c_str(), net.scenes[0].name);
  TEST_ASSERT_EQUAL_STRING((a46 + "\xC3\xB3").c_str(), net.scenes[1].name);
  TEST_ASSERT_EQUAL_STRING(a47.c_str(), net.groups[0].name);
}

// casambi-bt upper-cases the type before matching it.
void test_control_types_match_in_any_case() {
  JsonDocument doc;
  stored(doc);
  doc["fixtures"][0]["controls"][1]["type"] = "Dimmer";
  doc["fixtures"][1]["controls"][0]["type"] = "ONOFF";
  doc["fixtures"][0]["controls"][0]["type"] = "Overheat";
  doc["fixtures"][1]["controls"][1]["type"] = "battery";
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  TEST_ASSERT_EQUAL(ControlType::Dimmer, net.types[0].control[1].type);
  TEST_ASSERT_EQUAL(ControlType::OnOff, net.types[1].control[0].type);
  TEST_ASSERT_EQUAL(ControlType::Overheat, net.types[0].control[0].type);
  TEST_ASSERT_EQUAL(ControlType::Battery, net.types[1].control[1].type);
  doc["fixtures"][1]["controls"][1]["type"] = "revision";
  TEST_ASSERT_NULL(load_network(doc.as<JsonVariantConst>(), net));
  TEST_ASSERT_EQUAL(ControlType::Other, net.types[1].control[1].type);
}

void test_fixture_usable_checks_one_definition() {
  JsonDocument f;
  TEST_ASSERT_FALSE(deserializeJson(f, kTwo));
  TEST_ASSERT_TRUE(fixture_usable(f.as<JsonObjectConst>()));
  f["stateLength"] = 9;  // more state than the model holds
  TEST_ASSERT_FALSE(fixture_usable(f.as<JsonObjectConst>()));
  f["stateLength"] = 1;  // the second dimmer now lies outside the state
  TEST_ASSERT_FALSE(fixture_usable(f.as<JsonObjectConst>()));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_filter_keeps_only_what_is_used);
  RUN_TEST(test_loads_network_units_scenes_and_types);
  RUN_TEST(test_highest_role_key_first_of_equals);
  RUN_TEST(test_fixture_controls);
  RUN_TEST(test_read_only_length_and_offsets_by_order);
  RUN_TEST(test_hidden_and_site_scenes_are_left_out);
  RUN_TEST(test_missing_fixture_types_are_listed_once);
  RUN_TEST(test_fixture_ids_above_16_bits_stay_whole);
  RUN_TEST(test_groups_keep_only_their_known_units);
  RUN_TEST(test_groups_that_do_not_fit_are_skipped_not_fatal);
  RUN_TEST(test_no_grid_means_no_groups);
  RUN_TEST(test_refusals);
  RUN_TEST(test_the_stored_form_round_trips);
  RUN_TEST(test_a_document_without_the_current_format_is_stale);
  RUN_TEST(test_fixture_usable_checks_one_definition);
  RUN_TEST(test_a_deep_branch_the_filter_drops_still_counts);
  RUN_TEST(test_long_names_are_cut_between_characters);
  RUN_TEST(test_control_types_match_in_any_case);
  return UNITY_END();
}

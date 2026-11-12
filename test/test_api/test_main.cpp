// The API's three descriptions of itself agree: the route table GET /api serves, the OpenAPI spec
// GET /openapi.json serves, and the routes src/web.cpp registers.

#include <ArduinoJson.h>
#include <unity.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "api_routes.h"
#include "openapi.h"

using namespace casambi::web;

void setUp() {}
void tearDown() {}

static JsonDocument spec() {
  JsonDocument doc;
  const DeserializationError err = deserializeJson(doc, OPENAPI_JSON, DeserializationOption::NestingLimit(32));
  TEST_ASSERT_EQUAL_STRING("Ok", err.c_str());
  return doc;
}

static std::string lower(const char *s) {
  std::string out(s);
  for (char &c : out) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  return out;
}

static bool in_table(const char *method, const char *path) {
  for (const ApiRoute &r : kApiRoutes) {
    if (lower(r.method) == method && strcmp(r.path, path) == 0) return true;
  }
  return false;
}

void test_the_spec_is_openapi_3() {
  JsonDocument doc = spec();
  TEST_ASSERT_EQUAL_STRING("3.0.3", doc["openapi"]);
  TEST_ASSERT_TRUE(doc["info"]["title"].is<const char *>());
}

// The page is for people; every other route is in the spec, and the spec has nothing else.
void test_the_spec_and_the_table_name_the_same_routes() {
  JsonDocument doc = spec();
  for (const ApiRoute &r : kApiRoutes) {
    if (strcmp(r.path, "/") == 0) continue;
    TEST_ASSERT_TRUE_MESSAGE(doc["paths"][r.path][lower(r.method)].is<JsonObject>(), r.path);
  }
  for (JsonPair p : doc["paths"].as<JsonObject>()) {
    for (JsonPair m : p.value().as<JsonObject>()) {
      TEST_ASSERT_TRUE_MESSAGE(in_table(m.key().c_str(), p.key().c_str()), p.key().c_str());
    }
  }
}

static void refs_resolve(JsonVariantConst v, JsonDocument &doc) {
  if (v.is<JsonObjectConst>()) {
    for (JsonPairConst p : v.as<JsonObjectConst>()) {
      if (strcmp(p.key().c_str(), "$ref") == 0) {
        std::string ref = p.value().as<const char *>();
        TEST_ASSERT_EQUAL_STRING_LEN("#/components/", ref.c_str(), 13);
        const size_t slash = ref.find('/', 13);
        const std::string kind = ref.substr(13, slash - 13), name = ref.substr(slash + 1);
        TEST_ASSERT_TRUE_MESSAGE(doc["components"][kind][name].is<JsonObject>(), ref.c_str());
      } else {
        refs_resolve(p.value(), doc);
      }
    }
  } else if (v.is<JsonArrayConst>()) {
    for (JsonVariantConst e : v.as<JsonArrayConst>()) refs_resolve(e, doc);
  }
}

void test_every_reference_resolves() {
  JsonDocument doc = spec();
  refs_resolve(doc.as<JsonVariantConst>(), doc);
}

// Every endpoint has a response, and every action documents a reply body.
void test_every_operation_has_a_summary_and_responses() {
  JsonDocument doc = spec();
  for (JsonPair p : doc["paths"].as<JsonObject>()) {
    for (JsonPair m : p.value().as<JsonObject>()) {
      TEST_ASSERT_TRUE_MESSAGE(m.value()["summary"].is<const char *>(), p.key().c_str());
      TEST_ASSERT_TRUE_MESSAGE(m.value()["responses"].as<JsonObject>().size() > 0, p.key().c_str());
    }
  }
}

// src/web.cpp registers each route with route("<path>", HTTP_<METHOD>, ...): each one is in the
// table, and the table has nothing web.cpp does not register.
void test_web_cpp_registers_exactly_the_table() {
  FILE *f = fopen("src/web.cpp", "r");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, "run from the project directory");
  std::string text;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
  fclose(f);
  unsigned found = 0;
  for (size_t at = text.find("route(\""); at != std::string::npos; at = text.find("route(\"", at + 1)) {
    const size_t start = at + 7, end = text.find('"', start);
    const std::string path = text.substr(start, end - start);
    const size_t m = text.find("HTTP_", end);
    const std::string method = lower(text.substr(m + 5, text.find_first_of(",)", m) - m - 5).c_str());
    TEST_ASSERT_TRUE_MESSAGE(in_table(method.c_str(), path.c_str()), path.c_str());
    found++;
  }
  TEST_ASSERT_EQUAL_UINT(kApiRouteCount, found);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_the_spec_is_openapi_3);
  RUN_TEST(test_the_spec_and_the_table_name_the_same_routes);
  RUN_TEST(test_every_reference_resolves);
  RUN_TEST(test_every_operation_has_a_summary_and_responses);
  RUN_TEST(test_web_cpp_registers_exactly_the_table);
  return UNITY_END();
}

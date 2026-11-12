#include <unity.h>

#include <ArduinoJson.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "body_reader.h"

using namespace casambi;

void setUp() {}
void tearDown() {}

// One script entry per read: the bytes of a record, or "" for a read that finds none decrypted
// yet, which is what NetworkClientSecure answers between TLS records. Closed once it runs out.
struct Socket {
  std::vector<std::string> script;
  size_t at = 0;

  int read(uint8_t *buf, size_t n) {
    if (at == script.size()) return -1;
    std::string &s = script[at];
    if (s.empty()) {
      at++;
      return -1;
    }
    const size_t k = std::min(n, s.size());
    memcpy(buf, s.data(), k);
    s.erase(0, k);
    if (s.empty()) at++;
    return static_cast<int>(k);
  }
  bool connected() const { return at < script.size(); }
};

static std::string numbers(int n) {
  std::string s;
  for (int i = 0; i < n; i++) s += (i ? "," : "") + std::to_string(i);
  return s;
}

void test_gaps_between_records_are_waited_out() {
  Socket sock{{"{\"units\":[", "", "", numbers(300), "", "]", "", "", "", ",\"name\":\"x\"}"}};
  int waits = 0;
  BodyReader body(sock, [&] { waits++; }, 15000);
  JsonDocument doc;
  TEST_ASSERT_EQUAL(DeserializationError::Ok, deserializeJson(doc, body).code());
  TEST_ASSERT_EQUAL(300, doc["units"].size());
  TEST_ASSERT_EQUAL(299, doc["units"][299].as<int>());
  TEST_ASSERT_EQUAL_STRING("x", doc["name"]);
  TEST_ASSERT_EQUAL(6, waits);
}

void test_a_gap_longer_than_the_patience_ends_the_body() {
  Socket sock{{"{\"a\":", "", "", "", "", "", "1}"}};
  int waits = 0;
  BodyReader body(sock, [&] { waits++; }, 3);
  JsonDocument doc;
  TEST_ASSERT_EQUAL(DeserializationError::IncompleteInput, deserializeJson(doc, body).code());
  TEST_ASSERT_EQUAL(3, waits);
}

void test_a_closed_connection_ends_the_body_at_once() {
  Socket sock{{"{\"a\":"}};
  int waits = 0;
  BodyReader body(sock, [&] { waits++; }, 15000);
  JsonDocument doc;
  TEST_ASSERT_EQUAL(DeserializationError::IncompleteInput, deserializeJson(doc, body).code());
  TEST_ASSERT_EQUAL(0, waits);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_gaps_between_records_are_waited_out);
  RUN_TEST(test_a_gap_longer_than_the_patience_ends_the_body);
  RUN_TEST(test_a_closed_connection_ends_the_body_at_once);
  return UNITY_END();
}

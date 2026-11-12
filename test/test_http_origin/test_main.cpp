#include <unity.h>

#include "http_origin.h"

using namespace http;

void setUp() {}
void tearDown() {}

static const char *HOSTNAME = "casambi-controller";
static const char *IP = "192.0.2.10";

void the_names_this_device_answers_to_are_accepted() {
  TEST_ASSERT_TRUE(hostIsOurs("casambi-controller", HOSTNAME, IP));
  TEST_ASSERT_TRUE(hostIsOurs("casambi-controller.local", HOSTNAME, IP));
  TEST_ASSERT_TRUE(hostIsOurs("192.0.2.10", HOSTNAME, IP));
}

// Phones that cannot resolve .local reach the board by the name the router's DNS gives it.
void a_router_name_in_a_zone_no_one_can_register_is_accepted() {
  TEST_ASSERT_TRUE(hostIsOurs("casambi-controller.lan", HOSTNAME, IP));
  TEST_ASSERT_TRUE(hostIsOurs("casambi-controller.home", HOSTNAME, IP));
  TEST_ASSERT_TRUE(hostIsOurs("casambi-controller.home.arpa", HOSTNAME, IP));
  TEST_ASSERT_TRUE(hostIsOurs("casambi-controller.internal", HOSTNAME, IP));
  TEST_ASSERT_TRUE(hostIsOurs("casambi-controller.localdomain:80", HOSTNAME, IP));
}

void a_fully_qualified_name_may_end_in_a_dot() {
  TEST_ASSERT_TRUE(hostIsOurs("casambi-controller.local.", HOSTNAME, IP));
  TEST_ASSERT_TRUE(hostIsOurs("192.0.2.10.", HOSTNAME, IP));
  TEST_ASSERT_TRUE(hostIsOurs("casambi-controller.lan.:80", HOSTNAME, IP));
  TEST_ASSERT_FALSE(hostIsOurs("casambi-controller.local..", HOSTNAME, IP));
  TEST_ASSERT_FALSE(hostIsOurs(".", HOSTNAME, IP));
}

void a_port_is_not_part_of_the_name() {
  TEST_ASSERT_TRUE(hostIsOurs("192.0.2.10:80", HOSTNAME, IP));
  TEST_ASSERT_TRUE(hostIsOurs("casambi-controller.local:80", HOSTNAME, IP));
}

// Hostnames are case-insensitive, and a browser is free to send any casing.
void casing_does_not_matter() {
  TEST_ASSERT_TRUE(hostIsOurs("Casambi-Controller.LOCAL", HOSTNAME, IP));
  TEST_ASSERT_TRUE(hostIsOurs("CASAMBI-CONTROLLER", HOSTNAME, IP));
}

// The rebinding case: the attacker's name resolves to this device's address.
void a_name_this_device_does_not_answer_to_is_refused() {
  TEST_ASSERT_FALSE(hostIsOurs("attacker.example", HOSTNAME, IP));
  TEST_ASSERT_FALSE(hostIsOurs("casambi-controller.attacker.example", HOSTNAME, IP));
  TEST_ASSERT_FALSE(hostIsOurs("casambi-controller.box", HOSTNAME, IP));  // a public TLD
  TEST_ASSERT_FALSE(hostIsOurs("casambi-controller.lan.attacker.example", HOSTNAME, IP));
  TEST_ASSERT_FALSE(hostIsOurs("casambi-controller.arpa", HOSTNAME, IP));
  TEST_ASSERT_FALSE(hostIsOurs("xcasambi-controller.lan", HOSTNAME, IP));
  TEST_ASSERT_FALSE(hostIsOurs("casambi-controllerlan", HOSTNAME, IP));
  TEST_ASSERT_FALSE(hostIsOurs(".lan", "", IP));
  TEST_ASSERT_FALSE(hostIsOurs("", HOSTNAME, IP));
  TEST_ASSERT_FALSE(hostIsOurs(nullptr, HOSTNAME, IP));
}

void an_origin_authority_must_be_the_host() {
  TEST_ASSERT_TRUE(originMatchesHost("http://casambi-controller.local", "casambi-controller.local"));
  TEST_ASSERT_TRUE(originMatchesHost("https://192.0.2.10:80", "192.0.2.10:80"));
  TEST_ASSERT_FALSE(originMatchesHost("http://attacker.example", "casambi-controller.local"));
}

// No "//" at all: treated as a bare authority rather than silently accepted.
void an_origin_without_a_scheme_is_compared_whole() {
  TEST_ASSERT_TRUE(originMatchesHost("casambi-controller.local", "casambi-controller.local"));
  TEST_ASSERT_FALSE(originMatchesHost("attacker.example", "casambi-controller.local"));
  TEST_ASSERT_FALSE(originMatchesHost("null", "casambi-controller.local"));  // sandboxed frames send it
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(the_names_this_device_answers_to_are_accepted);
  RUN_TEST(a_router_name_in_a_zone_no_one_can_register_is_accepted);
  RUN_TEST(a_fully_qualified_name_may_end_in_a_dot);
  RUN_TEST(a_port_is_not_part_of_the_name);
  RUN_TEST(casing_does_not_matter);
  RUN_TEST(a_name_this_device_does_not_answer_to_is_refused);
  RUN_TEST(an_origin_authority_must_be_the_host);
  RUN_TEST(an_origin_without_a_scheme_is_compared_whole);
  return UNITY_END();
}

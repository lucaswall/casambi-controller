#include "cloud.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>

#include <cstdio>
#include <cstring>
#include <memory>

#include "log.h"
#include "network_doc.h"

namespace casambi::cloud {
namespace {

constexpr const char *kApi = "https://api.casambi.com";
constexpr const char *kDeviceName = "casambi-controller";
constexpr uint32_t kTimeoutMs = 15000;

// api.casambi.com chains to DigiCert Global Root G2 (through GeoTrust TLS RSA CA G1), valid to
// 2038. If Casambi moves to another CA the fetch fails, logs it, and the stored network keeps
// working; this certificate is then what needs replacing.
constexpr const char kRootCa[] = R"(-----BEGIN CERTIFICATE-----
MIIDjjCCAnagAwIBAgIQAzrx5qcRqaC7KGSxHQn65TANBgkqhkiG9w0BAQsFADBh
MQswCQYDVQQGEwJVUzEVMBMGA1UEChMMRGlnaUNlcnQgSW5jMRkwFwYDVQQLExB3
d3cuZGlnaWNlcnQuY29tMSAwHgYDVQQDExdEaWdpQ2VydCBHbG9iYWwgUm9vdCBH
MjAeFw0xMzA4MDExMjAwMDBaFw0zODAxMTUxMjAwMDBaMGExCzAJBgNVBAYTAlVT
MRUwEwYDVQQKEwxEaWdpQ2VydCBJbmMxGTAXBgNVBAsTEHd3dy5kaWdpY2VydC5j
b20xIDAeBgNVBAMTF0RpZ2lDZXJ0IEdsb2JhbCBSb290IEcyMIIBIjANBgkqhkiG
9w0BAQEFAAOCAQ8AMIIBCgKCAQEAuzfNNNx7a8myaJCtSnX/RrohCgiN9RlUyfuI
2/Ou8jqJkTx65qsGGmvPrC3oXgkkRLpimn7Wo6h+4FR1IAWsULecYxpsMNzaHxmx
1x7e/dfgy5SDN67sH0NO3Xss0r0upS/kqbitOtSZpLYl6ZtrAGCSYP9PIUkY92eQ
q2EGnI/yuum06ZIya7XzV+hdG82MHauVBJVJ8zUtluNJbd134/tJS7SsVQepj5Wz
tCO7TG1F8PapspUwtP1MVYwnSlcUfIKdzXOS0xZKBgyMUNGPHgm+F6HmIcr9g+UQ
vIOlCsRnKPZzFBQ9RnbDhxSJITRNrw9FDKZJobq7nMWxM4MphQIDAQABo0IwQDAP
BgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIBhjAdBgNVHQ4EFgQUTiJUIBiV
5uNu5g/6+rkS7QYXjzkwDQYJKoZIhvcNAQELBQADggEBAGBnKJRvDkhj6zHd6mcY
1Yl9PMWLSn/pvtsrF9+wX3N3KjITOYFnQoQj8kVnNeyIv/iPsGEMNKSuIEyExtv4
NeF22d+mQrvHRAiGfzZ0JFrabA0UWTW98kndth/Jsw1HKj2ZL7tcu7XUIOGZX1NG
Fdtom/DzMNU+MeKNhJ7jitralj41E6Vf8PlwUHBHQRFXGU7Aj64GxJUTFy8bJZ91
8rGOmaFvE7FBcf6IKshPECBV1/MUReXgRPTqh5Uykw7+U0b6LJ3/iyK5S9kJRaTe
pLiaWN0bfVKfjllDiIGknibVb63dDcY3fe0Dkhvld1927jyNxF1WW6LZZm6zNTfl
MrY=
-----END CERTIFICATE-----
)";

// One request, its JSON answer streamed through `filter` into `out`. HTTP/1.0 so the body is
// never chunked: the parser reads the socket directly and never holds the whole ~45 KB answer.
int request(NetworkClientSecure &tls, const char *method, const char *url, const char *body, const char *session,
            const JsonDocument *filter, JsonDocument &out) {
  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(kTimeoutMs);
  http.setConnectTimeout(kTimeoutMs);
  if (!http.begin(tls, url)) return -1;
  http.setUserAgent(kDeviceName);
  if (body) http.addHeader("Content-Type", "application/json");
  if (session) http.addHeader("X-Casambi-Session", session);
  const int code = body ? http.sendRequest(method, reinterpret_cast<uint8_t *>(const_cast<char *>(body)), strlen(body))
                        : http.sendRequest(method);
  if (code == HTTP_CODE_OK) {
    const DeserializationError err = filter
        ? deserializeJson(out, http.getStream(), DeserializationOption::Filter(*filter))
        : deserializeJson(out, http.getStream());
    if (err) {
      http.end();
      return -2;
    }
  }
  http.end();
  return code;
}

void say(char *why, size_t len, const char *fmt, int code) { snprintf(why, len, fmt, code); }

}  // namespace

Result fetch(const char *address, const char *password, uint32_t revision, JsonDocument &doc, char *why,
             size_t why_len) {
  char uuid[13] = "";
  size_t n = 0;
  for (const char *p = address; *p && n < 12; p++) {
    if (*p == ':') continue;
    uuid[n++] = static_cast<char>(*p >= 'A' && *p <= 'F' ? *p - 'A' + 'a' : *p);
  }
  uuid[n] = '\0';
  if (n != 12) {
    snprintf(why, why_len, "the configured network address is not 6 bytes");
    return Result::Failed;
  }

  NetworkClientSecure tls;
  tls.setCACert(kRootCa);
  char url[160];

  JsonDocument idDoc;
  snprintf(url, sizeof url, "%s/network/uuid/%s", kApi, uuid);
  int code = request(tls, "GET", url, nullptr, nullptr, nullptr, idDoc);
  if (code != HTTP_CODE_OK) {
    say(why, why_len, code == 404 ? "the cloud knows no network at this address (%d)" : "network lookup failed (%d)", code);
    return Result::Failed;
  }
  char id[kNetworkIdLen];
  snprintf(id, sizeof id, "%s", idDoc["id"] | "");
  if (!id[0]) {
    snprintf(why, why_len, "network lookup answered without an id");
    return Result::Failed;
  }

  JsonDocument login;
  login["password"] = password;
  login["deviceName"] = kDeviceName;
  char body[192];
  serializeJson(login, body, sizeof body);
  JsonDocument sessionDoc;
  snprintf(url, sizeof url, "%s/network/%s/session", kApi, id);
  code = request(tls, "POST", url, body, nullptr, nullptr, sessionDoc);
  if (code != HTTP_CODE_OK) {
    say(why, why_len, code == 401 || code == 403 ? "the cloud refused the network password (%d)" : "login failed (%d)", code);
    return Result::Failed;
  }
  char session[128];
  snprintf(session, sizeof session, "%s", sessionDoc["session"] | "");

  JsonDocument update;
  update["formatVersion"] = 1;
  update["deviceName"] = kDeviceName;
  update["revision"] = revision;
  serializeJson(update, body, sizeof body);
  JsonDocument filter;
  network_filter(filter);
  doc.clear();
  snprintf(url, sizeof url, "%s/network/%s/", kApi, id);
  code = request(tls, "PUT", url, body, session, &filter, doc);
  if (code != HTTP_CODE_OK) {
    say(why, why_len, code == 410 ? "the cloud says the network is gone (%d)" : "network download failed (%d)", code);
    return Result::Failed;
  }
  if (strcmp(doc["status"] | "", "UPTODATE") == 0) return Result::Unchanged;
  doc.remove("status");

  uint16_t types[kMaxTypes];
  const uint8_t ntypes = missing_fixtures(doc.as<JsonVariantConst>(), types, kMaxTypes);
  JsonDocument fixtureFilter;
  fixture_filter(fixtureFilter);
  for (uint8_t i = 0; i < ntypes; i++) {
    JsonDocument fixture;
    snprintf(url, sizeof url, "%s/fixture/%u", kApi, types[i]);
    code = request(tls, "GET", url, nullptr, nullptr, &fixtureFilter, fixture);
    if (code != HTTP_CODE_OK) {
      // A unit whose type cannot be fetched is listed without a light; the rest still work.
      logerror("cloud", "fixture %u: HTTP %d, that type's units get no light", types[i], code);
      continue;
    }
    if (!fixture_usable(fixture.as<JsonObjectConst>())) {
      logerror("cloud", "fixture %u is beyond what this firmware models; its units get no light", types[i]);
      continue;
    }
    doc["fixtures"].add(fixture);
  }

  // ~11 KB: on the heap, not the loop task's 8 KB stack.
  std::unique_ptr<Network> check(new Network);
  if (const char *bad = load_network(doc.as<JsonVariantConst>(), *check)) {
    snprintf(why, why_len, "the downloaded network is unusable: %s", bad);
    return Result::Failed;
  }
  return Result::Updated;
}

}  // namespace casambi::cloud

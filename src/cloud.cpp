#include "cloud.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

#include "body_reader.h"
#include "log.h"
#include "network_doc.h"
#include "timing.h"

namespace casambi::cloud {
namespace {

constexpr const char *kApi = "https://api.casambi.com";
constexpr const char *kDeviceName = "casambi-controller";
constexpr uint32_t kTimeoutMs = 15000;
// The whole fetch, three requests and one per missing fixture type. Its last request can still
// run two steps past it, ending well inside the loop watchdog's 180 s (kLoopStuckMs, mesh.cpp).
constexpr uint32_t kFetchMs = 90000;

// api.casambi.com chains to DigiCert Global Root G2 through GeoTrust TLS RSA CA G1, which expires
// in 2027-11, and Mozilla stops trusting G2 for websites in 2029-04. DigiCert Global Root G3 and
// TLS RSA4096 Root G5 are DigiCert's other current roots, so a move to either keeps working. All
// three are from Mozilla's bundle, checked against DigiCert's published SHA-256 fingerprints. A
// move to another CA fails every fetch with a certificate error; the stored network keeps working.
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
-----BEGIN CERTIFICATE-----
MIICPzCCAcWgAwIBAgIQBVVWvPJepDU1w6QP1atFcjAKBggqhkjOPQQDAzBhMQsw
CQYDVQQGEwJVUzEVMBMGA1UEChMMRGlnaUNlcnQgSW5jMRkwFwYDVQQLExB3d3cu
ZGlnaWNlcnQuY29tMSAwHgYDVQQDExdEaWdpQ2VydCBHbG9iYWwgUm9vdCBHMzAe
Fw0xMzA4MDExMjAwMDBaFw0zODAxMTUxMjAwMDBaMGExCzAJBgNVBAYTAlVTMRUw
EwYDVQQKEwxEaWdpQ2VydCBJbmMxGTAXBgNVBAsTEHd3dy5kaWdpY2VydC5jb20x
IDAeBgNVBAMTF0RpZ2lDZXJ0IEdsb2JhbCBSb290IEczMHYwEAYHKoZIzj0CAQYF
K4EEACIDYgAE3afZu4q4C/sLfyHS8L6+c/MzXRq8NOrexpu80JX28MzQC7phW1FG
fp4tn+6OYwwX7Adw9c+ELkCDnOg/QW07rdOkFFk2eJ0DQ+4QE2xy3q6Ip6FrtUPO
Z9wj/wMco+I+o0IwQDAPBgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIBhjAd
BgNVHQ4EFgQUs9tIpPmhxdiuNkHMEWNpYim8S8YwCgYIKoZIzj0EAwMDaAAwZQIx
AK288mw/EkrRLTnDCgmXc/SINoyIJ7vmiI1Qhadj+Z4y3maTD/HMsQmP3Wyr+mt/
oAIwOWZbwmSNuJ5Q3KjVSaLtx9zRSX8XAbjIho9OjIgrqJqpisXRAL34VOKa5Vt8
sycX
-----END CERTIFICATE-----
-----BEGIN CERTIFICATE-----
MIIFZjCCA06gAwIBAgIQCPm0eKj6ftpqMzeJ3nzPijANBgkqhkiG9w0BAQwFADBN
MQswCQYDVQQGEwJVUzEXMBUGA1UEChMORGlnaUNlcnQsIEluYy4xJTAjBgNVBAMT
HERpZ2lDZXJ0IFRMUyBSU0E0MDk2IFJvb3QgRzUwHhcNMjEwMTE1MDAwMDAwWhcN
NDYwMTE0MjM1OTU5WjBNMQswCQYDVQQGEwJVUzEXMBUGA1UEChMORGlnaUNlcnQs
IEluYy4xJTAjBgNVBAMTHERpZ2lDZXJ0IFRMUyBSU0E0MDk2IFJvb3QgRzUwggIi
MA0GCSqGSIb3DQEBAQUAA4ICDwAwggIKAoICAQCz0PTJeRGd/fxmgefM1eS87IE+
ajWOLrfn3q/5B03PMJ3qCQuZvWxX2hhKuHisOjmopkisLnLlvevxGs3npAOpPxG0
2C+JFvuUAT27L/gTBaF4HI4o4EXgg/RZG5Wzrn4DReW+wkL+7vI8toUTmDKdFqgp
wgscONyfMXdcvyej/Cestyu9dJsXLfKB2l2w4SMXPohKEiPQ6s+d3gMXsUJKoBZM
pG2T6T867jp8nVid9E6P/DsjyG244gXazOvswzH016cpVIDPRFtMbzCe88zdH5RD
nU1/cHAN1DrRN/BsnZvAFJNY781BOHW8EwOVfH/jXOnVDdXifBBiqmvwPXbzP6Po
sMH976pXTayGpxi0KcEsDr9kvimM2AItzVwv8n/vFfQMFawKsPHTDU9qTXeXAaDx
Zre3zu/O7Oyldcqs4+Fj97ihBMi8ez9dLRYiVu1ISf6nL3kwJZu6ay0/nTvEF+cd
Lvvyz6b84xQslpghjLSR6Rlgg/IwKwZzUNWYOwbpx4oMYIwo+FKbbuH2TbsGJJvX
KyY//SovcfXWJL5/MZ4PbeiPT02jP/816t9JXkGPhvnxd3lLG7SjXi/7RgLQZhNe
XoVPzthwiHvOAbWWl9fNff2C+MIkwcoBOU+NosEUQB+cZtUMCUbW8tDRSHZWOkPL
tgoRObqME2wGtZ7P6wIDAQABo0IwQDAdBgNVHQ4EFgQUUTMc7TZArxfTJc1paPKv
TiM+s0EwDgYDVR0PAQH/BAQDAgGGMA8GA1UdEwEB/wQFMAMBAf8wDQYJKoZIhvcN
AQEMBQADggIBAGCmr1tfV9qJ20tQqcQjNSH/0GEwhJG3PxDPJY7Jv0Y02cEhJhxw
GXIeo8mH/qlDZJY6yFMECrZBu8RHANmfGBg7sg7zNOok992vIGCukihfNudd5N7H
PNtQOa27PShNlnx2xlv0wdsUpasZYgcYQF+Xkdycx6u1UQ3maVNVzDl92sURVXLF
O4uJ+DQtpBflF+aZfTCIITfNMBc9uPK8qHWgQ9w+iUuQrm0D4ByjoJYJu32jtyoQ
REtGBzRj7TG5BO6jm5qu5jF49OokYTurWGT/u4cnYiWB39yhL/btp/96j1EuMPik
AdKFOV8BmZZvWltwGUb+hmA+rYAQCd05JS9Yf7vSdPD3Rh9GOUrYU9DzLjtxpdRv
/PNn5AeP3SYZ4Y1b+qOTEZvpyDrDVWiakuFSdjjo4bq9+0/V77PnSIMx8IIh47a+
p6tv75/fTM8BuGJqIz3nCU2AG3swpMPdB380vqQmsvZB6Akd4yCYqjdP//fx4ilw
MUc/dNAUFvohigLVigmUdy7yWSiLfFCSCmZ4OIN1xLVaqBHG5cGdZlXPU8Sv13WF
qUITVuwhd4GTWgzqltlJyqEI8pc7bZsEGCREjnwB8twl2F6GmrE52/WRMmrRpnCK
ovfepEWFJqgejF0pW8hL2JpqA15w8oVPbEtoL8pU9ozaMv7Da4M/OMZ+
-----END CERTIFICATE-----
)";

// The firmware's own failures, outside HTTPClient's codes (-1 to -11).
constexpr int kErrBadUrl = -100;
constexpr int kErrUnreadable = -101;
constexpr int kErrTooLong = -102;

// One request, its JSON answer streamed through `filter` into `out`. HTTP/1.0 so the body is
// never chunked: the parser reads the socket directly and never holds the whole ~45 KB answer.
// Each step waits kTimeoutMs at most, and no longer than the fetch that began at `started` has left.
int request(NetworkClientSecure &tls, uint32_t started, const char *method, const char *url, const char *body,
            const char *session, const JsonDocument *filter, JsonDocument &out) {
  const uint32_t spent = millis() - started;
  if (spent >= kFetchMs) return kErrTooLong;
  const uint32_t timeout = kFetchMs - spent < kTimeoutMs ? kFetchMs - spent : kTimeoutMs;
  tls.setHandshakeTimeout(timeout < 1000 ? 1 : timeout / 1000);  // seconds; HTTPClient's do not cover it
  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(timeout);
  http.setConnectTimeout(timeout);
  if (!http.begin(tls, url)) return kErrBadUrl;
  http.setUserAgent(kDeviceName);
  if (body) http.addHeader("Content-Type", "application/json");
  if (session) http.addHeader("X-Casambi-Session", session);
  const int code = body ? http.sendRequest(method, reinterpret_cast<uint8_t *>(const_cast<char *>(body)), strlen(body))
                        : http.sendRequest(method);
  if (code == HTTP_CODE_OK) {
    BodyReader reader(http.getStream(), [started] {
      delay(1);
      return !elapsed(millis(), started, kFetchMs);
    }, timeout);
    const auto nesting = DeserializationOption::NestingLimit(kCloudNesting);
    const DeserializationError err = filter
        ? deserializeJson(out, reader, DeserializationOption::Filter(*filter), nesting)
        : deserializeJson(out, reader, nesting);
    if (err) {
      http.end();
      if (elapsed(millis(), started, kFetchMs)) return kErrTooLong;
      logerror("cloud", "%s answer unreadable: %s", method, err.c_str());
      return kErrUnreadable;
    }
  }
  http.end();
  return code;
}

// HTTPClient reports DNS, TCP, TLS and certificate failures alike as -1; the TLS client keeps
// mbedTLS's reason. A reason of -1 is the core's own (TCP failure, handshake timeout): no text.
void say(NetworkClientSecure &tls, char *why, size_t len, const char *what, int code) {
  if (code == kErrTooLong) {
    snprintf(why, len, "%s: the whole fetch took over %u s", what, (unsigned)(kFetchMs / 1000));
    return;
  }
  char tls_error[80] = "";
  if (code != HTTPC_ERROR_CONNECTION_REFUSED || tls.lastError(tls_error, sizeof tls_error) >= -1) tls_error[0] = '\0';
  snprintf(why, len, "%s (%d)%s%s", what, code, tls_error[0] ? ": " : "", tls_error);
}

}  // namespace

Result fetch(const char *address, const char *password, uint32_t revision, const char *held_id, JsonDocument &doc,
             char *why, size_t why_len) {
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

  const uint32_t started = millis();
  NetworkClientSecure tls;
  tls.setCACert(kRootCa);
  char url[160];

  JsonDocument idDoc;
  snprintf(url, sizeof url, "%s/network/uuid/%s", kApi, uuid);
  int code = request(tls, started, "GET", url, nullptr, nullptr, nullptr, idDoc);
  if (code != HTTP_CODE_OK) {
    say(tls, why, why_len, code == 404 ? "the cloud knows no network at this address" : "network lookup failed", code);
    return Result::Failed;
  }
  char id[kNetworkIdLen];
  snprintf(id, sizeof id, "%s", idDoc["id"] | "");
  if (!id[0]) {
    snprintf(why, why_len, "network lookup answered without an id");
    return Result::Failed;
  }
  // The address now names another network: its revision can match the one held and answer UPTODATE.
  if (revision != 0 && strcmp(held_id, id) != 0) {
    logerror("cloud", "the stored network is not the one at this address; downloading it whole");
    revision = 0;
  }

  JsonDocument login;
  login["password"] = password;
  login["deviceName"] = kDeviceName;
  char body[192];
  serializeJson(login, body, sizeof body);
  JsonDocument sessionDoc;
  snprintf(url, sizeof url, "%s/network/%s/session", kApi, id);
  code = request(tls, started, "POST", url, body, nullptr, nullptr, sessionDoc);
  if (code != HTTP_CODE_OK) {
    say(tls, why, why_len, code == 401 || code == 403 ? "the cloud refused the network password" : "login failed", code);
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
  code = request(tls, started, "PUT", url, body, session, &filter, doc);
  if (code != HTTP_CODE_OK) {
    say(tls, why, why_len, code == 410 ? "the cloud says the network is gone" : "network download failed", code);
    return Result::Failed;
  }
  if (strcmp(doc["status"] | "", "UPTODATE") == 0) return Result::Unchanged;
  // casambi-bt goes by the status alone. Here a full answer at the revision held would mean a
  // reboot to load it, and the same answer again after that reboot: a loop.
  if (revision != 0 && (doc["network"]["revision"] | 0u) == revision) return Result::Unchanged;
  doc.remove("status");

  uint32_t types[kMaxTypes];
  const uint8_t ntypes = missing_fixtures(doc.as<JsonVariantConst>(), types, kMaxTypes);
  JsonDocument fixtureFilter;
  fixture_filter(fixtureFilter);
  for (uint8_t i = 0; i < ntypes; i++) {
    const unsigned long type = types[i];
    JsonDocument fixture;
    snprintf(url, sizeof url, "%s/fixture/%lu", kApi, type);
    code = request(tls, started, "GET", url, nullptr, nullptr, &fixtureFilter, fixture);
    // A type the cloud does not have is final: its units are listed without a light. Anything else
    // fails the fetch, or the gap would be stored and every later check would answer UPTODATE.
    if (code == HTTP_CODE_NOT_FOUND) {
      logerror("cloud", "fixture %lu: the cloud has no such type; its units get no light", type);
      continue;
    }
    if (code != HTTP_CODE_OK) {
      char what[48];
      snprintf(what, sizeof what, "fixture %lu could not be fetched", type);
      say(tls, why, why_len, what, code);
      return Result::Failed;
    }
    if (!fixture_usable(fixture.as<JsonObjectConst>())) {
      logerror("cloud", "fixture %lu is beyond what this firmware models; its units get no light", type);
      continue;
    }
    doc["fixtures"].add(fixture);
  }

  // ~11 KB: on the heap, not the loop task's 8 KB stack, and without throwing on a fragmented one.
  std::unique_ptr<Network> check(new (std::nothrow) Network);
  if (!check) {
    snprintf(why, why_len, "no memory to check the network");
    return Result::Failed;
  }
  if (const char *bad = load_network(doc.as<JsonVariantConst>(), *check)) {
    snprintf(why, why_len, "the downloaded network is unusable: %s", bad);
    return Result::Failed;
  }
  // Stored as the id compared above, whatever form the answer gives its own.
  doc["network"]["id"] = id;
  return Result::Updated;
}

}  // namespace casambi::cloud

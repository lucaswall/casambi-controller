#include "cloud.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <LittleFS.h>
#include <NetworkClientSecure.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

#include <StreamString.h>

#include "log.h"
#include "network_doc.h"
#include "timing.h"

namespace casambi::cloud {
namespace {

constexpr const char *kApi = "https://api.casambi.com";
constexpr const char *kDeviceName = "casambi-controller";
// On the board's WiFi a handshake took 7 s and others ran past 15 s; from a wired host, 0.7 s.
constexpr uint32_t kTimeoutMs = 20000;
// The whole fetch, three requests and one per missing fixture type. Its last request can still
// run two steps past it, ending inside the loop watchdog's 180 s (kLoopStuckMs, mesh.cpp).
constexpr uint32_t kFetchMs = 120000;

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
constexpr int kErrSpool = -103;

// The network answer goes to flash as it arrives and is parsed once the TLS session has closed:
// the session's buffers (two 16 KB records and the handshake) and the parsed document (~20 KB) do
// not fit beside WiFi in this board's heap together. On the first hardware run they were tried
// together, the heap fell to 2 KB, and every later fetch, and then the web server, starved.
constexpr const char *kSpool = "/cloud.tmp";
constexpr size_t kSpoolMax = 96 * 1024;

uint32_t g_started = 0;  // the fetch's start

// One request on the fetch's one HTTPClient, which keeps its TLS connection open from one request
// to the next (HTTP/1.1 keep-alive): on the board's lossy WiFi each handshake took 7 s or ran out
// its time, and each one fragments the heap. The body goes to `sink` when the answer is 200,
// chunked or not. Each step waits kTimeoutMs at most, and no longer than the fetch has left.
// `what` names it in the log, with the heap it started with.
int request(HTTPClient &http, NetworkClientSecure &tls, const char *what, const char *method, const char *url,
            const char *body, const char *session, Stream &sink) {
  const uint32_t spent = millis() - g_started;
  if (spent >= kFetchMs) return kErrTooLong;
  const uint32_t timeout = kFetchMs - spent < kTimeoutMs ? kFetchMs - spent : kTimeoutMs;
  const uint32_t heap = ESP.getFreeHeap(), block = ESP.getMaxAllocHeap(), at = millis();
  const bool reused = tls.connected();
  tls.setHandshakeTimeout(timeout < 1000 ? 1 : timeout / 1000);  // seconds; HTTPClient's do not cover it
  http.setTimeout(timeout);
  http.setConnectTimeout(timeout);
  if (!http.begin(tls, url)) return kErrBadUrl;
  http.setUserAgent(kDeviceName);
  if (body) http.addHeader("Content-Type", "application/json");
  if (session) http.addHeader("X-Casambi-Session", session);
  int code = body ? http.sendRequest(method, reinterpret_cast<uint8_t *>(const_cast<char *>(body)), strlen(body))
                  : http.sendRequest(method);
  if (code == HTTP_CODE_OK) {
    const int n = http.writeToStream(&sink);
    if (n < 0) code = elapsed(millis(), g_started, kFetchMs) ? kErrTooLong : n;
  }
  http.end();  // the connection stays open when the server allows
  logline("cloud", "%s: %d in %u ms%s; heap %u, largest block %u before it", what, code, (unsigned)(millis() - at),
          reused ? " on the open connection" : "", (unsigned)heap, (unsigned)block);
  return code;
}

// A small answer, parsed through `filter` when there is one.
int small(HTTPClient &http, NetworkClientSecure &tls, const char *what, const char *method, const char *url,
          const char *body, const char *session, const JsonDocument *filter, JsonDocument &out) {
  StreamString text;
  const int code = request(http, tls, what, method, url, body, session, text);
  if (code != HTTP_CODE_OK) return code;
  const auto nesting = DeserializationOption::NestingLimit(kCloudNesting);
  const DeserializationError err = filter
      ? deserializeJson(out, text.c_str(), DeserializationOption::Filter(*filter), nesting)
      : deserializeJson(out, text.c_str(), nesting);
  if (!err) return code;
  logerror("cloud", "%s answer unreadable: %s", what, err.c_str());
  return kErrUnreadable;
}

// The network answer, into a file as it arrives.
int spool(HTTPClient &http, NetworkClientSecure &tls, const char *url, const char *body, const char *session,
          size_t &bytes) {
  File f = LittleFS.open(kSpool, "w");
  if (!f) return kErrSpool;
  const int code = request(http, tls, "download", "PUT", url, body, session, f);
  bytes = f.size();
  f.close();
  if (code == HTTP_CODE_OK && bytes > kSpoolMax) return kErrSpool;
  return code;
}

// The spooled answer, parsed through the network filter.
bool parse_spool(const JsonDocument &filter, JsonDocument &doc, char *why, size_t why_len) {
  File f = LittleFS.open(kSpool, "r");
  if (!f) {
    snprintf(why, why_len, "the downloaded network could not be read back from flash");
    return false;
  }
  doc.clear();
  const DeserializationError err = deserializeJson(doc, f, DeserializationOption::Filter(filter),
                                                   DeserializationOption::NestingLimit(kCloudNesting));
  f.close();
  if (err || doc.overflowed()) {
    snprintf(why, why_len, "the downloaded network is unreadable: %s", err ? err.c_str() : "no memory");
    return false;
  }
  return true;
}

// HTTPClient reports DNS, TCP, TLS and certificate failures alike as -1; the TLS client keeps
// mbedTLS's reason. A reason of -1 is the core's own (TCP failure, handshake timeout): no text.
void say(NetworkClientSecure &tls, char *why, size_t len, const char *what, int code) {
  if (code == kErrTooLong) {
    snprintf(why, len, "%s: the whole fetch took over %u s", what, (unsigned)(kFetchMs / 1000));
    return;
  }
  if (code == kErrSpool) {
    snprintf(why, len, "%s: the answer could not be written to flash (or is over %u KB)", what,
             (unsigned)(kSpoolMax / 1024));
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

  g_started = millis();
  NetworkClientSecure tls;
  tls.setCACert(kRootCa);
  HTTPClient http;
  http.setReuse(true);
  char url[160];

  JsonDocument idDoc;
  snprintf(url, sizeof url, "%s/network/uuid/%s", kApi, uuid);
  int code = small(http, tls, "lookup", "GET", url, nullptr, nullptr, nullptr, idDoc);
  if (code != HTTP_CODE_OK) {
    say(tls, why, why_len, code == 404 ? "the cloud knows no network at this address" : "network lookup failed", code);
    return Result::Failed;
  }
  char id[kNetworkIdLen];
  snprintf(id, sizeof id, "%s", idDoc["id"] | "");
  idDoc.clear();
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
  login.clear();
  JsonDocument sessionDoc;
  snprintf(url, sizeof url, "%s/network/%s/session", kApi, id);
  code = small(http, tls, "login", "POST", url, body, nullptr, nullptr, sessionDoc);
  memset(body, 0, sizeof body);  // it held the password
  if (code != HTTP_CODE_OK) {
    say(tls, why, why_len, code == 401 || code == 403 ? "the cloud refused the network password" : "login failed", code);
    return Result::Failed;
  }
  char session[128];
  snprintf(session, sizeof session, "%s", sessionDoc["session"] | "");
  sessionDoc.clear();

  JsonDocument update;
  update["formatVersion"] = 1;
  update["deviceName"] = kDeviceName;
  update["revision"] = revision;
  serializeJson(update, body, sizeof body);
  snprintf(url, sizeof url, "%s/network/%s/", kApi, id);
  size_t bytes = 0;
  code = spool(http, tls, url, body, session, bytes);
  if (code != HTTP_CODE_OK) {
    LittleFS.remove(kSpool);
    say(tls, why, why_len, code == 410 ? "the cloud says the network is gone" : "network download failed", code);
    return Result::Failed;
  }
  JsonDocument filter;
  network_filter(filter);
  if (!parse_spool(filter, doc, why, why_len)) {
    LittleFS.remove(kSpool);
    return Result::Failed;
  }
  logline("cloud", "network answer %u bytes", (unsigned)bytes);
  if (strcmp(doc["status"] | "", "UPTODATE") == 0) {
    LittleFS.remove(kSpool);
    return Result::Unchanged;
  }
  // casambi-bt goes by the status alone. Here a full answer at the revision held would mean a
  // reboot to load it, and the same answer again after that reboot: a loop.
  if (revision != 0 && (doc["network"]["revision"] | 0u) == revision) {
    LittleFS.remove(kSpool);
    return Result::Unchanged;
  }

  // The fixture types the answer lacks, and then the document freed while they are fetched: each
  // fetch is a TLS session of its own.
  uint32_t types[kMaxTypes];
  const uint8_t ntypes = missing_fixtures(doc.as<JsonVariantConst>(), types, kMaxTypes);
  doc.clear();
  JsonDocument fixtureFilter;
  fixture_filter(fixtureFilter);
  JsonDocument fixtures;
  JsonArray fetched = fixtures.to<JsonArray>();
  for (uint8_t i = 0; i < ntypes; i++) {
    const unsigned long type = types[i];
    JsonDocument fixture;
    char what[32];
    snprintf(what, sizeof what, "fixture %lu", type);
    snprintf(url, sizeof url, "%s/fixture/%lu", kApi, type);
    code = small(http, tls, what, "GET", url, nullptr, nullptr, &fixtureFilter, fixture);
    // A type the cloud does not have is final: its units are listed without a light. Anything else
    // fails the fetch, or the gap would be stored and every later check would answer UPTODATE.
    if (code == HTTP_CODE_NOT_FOUND) {
      logerror("cloud", "fixture %lu: the cloud has no such type; its units get no light", type);
      continue;
    }
    if (code != HTTP_CODE_OK) {
      LittleFS.remove(kSpool);
      snprintf(what, sizeof what, "fixture %lu could not be fetched", type);
      say(tls, why, why_len, what, code);
      return Result::Failed;
    }
    if (!fixture_usable(fixture.as<JsonObjectConst>())) {
      logerror("cloud", "fixture %lu is beyond what this firmware models; its units get no light", type);
      continue;
    }
    fetched.add(fixture);
  }
  const bool reread = parse_spool(filter, doc, why, why_len);
  LittleFS.remove(kSpool);
  if (!reread) return Result::Failed;
  doc.remove("status");
  for (JsonVariantConst f : fixtures.as<JsonArrayConst>()) doc["fixtures"].add(f);
  fixtures.clear();

  // ~15 KB: on the heap, not the loop task's 8 KB stack, and without throwing on a fragmented one.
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

#pragma once
// Casambi Evolution framing: what goes over the one GATT characteristic, in both directions.
// Reverse engineered by casambi-bt (github.com/lkempf/casambi-bt); this is a port of its
// Evolution client, pinned byte for byte by test/test_protocol, with the differences listed in
// docs/protocol.md. Classic networks (protocol < 10) are not supported.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace casambi {

// Units declare the service in its 16-bit form; a 128-bit search costs a round trip first.
constexpr uint16_t kServiceUuid = 0xFE4D;
constexpr const char *kAuthCharUuid = "c9ffde48-ca5a-0001-ab83-8f519b482f77";
constexpr uint16_t kManufacturerId = 963;

constexpr uint8_t kMinProtocol = 10;
constexpr uint8_t kMaxTestedProtocol = 11;

// 10, 12 and 255 as the official app 3.21.1 reads them: the node says it was unpaired, a
// signature-auth answer (one byte, the access role), and the node's own debug log as UTF-8 text.
enum class Packet : uint8_t {
  UnitState = 6,
  SwitchEvent = 7,
  NetworkConfig = 9,
  Unpaired = 10,
  SignatureRole = 12,
  NodeLog = 255,
};

enum class OpCode : uint8_t { SetLevel = 1, SetState = 48 };

enum class TargetKind : uint8_t { All = 0, Unit = 1, Group = 2, Scene = 4 };

struct Target {
  TargetKind kind;
  uint8_t id;
  uint16_t code() const { return kind == TargetKind::All ? 0 : static_cast<uint16_t>(id << 8 | static_cast<uint8_t>(kind)); }
};

inline uint16_t be16(const uint8_t *p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }

inline uint32_t le32(const uint8_t *p) {
  return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
         static_cast<uint32_t>(p[3]) << 24;
}

inline void reverse32(const uint8_t in[32], uint8_t out[32]) {
  for (int i = 0; i < 32; i++) out[i] = in[31 - i];
}

// The first read of the auth characteristic: type 1, the protocol version, then the device's
// MTU, unit id and flags, and the 16-byte nonce the whole session is keyed on; some units append
// two more bytes. The version byte reads as flags:3 | protocol:5 (0x2B = 0x20 | 11). casambi-bt
// matches it exactly and broke when a firmware update changed it (lkempf/casambi-bt#28, #71);
// this board cannot take a library update, so it accepts any Evolution value. The official app
// 3.21.1 refuses protocol 13 and above; this board tries it, and the log names the version.
struct DeviceInfo {
  uint8_t mtu;
  uint16_t unit;
  uint16_t flags;
  uint8_t nonce[16];
};

inline bool parse_first_response(const uint8_t *data, size_t len, uint8_t protocol, DeviceInfo &out) {
  if (len < 23 || data[0] != 0x01) return false;
  const bool version_ok = data[1] == protocol || (data[1] & 0x1F) >= kMinProtocol;
  if (!version_ok) return false;
  out.mtu = data[2];
  out.unit = be16(data + 3);
  out.flags = be16(data + 5);
  memcpy(out.nonce, data + 7, 16);
  return true;
}

// The device opens the key exchange with its P-256 public key, coordinates little-endian.
// Returned big-endian, which is what the curve library takes.
inline bool parse_device_pubkey(const uint8_t *data, size_t len, uint8_t x_be[32], uint8_t y_be[32]) {
  if (len < 65 || data[0] != 0x02) return false;
  reverse32(data + 1, x_be);
  reverse32(data + 33, y_be);
  return true;
}

// App: what the official Android app 3.21.0 sends a network (rankjie fork's decompilation),
// accepted by a real network; what 0D means is unknown. Library: casambi-bt's. Which one a
// connection sends is connect_policy.h's choice.
enum class KexForm : uint8_t { App, Library };

constexpr size_t kKeyExchangeMax = 67;

// 02, our key with its coordinates little-endian, [0D,] 01. Returns the length.
inline size_t key_exchange_response(const uint8_t x_be[32], const uint8_t y_be[32], KexForm form,
                                    uint8_t out[kKeyExchangeMax]) {
  out[0] = 0x02;
  reverse32(x_be, out + 1);
  reverse32(y_be, out + 33);
  size_t n = 65;
  if (form == KexForm::App) out[n++] = 0x0D;
  out[n++] = 0x01;
  return n;
}

// Any type-3 notification, whatever its length, as the official app 3.21.1 takes it.
inline bool is_key_exchange_ack(const uint8_t *data, size_t len) { return len >= 1 && data[0] == 0x03; }

constexpr size_t kAuthPacketLen = 38;

// Sent as packet 1, before any operation: counter, type 4, key id, SHA-256 digest.
inline void auth_packet(uint8_t key_id, const uint8_t digest[32], uint8_t out[kAuthPacketLen]) {
  out[0] = 1;
  out[1] = out[2] = out[3] = 0;
  out[4] = 0x04;
  out[5] = key_id;
  memcpy(out + 6, digest, 32);
}

// The answer, decrypted, as the official app 3.21.1 reads it: 05, the access role the network
// grants the key (0 denied, 1 user, 2 manager, 3 admin), then, for any role but denied, the
// gateway's proof that it knows the network key (casambi_crypto.h gateway_proof). The app treats
// role 0 as no access; 06 is a unit-state packet there, never a refusal. casambi-bt reads none of it.
constexpr int kAuthAnswerLen = 34;
constexpr size_t kGatewayProofAt = 2;

enum class AuthAnswer : uint8_t { Accepted, Refused, Unexpected };

inline AuthAnswer auth_answer(const uint8_t *body, int n, int16_t &role) {
  role = -1;
  if (n < 1 || body[0] != 0x05) return AuthAnswer::Unexpected;
  if (n < 2) return AuthAnswer::Accepted;
  role = body[1];
  return role == 0 ? AuthAnswer::Refused : AuthAnswer::Accepted;
}

inline const char *access_name(int16_t role) {
  switch (role) {
    case 0: return "denied";
    case 1: return "user";
    case 2: return "manager";
    case 3: return "admin";
    default: return nullptr;
  }
}

constexpr size_t kOpHeaderLen = 9;
constexpr size_t kMaxPayload = 63;
// casambi-bt sends 5. The Android app reads the field as seconds the mesh keeps re-flooding the op.
constexpr uint8_t kLifetime = 5;

// 1..255, so the high byte stays 0, as casambi-bt's Classic context counts.
inline uint8_t next_origin(uint8_t origin) { return origin >= 255 ? 1 : static_cast<uint8_t>(origin + 1); }

// flags (lifetime << 11 | payload length), op, origin, target, age (10 ms ticks, 0 when sent),
// payload; big-endian.
inline size_t operation(uint16_t origin, OpCode op, Target target, const uint8_t *payload, size_t len,
                        uint8_t *out, size_t cap) {
  if (len > kMaxPayload || cap < kOpHeaderLen + len) return 0;
  const uint16_t flags = static_cast<uint16_t>((kLifetime & 15) << 11 | len);
  const uint16_t t = target.code();
  out[0] = static_cast<uint8_t>(flags >> 8);
  out[1] = static_cast<uint8_t>(flags);
  out[2] = static_cast<uint8_t>(op);
  out[3] = static_cast<uint8_t>(origin >> 8);
  out[4] = static_cast<uint8_t>(origin);
  out[5] = static_cast<uint8_t>(t >> 8);
  out[6] = static_cast<uint8_t>(t);
  out[7] = out[8] = 0;
  memcpy(out + kOpHeaderLen, payload, len);
  return kOpHeaderLen + len;
}

// An operation as sent: the counter (little-endian, also the nonce's counter), type 7, the op.
inline size_t data_packet(uint32_t counter, const uint8_t *op, size_t len, uint8_t *out, size_t cap) {
  if (cap < 5 + len) return 0;
  for (int i = 0; i < 4; i++) out[i] = static_cast<uint8_t>(counter >> (8 * i));
  out[4] = 0x07;
  memcpy(out + 5, op, len);
  return 5 + len;
}

// "00:00:5e:00:53:01" or "00005e005301", either case.
inline bool parse_address(const char *s, uint8_t out[6]) {
  int n = 0;
  for (const char *p = s; *p; p++) {
    if (*p == ':') continue;
    int v;
    if (*p >= '0' && *p <= '9') v = *p - '0';
    else if (*p >= 'a' && *p <= 'f') v = *p - 'a' + 10;
    else if (*p >= 'A' && *p <= 'F') v = *p - 'A' + 10;
    else return false;
    if (n >= 12) return false;
    out[n / 2] = static_cast<uint8_t>(n % 2 ? out[n / 2] | v : v << 4);
    n++;
  }
  return n == 12;
}

// NimBLE holds an address least significant byte first; `network` is as written, first byte first.
// Six bytes only: the address type does not matter.
inline bool is_network_address(const uint8_t radio[6], const uint8_t network[6]) {
  for (int i = 0; i < 6; i++) {
    if (radio[i] != network[5 - i]) return false;
  }
  return true;
}

// What a Casambi advertisement says, from its manufacturer data (company id 963 first, as the
// radio delivers it), as the official app reads it (rankjie fork's select_gateway): the short form
// starts with the network id; a unit's own carries it 12 bytes in, then its unit id and
// variant:3 | protocol:5. Other devices can repeat the short form (a TV did, casambi-bt-hass#53).
struct AdvertInfo {
  int16_t unit;      // -1: the short form
  uint8_t len;       // after the company id
  uint8_t protocol;  // 0 when absent
};

inline bool is_casambi(const uint8_t *md, size_t len) {
  return len >= 2 && md[0] == (kManufacturerId & 0xFF) && md[1] == (kManufacturerId >> 8);
}

inline bool parse_advert(const uint8_t *md, size_t len, const uint8_t network_id[6], AdvertInfo &out) {
  if (!is_casambi(md, len)) return false;
  const uint8_t *p = md + 2;
  const size_t n = len - 2;
  const uint8_t length = static_cast<uint8_t>(n > 255 ? 255 : n);
  if (n >= 19 && memcmp(p + 12, network_id, 6) == 0) {
    out = {p[18], length, static_cast<uint8_t>(n >= 20 ? p[19] & 0x1F : 0)};
    return true;
  }
  if (n >= 6 && memcmp(p, network_id, 6) == 0) {
    out = {-1, length, 0};
    return true;
  }
  return false;
}

// The official app takes the network id from the network address's own short advert, 7..21 bytes,
// not from the address (rankjie fork's select_gateway).
inline bool network_id_from(const uint8_t *md, size_t len, uint8_t id[6]) {
  if (!is_casambi(md, len) || len - 2 < 7 || len - 2 > 21) return false;
  memcpy(id, md + 2, 6);
  return true;
}

// The optional bytes as the official Android app reads them (rankjie fork's _parseUnitStates);
// casambi-bt steps over them.
struct UnitReport {
  uint8_t id;
  uint8_t flags;
  bool online;
  bool on;
  uint8_t priority;  // who set the state; priority_name()
  int16_t con;    // -1: absent; the unit's condition, condition_name()
  int16_t sid;    // -1: absent; the active scene, 0 for none
  uint8_t extra;  // 0xFF when absent, as the app takes it: the unit's last ON level
  const uint8_t *state;
  uint8_t state_len;
};

// The body of a UnitState packet (after the type byte): a run of entries of id, flags, a
// length/priority byte, up to three optional bytes the flags announce, the state itself and
// trailing padding. Mirrors casambi-bt's loop, including that it stops once fewer than four bytes
// remain — except that a state running past the end is refused, where Python's slicing would hand
// on a truncated one. Returns false then; entries before it were emitted.
template <class Emit>
bool parse_unit_states(const uint8_t *data, size_t len, Emit &&emit) {
  size_t pos = 0;
  while (len >= 4 && pos <= len - 4) {
    UnitReport r{};
    r.id = data[pos];
    r.flags = data[pos + 1];
    r.state_len = static_cast<uint8_t>(((data[pos + 2] >> 4) & 15) + 1);
    r.priority = data[pos + 2] & 15;
    pos += 3;
    r.online = r.flags & 2;
    r.on = r.flags & 1;
    size_t opt = pos;
    if (r.flags & 4) pos++;
    if (r.flags & 8) pos++;
    if (r.flags & 16) pos++;
    if (pos + r.state_len > len) return false;
    r.con = r.flags & 4 ? data[opt++] : -1;
    r.sid = r.flags & 8 ? data[opt++] : -1;
    r.extra = r.flags & 16 ? data[opt] : 0xFF;
    r.state = data + pos;
    pos += r.state_len;
    pos += (r.flags >> 6) & 3;
    emit(r);
  }
  return true;
}

// The condition byte as the official app 3.21.1 reads it: bits 7-6 the mode (80 condition, 40
// condition-X, C0 test), bits 5-4 information it ignores, bits 3-0 the status. 40 alone is a power
// failure; A0 is a vendor's ok and A1-AF a vendor's own errors.
inline const char *condition_name(int16_t con) {
  if (con < 0) return nullptr;
  if (con == 0x40) return "power failure";
  if (con == 0xFE) return "offline";
  if (con == 0xFF) return "undefined";
  if (con == 0xA0) return "ok";
  if (con > 0xA0 && con <= 0xAF) return "vendor error";
  if ((con & 0xC0) != 0x80) return "unknown";
  switch (con & 0x0F) {
    case 0: return "ok";
    case 1: return "overheated";
    case 2: return "ballast failure";
    case 3: return "driver failure";
    case 4:
    case 5:
    case 6: return "configuration failure";
    case 7: return "startup state";
    case 9: return "current limit";
    case 10: return "short circuit";
    case 11: return "open circuit";
    default: return "unknown";
  }
}

// What the app flags as a problem: a power failure, a vendor error, or a condition status 1-11
// other than the startup state (7) and the unnamed 8.
inline bool condition_problem(int16_t con) {
  if (con < 0) return false;
  if (con == 0x40 || (con > 0xA0 && con <= 0xAF)) return true;
  const int masked = con & 0xCF;
  return masked >= 0x81 && masked <= 0x8B && masked != 0x87 && masked != 0x88;
}

// The priority nibble of a unit-state record: who set the state, as the app names it. The app
// does not command a unit held at 1 or 2.
inline const char *priority_name(uint8_t priority) {
  switch (priority) {
    case 0: return "undefined";
    case 1: return "emergency";
    case 2: return "control system high";
    case 3: return "manual";
    case 4: return "automation highest";
    case 5: return "override date timer";
    case 6: return "override timer";
    case 8: return "presence";
    case 11: return "date timer";
    case 12: return "timer";
    case 14: return "automation lowest";
    case 15: return "startup";
    default: return nullptr;
  }
}

}  // namespace casambi

#pragma once
// The Evolution transport's cryptography, everything after the ECDH itself (which is mbedTLS on
// the board, src/ecdh.cpp). Every function here is pinned by test/test_crypto against vectors
// produced by the casambi-bt Python library's own code.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "aes128.h"
#include "aes_cmac.h"
#include "sha256.h"

namespace casambi {

constexpr size_t kMacLen = 16;
constexpr size_t kHeaderLen = 4;  // the packet counter, sent in clear and covered by the MAC

// Session key from the ECDH shared secret: the X coordinate as the curve library returns it
// (big-endian), reversed, hashed, and the two halves of the hash folded together.
inline void transport_key(const uint8_t shared_be[32], uint8_t key[16]) {
  uint8_t le[32];
  for (int i = 0; i < 32; i++) le[i] = shared_be[31 - i];
  uint8_t d[32];
  Sha256 h;
  h.update(le, sizeof le);
  h.finish(d);
  for (int i = 0; i < 16; i++) key[i] = static_cast<uint8_t>(d[i] ^ d[16 + i]);
}

inline void auth_digest(const uint8_t *network_key, size_t key_len, const uint8_t nonce[16],
                        const uint8_t transport[16], uint8_t out[32]) {
  Sha256 h;
  h.update(network_key, key_len);
  h.update(nonce, 16);
  h.update(transport, 16);
  h.finish(out);
}

// What the gateway's authentication answer carries after the role, as the official app 3.21.1
// checks it: SHA-256(network key ‖ our public key as we sent it, x then y, each little-endian ‖
// session key). Only a gateway holding the network key can produce it.
inline void gateway_proof(const uint8_t *network_key, size_t key_len, const uint8_t our_key_le[64],
                          const uint8_t transport[16], uint8_t out[32]) {
  Sha256 h;
  h.update(network_key, key_len);
  h.update(our_key_le, 64);
  h.update(transport, 16);
  h.finish(out);
}

// The two directions build their nonces differently, and mixing them up fails every MAC.
// Outgoing: the device's nonce with bytes 4..7 replaced by our counter, little-endian.
inline void outgoing_nonce(const uint8_t device_nonce[16], uint32_t counter, uint8_t out[16]) {
  memcpy(out, device_nonce, 16);
  for (int i = 0; i < 4; i++) out[4 + i] = static_cast<uint8_t>(counter >> (8 * i));
}

// Incoming: the packet's own 4 header bytes, then bytes 4..15 of the device's nonce.
inline void incoming_nonce(const uint8_t device_nonce[16], const uint8_t header[4], uint8_t out[16]) {
  memcpy(out, header, 4);
  memcpy(out + 4, device_nonce + 4, 12);
}

// CTR with the 32-bit block counter little-endian in nonce bytes 12..15, starting at zero.
inline void ctr_xor(const Aes128 &aes, const uint8_t nonce[16], uint8_t *data, size_t len) {
  uint8_t iv[16], block[16];
  memcpy(iv, nonce, 16);
  for (size_t off = 0, n = 0; off < len; off += 16, n++) {
    for (int i = 0; i < 4; i++) iv[12 + i] = static_cast<uint8_t>(n >> (8 * i));
    aes.encrypt(iv, block);
    const size_t take = len - off < 16 ? len - off : 16;
    for (size_t i = 0; i < take; i++) data[off + i] ^= block[i];
  }
}

// header || CTR(body) || CMAC(everything before it). Returns the length written, 0 if out is short.
inline size_t encrypt_then_mac(const uint8_t key[16], const uint8_t nonce[16], const uint8_t *packet,
                               size_t len, uint8_t *out, size_t cap) {
  if (len < kHeaderLen || cap < len + kMacLen) return 0;
  const Aes128 aes(key);
  memcpy(out, packet, len);
  ctr_xor(aes, nonce, out + kHeaderLen, len - kHeaderLen);
  aes_cmac(aes, out, len, out + len);
  return len + kMacLen;
}

// Verifies the MAC over header and ciphertext, then writes the decrypted body (no header).
// Returns the body length, or -1 for a short packet or a MAC that does not match.
inline int decrypt_and_verify(const uint8_t key[16], const uint8_t nonce[16], const uint8_t *packet,
                              size_t len, uint8_t *body, size_t cap) {
  if (len < kHeaderLen + kMacLen) return -1;
  const size_t signed_len = len - kMacLen;
  const size_t body_len = signed_len - kHeaderLen;
  if (cap < body_len) return -1;
  const Aes128 aes(key);
  uint8_t mac[16];
  aes_cmac(aes, packet, signed_len, mac);
  uint8_t diff = 0;
  for (size_t i = 0; i < kMacLen; i++) diff |= static_cast<uint8_t>(mac[i] ^ packet[signed_len + i]);
  if (diff != 0) return -1;
  memcpy(body, packet + kHeaderLen, body_len);
  ctr_xor(aes, nonce, body, body_len);
  return static_cast<int>(body_len);
}

}  // namespace casambi

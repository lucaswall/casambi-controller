#pragma once
// AES-CMAC (RFC 4493) over a whole buffer: every Casambi packet is in memory when it is signed.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "aes128.h"

namespace casambi {

namespace cmac_detail {

inline void shift_left(const uint8_t in[16], uint8_t out[16]) {
  const uint8_t carry = in[0] & 0x80;
  for (int i = 0; i < 15; i++) out[i] = static_cast<uint8_t>((in[i] << 1) | (in[i + 1] >> 7));
  out[15] = static_cast<uint8_t>(in[15] << 1);
  if (carry) out[15] ^= 0x87;
}

}  // namespace cmac_detail

inline void aes_cmac(const Aes128 &aes, const uint8_t *msg, size_t len, uint8_t mac[16]) {
  uint8_t l[16] = {0}, k1[16], k2[16];
  aes.encrypt(l, l);
  cmac_detail::shift_left(l, k1);
  cmac_detail::shift_left(k1, k2);

  const size_t blocks = len == 0 ? 1 : (len + 15) / 16;
  const bool complete = len != 0 && len % 16 == 0;
  uint8_t x[16] = {0};
  for (size_t b = 0; b + 1 < blocks; b++) {
    for (int i = 0; i < 16; i++) x[i] ^= msg[16 * b + i];
    aes.encrypt(x, x);
  }
  uint8_t last[16] = {0};
  const size_t tail = len - 16 * (blocks - 1);
  memcpy(last, msg + 16 * (blocks - 1), tail);
  if (complete) {
    for (int i = 0; i < 16; i++) last[i] ^= k1[i];
  } else {
    last[tail] = 0x80;
    for (int i = 0; i < 16; i++) last[i] ^= k2[i];
  }
  for (int i = 0; i < 16; i++) x[i] ^= last[i];
  aes.encrypt(x, mac);
}

}  // namespace casambi

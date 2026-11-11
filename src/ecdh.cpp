#include "ecdh.h"

#include <esp_random.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/ecp.h>

#include <cstring>

namespace casambi::ecdh {
namespace {

// The hardware RNG is a true RNG while the radio is on, which it always is when this runs.
int rng(void *, unsigned char *out, size_t len) {
  esp_fill_random(out, len);
  return 0;
}

// fixed_d: a private key to use instead of a fresh one (the self-test's), or nullptr.
bool run(const uint8_t *fixed_d, const uint8_t peer_x[32], const uint8_t peer_y[32], uint8_t our_x[32],
         uint8_t our_y[32], uint8_t shared[32]) {
  mbedtls_ecp_group grp;
  mbedtls_mpi d, z;
  mbedtls_ecp_point q, peer;
  mbedtls_ecp_group_init(&grp);
  mbedtls_mpi_init(&d);
  mbedtls_mpi_init(&z);
  mbedtls_ecp_point_init(&q);
  mbedtls_ecp_point_init(&peer);

  uint8_t point[65];
  point[0] = 0x04;  // uncompressed
  memcpy(point + 1, peer_x, 32);
  memcpy(point + 33, peer_y, 32);
  uint8_t ours[65];
  size_t ours_len = 0;

  bool ok = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
            mbedtls_ecp_point_read_binary(&grp, &peer, point, sizeof point) == 0 &&
            mbedtls_ecp_check_pubkey(&grp, &peer) == 0;
  if (ok && fixed_d) {
    ok = mbedtls_mpi_read_binary(&d, fixed_d, 32) == 0 && mbedtls_ecp_mul(&grp, &q, &d, &grp.G, rng, nullptr) == 0;
  } else if (ok) {
    ok = mbedtls_ecp_gen_keypair(&grp, &d, &q, rng, nullptr) == 0;
  }
  ok = ok && mbedtls_ecdh_compute_shared(&grp, &z, &peer, &d, rng, nullptr) == 0 &&
       mbedtls_mpi_write_binary(&z, shared, 32) == 0 &&
       mbedtls_ecp_point_write_binary(&grp, &q, MBEDTLS_ECP_PF_UNCOMPRESSED, &ours_len, ours, sizeof ours) == 0 &&
       ours_len == 65;
  if (ok) {
    memcpy(our_x, ours + 1, 32);
    memcpy(our_y, ours + 33, 32);
  }

  mbedtls_ecp_point_free(&peer);
  mbedtls_ecp_point_free(&q);
  mbedtls_mpi_free(&z);
  mbedtls_mpi_free(&d);
  mbedtls_ecp_group_free(&grp);
  return ok;
}

}  // namespace

bool exchange(const uint8_t peer_x[32], const uint8_t peer_y[32], uint8_t our_x[32], uint8_t our_y[32],
              uint8_t shared[32]) {
  return run(nullptr, peer_x, peer_y, our_x, our_y, shared);
}

bool self_test() {
  // Device private key 0x11..11 gives this public point; ours is 0x22..22.
  static const uint8_t kPeerX[32] = {0x02, 0x17, 0xe6, 0x17, 0xf0, 0xb6, 0x44, 0x39, 0x28, 0x27, 0x8f,
                                     0x96, 0x99, 0x9e, 0x69, 0xa2, 0x3a, 0x4f, 0x2c, 0x15, 0x2b, 0xdf,
                                     0x6d, 0x6c, 0xdf, 0x66, 0xe5, 0xb8, 0x02, 0x82, 0xd4, 0xed};
  static const uint8_t kPeerY[32] = {0x19, 0x4a, 0x7d, 0xeb, 0xcb, 0x97, 0x71, 0x2d, 0x2d, 0xda, 0x3c,
                                     0xa8, 0x5a, 0xa8, 0x76, 0x5a, 0x56, 0xf4, 0x5f, 0xc7, 0x58, 0x59,
                                     0x96, 0x52, 0xf2, 0x89, 0x7c, 0x65, 0x30, 0x6e, 0x57, 0x94};
  static const uint8_t kOurX[32] = {0xd6, 0x5a, 0x93, 0x97, 0x7c, 0xaa, 0x3d, 0x1b, 0x08, 0x18, 0x52,
                                    0xff, 0x57, 0xa7, 0x9e, 0x46, 0x5f, 0x16, 0x60, 0x57, 0x73, 0x04,
                                    0xba, 0xea, 0xd5, 0x05, 0xdd, 0x3a, 0x48, 0x58, 0x9c, 0xf3};
  static const uint8_t kShared[32] = {0xcc, 0xfc, 0x26, 0x1f, 0x58, 0x19, 0x3c, 0x98, 0xca, 0x4a, 0xd4,
                                      0xa5, 0x3b, 0xba, 0xc6, 0xf0, 0xee, 0x29, 0xbc, 0x4d, 0x48, 0x43,
                                      0x80, 0x90, 0x44, 0x69, 0x08, 0x62, 0x2c, 0xa7, 0x9a, 0xf6};
  uint8_t d[32];
  memset(d, 0x22, sizeof d);
  uint8_t x[32], y[32], shared[32];
  return run(d, kPeerX, kPeerY, x, y, shared) && memcmp(x, kOurX, 32) == 0 && memcmp(shared, kShared, 32) == 0;
}

}  // namespace casambi::ecdh

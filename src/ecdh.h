#pragma once
// The handshake's P-256 ECDH, on mbedTLS. Big-endian here; casambi_protocol.h converts.

#include <cstdint>

namespace casambi::ecdh {

// A fresh key pair and the shared X coordinate. False if the peer's point is not on the curve.
bool exchange(const uint8_t peer_x[32], const uint8_t peer_y[32], uint8_t our_x[32], uint8_t our_y[32],
              uint8_t shared[32]);

// Fixed keys against casambi-bt's own vector: the one handshake step `make test` cannot reach.
bool self_test();

}  // namespace casambi::ecdh

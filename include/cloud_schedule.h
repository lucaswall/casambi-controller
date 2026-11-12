#pragma once
// When the board asks the Casambi cloud again. Each attempt holds the main loop (MQTT, the page,
// OTA) for its TLS handshakes and logs in to the cloud, so a failure backs off rather than being
// retried on the next pass of the loop.

#include <cstdint>

#include "timing.h"

namespace casambi {

struct CloudSchedule {
  static constexpr uint32_t kEveryMs = 24UL * 60 * 60 * 1000;
  static constexpr uint32_t kRetryMs = 60000;  // the first retry; each failure after it doubles the wait
  // Without a network the board does nothing until a fetch works; with one, the stored network
  // keeps the lights running and a check can wait.
  static constexpr uint32_t kMaxWaitBareMs = 10UL * 60 * 1000;
  static constexpr uint32_t kMaxWaitMs = 6UL * 60 * 60 * 1000;
  static constexpr uint32_t kAskedMs = 10000;  // "Fetch from cloud" pressed again and again

  bool tried = false, done = false, failing = false;
  uint32_t last_try = 0, ok_at = 0, wait_ms = kRetryMs;

  bool due(uint32_t now, bool asked, bool network_loaded) const {
    if (!tried) return true;
    if (asked) return elapsed(now, last_try, kAskedMs);
    if (failing || !network_loaded) return elapsed(now, last_try, wait_ms);
    return elapsed(now, ok_at, kEveryMs);
  }

  // `now` is when the attempt ended: a slow attempt does not use up its own wait.
  void failed(uint32_t now, bool network_loaded) {
    const uint32_t cap = network_loaded ? kMaxWaitMs : kMaxWaitBareMs;
    wait_ms = !failing ? kRetryMs : wait_ms > cap / 2 ? cap : wait_ms * 2;
    tried = failing = true;
    last_try = now;
  }

  // Not checked, by choice: the next routine check waits a full period, and nothing reads as a
  // failure or as a fetch.
  void postpone(uint32_t now) {
    tried = true;
    failing = false;
    last_try = ok_at = now;
    wait_ms = kRetryMs;
  }

  void succeeded(uint32_t now) {
    tried = done = true;
    failing = false;
    last_try = ok_at = now;
    wait_ms = kRetryMs;
  }
};

}  // namespace casambi

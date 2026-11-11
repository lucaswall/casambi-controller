#pragma once
// Periodic work on the millis() clock.

#include <cstdint>

namespace casambi {

// Unsigned subtraction stays correct across the millis() rollover at ~49.7 days, where
// (now >= last + interval) would stall the loop for a full cycle.
inline bool elapsed(uint32_t now, uint32_t last, uint32_t interval) {
  return static_cast<uint32_t>(now - last) >= interval;
}

}  // namespace casambi

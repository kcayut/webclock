#pragma once

#include <cstdint>

namespace rlcd_power {

struct Idle {
  uint32_t last_active{0};
  bool paged{false};

  // The time of the last interaction, independent of redraws and network traffic.
  uint32_t update(uint32_t now, bool balanced, bool busy) {
    if (!balanced || busy) last_active = now;
    const uint32_t elapsed = now - last_active;
    paged = elapsed >= 30000;
    return paged ? 100 : elapsed >= 5000 ? 50 : 16;
  }
};

inline Idle idle;
}  // namespace rlcd_power

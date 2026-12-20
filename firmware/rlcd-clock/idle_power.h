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

// The main loop already wakes for keys, timers and alarm playback. While the
// face is quiet, share that wake instead of scheduling four independent timers.
struct Background {
  bool paused{false};
  uint32_t last_check{0};
  int64_t last_minute{0};

  bool due(uint32_t now, int64_t minute) {
    if (!paused) return false;
    // A clock correction or minute boundary must not wait for the next tick.
    if (minute == last_minute && now - last_check < 1000) return false;
    last_minute = minute;
    last_check = now;
    return true;
  }

  template<class... Pollers>
  bool set_paused(bool pause, uint32_t now, int64_t minute, Pollers &...pollers) {
    if (paused == pause) return false;
    paused = pause;
    last_check = now;
    last_minute = minute;
    if (pause) (pollers.stop_poller(), ...);
    else (pollers.start_poller(), ...);
    return true;
  }
};

inline Background background;

template<class Sensor>
void set_sample_period(Sensor &sensor, bool balanced) {
  const uint32_t period = balanced ? 300000 : 60000;
  if (sensor.get_update_interval() == period) return;
  sensor.stop_poller();
  sensor.set_update_interval(period);
  sensor.start_poller();
}
}  // namespace rlcd_power

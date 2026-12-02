#pragma once

#include "amp/L1/Clock.h"
#include "common/Utilities.h"

#include <cstdint>

namespace pbr {

/**
 * A `pp::adp::Clock` on `util::MonotonicNowMs()`: ms that only move forward and go on counting while the device
 * sleeps (THREADING § Clocks), so a gap that spans a suspend shows as one. The call paths' clock (`CallHopPath`,
 * `CallHopMediaChannel`, `CallDirectPath`): call liveness, the attach wait and the keys' hold windows count on it.
 * Not `MonotonicClock`, which reads steady_clock (it stops while Linux and Android are suspended); compare its times
 * only with each other. Stateless, so any thread may read it (the hop's frames are sealed and opened on the data
 * threads); a test passes a `pp::adp::VirtualClock`, whose reads are atomic.
 */
class MonotonicNowClock final : public pp::adp::Clock {
public:
  int64_t NowMs() const override { return ::pp::util::MonotonicNowMs(); }

  /** The process's one (stateless; lives as long as the program). */
  static const MonotonicNowClock& Process() {
    static const MonotonicNowClock clock;
    return clock;
  }
};

} // namespace pbr

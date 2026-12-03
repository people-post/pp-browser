#pragma once

#include <cstdint>

namespace pbr {

/**
 * Which of a live session's legs a thing is about (live-sessions DESIGN § Components): the pair leg (one Amp bundle
 * to one participant: direct, punched or circuit-relayed) or the relay seat (a seat on a media relay). Neutral
 * (LS003): a call's "1:1 path" runs on the pair leg, its "hop" on the relay seat.
 */
enum class LiveLegKind : uint8_t {
  None,      // no leg (not started yet)
  Pair,      // the pair leg
  RelaySeat, // the relay seat
};

} // namespace pbr

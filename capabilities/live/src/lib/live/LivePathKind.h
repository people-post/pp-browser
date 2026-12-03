#pragma once

#include <cstdint>

namespace pbr {

/**
 * Which of a live session's paths a thing is about (live-sessions DESIGN § Components, LS003 3): the pair path (one Amp
 * bundle to one participant over a direct, punched or circuit-relayed link) or the relay path (a seat on a media
 * relay). Neutral (LS003): a call's "1:1 path" is the pair path, its "hop" the relay seat.
 */
enum class LivePathKind : uint8_t {
  None,      // no path (not started yet)
  Pair,      // the pair path
  RelaySeat, // the relay seat
};

} // namespace pbr

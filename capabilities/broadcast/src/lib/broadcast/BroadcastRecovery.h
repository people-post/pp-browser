#pragma once

#include "lib/live/CallMediaBundleLogic.h"

#include <array>
#include <chrono>
#include <cstddef>

namespace pbr {

// Broadcast's relay-loss recovery (peer-scoped-broadcast B010), named once for the broadcaster (re-attach) and the
// viewer (re-admission): the product's own policy (media-client-layers L009; live-sessions LS001 keeps policy per
// product). A recovery retries its pass over the hops with a capped back-off and never ends a show on its own; the
// back-off starts over only once the show has been Live (the watch Listening) for the stable window since its last
// recovery; a viewer with no media for its give-up window stops.

/** The waits before the 1st, 2nd, 3rd and 4th recovery pass in a row; every later one waits the cap. */
inline constexpr std::array<std::chrono::milliseconds, 4> kBroadcastRecoveryBackoffSteps{
    std::chrono::milliseconds{500}, std::chrono::milliseconds{1'000}, std::chrono::milliseconds{2'000},
    std::chrono::milliseconds{4'000}};
inline constexpr std::chrono::milliseconds kBroadcastRecoveryBackoffCap{5'000};
/** The wait before recovery pass `step` in a row (0: the first). */
constexpr std::chrono::milliseconds BroadcastRecoveryBackoff(size_t step) {
  return step < kBroadcastRecoveryBackoffSteps.size() ? kBroadcastRecoveryBackoffSteps[step]
                                                      : kBroadcastRecoveryBackoffCap;
}
/** Live / Listening this long since the last recovery: the next loss waits the first step again. */
inline constexpr std::chrono::milliseconds kBroadcastRecoveryStableWindow{30'000};
/**
 * A viewer with no media this long since its loss stops ("Stream interrupted"): calls' reconnect window, the one their
 * participants are taken as gone after (V067, kParticipantGoneMs; K008).
 */
inline constexpr std::chrono::milliseconds kBroadcastViewerGiveUp{kCallMediaReconnectWindowMs};

} // namespace pbr

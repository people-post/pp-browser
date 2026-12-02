#pragma once

#include <chrono>

namespace pbr {

// Broadcast's relay-loss recovery, named once for the broadcaster (re-attach) and the viewer (re-admission): the
// product's own policy (media-client-layers L009; live-sessions LS001 keeps policy per product).

/** Losses in a row a show / watch recovers from; the next one fails it. */
inline constexpr int kBroadcastRecoveryTries = 3;
/** The wait before the n-th recovery in a row is this × n. */
inline constexpr std::chrono::milliseconds kBroadcastRecoveryBackoffUnit{500};

} // namespace pbr

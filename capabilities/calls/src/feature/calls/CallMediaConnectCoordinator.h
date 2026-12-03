#pragma once

#include "feature/live/LivePairLeg.h"

namespace pbr {

/**
 * A call's 1:1 connect sequence is live's pair leg (live-sessions S3: `LivePairLeg`, in feature/live). The calls code
 * keeps these names until the one mechanical rename at the end of S5 (LS003).
 */
using CallMediaConnectCoordinator = LivePairLeg;
using CallMediaConnectRequest = LivePairConnectRequest;
using CallMediaConnectHooks = LivePairConnectHooks;

} // namespace pbr

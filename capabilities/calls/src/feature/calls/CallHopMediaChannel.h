#pragma once

#include "feature/live/LiveFrameChannel.h"

namespace pbr {

/**
 * A call's hop data plane is live's relay seat channel (live-sessions S3: `LiveFrameChannel`, in feature/live, on
 * published views and closable send ports). The calls code keeps this name until the one mechanical rename at the end
 * of S5 (LS003).
 */
using CallHopMediaChannel = LiveFrameChannel;

} // namespace pbr

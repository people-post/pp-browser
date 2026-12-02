#pragma once

#include "feature/live/LiveEngineHandle.h"

namespace pbr {

/**
 * A call's handle on the media engine is live's session handle (live-sessions S3: `LiveEngineHandle`, in
 * feature/live). The calls code keeps this name until the one mechanical rename at the end of S5 (LS003).
 */
using CallEngine = LiveEngineHandle;

} // namespace pbr

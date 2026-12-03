#pragma once

#include <string>

namespace pbr {

/**
 * The seal context of a call's media frames through a hop's fan-out (pp-cpp-mesh MediaFrame, A029 H2): calls' wire,
 * pinned byte for byte. Calls passes it to live's relay seat channel (live never spells it, LS003); a frame sealed for
 * it never opens on the 1:1 path (live's LivePairFrameContext), under another call, or a broadcast's context.
 */
inline std::string CallMediaSfuContext(const std::string& call_id) {
  return "call-media-sfu|" + call_id;
}

} // namespace pbr

#pragma once

#include <string>

namespace pbr {

/**
 * The seal context of a pair's media frames (pp-cpp-mesh MediaFrame, A029 H2): the pair bundle seals and opens them
 * here. A frame sealed for it never opens under a relay seat's context (the product's: calls' CallMediaSfuContext),
 * under another session's, or a broadcast's (BroadcastMediaFrameContext). Its value is calls' wire (`call-media|`),
 * pinned byte for byte; the pair's bundle spells it until the product passes it in (LS003).
 */
inline std::string LivePairFrameContext(const std::string& session_id) {
  return "call-media|" + session_id;
}

} // namespace pbr

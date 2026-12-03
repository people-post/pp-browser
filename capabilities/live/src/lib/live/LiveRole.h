#pragma once

#include <cstdint>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * A live session's roles (projects/capability-repos CR029 move 4): what one participant's seat does with the
 * session's media. A group call is everyone publishing and subscribing, a broadcast one publisher and many
 * subscribers. One vocabulary, each product's workflow on top (media-client-layers L001, L002), no base class. The
 * session itself is feature/live/LiveSession (live-sessions LS001, by composition); this file was lib/live/LiveSession.h
 * until then (LS003, settled question 2).
 */
enum class LiveRole : uint8_t {
  Publisher,              // sends the session's media, receives none of it (a broadcaster)
  Subscriber,             // receives, sends none (a broadcast's viewer)
  PublisherAndSubscriber, // both (everyone in a group call)
};

bool LiveRolePublishes(LiveRole role);
bool LiveRoleSubscribes(LiveRole role);

/**
 * What a live session asks a media relay for its seat, in the session's terms (no mesh: lib/ may not include it);
 * live's domain/call_media makes the mesh's attach request of it (`ToMediaRelayAttachRequest`), with the hop.
 */
struct LiveRelaySeatRequest {
  /** The relay's session: a call's id, a show's join handle. */
  std::string session_id;
  /** What the relay admits the seat by: the session id today. */
  std::string auth;
  /** The seats the relay's quote is for. */
  int participants = 1;
  /** What the seat asks to send and to receive; 0 in the direction its role does not use. */
  int64_t up_bps = 0;
  int64_t down_bps = 0;
};

/**
 * The seat `role` asks for in `session_id`. The rates are the product's (its policy, not live's): they pass
 * through unchanged, but the one in the direction the role does not use is 0 (a publisher's down, a subscriber's
 * up).
 */
LiveRelaySeatRequest MakeLiveRelaySeatRequest(LiveRole role, const std::string& session_id, int participants,
                                              int64_t up_bps, int64_t down_bps);

} // namespace pbr

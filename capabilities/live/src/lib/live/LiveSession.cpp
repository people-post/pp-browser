#include "lib/live/LiveSession.h"

namespace pbr {

bool LiveRolePublishes(const LiveRole role) {
  return role == LiveRole::Publisher || role == LiveRole::PublisherAndSubscriber;
}

bool LiveRoleSubscribes(const LiveRole role) {
  return role == LiveRole::Subscriber || role == LiveRole::PublisherAndSubscriber;
}

LiveRelaySeatRequest MakeLiveRelaySeatRequest(const LiveRole role, const std::string& session_id,
                                              const int participants, const int64_t up_bps, const int64_t down_bps) {
  LiveRelaySeatRequest seat;
  seat.session_id = session_id;
  seat.auth = session_id;
  seat.participants = participants;
  seat.up_bps = LiveRolePublishes(role) ? up_bps : 0;
  seat.down_bps = LiveRoleSubscribes(role) ? down_bps : 0;
  return seat;
}

} // namespace pbr

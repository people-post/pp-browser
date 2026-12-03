#pragma once

#include "domain/transport/ILiveTransport.h"
#include "mesh/reach/PeerReachCoordinator.h"

#include <cstdint>
#include <string>
#include <variant>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

// What a pair path's connect sequence reports to its owner (live-sessions S3; LivePairPath since S5b), through the
// outbox the owner gave it; the owner hands each back to it (`LivePairPath::Handle`), or acts on it (an unbound
// stream).

namespace connect_event {

/** Attempt `attempt` of sequence `seq` has its link (or failed to get one). */
struct LinkReady {
  uint64_t seq = 0;
  int attempt = 0;
  mesh::PeerReachCoordinator::ReachRoe reached;
};
/** Attempt `attempt`'s bundle open finished. */
struct AttemptDone {
  uint64_t seq = 0;
  int attempt = 0;
  LiveTransportRoe connected;
};
/** Attempt `attempt` ran past its watchdog. */
struct WatchdogDue {
  uint64_t seq = 0;
  int attempt = 0;
};
/** The pause before attempt `attempt + 1` ended. */
struct RetryDue {
  uint64_t seq = 0;
  int attempt = 0;
};
/** Sequence `seq` ended: hand its result to the owner (never inside the step that ended it). */
struct Finished {
  uint64_t seq = 0;
  LiveTransportRoe result;
};

} // namespace connect_event

using ConnectEvent = std::variant<connect_event::LinkReady, connect_event::AttemptDone, connect_event::WatchdogDue,
                                  connect_event::RetryDue, connect_event::Finished>;

/** A pair frame arrived for a stream not bound yet (transport I/O): the owner binds it (at most every 250 ms). */
struct LivePairStreamUnbound {
  std::string session_id;
};

} // namespace pbr

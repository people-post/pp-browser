#pragma once

#include "lib/calls/CallLifecycleTypes.h"
#include "lib/calls/CallMediaError.h"
#include "lib/live/CallMediaSeat.h"
#include "common/media/CallMediaHealth.h"

#include <optional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * What the GUI reads about the call stack, published by the calls owner after each of its steps
 * (thread-ownership t2b): the GUI never reads owner memory directly.
 */
struct CallUiState {
  // Lifecycle
  CallPhase phase = CallPhase::Idle;
  CallMediaStatus media_status = CallMediaStatus::None;
  /** Which path carries the shown call (the call's one value). */
  CallMediaPath media_path = CallMediaPath::Undecided;
  std::string active_call_id;
  /** When the shown call's media first went live, util::MonotonicNowMs (0: never) — the call timer, "was connected". */
  int64_t live_since_ms = 0;
  std::string accepting_call_id;
  std::string last_ring_call_id;
  std::string last_error;
  /** Its locale key when calls worded it (empty: raw text). */
  std::string last_error_key;
  // Session manager / topology / bridge
  /** Why the hop path is being recovered (one reason; CallHopPath::Recovery). */
  CallRecovery recovery = CallRecovery::None;
  bool direct_connect_failed = false;
  bool direct_connect_missing_mic = false;
  bool direct_connect_seed_unreachable = false;
  std::string media_activity;
  /** Pending media error for the GUI to show once (TakeLastMediaError). */
  std::optional<CallMediaError> last_media_error;
  /** The last call the peer ended or declined while this side had it (TakeRemoteEnd); empty if none. */
  std::string remote_ended_call_id;
  /** That end was the peer declining our call (else it ended the call). */
  bool remote_ended_declined = false;
  CallHopHealth hop_health;
  std::string media_path_kind;
  CallLinkCounters media_link;
  /** V053: the active group call this device waits alone in ends for it then, util::MonotonicNowMs (0: not waiting). */
  int64_t alone_until_ms = 0;
  /** V067: the shown call's participants nothing has come from for a few seconds (their tiles: "Reconnecting…"). */
  std::vector<std::string> quiet_participants;

  // Stack-level (hub / app reads from UI).
  bool available = false;                  // sessions + lifecycle exist
  const void* sessions_identity = nullptr; // changes when the session manager is rebuilt
  bool want_ephemeral_listen = false;      // N025 mobile listen desire
  bool connect_in_flight = false;          // call-media Connect sequence running

  bool MediaChromeLive() const {
    return phase == CallPhase::InCall &&
           (media_status == CallMediaStatus::DirectLive || media_status == CallMediaStatus::HopLive);
  }
  bool ShouldSuppressRing(const std::string& call_id) const {
    if (call_id.empty()) {
      return false;
    }
    return (!accepting_call_id.empty() && accepting_call_id == call_id) ||
           (phase == CallPhase::Accepting && active_call_id == call_id);
  }
};

} // namespace pbr

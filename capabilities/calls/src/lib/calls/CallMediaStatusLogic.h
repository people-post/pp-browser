#pragma once

#include "lib/live/LivePairPlanner.h"
#include "lib/live/LiveRelayPlanner.h"
#include "lib/calls/CallLifecycleTypes.h"

#include <optional>

namespace pbr {

/**
 * Pure rules between the path planners and the call's media Status (V037 "State + Status"): what a
 * planner's progress shows as, and when a planner may arm. LiveCalls applies them.
 */

/** The media Status a group (hop) planner phase shows as; nullopt: no change (idle / stopping). */
inline std::optional<CallMediaStatus> MediaStatusForHopProgress(const LiveRelayPlannerPhase phase) {
  switch (phase) {
    case LiveRelayPlannerPhase::WaitingAttach:
      return CallMediaStatus::HopWaiting;
    case LiveRelayPlannerPhase::Attaching:
      return CallMediaStatus::HopAttaching;
    case LiveRelayPlannerPhase::Live:
      return CallMediaStatus::HopLive;
    case LiveRelayPlannerPhase::Migrating:
      return CallMediaStatus::Migrating;
    case LiveRelayPlannerPhase::Idle:
    case LiveRelayPlannerPhase::Stopping:
      return std::nullopt;
  }
  return std::nullopt;
}

/**
 * The media Status a 1:1 (direct) planner phase shows as; nullopt: no change. Live is not reported
 * here — DirectConnected (a lifecycle event) moves the call to DirectLive with its phase.
 */
inline std::optional<CallMediaStatus> MediaStatusForDirectProgress(const LivePairPlannerPhase phase) {
  switch (phase) {
    case LivePairPlannerPhase::Arming:
    case LivePairPlannerPhase::Connecting:
    case LivePairPlannerPhase::KeyWait:
      return CallMediaStatus::DirectConnecting;
    case LivePairPlannerPhase::DegradedTxOnly:
      return CallMediaStatus::DegradedTxOnly;
    case LivePairPlannerPhase::Reconnecting:
      return CallMediaStatus::Reconnecting;
    case LivePairPlannerPhase::Live:
    case LivePairPlannerPhase::Idle:
    case LivePairPlannerPhase::Stopping:
      return std::nullopt;
  }
  return std::nullopt;
}

/**
 * A SoftMigrate to the group path may arm from a 1:1 (or not yet decided) Status only — a 1:1 that is
 * reconnecting included: a third join must still take the call to the hop (lab group_call_three: it was
 * refused, and the joiner ejected, while the 1:1 reconnected).
 */
inline bool SoftMigrateMayArm(const CallMediaStatus status) {
  return status == CallMediaStatus::DirectLive || status == CallMediaStatus::DirectConnecting ||
         status == CallMediaStatus::DegradedTxOnly || status == CallMediaStatus::Reconnecting ||
         status == CallMediaStatus::Deciding || status == CallMediaStatus::None;
}

/**
 * The 1:1 planner asks to arm while the Status does not allow the direct path yet: honoured only in
 * the phases where a call is being set up (accept / joined / key or media pending).
 */
inline bool ShouldHonorDirectArmingRequest(const CallPhase phase) {
  return phase == CallPhase::Accepting || phase == CallPhase::JoinedLocal || phase == CallPhase::MediaPending ||
         phase == CallPhase::MediaConnecting;
}

} // namespace pbr

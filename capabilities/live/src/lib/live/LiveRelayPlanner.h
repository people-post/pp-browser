#pragma once

#include "lib/live/LivePlannerSelectLogic.h"

#include <cstdint>
#include <string>

namespace pbr {

/** Hop planner phases (V039) — CallHopPath owns Apply. */
enum class LiveRelayPlannerPhase : uint8_t {
  Idle = 0,
  WaitingAttach,
  Migrating,
  Attaching,
  Live,
  Stopping,
};

enum class LiveRelayPlannerEvent : uint8_t {
  LocalAcceptN3 = 0,
  RemoteAcceptN3,
  RelayAttachInbound,
  SoftMigrateRequested,
  AttachSucceeded,
  AttachFailed,
  AttachWaitExpired,
  RelayRefuse,
  Stop,
};

enum class LiveRelayPlannerDecision : uint8_t {
  Transition = 0,
  Keep,
  Ignore,
};

struct LiveRelayPlannerApplyContext {
  bool allows_relay_path = false;
  /** The direct attempt failed (Status Failed): a group call still takes its hop's attach (#380). */
  bool direct_failed = false;
  bool should_arm_relay = false; // N≥3 / effective planner N
  bool has_relay_hint = false;
  bool soft_migrate_in_flight = false;
  bool relay_attached = false;
};

struct LiveRelayPlannerPhaseOutcome {
  LiveRelayPlannerDecision decision = LiveRelayPlannerDecision::Ignore;
  LiveRelayPlannerPhase next = LiveRelayPlannerPhase::Idle;
};

inline const char* LiveRelayPlannerPhaseName(LiveRelayPlannerPhase p) {
  switch (p) {
    case LiveRelayPlannerPhase::Idle:
      return "Idle";
    case LiveRelayPlannerPhase::WaitingAttach:
      return "WaitingAttach";
    case LiveRelayPlannerPhase::Migrating:
      return "Migrating";
    case LiveRelayPlannerPhase::Attaching:
      return "Attaching";
    case LiveRelayPlannerPhase::Live:
      return "Live";
    case LiveRelayPlannerPhase::Stopping:
      return "Stopping";
  }
  return "?";
}

inline const char* LiveRelayPlannerEventName(LiveRelayPlannerEvent ev) {
  switch (ev) {
    case LiveRelayPlannerEvent::LocalAcceptN3:
      return "LocalAcceptN3";
    case LiveRelayPlannerEvent::RemoteAcceptN3:
      return "RemoteAcceptN3";
    case LiveRelayPlannerEvent::RelayAttachInbound:
      return "SfuAttachInbound";
    case LiveRelayPlannerEvent::SoftMigrateRequested:
      return "SoftMigrateRequested";
    case LiveRelayPlannerEvent::AttachSucceeded:
      return "AttachSucceeded";
    case LiveRelayPlannerEvent::AttachFailed:
      return "AttachFailed";
    case LiveRelayPlannerEvent::AttachWaitExpired:
      return "AttachWaitExpired";
    case LiveRelayPlannerEvent::RelayRefuse:
      return "HopRefuse";
    case LiveRelayPlannerEvent::Stop:
      return "Stop";
  }
  return "?";
}

inline LiveRelayPlannerPhaseOutcome DecideLiveRelayPlannerPhase(LiveRelayPlannerPhase phase, LiveRelayPlannerEvent ev,
                                                                const LiveRelayPlannerApplyContext& ctx) {
  LiveRelayPlannerPhaseOutcome out;
  out.next = phase;

  switch (ev) {
    case LiveRelayPlannerEvent::Stop:
      if (phase == LiveRelayPlannerPhase::Idle) {
        out.decision = LiveRelayPlannerDecision::Keep;
        return out;
      }
      out.decision = LiveRelayPlannerDecision::Transition;
      out.next = LiveRelayPlannerPhase::Idle;
      return out;

    case LiveRelayPlannerEvent::LocalAcceptN3:
    case LiveRelayPlannerEvent::RemoteAcceptN3:
      if (!ctx.should_arm_relay && !ctx.has_relay_hint) {
        out.decision = LiveRelayPlannerDecision::Ignore;
        return out;
      }
      if (ctx.relay_attached && phase == LiveRelayPlannerPhase::Live) {
        out.decision = LiveRelayPlannerDecision::Keep;
        return out;
      }
      out.decision = LiveRelayPlannerDecision::Transition;
      if (ctx.has_relay_hint) {
        out.next = LiveRelayPlannerPhase::Attaching;
      } else {
        out.next = LiveRelayPlannerPhase::WaitingAttach;
      }
      return out;

    case LiveRelayPlannerEvent::SoftMigrateRequested:
      if (!ctx.should_arm_relay && !ctx.allows_relay_path && phase == LiveRelayPlannerPhase::Idle) {
        out.decision = LiveRelayPlannerDecision::Ignore;
        return out;
      }
      if (ctx.soft_migrate_in_flight && phase == LiveRelayPlannerPhase::Migrating) {
        out.decision = LiveRelayPlannerDecision::Keep;
        return out;
      }
      out.decision = LiveRelayPlannerDecision::Transition;
      out.next = LiveRelayPlannerPhase::Migrating;
      return out;

    case LiveRelayPlannerEvent::RelayAttachInbound:
      if (!ctx.allows_relay_path && !(ctx.direct_failed && ctx.should_arm_relay)) {
        out.decision = LiveRelayPlannerDecision::Ignore;
        return out;
      }
      if (phase == LiveRelayPlannerPhase::Live && ctx.relay_attached) {
        out.decision = LiveRelayPlannerDecision::Keep;
        return out;
      }
      out.decision = LiveRelayPlannerDecision::Transition;
      out.next = LiveRelayPlannerPhase::Attaching;
      return out;

    case LiveRelayPlannerEvent::AttachSucceeded:
      if (phase == LiveRelayPlannerPhase::Idle || phase == LiveRelayPlannerPhase::Stopping) {
        out.decision = LiveRelayPlannerDecision::Ignore;
        return out;
      }
      out.decision = LiveRelayPlannerDecision::Transition;
      out.next = LiveRelayPlannerPhase::Live;
      return out;

    case LiveRelayPlannerEvent::AttachFailed:
    case LiveRelayPlannerEvent::AttachWaitExpired:
    case LiveRelayPlannerEvent::RelayRefuse:
      if (phase == LiveRelayPlannerPhase::Idle) {
        out.decision = LiveRelayPlannerDecision::Ignore;
        return out;
      }
      out.decision = LiveRelayPlannerDecision::Transition;
      out.next = LiveRelayPlannerPhase::Idle;
      return out;
  }

  out.decision = LiveRelayPlannerDecision::Ignore;
  return out;
}

} // namespace pbr

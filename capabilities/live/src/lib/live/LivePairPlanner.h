#pragma once

#include <cstdint>
#include <string>

namespace pbr {

/** Direct planner phases (V039) — CallDirectPath owns Apply. */
enum class LivePairPlannerPhase : uint8_t {
  Idle = 0,
  Arming,
  KeyWait,
  Connecting,
  Live,
  DegradedTxOnly,
  Stopping,
  /** k4: the call lost its last path; the transport waits for a new one (reconnect window). */
  Reconnecting,
};

enum class LivePairPlannerEvent : uint8_t {
  ScheduleOfferer = 0,
  ScheduleAnswerer,
  KeyReady,
  KeyTimeout,
  ConnectSucceeded,
  ConnectFailed,
  TxOnlyGraceExpired,
  CircuitEscalated,
  ReleaseTransport,
  Stop,
  /** k3: the live call's media moved to another path (make-before-break); the phase is kept. */
  PathMigrated,
  /** k4: the call lost its last path (no standby) — reconnect window. */
  PathLost,
  /** K014: the call was connected and lost its media for good (LiveTransportErr::Dropped): never ConnectFailed. */
  Dropped,
};

enum class LivePairPlannerDecision : uint8_t {
  Transition = 0,
  Keep,
  Ignore,
};

struct LivePairPlannerApplyContext {
  bool allows_pair_path = false;
  bool media_live_same_call = false;
  bool peer_nonempty = false;
  bool has_media_key = false;
  bool stopping = false;
};

struct LivePairPlannerPhaseOutcome {
  LivePairPlannerDecision decision = LivePairPlannerDecision::Ignore;
  LivePairPlannerPhase next = LivePairPlannerPhase::Idle;
};

inline const char* LivePairPlannerPhaseName(LivePairPlannerPhase p) {
  switch (p) {
    case LivePairPlannerPhase::Idle:
      return "Idle";
    case LivePairPlannerPhase::Arming:
      return "Arming";
    case LivePairPlannerPhase::KeyWait:
      return "KeyWait";
    case LivePairPlannerPhase::Connecting:
      return "Connecting";
    case LivePairPlannerPhase::Live:
      return "Live";
    case LivePairPlannerPhase::DegradedTxOnly:
      return "DegradedTxOnly";
    case LivePairPlannerPhase::Stopping:
      return "Stopping";
    case LivePairPlannerPhase::Reconnecting:
      return "Reconnecting";
  }
  return "?";
}

inline const char* LivePairPlannerEventName(LivePairPlannerEvent ev) {
  switch (ev) {
    case LivePairPlannerEvent::ScheduleOfferer:
      return "ScheduleOfferer";
    case LivePairPlannerEvent::ScheduleAnswerer:
      return "ScheduleAnswerer";
    case LivePairPlannerEvent::KeyReady:
      return "KeyReady";
    case LivePairPlannerEvent::KeyTimeout:
      return "KeyTimeout";
    case LivePairPlannerEvent::ConnectSucceeded:
      return "ConnectSucceeded";
    case LivePairPlannerEvent::ConnectFailed:
      return "ConnectFailed";
    case LivePairPlannerEvent::TxOnlyGraceExpired:
      return "TxOnlyGraceExpired";
    case LivePairPlannerEvent::CircuitEscalated:
      return "CircuitEscalated";
    case LivePairPlannerEvent::ReleaseTransport:
      return "ReleaseTransport";
    case LivePairPlannerEvent::Stop:
      return "Stop";
    case LivePairPlannerEvent::PathMigrated:
      return "PathMigrated";
    case LivePairPlannerEvent::PathLost:
      return "PathLost";
    case LivePairPlannerEvent::Dropped:
      return "Dropped";
  }
  return "?";
}

/**
 * Pure Direct planner table (V039). Effects stay in CallDirectPath::Apply.
 * Status Direct* is required for Schedule/Key/Connect progress; Stop/Release always allowed.
 */
inline LivePairPlannerPhaseOutcome DecideLivePairPlannerPhase(LivePairPlannerPhase phase, LivePairPlannerEvent ev,
                                                              const LivePairPlannerApplyContext& ctx) {
  LivePairPlannerPhaseOutcome out;
  out.next = phase;

  if (ctx.stopping && ev != LivePairPlannerEvent::Stop && ev != LivePairPlannerEvent::ReleaseTransport) {
    out.decision = LivePairPlannerDecision::Ignore;
    return out;
  }

  switch (ev) {
    case LivePairPlannerEvent::PathMigrated:
      // Only a call with media has a path to move. Live stays Live; a TX-only call that moved
      // (make-before-break escalation, k3-4) is Live again on its new path.
      if (phase == LivePairPlannerPhase::Live) {
        out.decision = LivePairPlannerDecision::Keep;
        out.next = phase;
      } else if (phase == LivePairPlannerPhase::DegradedTxOnly || phase == LivePairPlannerPhase::Reconnecting) {
        out.decision = LivePairPlannerDecision::Transition;
        out.next = LivePairPlannerPhase::Live;
      } else {
        out.decision = LivePairPlannerDecision::Ignore;
        out.next = phase;
      }
      return out;

    case LivePairPlannerEvent::PathLost:
      if (phase == LivePairPlannerPhase::Live || phase == LivePairPlannerPhase::DegradedTxOnly) {
        out.decision = LivePairPlannerDecision::Transition;
        out.next = LivePairPlannerPhase::Reconnecting;
      } else {
        out.decision = LivePairPlannerDecision::Ignore;
        out.next = phase;
      }
      return out;

    case LivePairPlannerEvent::Stop:
      if (phase == LivePairPlannerPhase::Idle) {
        out.decision = LivePairPlannerDecision::Keep;
        return out;
      }
      out.decision = LivePairPlannerDecision::Transition;
      out.next = LivePairPlannerPhase::Idle;
      return out;

    case LivePairPlannerEvent::ReleaseTransport:
      // SoftMigrate: drop stream; capture may stay up — planner returns to Idle for Direct path.
      if (phase == LivePairPlannerPhase::Idle) {
        out.decision = LivePairPlannerDecision::Keep;
        return out;
      }
      out.decision = LivePairPlannerDecision::Transition;
      out.next = LivePairPlannerPhase::Idle;
      return out;

    case LivePairPlannerEvent::ScheduleOfferer:
    case LivePairPlannerEvent::ScheduleAnswerer:
      if (!ctx.allows_pair_path) {
        out.decision = LivePairPlannerDecision::Ignore;
        return out;
      }
      if (ctx.media_live_same_call &&
          (phase == LivePairPlannerPhase::Live || phase == LivePairPlannerPhase::Connecting ||
           phase == LivePairPlannerPhase::DegradedTxOnly)) {
        out.decision = LivePairPlannerDecision::Keep;
        return out;
      }
      if (!ctx.peer_nonempty) {
        out.decision = LivePairPlannerDecision::Ignore;
        return out;
      }
      out.decision = LivePairPlannerDecision::Transition;
      out.next = LivePairPlannerPhase::Arming;
      return out;

    case LivePairPlannerEvent::KeyReady:
      if (phase != LivePairPlannerPhase::KeyWait && phase != LivePairPlannerPhase::Arming &&
          phase != LivePairPlannerPhase::Idle) {
        if (phase == LivePairPlannerPhase::Connecting || phase == LivePairPlannerPhase::Live) {
          out.decision = LivePairPlannerDecision::Keep;
          return out;
        }
        out.decision = LivePairPlannerDecision::Ignore;
        return out;
      }
      if (!ctx.allows_pair_path) {
        out.decision = LivePairPlannerDecision::Ignore;
        return out;
      }
      out.decision = LivePairPlannerDecision::Transition;
      out.next = LivePairPlannerPhase::Connecting;
      return out;

    case LivePairPlannerEvent::KeyTimeout:
      if (phase != LivePairPlannerPhase::KeyWait && phase != LivePairPlannerPhase::Arming) {
        out.decision = LivePairPlannerDecision::Ignore;
        return out;
      }
      out.decision = LivePairPlannerDecision::Transition;
      out.next = LivePairPlannerPhase::Idle;
      return out;

    case LivePairPlannerEvent::ConnectSucceeded:
      if (phase != LivePairPlannerPhase::Connecting && phase != LivePairPlannerPhase::Arming &&
          phase != LivePairPlannerPhase::DegradedTxOnly && phase != LivePairPlannerPhase::Live &&
          phase != LivePairPlannerPhase::Reconnecting) {
        out.decision = LivePairPlannerDecision::Ignore;
        return out;
      }
      if (!ctx.allows_pair_path && phase != LivePairPlannerPhase::Live) {
        out.decision = LivePairPlannerDecision::Ignore;
        return out;
      }
      out.decision = LivePairPlannerDecision::Transition;
      out.next = LivePairPlannerPhase::Live;
      return out;

    case LivePairPlannerEvent::ConnectFailed:
    case LivePairPlannerEvent::Dropped:
      if (phase == LivePairPlannerPhase::Idle || phase == LivePairPlannerPhase::Stopping) {
        out.decision = LivePairPlannerDecision::Ignore;
        return out;
      }
      out.decision = LivePairPlannerDecision::Transition;
      out.next = LivePairPlannerPhase::Idle;
      return out;

    case LivePairPlannerEvent::TxOnlyGraceExpired:
      if (phase != LivePairPlannerPhase::Live) {
        out.decision = LivePairPlannerDecision::Ignore;
        return out;
      }
      out.decision = LivePairPlannerDecision::Transition;
      out.next = LivePairPlannerPhase::DegradedTxOnly;
      return out;

    case LivePairPlannerEvent::CircuitEscalated:
      if (phase != LivePairPlannerPhase::DegradedTxOnly && phase != LivePairPlannerPhase::Live) {
        out.decision = LivePairPlannerDecision::Ignore;
        return out;
      }
      out.decision = LivePairPlannerDecision::Transition;
      out.next = LivePairPlannerPhase::Connecting;
      return out;
  }

  out.decision = LivePairPlannerDecision::Ignore;
  return out;
}

/** After Arming: answerer without key → KeyWait; else Connecting. */
inline LivePairPlannerPhase PairPlannerPhaseAfterArm(bool offerer, bool has_media_key) {
  if (!offerer && !has_media_key) {
    return LivePairPlannerPhase::KeyWait;
  }
  return LivePairPlannerPhase::Connecting;
}

/**
 * What is known when a call's connect sequence has given up (B44). A failed connection leaves the
 * call open: the call shows Failed, and a later connection for it — the peer's retry, or ours —
 * reconnects it (PeerReconnected). Only closing (either side) ends the call.
 */
struct LiveConnectFailureFacts {
  /** Direct media is up anyway (the peer's own redial / hello landed). */
  bool direct_media_ready = false;
  /** The peer's hello is mid-handshake on an inbound bundle. */
  bool inbound_in_progress = false;
  /** The one hello grace was already given. */
  bool hello_grace_used = false;
};

enum class LiveConnectFailureDecision {
  /** Direct media is up: commit Connected. */
  Commit,
  /** Hold the failure one short grace for the peer's hello in progress. */
  WaitForHello,
  /** Show Failed; the call stays open (Retry / the peer's connection can still reconnect it). */
  Fail,
};

inline LiveConnectFailureDecision DecideConnectFailure(const LiveConnectFailureFacts& f) {
  if (f.direct_media_ready) {
    return LiveConnectFailureDecision::Commit;
  }
  if (f.inbound_in_progress && !f.hello_grace_used) {
    return LiveConnectFailureDecision::WaitForHello;
  }
  return LiveConnectFailureDecision::Fail;
}

} // namespace pbr

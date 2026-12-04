#include "lib/live/LivePairSessionLogic.h"

namespace pbr {

LivePairSessionPhaseOutcome DecideLivePairSessionPhase(LivePairSessionPhase phase, LivePairSessionEvent ev,
                                                       const LivePairSessionApplyContext& ctx) {
  LivePairSessionPhaseOutcome out;
  switch (ev) {
    case LivePairSessionEvent::ConnectRequested:
      out.decision = LivePairSessionPhaseDecision::Transition;
      out.next = LivePairSessionPhase::Dialing;
      return out;

    case LivePairSessionEvent::OpenStreamOk:
      if (phase == LivePairSessionPhase::Dialing) {
        out.decision = LivePairSessionPhaseDecision::Transition;
        out.next = LivePairSessionPhase::HelloOutbound;
        return out;
      }
      // Inbound hello failed while Connect waiter still live — resume outbound.
      if (phase == LivePairSessionPhase::Idle && ctx.connect_waiter_active) {
        out.decision = LivePairSessionPhaseDecision::Transition;
        out.next = LivePairSessionPhase::Dialing;
        return out;
      }
      // Dual-dial: outbound hello proceeds without stealing HelloInbound.
      if (phase == LivePairSessionPhase::HelloInbound) {
        out.decision = LivePairSessionPhaseDecision::Keep;
        out.next = phase;
        return out;
      }
      return out; // Ignore (Detaching / Idle without waiter / unexpected)

    case LivePairSessionEvent::OpenStreamFail:
      if (phase == LivePairSessionPhase::Dialing || phase == LivePairSessionPhase::HelloOutbound) {
        out.decision = LivePairSessionPhaseDecision::Transition;
        out.next = LivePairSessionPhase::Idle;
        return out;
      }
      return out;

    case LivePairSessionEvent::InboundStream:
      out.decision = LivePairSessionPhaseDecision::Transition;
      out.next = LivePairSessionPhase::HelloInbound;
      return out;

    case LivePairSessionEvent::HelloOk:
      if (phase == LivePairSessionPhase::HelloInbound) {
        out.decision = LivePairSessionPhaseDecision::Transition;
        out.next = LivePairSessionPhase::HelloInbound;
        return out;
      }
      if (phase == LivePairSessionPhase::HelloOutbound || phase == LivePairSessionPhase::Dialing) {
        out.decision = LivePairSessionPhaseDecision::Transition;
        out.next = LivePairSessionPhase::HelloOutbound;
        return out;
      }
      return out;

    case LivePairSessionEvent::HelloFail:
      if (phase == LivePairSessionPhase::HelloInbound) {
        out.decision = LivePairSessionPhaseDecision::Transition;
        out.next =
            (ctx.connect_waiter_active && !ctx.has_stream) ? LivePairSessionPhase::Dialing : LivePairSessionPhase::Idle;
        return out;
      }
      if (phase == LivePairSessionPhase::HelloOutbound || phase == LivePairSessionPhase::Dialing) {
        out.decision = LivePairSessionPhaseDecision::Transition;
        out.next = LivePairSessionPhase::Idle;
        return out;
      }
      return out;

    case LivePairSessionEvent::AdoptWon:
      out.decision = LivePairSessionPhaseDecision::Transition;
      out.next = LivePairSessionPhase::Adopting;
      return out;

    case LivePairSessionEvent::AdoptLost:
      if (phase == LivePairSessionPhase::HelloInbound) {
        out.decision = LivePairSessionPhaseDecision::Transition;
        out.next =
            (ctx.connect_waiter_active && !ctx.has_stream) ? LivePairSessionPhase::Dialing : LivePairSessionPhase::Idle;
        return out;
      }
      if (phase == LivePairSessionPhase::HelloOutbound || phase == LivePairSessionPhase::Dialing) {
        out.decision = LivePairSessionPhaseDecision::Transition;
        out.next = LivePairSessionPhase::Idle;
        return out;
      }
      return out;

    case LivePairSessionEvent::DuplexStarted:
      if (phase == LivePairSessionPhase::Adopting || phase == LivePairSessionPhase::HelloOutbound ||
          phase == LivePairSessionPhase::HelloInbound) {
        out.decision = LivePairSessionPhaseDecision::Transition;
        out.next = LivePairSessionPhase::MediaReady;
        return out;
      }
      if (phase == LivePairSessionPhase::MediaReady) {
        out.decision = LivePairSessionPhaseDecision::Keep;
        out.next = phase;
        return out;
      }
      return out;

    case LivePairSessionEvent::ConnectTimeout:
      if (phase == LivePairSessionPhase::Dialing || phase == LivePairSessionPhase::HelloOutbound) {
        out.decision = LivePairSessionPhaseDecision::Transition;
        out.next = LivePairSessionPhase::Idle;
        return out;
      }
      return out;

    case LivePairSessionEvent::DetachRequested:
      // Late outbound abort (settled mid-hello) — Idle without full DetachLocked teardown.
      // MediaReady / Adopting teardown uses DetachLocked → SetPhase(Detaching→Idle).
      if (phase == LivePairSessionPhase::Dialing || phase == LivePairSessionPhase::HelloOutbound) {
        out.decision = LivePairSessionPhaseDecision::Transition;
        out.next = LivePairSessionPhase::Idle;
        return out;
      }
      out.decision = LivePairSessionPhaseDecision::Keep;
      out.next = phase;
      return out;

    case LivePairSessionEvent::DuplexEof:
    case LivePairSessionEvent::DuplexError:
    case LivePairSessionEvent::ConnectSuperseded:
    case LivePairSessionEvent::HandlerCleared:
      // Compound effects live in Fail / DetachLocked / ClearInboundHandler.
      out.decision = LivePairSessionPhaseDecision::Keep;
      out.next = phase;
      return out;
  }
  return out;
}

bool LiveFailNotifySuppressed(LivePairSessionPhase phase) {
  return phase == LivePairSessionPhase::Idle || phase == LivePairSessionPhase::Detaching;
}

bool LocalWinsPairGlare(const std::string& local_peer_id, const std::string& remote_peer_id) {
  if (local_peer_id.empty() || remote_peer_id.empty()) {
    // Without both identities, claiming a win makes dual-dial RejectGlare on both sides.
    return false;
  }
  return local_peer_id > remote_peer_id;
}

bool LocalWinsPairGlareForRoles(const bool local_offerer, const bool remote_offerer, const std::string& local_peer_id,
                                const std::string& remote_peer_id) {
  if (local_offerer != remote_offerer) {
    return local_offerer;
  }
  return LocalWinsPairGlare(local_peer_id, remote_peer_id);
}

} // namespace pbr

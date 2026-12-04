#include "lib/live/LiveBundleLogic.h"

namespace pbr {

LiveInboundHelloDecision DecideLiveInboundHello(const LiveInboundHelloContext& ctx) {
  if (ctx.from_another_peer) {
    return LiveInboundHelloDecision::RejectPeer;
  }
  if (ctx.other_bundle_busy) {
    return LiveInboundHelloDecision::RejectBusy;
  }
  switch (ctx.phase) {
    case LiveBundlePhase::MediaReady:
    case LiveBundlePhase::AwaitingMedia:
    case LiveBundlePhase::InboundHello:
    case LiveBundlePhase::Closing:
      return LiveInboundHelloDecision::RejectBusy;
    case LiveBundlePhase::OutboundHello:
      // Simultaneous open: exactly one side must win. local_wins_glare is role-aware and
      // antisymmetric (LocalWinsPairGlareForRoles). The old rule let an answerer always yield
      // and an offerer with the lower PeerId yield too — both yielded, both bundles closed.
      if (ctx.local_wins_glare) {
        return LiveInboundHelloDecision::RejectGlare;
      }
      // Loser (or outbound not bound yet): accept inbound and drop any provisional outbound.
      return LiveInboundHelloDecision::AcceptAndYield;
    case LiveBundlePhase::Idle:
      return LiveInboundHelloDecision::Accept;
  }
  return LiveInboundHelloDecision::RejectBusy;
}

LiveHelloAckDecision DecideLiveHelloAck(const LiveHelloAckContext& ctx) {
  if (!ctx.from_outbound_control) {
    return LiveHelloAckDecision::IgnoreStale;
  }
  if (ctx.phase == LiveBundlePhase::InboundHello || ctx.phase == LiveBundlePhase::Idle ||
      ctx.phase == LiveBundlePhase::Closing || ctx.phase == LiveBundlePhase::MediaReady) {
    return LiveHelloAckDecision::IgnoreStale;
  }
  if (ctx.phase != LiveBundlePhase::OutboundHello && ctx.phase != LiveBundlePhase::AwaitingMedia) {
    return LiveHelloAckDecision::IgnoreStale;
  }
  if (ctx.ack_ok) {
    return LiveHelloAckDecision::ProceedToMedia;
  }
  // Dual-dial: peer may RejectGlare our outbound even when identities were briefly unknown.
  // Yield so inbound adopt can proceed instead of failing the leg.
  if (ctx.phase == LiveBundlePhase::OutboundHello && ctx.offerer) {
    return LiveHelloAckDecision::YieldOutbound;
  }
  return LiveHelloAckDecision::Fail;
}

LiveChannelCloseAction RouteLiveChannelClose(const LiveChannelCloseInput& in) {
  if (in.placeholder) {
    return LiveChannelCloseAction::DropPlaceholder;
  }
  switch (in.slot) {
    case LivePathSlot::Candidate:
      return LiveChannelCloseAction::AbandonCandidate;
    case LivePathSlot::Retiring:
      return LiveChannelCloseAction::DropRetiring;
    case LivePathSlot::Standby:
      return LiveChannelCloseAction::DropStandby;
    case LivePathSlot::Active:
      break;
  }
  // K014: whoever closed it — the peer's hang-up comes as `bye` first (the leg is gone by its close).
  if (in.phase == LiveBundlePhase::MediaReady && !in.local_cancel) {
    return LiveChannelCloseAction::ActivePathClosed;
  }
  if (in.phase == LiveBundlePhase::Idle) {
    return LiveChannelCloseAction::Ignore;
  }
  if (in.local_cancel || in.phase == LiveBundlePhase::Closing) {
    return LiveChannelCloseAction::TearDownQuietly;
  }
  // Dual-dial: the peer abandoned its outbound (our inbound) after we won glare, or we rejected it —
  // the winning outbound control stays.
  if (in.role == LiveChannelRole::InboundControl && in.phase == LiveBundlePhase::OutboundHello) {
    return LiveChannelCloseAction::DropInboundControl;
  }
  // Any other channel of a connecting leg closing fails it; the peer closing it is reported.
  return in.remote_terminal ? LiveChannelCloseAction::TearDownReported : LiveChannelCloseAction::TearDownQuietly;
}

LivePairSessionPhase LiveBundlePhaseToSessionPhase(const LiveBundlePhase phase) {
  switch (phase) {
    case LiveBundlePhase::Idle:
      return LivePairSessionPhase::Idle;
    case LiveBundlePhase::OutboundHello:
      return LivePairSessionPhase::HelloOutbound;
    case LiveBundlePhase::InboundHello:
      return LivePairSessionPhase::HelloInbound;
    case LiveBundlePhase::AwaitingMedia:
      return LivePairSessionPhase::Adopting;
    case LiveBundlePhase::MediaReady:
      return LivePairSessionPhase::MediaReady;
    case LiveBundlePhase::Closing:
      return LivePairSessionPhase::Detaching;
  }
  return LivePairSessionPhase::Idle;
}

LiveLinkPhase LiveBundlePhaseToLinkPhase(const LiveBundlePhase phase) {
  switch (phase) {
    case LiveBundlePhase::Idle:
    case LiveBundlePhase::Closing:
      return LiveLinkPhase::Closed;
    case LiveBundlePhase::OutboundHello:
    case LiveBundlePhase::InboundHello:
      return LiveLinkPhase::ControlHello;
    case LiveBundlePhase::AwaitingMedia:
      return LiveLinkPhase::AwaitingMedia;
    case LiveBundlePhase::MediaReady:
      return LiveLinkPhase::MediaReady;
  }
  return LiveLinkPhase::Closed;
}

bool LiveBundlePhaseIsActive(const LiveBundlePhase phase) {
  return phase != LiveBundlePhase::Idle && phase != LiveBundlePhase::Closing;
}

bool ShouldFailOverToStandby(const LiveFailoverInput& in) {
  if (!in.have_standby || !in.standby_link_alive) {
    return false;
  }
  if (in.peer_heartbeats && in.standby_silence_ms >= kLiveStandbyStaleMs) {
    return false;
  }
  if (in.active_link_lost) {
    return true;
  }
  return !in.awaiting_bye && in.peer_heartbeats && in.active_silence_ms >= kLiveActiveSilenceFailoverMs &&
         in.since_failover_ms >= kLiveFailoverHoldDownMs;
}

bool ShouldEnterPathLost(const LiveFailoverInput& in) {
  if (ShouldFailOverToStandby(in)) {
    return false;
  }
  if (in.active_link_lost) {
    return true;
  }
  return !in.awaiting_bye && in.peer_heartbeats && in.active_silence_ms >= kLiveActiveSilenceLostMs &&
         in.since_failover_ms >= kLiveFailoverHoldDownMs;
}

LiveActiveCloseAction DecideLiveActiveClose(const LiveActiveCloseInput& in) {
  if (in.role == LiveChannelRole::Media && in.remote_close && in.control_open) {
    return LiveActiveCloseAction::AwaitControl;
  }
  if (in.retiring_alive) {
    return LiveActiveCloseAction::FallBackToRetiring;
  }
  if (in.standby_alive) {
    return LiveActiveCloseAction::FailOverToStandby;
  }
  return LiveActiveCloseAction::PathLost;
}

bool LiveSeqWindow::Accept(const uint32_t seq) {
  const auto anchor = [&]() {
    have_ = true;
    highest_ = seq;
    seen_.reset();
    seen_.set(0);
    return true;
  };
  if (!have_) {
    return anchor();
  }
  if (seq > highest_) {
    const uint32_t shift = seq - highest_;
    if (shift >= kWindow) {
      seen_.reset();
    } else {
      seen_ <<= shift;
    }
    seen_.set(0);
    highest_ = seq;
    return true;
  }
  const uint32_t behind = highest_ - seq;
  if (behind >= kWindow) {
    return anchor(); // far behind: the sender restarted its seq
  }
  if (seen_.test(behind)) {
    return false;
  }
  seen_.set(behind);
  return true;
}

LiveRetiringAction DecideLiveRetiring(const LiveRetiringInput& in) {
  if (in.link_lost || in.since_switch_ms >= kLiveRetireAbandonMs) {
    return LiveRetiringAction::Drop;
  }
  if (in.drove_switch && !in.release_sent && in.can_send && in.since_switch_ms >= kLiveRetireAfterSwitchMs &&
      (in.rx_since_switch || in.since_switch_ms >= kLiveRetireAtMostMs)) {
    return LiveRetiringAction::SendRelease;
  }
  return LiveRetiringAction::Keep;
}

} // namespace pbr

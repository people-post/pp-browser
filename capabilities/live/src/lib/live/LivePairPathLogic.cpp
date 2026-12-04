#include "lib/live/LivePairPathLogic.h"

#include "lib/live/LivePlannerSelectLogic.h"

#include "common/PbrCompat.h"

namespace pbr {

PairHealthAction DecidePairHealth(const PairHealthInput& in) {
  if (in.already_failed || !in.engine_running || in.relay_in_flight || in.connect_in_flight || in.peer_ended) {
    return PairHealthAction::None;
  }
  if (in.direct_ready && in.media_connected) {
    return PairHealthAction::Healthy;
  }
  if (in.direct_was_connected && !in.direct_ready) {
    // A call that was connected is never "connect timed out": its leg reports how it ended, and a
    // call carried by (or moving onto) the hop, or a group's, is the hop's to judge.
    if (in.relay_attached || in.relay_expected || ShouldArmRelayPlanner(in.n_joined)) {
      return PairHealthAction::None;
    }
    return in.stream_gone_ms >= kPairStreamGoneGraceMs ? PairHealthAction::Dropped : PairHealthAction::None;
  }
  if (!in.has_call) {
    return PairHealthAction::None;
  }
  if (in.direct_ready) {
    return PairHealthAction::HealConnected; // the stream came up before it was committed
  }
  if (ShouldArmRelayPlanner(in.n_joined) || in.started_at_ms <= 0) {
    return PairHealthAction::None; // a group call's media is the hop's to judge
  }
  return in.now_ms - in.started_at_ms >= in.timeout_ms ? PairHealthAction::TimedOut : PairHealthAction::None;
}

BundleFailureAction DecideBundleFailure(const BundleFailureInput& in) {
  if (!in.engine_call || (in.direct_ready && in.media_connected)) {
    return BundleFailureAction::Ignore;
  }
  // SoftMigrate swaps the send to the hop but leaves the 1:1 stream until it is released: its
  // teardown must not fail a call the hop carries.
  if (in.relay_attached && in.media_connected) {
    return BundleFailureAction::CarriedByRelay;
  }
  // PreferLocal releases the 1:1 stream while capture stays up and the attach may still lag.
  if (in.relay_pending || (in.soft_close && in.engine_running && in.media_connected)) {
    return BundleFailureAction::AwaitRelay;
  }
  return BundleFailureAction::Fail;
}

NetworkChangeAction DecideOnNetworkChange(const LivePairPlannerPhase phase, const bool on_relay, const bool offerer) {
  if (phase == LivePairPlannerPhase::Reconnecting) {
    return NetworkChangeAction::Reanchor;
  }
  // Live on a direct path: if it died with the old network, the transport fails over to the
  // standby or reports the path lost.
  if (phase == LivePairPlannerPhase::Live && on_relay && offerer) {
    return NetworkChangeAction::RestartDirectUpgrade;
  }
  return NetworkChangeAction::None;
}

bool ShouldArmDirectUpgrade(const PathKeepingInput& in) {
  return in.offerer && in.has_call && in.on_relay && !in.already_for_call && in.policy_upgrade_to_direct;
}

bool ShouldArmRelayStandby(const PathKeepingInput& in) {
  return in.offerer && in.has_call && !in.on_relay && !in.already_for_call && in.has_circuit_reach &&
         in.policy_relay_standby;
}

std::optional<int> RetryDelayMs(const std::span<const int> delays, const int attempt) {
  if (attempt < 0 || static_cast<size_t>(attempt) >= delays.size()) {
    return std::nullopt;
  }
  return delays[static_cast<size_t>(attempt)];
}

} // namespace pbr

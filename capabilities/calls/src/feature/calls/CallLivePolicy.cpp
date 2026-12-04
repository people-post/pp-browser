#include "feature/calls/CallLivePolicy.h"

#include "feature/calls/CallHopRanking.h"
#include "lib/calls/CallHopAttachLogic.h"
#include "lib/calls/CallParticipantLiveness.h"
#include "lib/live/LivePairPathLogic.h"
#include "lib/pricing/InitiationPricing.h"

#include <span>

#include "common/PbrCompat.h"

namespace pbr {

LivePathPolicy DecideCallPathPolicy(const MobilityClass local, const MobilityClass remote) {
  LivePathPolicy policy;
  const bool any_mobile = local == MobilityClass::Mobile || remote == MobilityClass::Mobile;
  const bool any_unknown = local == MobilityClass::Unknown || remote == MobilityClass::Unknown;
  if (any_mobile) {
    // A mobile end rebinds: a punched path dies with the next NAT mapping. The relay carries the
    // call; direct dialing still runs (a reachable peer needs no punch), but the circuit the call
    // anchors on is built beside it, not after the dial's budget (#577).
    policy.punch_at_start = false;
    policy.race_circuit_at_start = true;
    policy.upgrade_to_direct = false;
    policy.relay_role = LiveRelayRole::Anchor;
    policy.standby_priority = LiveStandbyPriority::High;
    return policy;
  }
  // Stationary / Unknown pairs punch (Unknown as Stationary); Unknown keeps a high standby priority.
  policy.standby_priority = any_unknown ? LiveStandbyPriority::High : LiveStandbyPriority::Low;
  return policy;
}

const CallLivePolicy& CallLivePolicy::Unbound() {
  static const CallLivePolicy unbound;
  return unbound;
}

LivePathPolicy CallLivePolicy::PathPolicy(const LiveSessionId& call_id) const {
  return path_policy_ ? path_policy_(call_id) : LivePathPolicy{};
}

bool CallLivePolicy::MayMigrate(const LiveSessionId& /*call_id*/, const LiveMigration move) const {
  // V050: a call's topology only moves up — a 1:1 call onto the group's hop at its third join, and the group to another
  // hop when its hop cannot serve a newcomer (full, or out of the newcomer's reach); never back to 1:1, even when only
  // two are left. Who moves, and when, stays calls' (the owner picks, V054).
  switch (move) {
    case LiveMigration::PairToRelay:
    case LiveMigration::RelayMove:
      return true;
    case LiveMigration::RelayToPair:
      return false;
  }
  return false;
}

std::vector<LiveRelayCandidate> CallLivePolicy::RelayCandidates(const LiveSessionId& /*call_id*/) const {
  // The device's ranking (contacts ∪ directory ∪ DHT ∪ seeds, durable relays first, V054); the group path orders them
  // for a pick (scope, its own Node on a confirmed LAN, the planned or named hop first: V035, V050).
  return ranking_ ? ranking_->Ranked() : std::vector<LiveRelayCandidate>{};
}

LiveQuoteGate CallLivePolicy::QuoteGate(const LiveSessionId& /*call_id*/) const {
  // Calls take only volunteer / free hops today (pricing: initiation pricing's relay gate).
  return [](const LiveRelayQuote& quote) -> Roe<void> { return InitiationPricing::CheckRelayQuotePayable(quote.rate); };
}

std::chrono::milliseconds CallLivePolicy::AttachWait(const LiveSessionId& /*call_id*/) const {
  // V021 / V025: a joiner waits this long for the hop's CallSfuAttach (it must outlast a multi-hop quote and attach).
  return std::chrono::milliseconds(kSfuAttachWaitDefaultMs);
}

namespace {

/** A schedule that gives up (k3, K003): attempt n after `waits[n - 1]`, none past the list. */
LiveRecovery GivingUpAfter(const std::span<const int> waits) {
  LiveRecovery recovery;
  recovery.first_wait = std::chrono::milliseconds(waits.front());
  recovery.quick_attempts = static_cast<int>(waits.size());
  for (size_t i = 1; i < waits.size(); ++i) {
    recovery.backoff.push_back(std::chrono::milliseconds(waits[i]));
  }
  return recovery; // no steady pace: after the last miss, nothing more
}

} // namespace

LiveRecovery CallLivePolicy::Recovery(const LiveSessionId& /*call_id*/, const LiveLoss loss) const {
  switch (loss) {
    case LiveLoss::PairPath: {
      // k4 / K014: at once when the path is lost, then every 2 s while the reconnect window lasts (the leg's window
      // ends it); K012: after a network change, once the links settle.
      LiveRecovery recovery;
      recovery.steady_retry = kPairReanchorRetry;
      recovery.after_network_move = kPairNetworkSettle;
      return recovery;
    }
    case LiveLoss::PairDirect:
      // k3 / K013: a relayed call's offerer punches for a direct link 3, 20, 60 s apart, then stays on the relay.
      return GivingUpAfter(kDirectUpgradeDelaysMs);
    case LiveLoss::PairStandby:
      // K003 / K013: a direct call's offerer asks a relayed standby 5, 20, 60 s apart, then a lost path re-anchors.
      return GivingUpAfter(kRelayStandbyDelaysMs);
    case LiveLoss::RelaySeat:
      break;
  }
  // A guest's relay seat (V067's hop; lab group_call_on_the_road).
  LiveRecovery recovery;
  recovery.quick_attempts = kGuestReattachQuickAttempts;
  for (int n = 1; n <= kGuestReattachQuickAttempts; ++n) {
    recovery.backoff.push_back(kGuestReattachBackoffStep * n);
  }
  recovery.steady_retry = kGuestReattachSlowRetry;
  return recovery;
}

LiveLivenessWindows CallLivePolicy::Liveness(const LiveSessionId& /*call_id*/) const {
  return CallLivenessWindows(); // V067
}

} // namespace pbr

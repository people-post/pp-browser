#include "feature/calls/CallLivePolicy.h"

#include "feature/calls/CallHopRanking.h"
#include "lib/calls/CallHopAttachLogic.h"
#include "lib/calls/CallParticipantLiveness.h"
#include "lib/pricing/InitiationPricing.h"

#include "common/PbrCompat.h"

namespace pbr {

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
    case LiveMigration::PairToHop:
    case LiveMigration::RelayMove:
      return true;
    case LiveMigration::HopToPair:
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

LiveRecovery CallLivePolicy::Recovery(const LiveSessionId& /*call_id*/, const LiveLoss /*loss*/) const {
  // The one loss a call recovers through live today: a guest's relay seat (the 1:1 path's are S4c's).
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

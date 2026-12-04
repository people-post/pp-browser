#pragma once

#include "feature/live/ILivePolicy.h"

#include <chrono>
#include <functional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr::live_testing {

/**
 * A product's policy as a test writes it (ILivePolicy): each answer a field the test sets, the same for every session
 * unless a function says otherwise, and each ask recorded (`asks`: "<what> <session>"). Owner only, as the port is;
 * the gate it hands out holds a copy of `quote_gate`.
 */
class FakeLivePolicy final : public ILivePolicy {
public:
  /** The pair's path policy per session (empty: `LivePathPolicy{}`); a function so a test can flip it mid-call. */
  std::function<LivePathPolicy(const LiveSessionId&)> path_policy;
  bool pair_to_relay = true;
  bool relay_to_pair = false;
  bool relay_move = true;
  std::vector<LiveRelayCandidate> relay_candidates;
  /** Empty: every quote accepted. */
  LiveQuoteGate quote_gate;
  std::chrono::milliseconds attach_wait{0};
  /** Every loss's recovery, unless `recovery_for` answers per loss. */
  LiveRecovery recovery;
  std::function<LiveRecovery(LiveLoss)> recovery_for;
  LiveLivenessWindows liveness;
  mutable std::vector<std::string> asks;

  LivePathPolicy PathPolicy(const LiveSessionId& session) const override {
    Ask("PathPolicy", session);
    return path_policy ? path_policy(session) : LivePathPolicy{};
  }
  bool MayMigrate(const LiveSessionId& session, const LiveMigration move) const override {
    Ask("MayMigrate", session);
    switch (move) {
      case LiveMigration::PairToRelay:
        return pair_to_relay;
      case LiveMigration::RelayToPair:
        return relay_to_pair;
      case LiveMigration::RelayMove:
        return relay_move;
    }
    return false;
  }
  std::vector<LiveRelayCandidate> RelayCandidates(const LiveSessionId& session) const override {
    Ask("RelayCandidates", session);
    return relay_candidates;
  }
  LiveQuoteGate QuoteGate(const LiveSessionId& session) const override {
    Ask("QuoteGate", session);
    if (quote_gate) {
      return quote_gate;
    }
    return [](const LiveRelayQuote&) -> Roe<void> { return {}; };
  }
  std::chrono::milliseconds AttachWait(const LiveSessionId& session) const override {
    Ask("AttachWait", session);
    return attach_wait;
  }
  LiveRecovery Recovery(const LiveSessionId& session, const LiveLoss loss) const override {
    Ask("Recovery", session);
    return recovery_for ? recovery_for(loss) : recovery;
  }
  LiveLivenessWindows Liveness(const LiveSessionId& session) const override {
    Ask("Liveness", session);
    return liveness;
  }

private:
  void Ask(const char* what, const LiveSessionId& session) const { asks.push_back(std::string(what) + " " + session); }
};

} // namespace pbr::live_testing

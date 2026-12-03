#pragma once

#include "feature/live/ILivePolicy.h"
#include "lib/live/LiveMobility.h"
#include "lib/live/LivePathPolicy.h"

#include <chrono>
#include <functional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

class CallHopRanking;

/**
 * Calls' answers to live's `ILivePolicy` (live-sessions S4, LS001: the mechanism live's, the choices the product's):
 * what a call's live session may do, from calls' decisions — the pair's path policy (K013, privacy T1), topology moves
 * (V050), the relays a call could take (V054), the quote's payment gate (pricing), how long a joiner waits for the
 * hop's attach (V021 / V025), the guest reattach's pace and the participants' liveness windows (V067). One per device (`CallDevice` holds it), answering per call id; it outlives
 * every call's live session. Owner only (`kMediaSessionsOwner`); the quote gate it hands out holds nothing.
 */
/**
 * A call's pair path policy (call-path-resilience M6 / K013, K015): a function of the two mobility classes only — both
 * ends know both from `caps.mobility`, so both compute the same one. Unknown counts as Mobile for relay decisions and
 * as Stationary for punching (K004). Calls' decision (LS003 5); live holds the neutral LivePathPolicy it fills.
 */
LivePathPolicy DecideCallPathPolicy(MobilityClass local, MobilityClass remote);

class CallLivePolicy final : public ILivePolicy {
public:
  /**
   * A guest whose relay transport was lost reattaches at once, then after failed attempt n waits
   * `kGuestReattachBackoffStep` × n, for `kGuestReattachQuickAttempts` quick attempts; once they are spent it keeps
   * trying while the call is on the hop, every `kGuestReattachSlowRetry` (lab group_call_on_the_road: a phone out of
   * coverage comes back without its network moving).
   */
  static constexpr int kGuestReattachQuickAttempts = 3;
  static constexpr std::chrono::milliseconds kGuestReattachBackoffStep{400};
  static constexpr std::chrono::milliseconds kGuestReattachSlowRetry{3'000};
  /** K014: a 1:1 call's re-anchor that did not reach the peer tries again this often, for the whole reconnect window. */
  static constexpr std::chrono::milliseconds kPairReanchorRetry{2'000};
  /**
   * K012: after a network change a reconnecting 1:1 call re-anchors this long later, past Amp's 2 s probe of its
   * links (the links left are the ones that answered).
   */
  static constexpr std::chrono::milliseconds kPairNetworkSettle{2'500};

  /** Calls' answers with no device behind them (a harness's call media): no relays, the pair's default policy. */
  static const CallLivePolicy& Unbound();

  /** The pair's path policy for a call (the stack's: the two mobility classes, K013, narrowed by T1's audience). */
  using PathPolicySource = std::function<LivePathPolicy(const LiveSessionId& call_id)>;
  /** Where the pair's path policy comes from (unset: `LivePathPolicy{}`, as a 1:1 path without one had). */
  void SetPathPolicySource(PathPolicySource source) { path_policy_ = std::move(source); }
  /** The device's ranked hops (V054); null: none. It outlives this, or is unset first. */
  void SetRanking(const CallHopRanking* ranking) { ranking_ = ranking; }

  LivePathPolicy PathPolicy(const LiveSessionId& call_id) const override;
  bool MayMigrate(const LiveSessionId& call_id, LiveMigration move) const override;
  std::vector<LiveRelayCandidate> RelayCandidates(const LiveSessionId& call_id) const override;
  LiveQuoteGate QuoteGate(const LiveSessionId& call_id) const override;
  std::chrono::milliseconds AttachWait(const LiveSessionId& call_id) const override;
  LiveRecovery Recovery(const LiveSessionId& call_id, LiveLoss loss) const override;
  LiveLivenessWindows Liveness(const LiveSessionId& call_id) const override;

private:
  PathPolicySource path_policy_;
  const CallHopRanking* ranking_ = nullptr;
};

} // namespace pbr

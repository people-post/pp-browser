// live-sessions S4: calls' answers to live's policy port (CallLivePolicy, ILivePolicy) are today's decisions, each the
// value calls' paths read before the port: the pair policy (K013, privacy T1, through the stack's source), V050's
// moves, the device's hop ranking (V054), the quote's payment gate (pricing), the guest reattach's pace and V067's
// liveness windows, and how long a joiner waits for the hop's attach. A change of any is a decision first, then here.
#include "feature/calls/CallLivePolicy.h"
#include "feature/live/LivePairPathManager.h"

#include "feature/calls/CallHopRanking.h"
#include "feature/calls/CallHopRelayDeps.h"
#include "lib/calls/CallHopAttachLogic.h"
#include "lib/calls/CallParticipantLiveness.h"
#include "lib/live/LivePathPolicy.h"
#include "lib/pricing/InitiationPricing.h"
#include "core/people/ContactsStore.h"
#include "common/Utilities.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

using std::chrono::milliseconds;

void ExpectSamePathPolicy(const LivePathPolicy& got, const LivePathPolicy& want) {
  EXPECT_EQ(got.punch_at_start, want.punch_at_start);
  EXPECT_EQ(got.race_circuit_at_start, want.race_circuit_at_start);
  EXPECT_EQ(got.upgrade_to_direct, want.upgrade_to_direct);
  EXPECT_EQ(got.relay_role, want.relay_role);
  EXPECT_EQ(got.standby_priority, want.standby_priority);
  EXPECT_EQ(got.want_relay_standby, want.want_relay_standby);
  EXPECT_EQ(got.relay_only, want.relay_only);
}

TEST(CallLivePolicyTest, ThePairPolicyIsTheStacksForTheCall) {
  CallLivePolicy policy;
  // No source yet: the default policy a 1:1 path without one had (k6: a Stationary pair punches, upgrades, keeps a
  // relayed standby).
  ExpectSamePathPolicy(policy.PathPolicy("call:1"), LivePathPolicy{});

  // K013 / K015 from the two mobility classes, and T1's relay-only narrowing, as the stack's source decides them.
  std::vector<std::string> asked;
  policy.SetPathPolicySource([&asked](const LiveSessionId& call_id) {
    asked.push_back(call_id);
    const LivePathPolicy mobile = DecideCallPathPolicy(MobilityClass::Mobile, MobilityClass::Stationary);
    return call_id == "call:private" ? RelayOnlyPolicy(mobile) : mobile;
  });
  ExpectSamePathPolicy(policy.PathPolicy("call:1"),
                       DecideCallPathPolicy(MobilityClass::Mobile, MobilityClass::Stationary));
  ExpectSamePathPolicy(policy.PathPolicy("call:private"),
                       RelayOnlyPolicy(DecideCallPathPolicy(MobilityClass::Mobile, MobilityClass::Stationary)));
  EXPECT_EQ(asked, (std::vector<std::string>{"call:1", "call:private"})) << "asked per call";
  EXPECT_FALSE(policy.PathPolicy("call:1").upgrade_to_direct) << "K013: a Mobile pair never moves onto direct";
}

TEST(CallLivePolicyTest, ACallsTopologyOnlyMovesUp) {
  // V050: 1:1 → the group's hop at the third join, the group to another hop for a newcomer; never back to 1:1.
  const CallLivePolicy policy;
  EXPECT_TRUE(policy.MayMigrate("call:1", LiveMigration::PairToRelay));
  EXPECT_TRUE(policy.MayMigrate("call:1", LiveMigration::RelayMove));
  EXPECT_FALSE(policy.MayMigrate("call:1", LiveMigration::RelayToPair));
}

TEST(CallLivePolicyTest, TheRelayCandidatesAreTheDevicesHopRanking) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / ("pp_call_live_policy_" + util::GenerateUuid());
  std::filesystem::create_directories(dir);
  {
    ContactsStore contacts(dir.string());
    CallHopRanking ranking(contacts);
    CallHopMediaRelayDeps deps;
    deps.bootstrap_peers = {"/ip4/1.2.3.4/tcp/443/p2p/12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR"};
    deps.prefer_contacts = false;
    ranking.SetMediaRelayDeps(&deps);

    CallLivePolicy policy;
    EXPECT_TRUE(policy.RelayCandidates("call:1").empty()) << "no ranking: no relays (a harness)";
    policy.SetRanking(&ranking);
    const std::vector<LiveRelayCandidate> got = policy.RelayCandidates("call:1");
    const std::vector<mesh::MeshHopCandidate> want = ranking.Ranked();
    ASSERT_FALSE(want.empty());
    ASSERT_EQ(got.size(), want.size());
    for (size_t i = 0; i < want.size(); ++i) {
      EXPECT_EQ(got[i].peer_id, want[i].peer_id) << i;
      EXPECT_EQ(got[i].multiaddr, want[i].multiaddr) << i;
    }
    policy.SetRanking(nullptr);
  }
  std::filesystem::remove_all(dir);
}

TEST(CallLivePolicyTest, TheQuoteGateIsInitiationPricings) {
  // Calls take only volunteer / free hops today: the gate is pricing's, whatever the call.
  const LiveQuoteGate gate = CallLivePolicy().QuoteGate("call:1");
  for (const double rate : {0.0, 1.25}) {
    LiveRelayQuote quote;
    quote.rate = rate;
    const Roe<void> got = gate(quote);
    const Roe<void> want = InitiationPricing::CheckRelayQuotePayable(rate);
    EXPECT_EQ(static_cast<bool>(got), static_cast<bool>(want)) << rate;
    if (!want) {
      EXPECT_EQ(got.error().message, want.error().message) << rate;
    }
  }
}

TEST(CallLivePolicyTest, AGuestReattachesAtOnceThen400MsTimesNThenEvery3S) {
  // The guest reattach CallHopPath ran with literals before S4 (pinned by live_timing_pins_test and
  // HopOnTheSimulatorTest.AGuestReattachRunsAtOnceThenBacksOff400MsTimesNThenEvery3S): three quick attempts 400 and
  // 800 ms apart, then every 3 s once they are spent (since S4b's fix: no backoff before the slow pace). The third
  // entry (1.2 s) still serves an attempt that fails after a network move started the count over (its number 3 or
  // more, the count below the quick attempts): a quick backoff, as before.
  const LiveRecovery recovery = CallLivePolicy().Recovery("call:1", LiveLoss::RelaySeat);
  EXPECT_EQ(recovery.quick_attempts, 3);
  EXPECT_EQ(recovery.backoff, (std::vector<milliseconds>{milliseconds(400), milliseconds(800), milliseconds(1'200)}));
  for (int attempt = 1; attempt <= 10; ++attempt) {
    EXPECT_EQ(recovery.BackoffAfter(attempt), milliseconds(400 * std::min(attempt, 3))) << attempt;
  }
  EXPECT_EQ(recovery.steady_retry, milliseconds(3'000));
}

TEST(CallLivePolicyTest, ThePairsSchedulesAreTodays) {
  // Read by live's LivePairPathManager since live-sessions S4c (CallDirectPath's literals and lib/live's tables before;
  // pinned by live_timing_pins_test and PairOnTheSimulatorTest.AReconnectingCallsReanchorTriesAgain2sAfterAMiss).
  const CallLivePolicy policy;
  const auto waits = [](const LiveRecovery& recovery) {
    std::vector<int64_t> out;
    for (int attempt = 0;; ++attempt) {
      const std::optional<milliseconds> wait = LivePairPathManager::NextWait(recovery, attempt);
      if (!wait || attempt > 10) {
        return out;
      }
      out.push_back(wait->count());
    }
  };
  // k3 / K013: punches for a direct link 3, 20, 60 s apart, then the pair stays on the relay.
  EXPECT_EQ(waits(policy.Recovery("call:1", LiveLoss::PairDirect)), (std::vector<int64_t>{3'000, 20'000, 60'000}));
  // K003 / K013: asks for a relayed standby 5, 20, 60 s apart, then a lost path re-anchors.
  EXPECT_EQ(waits(policy.Recovery("call:1", LiveLoss::PairStandby)), (std::vector<int64_t>{5'000, 20'000, 60'000}));
  // k4 / K014: a re-anchor at once, then every 2 s (the reconnect window ends it); K012: 2.5 s after a network move.
  const LiveRecovery reanchor = policy.Recovery("call:1", LiveLoss::PairPath);
  EXPECT_EQ(reanchor.first_wait, milliseconds(0));
  EXPECT_EQ(reanchor.steady_retry, milliseconds(2'000));
  EXPECT_EQ(reanchor.after_network_move, milliseconds(2'500));
  EXPECT_EQ(LivePairPathManager::NextWait(reanchor, 5), milliseconds(2'000)) << "no give-up of its own";
}

TEST(CallLivePolicyTest, AJoinerWaits45SForTheHopsAttach) {
  // V021 / V025: the attach wait CallHopPath armed with kSfuAttachWaitDefaultMs before S4b (its value pinned in
  // live_timing_pins_test).
  EXPECT_EQ(CallLivePolicy().AttachWait("call:1"), milliseconds(kSfuAttachWaitDefaultMs));
  EXPECT_EQ(CallLivePolicy().AttachWait("call:1"), milliseconds(45'000));
}

TEST(CallLivePolicyTest, TheLivenessWindowsAreV067s) {
  const LiveLivenessWindows got = CallLivePolicy().Liveness("call:1");
  const LiveLivenessWindows want = CallLivenessWindows();
  EXPECT_EQ(got.quiet_ms, want.quiet_ms);
  EXPECT_EQ(got.gone_ms, want.gone_ms);
  EXPECT_EQ(got.never_heard_gone_ms, want.never_heard_gone_ms);
  EXPECT_EQ(got.quiet_together_ms, want.quiet_together_ms);
  EXPECT_EQ(got.shut_out_ms, want.shut_out_ms);
  EXPECT_EQ(got.rejoin_wait_ms, want.rejoin_wait_ms);
  EXPECT_EQ(got.rejoin_asks_max, want.rejoin_asks_max);
  EXPECT_EQ(got.slept_gap_ms, want.slept_gap_ms);
  // V067 3: quiet 3 s, gone 30 s, never heard 75 s (the values themselves: live_timing_pins_test).
  EXPECT_EQ(got.quiet_ms, 3'000);
  EXPECT_EQ(got.gone_ms, 30'000);
  EXPECT_EQ(got.never_heard_gone_ms, 75'000);
}

TEST(CallLivePolicyTest, UnboundAnswersAsADeviceWithNothingBehindIt) {
  const CallLivePolicy& unbound = CallLivePolicy::Unbound();
  EXPECT_EQ(&unbound, &CallLivePolicy::Unbound());
  ExpectSamePathPolicy(unbound.PathPolicy("call:1"), LivePathPolicy{});
  EXPECT_TRUE(unbound.RelayCandidates("call:1").empty());
  EXPECT_FALSE(unbound.MayMigrate("call:1", LiveMigration::RelayToPair));
  EXPECT_EQ(unbound.Liveness("call:1").gone_ms, kParticipantGoneMs);
}

// --- The pair path policy (K013; calls' decision, LS003 5) ---------------------------------------------------------

// Both ends compute the same policy: it is symmetric in the pair.
TEST(CallPathPolicyTest, BothEndsAgree) {
  const MobilityClass all[] = {MobilityClass::Unknown, MobilityClass::Stationary, MobilityClass::Mobile};
  for (auto a : all) {
    for (auto b : all) {
      const auto ab = DecideCallPathPolicy(a, b);
      const auto ba = DecideCallPathPolicy(b, a);
      EXPECT_EQ(ab.punch_at_start, ba.punch_at_start);
      EXPECT_EQ(ab.race_circuit_at_start, ba.race_circuit_at_start);
      EXPECT_EQ(ab.upgrade_to_direct, ba.upgrade_to_direct);
      EXPECT_EQ(ab.relay_role, ba.relay_role);
      EXPECT_EQ(ab.standby_priority, ba.standby_priority);
      EXPECT_EQ(ab.want_relay_standby, ba.want_relay_standby);
    }
  }
}

TEST(CallPathPolicyTest, PairTable) {
  const auto ss = DecideCallPathPolicy(MobilityClass::Stationary, MobilityClass::Stationary);
  EXPECT_TRUE(ss.punch_at_start);
  EXPECT_TRUE(ss.upgrade_to_direct);
  EXPECT_EQ(ss.relay_role, LiveRelayRole::Standby);
  EXPECT_EQ(StandbyPriorityFor(ss, false), LiveStandbyPriority::Low);
  EXPECT_EQ(StandbyPriorityFor(ss, true), LiveStandbyPriority::Medium) << "a punched primary is fragile";

  const auto ms = DecideCallPathPolicy(MobilityClass::Mobile, MobilityClass::Stationary);
  EXPECT_FALSE(ms.punch_at_start);
  EXPECT_FALSE(ms.upgrade_to_direct);
  EXPECT_EQ(ms.relay_role, LiveRelayRole::Anchor);
  EXPECT_EQ(StandbyPriorityFor(ms, false), LiveStandbyPriority::High);

  // Unknown: Stationary for punching, Mobile for relay priority (K004).
  const auto us = DecideCallPathPolicy(MobilityClass::Unknown, MobilityClass::Stationary);
  EXPECT_TRUE(us.punch_at_start);
  EXPECT_TRUE(us.upgrade_to_direct);
  EXPECT_EQ(us.relay_role, LiveRelayRole::Standby);
  EXPECT_EQ(StandbyPriorityFor(us, false), LiveStandbyPriority::High);
  EXPECT_TRUE(us.want_relay_standby);
}

// #577 (K015): a pair whose relay is the anchor builds the circuit beside the direct dial; a pair
// that keeps a direct path dials first and builds the circuit only after the dial's budget.
TEST(CallPathPolicyTest, OnlyAnAnchorPairRacesTheCircuitAtStart) {
  const MobilityClass all[] = {MobilityClass::Unknown, MobilityClass::Stationary, MobilityClass::Mobile};
  for (auto a : all) {
    for (auto b : all) {
      const auto policy = DecideCallPathPolicy(a, b);
      EXPECT_EQ(policy.race_circuit_at_start, policy.relay_role == LiveRelayRole::Anchor)
          << MobilityClassWire(a) << "/" << MobilityClassWire(b);
    }
  }
  const auto ms = DecideCallPathPolicy(MobilityClass::Mobile, MobilityClass::Stationary);
  EXPECT_TRUE(ms.race_circuit_at_start);
  EXPECT_FALSE(ms.relay_only) << "the direct dial still runs beside the circuit";
  EXPECT_FALSE(DecideCallPathPolicy(MobilityClass::Stationary, MobilityClass::Stationary).race_circuit_at_start);
  EXPECT_FALSE(DecideCallPathPolicy(MobilityClass::Unknown, MobilityClass::Stationary).race_circuit_at_start);
}

} // namespace
} // namespace pbr

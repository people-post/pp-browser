// The timings live-sessions S2's traces depend on (LS004, DESIGN § Risks and pins: "a timing moves"), pinned with the
// decision each comes from. A move of path code must keep every value; a change is a decision first, then here. Each
// constant is the one the code reads (named where it is defined); the second test steps the pure logic at the pinned
// times, so a copy defined elsewhere that the code read instead would show. Broadcast's loss budget is pinned in
// broadcast's own tests (BroadcasterWorkflowTest / BroadcastViewerWorkflowTest, TheLossBudgetIsPinned): calls does not
// see broadcast.
#include "feature/calls/CallDirectPath.h"
#include "feature/calls/CallLivePolicy.h"
#include "lib/calls/CallTypes.h"
#include "lib/live/LivePairPathLogic.h"
#include "lib/calls/CallHopAttachLogic.h"
#include "lib/calls/CallParticipantLiveness.h"
#include "lib/calls/CallScreen.h"
#include "lib/calls/CallSessionLogic.h"
#include "lib/live/LiveBundleLogic.h"
#include "lib/live/LiveKeyRing.h"

#include <gtest/gtest.h>

#include <map>

#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

namespace pbr {
namespace {

TEST(LiveTimingPinsTest, TheConstantsTheTracesDependOn) {
  // V067 3: nothing heard for 3 s reads "Reconnecting…"; 30 s (the 1:1 reconnect window) is gone; someone never heard
  // is gone after their attach wait plus the window (75 s).
  EXPECT_EQ(kParticipantQuietMs, 3'000);
  EXPECT_EQ(kParticipantGoneMs, 30'000);
  EXPECT_EQ(kParticipantGoneMs, kLiveReconnectWindowMs) << "V067: the window is the 1:1 call's";
  EXPECT_EQ(kSfuAttachWaitDefaultMs, 45'000);
  EXPECT_EQ(kParticipantNeverHeardGoneMs, 75'000);
  // V067 3 / 5: the watch steps every second; two steps more than 5 s apart: this device was asleep (every clock
  // starts over). V067 6: asleep for the whole gone window: away too long.
  EXPECT_EQ(kParticipantLivenessStepMs, 1'000);
  EXPECT_EQ(CallSessionLogic::kAppSleptGapMs, 5'000);
  // V067 8: everyone stopping within 2 s of each other is our own network; frames that never open for 5 s: shut out;
  // an ask to rejoin waits 15 s, at most two of them while shut out.
  EXPECT_EQ(kParticipantsQuietTogetherMs, 2'000);
  EXPECT_EQ(kShutOutMs, 5'000);
  EXPECT_EQ(kRejoinWaitMs, 15'000);
  EXPECT_EQ(kRejoinAsksMax, 2);
  // B97 (narrowed by V067 4 to a group call off the hop): nothing from anyone for 30 s ends the call. A second
  // literal 30 s, not the reconnect window's constant.
  EXPECT_EQ(kGroupNoMediaEndMs, 30'000);

  // V068 1: a rotation's minter holds the old epoch at most 3 s; V068 2: an epoch no longer sealed with opens 3 s more.
  EXPECT_EQ(LiveKeyRing::kSealHoldMaxMs, 3'000);
  EXPECT_EQ(LiveKeyRing::kPreviousEpochGraceMs, 3'000);

  // Guest reattach (calls' answer to ILivePolicy::Recovery, read through live's LiveRelayPath, its path manager since
  // live-sessions S4):
  // 3 quick attempts, 400 ms × n apart, then every 3 s while the call is on the hop (the schedule itself:
  // HopOnTheSimulatorTest.AGuestReattachRunsAtOnceThenBacksOff400MsTimesNThenEvery3S).
  EXPECT_EQ(CallLivePolicy::kGuestReattachQuickAttempts, 3);
  EXPECT_EQ(CallLivePolicy::kGuestReattachBackoffStep.count(), 400);
  EXPECT_EQ(CallLivePolicy::kGuestReattachSlowRetry.count(), 3'000);

  // K008: the active path heartbeats every 500 ms, a standby every 10 s (hot); the active path silent 1.5 s fails over
  // (≈ 3 missed heartbeats); a call with no path waits 30 s for one.
  EXPECT_EQ(kLiveActiveHeartbeatMs, 500);
  EXPECT_EQ(kLiveStandbyHeartbeatMs, 10'000);
  EXPECT_EQ(kLiveActiveSilenceFailoverMs, 1'500);
  EXPECT_EQ(kLiveReconnectWindowMs, 30'000);
  // k4 / k7 around K008: silent 3 s with no standby is lost; a standby silent 25 s is stale; no second failover for
  // 3 s; a quiet rebind has 1 s before the loss is said.
  EXPECT_EQ(kLiveActiveSilenceLostMs, 3'000);
  EXPECT_EQ(kLiveStandbyStaleMs, 25'000);
  EXPECT_EQ(kLiveFailoverHoldDownMs, 3'000);
  EXPECT_EQ(kLiveQuietRebindGraceMs, 1'000);

  // The 1:1 path's own timings (pinned before live-sessions S4c moved its resilience; the re-anchor's are calls' answer
  // to ILivePolicy::Recovery(PairPath) since): K014: a re-anchor that did not reach the peer tries again every 2 s for
  // the whole window; K012: after a network change a reconnecting call re-anchors 2.5 s later (past Amp's 2 s probe).
  EXPECT_EQ(CallLivePolicy::kPairReanchorRetry.count(), 2'000);
  EXPECT_EQ(CallLivePolicy::kPairNetworkSettle.count(), 2'500);
  // k3 / K013: a relayed call's offerer punches for a direct link 3, 20, 60 s apart, then stays; K003 / K013: a direct
  // call's offerer asks a relayed standby 5, 20, 60 s apart, then a lost path re-anchors.
  EXPECT_EQ(std::vector<int>(std::begin(kDirectUpgradeDelaysMs), std::end(kDirectUpgradeDelaysMs)),
            (std::vector<int>{3'000, 20'000, 60'000}));
  EXPECT_EQ(std::vector<int>(std::begin(kRelayStandbyDelaysMs), std::end(kRelayStandbyDelaysMs)),
            (std::vector<int>{5'000, 20'000, 60'000}));
  // The circuit reservation (StartReserve's 15 s lease) is renewed every 10 s; B44: a failed attempt waits 3 s for the
  // peer's inbound hello under way; a call with no media yet times out at 75 s (the answerer's wait for the dial and
  // its retries, H013's 60 s hold inside it).
  EXPECT_EQ(CallDirectPath::kReserveRenewIntervalMs, 10'000);
  EXPECT_EQ(CallDirectPath::kInboundRecoveryGrace.count(), 3'000);
  EXPECT_EQ(CallDirectPath::kMeshConnectTimeoutMs, 75'000);
  EXPECT_EQ(kCallAnswererAwaitHoldMs, 60'000);
  // V015: the deferred answerer polls for the media key 90 rounds of 1 s.
  EXPECT_EQ(CallDirectPath::kMediaKeyInboxPollRounds, 90);
  EXPECT_EQ(CallDirectPath::kMediaKeyPollRound.count(), 1'000);
}

// The values above are the ones the logic reads: stepped at the pinned times, it turns exactly there.
TEST(LiveTimingPinsTest, TheLogicTurnsAtThePinnedTimes) {
  // V067: Bob heard at 10 s, Carol all along.
  ParticipantLivenessWatch watch{CallLivenessWindows()};
  std::map<std::string, LiveParticipantClock> clocks; // each participant's, written back after each step
  const auto step = [&](const int64_t now) {
    ParticipantLivenessSample sample;
    sample.now_ms = now;
    sample.our_media_live = true;
    sample.peers = {{"account:bob", 10'000, clocks["account:bob"]}, {"account:carol", now, clocks["account:carol"]}};
    ParticipantLivenessStep stepped = watch.Step(sample);
    for (const auto& [who, clock] : stepped.clocks) {
      clocks[who] = clock;
    }
    return stepped;
  };
  ParticipantLivenessStep last;
  for (int64_t now = 10'000; now <= 12'000; now += 1'000) {
    last = step(now);
  }
  EXPECT_TRUE(last.quiet.empty()) << "2 s";
  last = step(13'000);
  EXPECT_EQ(last.quiet, std::vector<std::string>{"account:bob"}) << "3 s";
  for (int64_t now = 14'000; now <= 39'000; now += 1'000) {
    last = step(now);
    EXPECT_TRUE(last.gone.empty()) << now;
  }
  EXPECT_EQ(step(40'000).gone, std::vector<std::string>{"account:bob"}) << "30 s";

  // V068: our rotation holds the old epoch until 3 s have passed; the old epoch then opens for 3 s more.
  LiveKeyRing ring;
  ring.Install(1, ByteVector(32, 1), 0);
  ring.Install(2, ByteVector(32, 2), 1'000, {7});
  EXPECT_EQ(ring.Current(3'999).epoch, 1u);
  EXPECT_EQ(ring.Current(4'000).epoch, 2u) << "the hold's end";
  EXPECT_EQ(ring.ForOpen(6'999).size(), 2u);
  EXPECT_EQ(ring.ForOpen(7'000).size(), 1u) << "the grace's end";

  // K008: silent 1.5 s with a standby fails over; 3 s without one is lost.
  LiveFailoverInput in;
  in.peer_heartbeats = true;
  in.have_standby = true;
  in.standby_link_alive = true;
  in.active_silence_ms = 1'499;
  EXPECT_FALSE(ShouldFailOverToStandby(in));
  in.active_silence_ms = 1'500;
  EXPECT_TRUE(ShouldFailOverToStandby(in));
  in.since_failover_ms = 2'999;
  EXPECT_FALSE(ShouldFailOverToStandby(in)) << "held down";
  in.since_failover_ms = 3'000;
  EXPECT_TRUE(ShouldFailOverToStandby(in));
  in.have_standby = false;
  in.active_silence_ms = 2'999;
  EXPECT_FALSE(ShouldEnterPathLost(in));
  in.active_silence_ms = 3'000;
  EXPECT_TRUE(ShouldEnterPathLost(in));
}

} // namespace
} // namespace pbr

// The timings live-sessions S2's traces depend on (LS004, DESIGN § Risks and pins: "a timing moves"), pinned with the
// decision each comes from. A move of path code must keep every value; a change is a decision first, then here. Each
// constant is the one the code reads (named where it is defined); the second test steps the pure logic at the pinned
// times, so a copy defined elsewhere that the code read instead would show. Broadcast's loss budget is pinned in
// broadcast's own tests (BroadcasterWorkflowTest / BroadcastViewerWorkflowTest, TheLossBudgetIsPinned): calls does not
// see broadcast.
#include "feature/calls/CallLivePolicy.h"
#include "lib/calls/CallHopAttachLogic.h"
#include "lib/calls/CallParticipantLiveness.h"
#include "lib/calls/CallScreen.h"
#include "lib/calls/CallSessionLogic.h"
#include "lib/live/CallMediaBundleLogic.h"
#include "lib/live/SfuKeyRing.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

namespace pbr {
namespace {

TEST(LiveTimingPinsTest, TheConstantsTheTracesDependOn) {
  // V067 3: nothing heard for 3 s reads "Reconnecting…"; 30 s (the 1:1 reconnect window) is gone; someone never heard
  // is gone after their attach wait plus the window (75 s).
  EXPECT_EQ(kParticipantQuietMs, 3'000);
  EXPECT_EQ(kParticipantGoneMs, 30'000);
  EXPECT_EQ(kParticipantGoneMs, kCallMediaReconnectWindowMs) << "V067: the window is the 1:1 call's";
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
  EXPECT_EQ(SfuKeyRing::kSealHoldMaxMs, 3'000);
  EXPECT_EQ(SfuKeyRing::kPreviousEpochGraceMs, 3'000);

  // Guest reattach (calls' answer to ILivePolicy::Recovery, read by CallHopPath since live-sessions S4): 3 quick
  // attempts, 400 ms × n apart, then the slow retry 3 s after the last backoff while the call is on the hop (the
  // schedule itself: HopOnTheSimulatorTest.AGuestReattachRunsAtOnceThenBacksOff400MsTimesNThenKeepsASlowPace).
  EXPECT_EQ(CallLivePolicy::kGuestReattachQuickAttempts, 3);
  EXPECT_EQ(CallLivePolicy::kGuestReattachBackoffStep.count(), 400);
  EXPECT_EQ(CallLivePolicy::kGuestReattachSlowRetry.count(), 3'000);

  // K008: the active path heartbeats every 500 ms, a standby every 10 s (hot); the active path silent 1.5 s fails over
  // (≈ 3 missed heartbeats); a call with no path waits 30 s for one.
  EXPECT_EQ(kCallMediaActiveHeartbeatMs, 500);
  EXPECT_EQ(kCallMediaStandbyHeartbeatMs, 10'000);
  EXPECT_EQ(kCallMediaActiveSilenceFailoverMs, 1'500);
  EXPECT_EQ(kCallMediaReconnectWindowMs, 30'000);
  // k4 / k7 around K008: silent 3 s with no standby is lost; a standby silent 25 s is stale; no second failover for
  // 3 s; a quiet rebind has 1 s before the loss is said.
  EXPECT_EQ(kCallMediaActiveSilenceLostMs, 3'000);
  EXPECT_EQ(kCallMediaStandbyStaleMs, 25'000);
  EXPECT_EQ(kCallMediaFailoverHoldDownMs, 3'000);
  EXPECT_EQ(kCallMediaQuietRebindGraceMs, 1'000);
}

// The values above are the ones the logic reads: stepped at the pinned times, it turns exactly there.
TEST(LiveTimingPinsTest, TheLogicTurnsAtThePinnedTimes) {
  // V067: Bob heard at 10 s, Carol all along.
  ParticipantLivenessWatch watch{CallLivenessWindows()};
  const auto step = [&watch](const int64_t now) {
    ParticipantLivenessSample sample;
    sample.now_ms = now;
    sample.our_media_live = true;
    sample.peers = {{"account:bob", 10'000}, {"account:carol", now}};
    return watch.Step(sample);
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
  SfuKeyRing ring;
  ring.Install(1, ByteVector(32, 1), 0);
  ring.Install(2, ByteVector(32, 2), 1'000, {7});
  EXPECT_EQ(ring.Current(3'999).epoch, 1u);
  EXPECT_EQ(ring.Current(4'000).epoch, 2u) << "the hold's end";
  EXPECT_EQ(ring.ForOpen(6'999).size(), 2u);
  EXPECT_EQ(ring.ForOpen(7'000).size(), 1u) << "the grace's end";

  // K008: silent 1.5 s with a standby fails over; 3 s without one is lost.
  CallMediaFailoverInput in;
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

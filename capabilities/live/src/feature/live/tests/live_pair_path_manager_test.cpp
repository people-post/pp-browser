// live-sessions S4c: a session's path manager, pair side (LivePairPathManager) — the upgrade's and the standby's
// schedules on the policy's PathPolicy and Recovery, the re-anchor's waits, the TX-only escalation's once. Passive: its
// timers are delayed events through the outbox a test plays here (each `After` recorded, nothing run by itself).
#include "feature/live/LivePairPathManager.h"
#include "feature/live/testing/FakeLivePolicy.h"

#include <gtest/gtest.h>

#include <chrono>
#include <optional>
#include <vector>

namespace pbr {
namespace {

using live_testing::FakeLivePolicy;
using std::chrono::milliseconds;

struct Timers {
  std::vector<milliseconds> after;
  std::vector<LivePairPathEvent> events;
  std::vector<pp::OwnerExecutor::TimerId> cancelled;
  pp::OwnerExecutor::TimerId next = 0;

  OwnerOutbox<LivePairPathEvent> Outbox() {
    OwnerOutbox<LivePairPathEvent>::Sink sink;
    sink.emit = [](LivePairPathEvent) {};
    sink.after = [this](milliseconds delay, LivePairPathEvent event) {
      after.push_back(delay);
      events.push_back(event);
      return ++next;
    };
    sink.cancel = [this](pp::OwnerExecutor::TimerId id) { cancelled.push_back(id); };
    return OwnerOutbox<LivePairPathEvent>(std::move(sink));
  }
};

LiveRecovery GivingUp(const milliseconds first, std::vector<milliseconds> then) {
  LiveRecovery recovery;
  recovery.first_wait = first;
  recovery.quick_attempts = static_cast<int>(then.size()) + 1;
  recovery.backoff = std::move(then);
  return recovery;
}

FakeLivePolicy Policy() {
  FakeLivePolicy policy;
  policy.recovery_for = [](const LiveLoss loss) {
    switch (loss) {
      case LiveLoss::PairDirect:
        return GivingUp(milliseconds(3'000), {milliseconds(20'000), milliseconds(60'000)});
      case LiveLoss::PairStandby:
        return GivingUp(milliseconds(5'000), {milliseconds(20'000), milliseconds(60'000)});
      case LiveLoss::PairPath: {
        LiveRecovery recovery;
        recovery.steady_retry = milliseconds(2'000);
        recovery.after_network_move = milliseconds(2'500);
        return recovery;
      }
      case LiveLoss::RelaySeat:
        break;
    }
    return LiveRecovery{};
  };
  return policy;
}

LivePairPathManager::Facts Offerer(const bool on_relay) {
  LivePairPathManager::Facts facts;
  facts.offerer = true;
  facts.has_session = true;
  facts.same_session = true;
  facts.on_relay = on_relay;
  facts.has_circuit_reach = true;
  return facts;
}

TEST(LivePairPathManagerTest, NextWaitIsTheFirstWaitThenTheBackoffThenTheSteadyPaceOrNothing) {
  const LiveRecovery giving_up = GivingUp(milliseconds(3'000), {milliseconds(20'000), milliseconds(60'000)});
  EXPECT_EQ(LivePairPathManager::NextWait(giving_up, 0), milliseconds(3'000));
  EXPECT_EQ(LivePairPathManager::NextWait(giving_up, 1), milliseconds(20'000));
  EXPECT_EQ(LivePairPathManager::NextWait(giving_up, 2), milliseconds(60'000));
  EXPECT_EQ(LivePairPathManager::NextWait(giving_up, 3), std::nullopt) << "no steady pace: it gives up";
  LiveRecovery steady;
  steady.steady_retry = milliseconds(2'000);
  EXPECT_EQ(LivePairPathManager::NextWait(steady, 0), milliseconds(0)) << "at once";
  EXPECT_EQ(LivePairPathManager::NextWait(steady, 7), milliseconds(2'000));
}

TEST(LivePairPathManagerTest, TheUpgradeIsThePolicysAndRunsOnItsSchedule) {
  FakeLivePolicy policy = Policy();
  Timers timers;
  LivePairPathManager paths("session:1", policy);
  paths.SetOutbox(timers.Outbox());

  EXPECT_FALSE(paths.MayArmUpgrade(Offerer(/*on_relay=*/false))) << "a direct pair does not punch";
  LivePairPathManager::Facts answerer = Offerer(true);
  answerer.offerer = false;
  EXPECT_FALSE(paths.MayArmUpgrade(answerer)) << "the offerer drives";
  policy.path_policy = [](const LiveSessionId&) {
    LivePathPolicy mobile;
    mobile.upgrade_to_direct = false; // K013: a Mobile pair anchors on the relay
    return mobile;
  };
  EXPECT_FALSE(paths.MayArmUpgrade(Offerer(true)));
  policy.path_policy = {};
  ASSERT_TRUE(paths.MayArmUpgrade(Offerer(true)));

  paths.StartUpgrade();
  EXPECT_TRUE(paths.UpgradeArmed());
  EXPECT_FALSE(paths.MayArmUpgrade(Offerer(true))) << "already running";
  EXPECT_EQ(timers.after, std::vector<milliseconds>{milliseconds(3'000)});
  ASSERT_TRUE(paths.OnUpgradeDue());
  EXPECT_FALSE(paths.OnUpgradeDue()) << "once per timer";
  EXPECT_EQ(paths.BeginUpgradeAttempt(), 1);
  ASSERT_TRUE(paths.ScheduleUpgrade());
  EXPECT_EQ(timers.after.back(), milliseconds(20'000));
  ASSERT_TRUE(paths.OnUpgradeDue());
  EXPECT_EQ(paths.BeginUpgradeAttempt(), 2);
  ASSERT_TRUE(paths.ScheduleUpgrade());
  EXPECT_EQ(timers.after.back(), milliseconds(60'000));
  ASSERT_TRUE(paths.OnUpgradeDue());
  EXPECT_EQ(paths.BeginUpgradeAttempt(), 3);
  EXPECT_FALSE(paths.ScheduleUpgrade()) << "three misses: the pair stays on the relay";

  // A cancelled timer's event is stale.
  paths.DisarmUpgrade();
  paths.StartUpgrade();
  paths.CancelUpgradeTimer();
  EXPECT_FALSE(paths.OnUpgradeDue());
}

TEST(LivePairPathManagerTest, TheStandbyIsThePolicysAndRunsOnItsSchedule) {
  FakeLivePolicy policy = Policy();
  Timers timers;
  LivePairPathManager paths("session:1", policy);
  paths.SetOutbox(timers.Outbox());
  EXPECT_FALSE(paths.MayArmStandby(Offerer(/*on_relay=*/true))) << "a relayed pair needs no relayed standby";
  LivePairPathManager::Facts no_circuit = Offerer(false);
  no_circuit.has_circuit_reach = false;
  EXPECT_FALSE(paths.MayArmStandby(no_circuit));
  policy.path_policy = [](const LiveSessionId&) {
    LivePathPolicy relay_only;
    relay_only.want_relay_standby = false;
    return relay_only;
  };
  EXPECT_FALSE(paths.MayArmStandby(Offerer(false)));
  policy.path_policy = {};
  ASSERT_TRUE(paths.MayArmStandby(Offerer(false)));
  paths.StartStandby();
  EXPECT_EQ(timers.after, std::vector<milliseconds>{milliseconds(5'000)});
  ASSERT_TRUE(paths.OnStandbyDue());
  EXPECT_EQ(paths.BeginStandbyAttempt(), 1);
  ASSERT_TRUE(paths.ScheduleStandby());
  EXPECT_EQ(timers.after.back(), milliseconds(20'000));
  paths.DisarmStandby();
  EXPECT_FALSE(paths.StandbyArmed());
}

TEST(LivePairPathManagerTest, AReanchorWaitsNothingTheSettleOrTheRetry) {
  const FakeLivePolicy policy = Policy();
  Timers timers;
  LivePairPathManager paths("session:1", policy);
  paths.SetOutbox(timers.Outbox());
  paths.ScheduleReanchor(LivePairPathManager::ReanchorWhen::Now);
  paths.ScheduleReanchor(LivePairPathManager::ReanchorWhen::AfterNetworkMove);
  paths.ScheduleReanchor(LivePairPathManager::ReanchorWhen::AfterMiss);
  EXPECT_EQ(timers.after, (std::vector<milliseconds>{milliseconds(0), milliseconds(2'500), milliseconds(2'000)}));
  EXPECT_TRUE(paths.ReanchorArmed());
  ASSERT_TRUE(paths.OnReanchorDue());
  EXPECT_FALSE(paths.OnReanchorDue());
  paths.ScheduleReanchor(LivePairPathManager::ReanchorWhen::AfterMiss);
  paths.DisarmReanchor();
  EXPECT_FALSE(paths.OnReanchorDue()) << "disarmed: a due re-anchor is dropped";

  paths.SetReanchorRetryForTest(milliseconds(20));
  paths.SetNetworkSettleForTest(milliseconds(30));
  paths.ScheduleReanchor(LivePairPathManager::ReanchorWhen::AfterMiss);
  paths.ScheduleReanchor(LivePairPathManager::ReanchorWhen::AfterNetworkMove);
  EXPECT_EQ(timers.after.back(), milliseconds(30));
  EXPECT_EQ(timers.after[timers.after.size() - 2], milliseconds(20));
}

TEST(LivePairPathManagerTest, ATxOnlyEscalationHappensOncePerSession) {
  const FakeLivePolicy policy = Policy();
  LivePairPathManager paths("session:1", policy);
  EXPECT_FALSE(paths.TxOnlyEscalated());
  paths.NoteTxOnlyEscalated();
  EXPECT_TRUE(paths.TxOnlyEscalated());
  paths.ResetTxOnly();
  EXPECT_FALSE(paths.TxOnlyEscalated());
}

TEST(LivePairPathManagerTest, AnotherPolicyTakesOver) {
  const FakeLivePolicy first = Policy();
  FakeLivePolicy second = Policy();
  second.path_policy = [](const LiveSessionId&) {
    LivePathPolicy relay_only;
    relay_only.relay_only = true;
    return relay_only;
  };
  LivePairPathManager paths("session:1", first);
  EXPECT_FALSE(paths.PathPolicy().relay_only);
  paths.SetPolicy(second);
  EXPECT_TRUE(paths.PathPolicy().relay_only);
  EXPECT_EQ(second.asks.back(), "PathPolicy session:1");
}

} // namespace
} // namespace pbr

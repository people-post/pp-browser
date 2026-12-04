// live-sessions S4b: a session's relay path's recovery (LiveRelayPath, the path manager's part before S5b) — the
// migrate flight and its generation, a move waiting for the flight, the attach wait on the policy's window, the seat's
// recovery on the policy's attempts, backoff and steady pace. Passive: its timers are delayed events through the outbox
// a test plays here (each `After` recorded, nothing run by itself).
#include "feature/live/LiveRelayPath.h"
#include "feature/live/testing/FakeLivePolicy.h"
#include "feature/live/testing/FakeParticipantsOwner.h"
#include "feature/live/testing/FakeLiveSignals.h"
#include "feature/live/testing/FakeSessionEngine.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <variant>
#include <vector>

namespace pbr {
namespace {

using live_testing::FakeLivePolicy;
using live_testing::FakeLiveSignals;
using std::chrono::milliseconds;

/** The owner's side of the manager's outbox: what it asked to have back, and when. */
struct Timers {
  struct Due {
    milliseconds delay{0};
    LiveRelayPathEvent event;
    pp::OwnerExecutor::TimerId id = 0;
  };
  std::vector<Due> after;
  std::vector<pp::OwnerExecutor::TimerId> cancelled;
  pp::OwnerExecutor::TimerId next = 0;

  OwnerOutbox<LiveRelayPathEvent> Outbox() {
    OwnerOutbox<LiveRelayPathEvent>::Sink sink;
    sink.emit = [](LiveRelayPathEvent) {};
    sink.after = [this](milliseconds delay, LiveRelayPathEvent event) {
      after.push_back({delay, std::move(event), ++next});
      return next;
    };
    sink.cancel = [this](pp::OwnerExecutor::TimerId id) { cancelled.push_back(id); };
    return OwnerOutbox<LiveRelayPathEvent>(std::move(sink));
  }
};

/** A relay path with its lent parts (a seat on no relay, a fake engine): these tests drive its recovery alone. */
struct Rig {
  Rig(const ILivePolicy& policy, ILiveSignals& signals, const pp::adp::Clock& clock)
      : channel("session:1", "frames|session:1", handle, nullptr, clock),
        path("session:1", channel, seat, *handle, keys, participants, liveness, signals, policy, clock) {}
  live_testing::FakeSessionEngine engine;
  std::shared_ptr<LiveEngineHandle> handle = std::make_shared<LiveEngineHandle>("session:1", engine);
  LiveFrameChannel channel;
  LiveRelaySeat seat{[]() { return mesh::MediaRelayAttachPorts{}; }};
  live_testing::FakeParticipantsOwner participants;
  ParticipantLivenessWatch liveness{LiveLivenessWindows{}};
  std::shared_ptr<LiveKeyRing> keys = std::make_shared<LiveKeyRing>();
  LiveRelayPath path;
};

FakeLivePolicy Policy() {
  FakeLivePolicy policy;
  policy.attach_wait = milliseconds(45'000);
  policy.recovery.quick_attempts = 3;
  policy.recovery.backoff = {milliseconds(400), milliseconds(800), milliseconds(1'200)};
  policy.recovery.steady_retry = milliseconds(3'000);
  return policy;
}

TEST(LiveRelayPathRecoveryTest, AFlightFencesEveryEarlierContinuation) {
  const FakeLivePolicy policy = Policy();
  pp::adp::VirtualClock clock(1'000);
  FakeLiveSignals signals;
  Rig rig(policy, signals, clock);
  LiveRelayPath& paths = rig.path;
  EXPECT_FALSE(paths.InFlight());
  EXPECT_TRUE(paths.IsGenerationCurrent(0)) << "unfenced";

  const uint64_t first = paths.ClaimFlight();
  EXPECT_TRUE(paths.InFlight());
  EXPECT_TRUE(paths.OwnsFlight(first));
  EXPECT_TRUE(paths.IsGenerationCurrent(first));
  const uint64_t second = paths.ClaimFlight();
  EXPECT_FALSE(paths.IsGenerationCurrent(first)) << "a newer flight fences the older one's continuations";
  EXPECT_FALSE(paths.OwnsFlight(first));
  EXPECT_TRUE(paths.OwnsFlight(second));
  paths.ReleaseFlight();
  EXPECT_FALSE(paths.InFlight());

  // A move queued behind the last flight owns it without fencing anyone; a stop fences everything.
  paths.ClaimFlightAt(paths.Generation());
  EXPECT_TRUE(paths.IsGenerationCurrent(second));
  paths.CancelFlights();
  EXPECT_FALSE(paths.IsGenerationCurrent(second));
}

TEST(LiveRelayPathRecoveryTest, TheRelaysAndAMoveWaitingForTheFlight) {
  const FakeLivePolicy policy = Policy();
  pp::adp::VirtualClock clock;
  FakeLiveSignals signals;
  Rig rig(policy, signals, clock);
  LiveRelayPath& paths = rig.path;
  paths.SetAttachingRelay("relay:a");
  EXPECT_EQ(paths.AttachingRelay(), "relay:a");
  paths.SetAttachedRelay("relay:a");
  paths.SetAttachingRelay({});
  EXPECT_EQ(paths.AttachedRelay(), "relay:a");
  paths.SetAttachingRelay("relay:b");
  paths.LeaveRelay();
  EXPECT_TRUE(paths.AttachedRelay().empty());
  EXPECT_TRUE(paths.AttachingRelay().empty());

  paths.SetPendingMove("relay:c");
  EXPECT_EQ(paths.PendingMove(), "relay:c");
  EXPECT_EQ(paths.TakePendingMove(), "relay:c");
  EXPECT_TRUE(paths.PendingMove().empty()) << "taken once";
  paths.SetPendingMove("relay:d");
  paths.ClearPendingMove();
  EXPECT_TRUE(paths.TakePendingMove().empty());
}

TEST(LiveRelayPathRecoveryTest, MovesAreThePolicys) {
  FakeLivePolicy policy = Policy();
  pp::adp::VirtualClock clock;
  FakeLiveSignals signals;
  Rig rig(policy, signals, clock);
  LiveRelayPath& paths = rig.path;
  EXPECT_TRUE(paths.MayMigrate(LiveMigration::RelayMove));
  policy.relay_move = false;
  EXPECT_FALSE(paths.MayMigrate(LiveMigration::RelayMove));
  EXPECT_FALSE(paths.MayMigrate(LiveMigration::RelayToPair));
  EXPECT_EQ(policy.asks.back(), "MayMigrate session:1");
}

TEST(LiveRelayPathRecoveryTest, TheAttachWaitRunsOnThePolicysWindowAndAStaleDeadlineIsDropped) {
  FakeLivePolicy policy = Policy();
  pp::adp::VirtualClock clock(10'000);
  Timers timers;
  FakeLiveSignals signals;
  Rig rig(policy, signals, clock);
  LiveRelayPath& paths = rig.path;
  paths.SetOutbox(timers.Outbox());

  paths.BeginAttachWait();
  EXPECT_TRUE(paths.AttachWaiting());
  EXPECT_EQ(paths.AttachWaitDeadlineMs(), 55'000) << "now plus the policy's wait";
  ASSERT_EQ(timers.after.size(), 1u);
  EXPECT_EQ(timers.after[0].delay, milliseconds(45'000));
  const auto first = std::get<live_relay_path_event::AttachWaitDue>(timers.after[0].event);

  // Waiting again re-arms: the first deadline is stale, its timer cancelled.
  clock.Advance(5'000);
  paths.BeginAttachWait();
  EXPECT_EQ(paths.AttachWaitDeadlineMs(), 60'000);
  ASSERT_EQ(timers.after.size(), 2u);
  EXPECT_EQ(timers.cancelled, std::vector<pp::OwnerExecutor::TimerId>{1});
  const auto second = std::get<live_relay_path_event::AttachWaitDue>(timers.after[1].event);
  EXPECT_FALSE(paths.OnAttachWaitDue(first));
  EXPECT_TRUE(paths.OnAttachWaitDue(second));
  EXPECT_TRUE(paths.AttachWaiting()) << "the owner decides what a deadline means";

  // A stop cancels the deadline but leaves the wait; a clear ends it.
  paths.BeginAttachWait();
  const auto third = std::get<live_relay_path_event::AttachWaitDue>(timers.after.back().event);
  paths.CancelAttachWaitTimer();
  EXPECT_FALSE(paths.OnAttachWaitDue(third));
  EXPECT_TRUE(paths.AttachWaiting());
  paths.ClearAttachWait();
  EXPECT_FALSE(paths.AttachWaiting());
  EXPECT_EQ(paths.AttachWaitDeadlineMs(), 0);
}

TEST(LiveRelayPathRecoveryTest, TheSeatsRecoveryFollowsThePolicyAndStartsOverOnSuccessAndOnANetworkMove) {
  FakeLivePolicy policy = Policy();
  pp::adp::VirtualClock clock;
  Timers timers;
  FakeLiveSignals signals;
  Rig rig(policy, signals, clock);
  LiveRelayPath& paths = rig.path;
  paths.SetOutbox(timers.Outbox());

  for (int n = 1; n <= 2; ++n) {
    EXPECT_FALSE(paths.QuickAttemptsSpent()) << n;
    EXPECT_EQ(paths.BeginAttempt(), n);
    EXPECT_TRUE(paths.AttemptInFlight());
    paths.AttemptEnded();
    EXPECT_EQ(paths.AttemptFailed(n), LiveRetryAfterFailure::Backoff) << n;
    ASSERT_EQ(timers.after.size(), static_cast<size_t>(n));
    EXPECT_EQ(timers.after.back().delay, milliseconds(400 * n)) << n;
    EXPECT_FALSE(std::get<live_relay_path_event::RetryDue>(timers.after.back().event).steady);
  }
  // The last quick attempt's failure earns no backoff: the steady pace takes over from it.
  EXPECT_EQ(paths.BeginAttempt(), 3);
  paths.AttemptEnded();
  EXPECT_TRUE(paths.QuickAttemptsSpent());
  EXPECT_EQ(paths.AttemptFailed(3), LiveRetryAfterFailure::SteadyPace);
  EXPECT_EQ(timers.after.size(), 2u);

  // Past the quick attempts: the steady pace, one at a time.
  EXPECT_FALSE(paths.SteadyRetryPending());
  paths.ScheduleSteadyRetry();
  EXPECT_TRUE(paths.SteadyRetryPending());
  EXPECT_EQ(timers.after.back().delay, milliseconds(3'000));
  EXPECT_TRUE(paths.OnRetryDue(std::get<live_relay_path_event::RetryDue>(timers.after.back().event)));
  EXPECT_FALSE(paths.SteadyRetryPending());
  EXPECT_FALSE(paths.OnRetryDue(live_relay_path_event::RetryDue{}));

  // A network move with the loop stopped (spent, none in flight): start over, and say so.
  EXPECT_TRUE(paths.RestartRecovery());
  EXPECT_EQ(paths.Attempts(), 0);
  // With an attempt in flight it starts over too, but the attempt goes on.
  for (int n = 1; n <= 3; ++n) {
    (void)paths.BeginAttempt();
    paths.AttemptEnded();
  }
  (void)paths.BeginAttempt();
  EXPECT_FALSE(paths.RestartRecovery());
  EXPECT_EQ(paths.Attempts(), 0);

  // Success starts over; a fresh seat counts nothing; a stop clears the attempt in flight.
  (void)paths.BeginAttempt();
  paths.AttemptSucceeded();
  EXPECT_EQ(paths.Attempts(), 0);
  (void)paths.BeginAttempt();
  paths.ResetRecovery();
  EXPECT_EQ(paths.Attempts(), 0);
  EXPECT_FALSE(paths.AttemptInFlight());
}

TEST(LiveRelayPathRecoveryTest, TheGenerationIsReadOnAnyThread) {
  // An attach's still-wanted check runs on the relay's I/O while the owner claims and cancels flights.
  const FakeLivePolicy policy = Policy();
  pp::adp::VirtualClock clock;
  FakeLiveSignals signals;
  Rig rig(policy, signals, clock);
  LiveRelayPath& paths = rig.path;
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> reads{0};
  std::thread io([&] {
    while (!stop.load()) {
      const uint64_t gen = paths.Generation();
      (void)paths.IsGenerationCurrent(gen);
      reads.fetch_add(1);
    }
  });
  for (int i = 0; i < 1'000; ++i) {
    (void)paths.ClaimFlight();
    paths.CancelFlights();
  }
  while (reads.load() == 0) {
    std::this_thread::yield();
  }
  stop = true;
  io.join();
  EXPECT_EQ(paths.Generation(), 2'000u);
}

TEST(LiveRelayPathRecoveryTest, ASeatIsAnnouncedToEveryoneAndAgainTwoSecondsLater) {
  const FakeLivePolicy policy = Policy();
  pp::adp::VirtualClock clock(1'000);
  FakeLiveSignals signals;
  Rig rig(policy, signals, clock);
  LiveRelayPath& paths = rig.path;
  Timers timers;
  paths.SetOutbox(timers.Outbox());
  paths.SetAttachedRelay("relay-a");

  const LiveSeatNotice notice{"relay-a", "/ip4/203.0.113.5/udp/4001/quic-v1", 77};
  paths.Announce(notice);
  ASSERT_EQ(signals.sent.size(), 1u);
  EXPECT_EQ(signals.sent[0].session, "session:1");
  EXPECT_TRUE(signals.sent[0].to.empty()) << "everyone else in the session";
  EXPECT_EQ(std::get<LiveSeatNotice>(signals.sent[0].signal), notice);
  ASSERT_EQ(timers.after.size(), 1u);
  EXPECT_EQ(timers.after[0].delay, milliseconds(2'000)) << "the repeat the traces pin (call_sfu_attach + 2 s)";
  EXPECT_EQ(kLiveSeatAnnounceRepeat, milliseconds(2'000));

  paths.OnAnnounceDue(std::get<live_relay_path_event::AnnounceDue>(timers.after[0].event), /*seated=*/true, 77);
  ASSERT_EQ(signals.sent.size(), 2u) << "still the seat announced: once more";
  EXPECT_EQ(std::get<LiveSeatNotice>(signals.sent[1].signal), notice);
  EXPECT_EQ(timers.after.size(), 1u) << "and only once";
}

TEST(LiveRelayPathRecoveryTest, ARepeatForASeatThatChangedSinceIsDropped) {
  const FakeLivePolicy policy = Policy();
  pp::adp::VirtualClock clock(1'000);
  FakeLiveSignals signals;
  Rig rig(policy, signals, clock);
  LiveRelayPath& paths = rig.path;
  Timers timers;
  paths.SetOutbox(timers.Outbox());
  paths.SetAttachedRelay("relay-a");
  paths.Announce(LiveSeatNotice{"relay-a", "", 77});
  ASSERT_EQ(timers.after.size(), 1u);
  const auto due = std::get<live_relay_path_event::AnnounceDue>(timers.after[0].event);
  signals.sent.clear();

  paths.OnAnnounceDue(due, /*seated=*/false, 77);
  EXPECT_TRUE(signals.sent.empty()) << "the seat no longer carries the media";
  paths.OnAnnounceDue(due, /*seated=*/true, 78);
  EXPECT_TRUE(signals.sent.empty()) << "another stream published since";
  paths.SetAttachedRelay("relay-b");
  paths.OnAnnounceDue(due, /*seated=*/true, 77);
  EXPECT_TRUE(signals.sent.empty()) << "the session moved to another relay (V050): never the old seat";
  paths.LeaveRelay();
  paths.OnAnnounceDue(due, /*seated=*/true, 77);
  EXPECT_TRUE(signals.sent.empty());
}

} // namespace
} // namespace pbr

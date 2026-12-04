// live-sessions S5: a pair path's wait for the session's key (LivePairPath's key wait, from calls' 1:1 path; V015) —
// one wait at a time, a look every round for at most `rounds` looks, a stale look dropped. Its looks go through an
// outbox the test plays (nothing runs by itself).
#include "feature/live/LivePairPath.h"
#include "feature/live/testing/FakeLivePolicy.h"
#include "feature/live/testing/PairPathFakes.h"

#include <gtest/gtest.h>

#include <chrono>
#include <variant>
#include <vector>

namespace pbr {
namespace {

using std::chrono::milliseconds;

/** A pair path with idle lent parts (a reach with no ports, a fake transport): these tests drive its key wait alone. */
struct PairRig {
  PairRig(const ILivePolicy& policy, int key_rounds = 1, milliseconds key_round = milliseconds(1'000))
      : path("session:1", policy, transport, reach, key_rounds, key_round) {}
  mesh::PeerReachCoordinator reach{mesh::PeerReachPorts{}};
  live_testing::FakePairTransport transport;
  LivePairPath path;
};

struct Looks {
  std::vector<live_pair_path_event::KeyPollDue> now;
  std::vector<std::pair<milliseconds, live_pair_path_event::KeyPollDue>> later;
  OwnerOutbox<LivePairPathEvent> Outbox() {
    OwnerOutbox<LivePairPathEvent>::Sink sink;
    sink.emit = [this](LivePairPathEvent due) { now.push_back(std::get<live_pair_path_event::KeyPollDue>(due)); };
    sink.after = [this](milliseconds delay, LivePairPathEvent due) {
      later.emplace_back(delay, std::get<live_pair_path_event::KeyPollDue>(due));
      return static_cast<pp::OwnerExecutor::TimerId>(later.size());
    };
    sink.cancel = [](pp::OwnerExecutor::TimerId) {};
    return OwnerOutbox<LivePairPathEvent>(std::move(sink));
  }
};

TEST(LivePairPathKeyWaitTest, ALookEveryRoundThenItGivesUp) {
  const live_testing::FakeLivePolicy policy;
  PairRig rig(policy, 3, milliseconds(1'000));
  LivePairPath& wait = rig.path;
  Looks looks;
  wait.SetOutbox(looks.Outbox());
  EXPECT_TRUE(wait.BeginKeyWait("account:offerer")) << "a round runs before the first look";
  EXPECT_TRUE(wait.KeyWaiting());
  EXPECT_EQ(wait.KeyWaitFor(), "account:offerer");
  ASSERT_EQ(looks.later.size(), 1u);
  EXPECT_EQ(looks.later[0].first, milliseconds(1'000));
  const auto absent = [] { return false; };
  EXPECT_EQ(wait.OnKeyPollDue(looks.later.back().second, absent), LivePairPath::KeyLook::Again);
  EXPECT_EQ(wait.OnKeyPollDue(looks.later.back().second, absent), LivePairPath::KeyLook::Again);
  EXPECT_EQ(looks.later.size(), 3u);
  EXPECT_EQ(wait.OnKeyPollDue(looks.later.back().second, absent), LivePairPath::KeyLook::GaveUp)
      << "three looks, spent";
}

TEST(LivePairPathKeyWaitTest, TheKeyFoundEndsItAndALaterLookIsStale) {
  const live_testing::FakeLivePolicy policy;
  PairRig rig(policy, 90, milliseconds(1'000));
  LivePairPath& wait = rig.path;
  Looks looks;
  wait.SetOutbox(looks.Outbox());
  (void)wait.BeginKeyWait("account:offerer");
  const live_pair_path_event::KeyPollDue first = looks.later.back().second;
  EXPECT_EQ(wait.OnKeyPollDue(first, [] { return true; }), LivePairPath::KeyLook::Ready);
  wait.EndKeyWait();
  EXPECT_FALSE(wait.KeyWaiting());
  EXPECT_TRUE(wait.KeyWaitFor().empty());
  EXPECT_EQ(wait.OnKeyPollDue(first, [] { return true; }), LivePairPath::KeyLook::Stale) << "the wait is over";
  (void)wait.BeginKeyWait("account:other");
  EXPECT_EQ(wait.OnKeyPollDue(first, [] { return true; }), LivePairPath::KeyLook::Stale) << "a newer wait";
}

TEST(LivePairPathKeyWaitTest, NoRoundsLooksOnceAtOnceAndGivesUp) {
  const live_testing::FakeLivePolicy policy;
  PairRig rig(policy, 90, milliseconds(1'000));
  LivePairPath& wait = rig.path;
  Looks looks;
  wait.SetOutbox(looks.Outbox());
  wait.SetKeyWaitRounds(0);
  EXPECT_FALSE(wait.BeginKeyWait("account:offerer"));
  ASSERT_EQ(looks.now.size(), 1u);
  bool asked = false;
  EXPECT_EQ(wait.OnKeyPollDue(looks.now[0], [&] { return asked = true; }), LivePairPath::KeyLook::GaveUp);
  EXPECT_FALSE(asked) << "no look may find it: the store is not read";
}

} // namespace
} // namespace pbr

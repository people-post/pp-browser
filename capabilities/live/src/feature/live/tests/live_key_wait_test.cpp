// live-sessions S5: a pair leg's wait for the session's key (LiveKeyWait, from calls' 1:1 path; V015) — one wait at a
// time, a look every round for at most `rounds` looks, a stale look dropped. Its looks go through an outbox the test
// plays (nothing runs by itself).
#include "feature/live/LiveKeyWait.h"

#include <gtest/gtest.h>

#include <chrono>
#include <vector>

namespace pbr {
namespace {

using std::chrono::milliseconds;

struct Looks {
  std::vector<live_key_event::PollDue> now;
  std::vector<std::pair<milliseconds, live_key_event::PollDue>> later;
  OwnerOutbox<live_key_event::PollDue> Outbox() {
    OwnerOutbox<live_key_event::PollDue>::Sink sink;
    sink.emit = [this](live_key_event::PollDue due) { now.push_back(due); };
    sink.after = [this](milliseconds delay, live_key_event::PollDue due) {
      later.emplace_back(delay, due);
      return static_cast<pp::OwnerExecutor::TimerId>(later.size());
    };
    sink.cancel = [](pp::OwnerExecutor::TimerId) {};
    return OwnerOutbox<live_key_event::PollDue>(std::move(sink));
  }
};

TEST(LiveKeyWaitTest, ALookEveryRoundThenItGivesUp) {
  LiveKeyWait wait(3, milliseconds(1'000));
  Looks looks;
  wait.SetOutbox(looks.Outbox());
  EXPECT_TRUE(wait.Begin("account:offerer")) << "a round runs before the first look";
  EXPECT_TRUE(wait.Waiting());
  EXPECT_EQ(wait.Who(), "account:offerer");
  ASSERT_EQ(looks.later.size(), 1u);
  EXPECT_EQ(looks.later[0].first, milliseconds(1'000));
  const auto absent = [] { return false; };
  EXPECT_EQ(wait.OnPollDue(looks.later.back().second, absent), LiveKeyWait::Look::Again);
  EXPECT_EQ(wait.OnPollDue(looks.later.back().second, absent), LiveKeyWait::Look::Again);
  EXPECT_EQ(looks.later.size(), 3u);
  EXPECT_EQ(wait.OnPollDue(looks.later.back().second, absent), LiveKeyWait::Look::GaveUp) << "three looks, spent";
}

TEST(LiveKeyWaitTest, TheKeyFoundEndsItAndALaterLookIsStale) {
  LiveKeyWait wait(90, milliseconds(1'000));
  Looks looks;
  wait.SetOutbox(looks.Outbox());
  (void)wait.Begin("account:offerer");
  const live_key_event::PollDue first = looks.later.back().second;
  EXPECT_EQ(wait.OnPollDue(first, [] { return true; }), LiveKeyWait::Look::Ready);
  wait.End();
  EXPECT_FALSE(wait.Waiting());
  EXPECT_TRUE(wait.Who().empty());
  EXPECT_EQ(wait.OnPollDue(first, [] { return true; }), LiveKeyWait::Look::Stale) << "the wait is over";
  (void)wait.Begin("account:other");
  EXPECT_EQ(wait.OnPollDue(first, [] { return true; }), LiveKeyWait::Look::Stale) << "a newer wait";
}

TEST(LiveKeyWaitTest, NoRoundsLooksOnceAtOnceAndGivesUp) {
  LiveKeyWait wait(90, milliseconds(1'000));
  Looks looks;
  wait.SetOutbox(looks.Outbox());
  wait.SetRounds(0);
  EXPECT_FALSE(wait.Begin("account:offerer"));
  ASSERT_EQ(looks.now.size(), 1u);
  bool asked = false;
  EXPECT_EQ(wait.OnPollDue(looks.now[0], [&] { return asked = true; }), LiveKeyWait::Look::GaveUp);
  EXPECT_FALSE(asked) << "no look may find it: the store is not read";
}

} // namespace
} // namespace pbr

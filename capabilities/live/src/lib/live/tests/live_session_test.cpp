// A live session's roles and the seat it asks a media relay for (CR029 move 4d): the session id is the auth, the
// product's rates pass through, and the direction a role does not use is 0.
#include "lib/live/LiveSession.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

namespace pbr {
namespace {

TEST(LiveSessionTest, RolesPublishAndSubscribe) {
  EXPECT_TRUE(LiveRolePublishes(LiveRole::Publisher));
  EXPECT_FALSE(LiveRoleSubscribes(LiveRole::Publisher));
  EXPECT_FALSE(LiveRolePublishes(LiveRole::Subscriber));
  EXPECT_TRUE(LiveRoleSubscribes(LiveRole::Subscriber));
  EXPECT_TRUE(LiveRolePublishes(LiveRole::PublisherAndSubscriber));
  EXPECT_TRUE(LiveRoleSubscribes(LiveRole::PublisherAndSubscriber));
}

TEST(LiveSessionTest, ThePublisherAndSubscriberSeatAsksBothRatesAsGiven) {
  const LiveRelaySeatRequest seat =
      MakeLiveRelaySeatRequest(LiveRole::PublisherAndSubscriber, "call:1", 3, 282'000, 564'000);
  EXPECT_EQ(seat.session_id, "call:1");
  EXPECT_EQ(seat.auth, "call:1") << "the relay admits the seat by its session id";
  EXPECT_EQ(seat.participants, 3);
  EXPECT_EQ(seat.up_bps, 282'000);
  EXPECT_EQ(seat.down_bps, 564'000);
}

TEST(LiveSessionTest, APublishersSeatReceivesNothing) {
  const LiveRelaySeatRequest seat = MakeLiveRelaySeatRequest(LiveRole::Publisher, "live:show:1", 1, 1'264'000, 0);
  EXPECT_EQ(seat.session_id, "live:show:1");
  EXPECT_EQ(seat.auth, "live:show:1");
  EXPECT_EQ(seat.participants, 1);
  EXPECT_EQ(seat.up_bps, 1'264'000);
  EXPECT_EQ(seat.down_bps, 0);
  EXPECT_EQ(MakeLiveRelaySeatRequest(LiveRole::Publisher, "s", 1, 64'000, 9'999).down_bps, 0)
      << "a down rate given to a publisher is dropped";
}

TEST(LiveSessionTest, ASubscribersSeatSendsNothing) {
  const LiveRelaySeatRequest seat = MakeLiveRelaySeatRequest(LiveRole::Subscriber, "live:show", 1, 0, 64'000);
  EXPECT_EQ(seat.session_id, "live:show");
  EXPECT_EQ(seat.auth, "live:show");
  EXPECT_EQ(seat.participants, 1);
  EXPECT_EQ(seat.up_bps, 0);
  EXPECT_EQ(seat.down_bps, 64'000);
  EXPECT_EQ(MakeLiveRelaySeatRequest(LiveRole::Subscriber, "s", 1, 9'999, 64'000).up_bps, 0)
      << "an up rate given to a subscriber is dropped";
}

} // namespace
} // namespace pbr

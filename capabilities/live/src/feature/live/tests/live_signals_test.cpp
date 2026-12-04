// live-sessions S5: the port a live session's control reaches its participants through (ILiveSignals, DESIGN § Ports):
// neutral signals, each named for the logs, carried by the product (the fake records what a test's product was asked).
#include "feature/live/ILiveSignals.h"
#include "feature/live/testing/FakeLiveSignals.h"

#include <gtest/gtest.h>

#include <iterator>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace pbr {
namespace {

using live_testing::FakeLiveSignals;

TEST(LiveSignalsTest, EverySignalHasItsOwnName) {
  const LiveSignal all[] = {LiveSeatNotice{},     LiveSeatTrouble{},    LiveSeatRefused{}, LivePunch{},
                            LiveGaveUpReaching{}, LiveKeyframeWanted{}, LiveCaps{}};
  static_assert(std::size(all) == std::variant_size_v<LiveSignal>, "one of each");
  std::set<std::string> names;
  for (const LiveSignal& signal : all) {
    names.insert(LiveSignalName(signal));
  }
  EXPECT_EQ(names.size(), std::size(all));
  EXPECT_STREQ(LiveSignalName(LiveSeatNotice{}), "seat_notice");
  EXPECT_STREQ(LiveSignalName(LiveCaps{}), "caps");
}

TEST(LiveSignalsTest, TheCarrierIsToldTheSessionTheRecipientsAndTheSignal) {
  FakeLiveSignals carrier;
  ILiveSignals& signals = carrier;
  signals.Send("s1", {}, LiveSeatNotice{"relay-a", "/ip4/203.0.113.5/udp/4001/quic-v1", 77});
  signals.Send("s1", {"p2"}, LiveKeyframeWanted{12});
  ASSERT_EQ(carrier.sent.size(), 2u);
  EXPECT_EQ(carrier.sent[0].session, "s1");
  EXPECT_TRUE(carrier.sent[0].to.empty()) << "empty: everyone else in the session";
  EXPECT_EQ(std::get<LiveSeatNotice>(carrier.sent[0].signal),
            (LiveSeatNotice{"relay-a", "/ip4/203.0.113.5/udp/4001/quic-v1", 77}));
  EXPECT_EQ(carrier.sent[1].to, std::vector<LiveParticipantId>{"p2"});
  EXPECT_EQ(std::get<LiveKeyframeWanted>(carrier.sent[1].signal).stream_id, 12u);
}

} // namespace
} // namespace pbr

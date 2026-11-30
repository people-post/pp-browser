// A live seat's attach request on the mesh (CR029 move 4d): the hop, its dial hint and the seat's fields, field by
// field; the quote's video offer keeps the mesh's defaults for the product to set.
#include "domain/call_media/LiveRelayAttach.h"
#include "mesh/types/MediaChannel.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>
#include "common/MeshAlias.h"

namespace pbr {
namespace {

TEST(LiveRelayAttachTest, TheSeatBecomesTheMeshsAttachRequest) {
  const LiveRelaySeatRequest seat =
      MakeLiveRelaySeatRequest(LiveRole::PublisherAndSubscriber, "call:1", 4, 282'000, 846'000);
  const mesh::MediaRelayAttachRequest request = ToMediaRelayAttachRequest(seat, "12D3KooWHop", "/ip4/1.2.3.4/tcp/443");
  EXPECT_EQ(request.hop_peer_id, "12D3KooWHop");
  EXPECT_EQ(request.hop_multiaddr, "/ip4/1.2.3.4/tcp/443");
  EXPECT_EQ(request.session_id, "call:1");
  EXPECT_EQ(request.auth, "call:1");
  EXPECT_EQ(request.quote.session_id, "call:1");
  EXPECT_EQ(request.quote.participants, 4);
  EXPECT_EQ(request.quote.want_up_bps, 282'000);
  EXPECT_EQ(request.quote.want_down_bps, 846'000);
  EXPECT_EQ(request.quote.video_levels, std::vector<uint8_t>{mesh::kDefaultVideoLevel}) << "the mesh's default offer";
  EXPECT_EQ(request.quote.video_parallel, 1);
}

TEST(LiveRelayAttachTest, NoDialHintLeavesTheMultiaddrEmpty) {
  const mesh::MediaRelayAttachRequest request =
      ToMediaRelayAttachRequest(MakeLiveRelaySeatRequest(LiveRole::Subscriber, "live:show", 1, 0, 64'000), "hop1", "");
  EXPECT_EQ(request.hop_peer_id, "hop1");
  EXPECT_TRUE(request.hop_multiaddr.empty());
  EXPECT_EQ(request.quote.want_up_bps, 0);
  EXPECT_EQ(request.quote.want_down_bps, 64'000);
}

} // namespace
} // namespace pbr

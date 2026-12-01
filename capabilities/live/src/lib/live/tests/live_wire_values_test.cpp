// The values a live session puts on the wire, pinned byte for byte: calls and broadcast derive them the same way on
// every device and release, so a change here breaks a call or a show between versions (CR029 move 4: no wire change).
#include "common/media/CallMediaProtocol.h"
#include "common/media/MediaRelayStream.h"
#include "lib/live/MediaKeyWrap.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

namespace pbr {
namespace {

// The `media_relay` stream a publisher sends on (FNV-1a 32 of its identity, never 0): calls give the Account id,
// broadcast the publisher's mesh PeerId. Values as computed before the move.
TEST(LiveWireValuesTest, PublisherStreamIdForIdentityIsPinned) {
  EXPECT_EQ(PublisherStreamIdForIdentity(""), 1u);
  EXPECT_EQ(PublisherStreamIdForIdentity("a"), 3826002220u);
  EXPECT_EQ(PublisherStreamIdForIdentity("alice"), 2267157479u);
  EXPECT_EQ(PublisherStreamIdForIdentity("account:9f3c2e"), 406544178u);
  EXPECT_EQ(PublisherStreamIdForIdentity("12D3KooWPub"), 4051927810u);
  EXPECT_EQ(PublisherStreamIdForIdentity("12D3KooWPeerA"), 3696149046u);
}

// The AAD a wrapped media key is sealed under (V015): `<label>|<session_id>|<epoch>|<key_id>`.
TEST(LiveWireValuesTest, MediaKeyWrapAadIsPinned) {
  EXPECT_EQ(MediaKeyWrapAad("broadcast_media_key", "live:show:00ff", 3, "k1"),
            "broadcast_media_key|live:show:00ff|3|k1");
  EXPECT_EQ(MediaKeyWrapAad("x", "s", 0, "k"), "x|s|0|k");
}

// A wrapped key unwraps under the same label, session, epoch and key id only.
TEST(LiveWireValuesTest, MediaKeyWrapRoundTripsUnderItsAadOnly) {
  const ByteVector session_key(32, 0x11);
  const ByteVector key(32, 0x22);
  auto wrapped = WrapMediaKeyB64("broadcast_media_key", session_key, key, "live:show:00ff", 3, "k1");
  ASSERT_TRUE(wrapped);
  auto back = UnwrapMediaKeyB64("broadcast_media_key", session_key, *wrapped, "live:show:00ff", 3, "k1");
  ASSERT_TRUE(back);
  EXPECT_EQ(*back, key);
  EXPECT_FALSE(UnwrapMediaKeyB64("call_media_key", session_key, *wrapped, "live:show:00ff", 3, "k1"));
  EXPECT_FALSE(UnwrapMediaKeyB64("broadcast_media_key", session_key, *wrapped, "live:show:00ff", 4, "k1"));
}

// The direct leg's protocol id is the realtime protocol's.
TEST(LiveWireValuesTest, CallMediaDirectProtocolIdIsPinned) {
  EXPECT_EQ(std::string(kCallMediaDirectProtocolId), "/pp/realtime/1.0.0");
}

} // namespace
} // namespace pbr

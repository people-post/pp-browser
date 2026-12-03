#include "domain/call_media/CallMediaFrameCrypto.h"
#include "mesh/l4/shared/MediaFrame.h"
#include "mesh/types/MediaChannel.h"
#include "common/MeshAlias.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace pbr {
namespace {

const mesh::ByteVector kKey(32, 0x42);
const std::vector<uint8_t> kOpus = {1, 2, 3, 4, 5};

mesh::MediaDataFrame Sealed(const std::string& context, uint16_t channel = mesh::kMediaChannelAudio) {
  mesh::MediaDataFrame f;
  f.stream_id = 77;
  f.channel_id = channel;
  f.channel_type = mesh::MediaChannelTypeFor(channel);
  f.seq = 9;
  f.instance = 0x1234;
  EXPECT_TRUE(mesh::SealMediaFrame(kKey, context, 1, f, kOpus));
  return f;
}

// The seal contexts are wire values, pinned byte for byte: a frame sealed by one release opens in the next only if
// they stay (CR029 move 4: no wire change). Broadcast's (`broadcast-media|…`) is pinned in broadcast's tests.
TEST(CallMediaFrameCryptoTest, TheSealContextsArePinned) {
  EXPECT_EQ(CallMediaDirectContext("call:1"), "call-media|call:1");
  EXPECT_EQ(CallMediaSfuContext("call:1"), "call-media-sfu|call:1");
  EXPECT_EQ(CallMediaDirectContext(""), "call-media|");
  EXPECT_EQ(CallMediaSfuContext(""), "call-media-sfu|");
}

// A029 H2: one frame for every path; the context keeps a frame to the feature, path and session it was sealed for.
TEST(CallMediaFrameCryptoTest, AFrameOpensOnlyUnderItsOwnPathAndCall) {
  const auto sfu = Sealed(CallMediaSfuContext("call:1"));
  auto opened = mesh::OpenMediaFrame(kKey, CallMediaSfuContext("call:1"), 1, sfu);
  ASSERT_TRUE(opened) << opened.error().message;
  EXPECT_EQ(*opened, kOpus);
  EXPECT_FALSE(mesh::OpenMediaFrame(kKey, CallMediaDirectContext("call:1"), 1, sfu)) << "the 1:1 path";
  EXPECT_FALSE(mesh::OpenMediaFrame(kKey, CallMediaSfuContext("call:2"), 1, sfu)) << "another call";

  const auto direct = Sealed(CallMediaDirectContext("call:1"));
  EXPECT_TRUE(mesh::OpenMediaFrame(kKey, CallMediaDirectContext("call:1"), 1, direct));
  EXPECT_FALSE(mesh::OpenMediaFrame(kKey, CallMediaSfuContext("call:1"), 1, direct)) << "a hop's fan-out";
}

// A group call seals once: every participant holding the epoch key opens the same bytes.
TEST(CallMediaFrameCryptoTest, OneSealOpensForEveryParticipantWithTheKey) {
  const auto video = Sealed(CallMediaSfuContext("call:g"), mesh::VideoChannel(mesh::kDefaultVideoLevel));
  const auto wire = mesh::EncodeMediaDataFrame(video);
  for (int peer = 0; peer < 2; ++peer) {
    auto frame = mesh::DecodeMediaDataFrame(wire);
    ASSERT_TRUE(frame);
    EXPECT_TRUE(mesh::OpenMediaFrame(kKey, CallMediaSfuContext("call:g"), 1, *frame));
  }
  EXPECT_FALSE(mesh::OpenMediaFrame(mesh::ByteVector(32, 0x24), CallMediaSfuContext("call:g"), 1, video));
}

// --- Sealed frames, byte for byte (live-sessions S2, LS004) ----------------------------------------------------------
// A frame's whole wire form for fixed inputs: the clear header, then the payload sealed under the key, the epoch, the
// header and the context (pp-cpp-mesh MediaFrame, A029 H2). The nonce is derived from the header and the epoch, never
// random and never sent, so the bytes are deterministic: a change here means a frame sealed by one release no longer
// opens in another. The hop path's own send is checked against the hop pin in calls' call_hop_media_channel_test.

const mesh::ByteVector kPinKey(32, 0x42);
constexpr uint32_t kPinEpoch = 3;
constexpr uint64_t kPinInstance = 0x0123456789ABCDEFull;
const std::vector<uint8_t> kPinPayload = {0xF8, 0x01, 0x02, 0x03}; // an Opus TOC byte and three bytes

std::string Hex(const std::vector<uint8_t>& bytes) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string out;
  for (const uint8_t b : bytes) {
    out.push_back(kDigits[b >> 4]);
    out.push_back(kDigits[b & 0x0F]);
  }
  return out;
}

/** An audio frame as the path builds it: `stream_id` the publisher's on a hop, 0 on the pair (the leg coordinator). */
mesh::MediaDataFrame PinFrame(const uint32_t stream_id) {
  mesh::MediaDataFrame f;
  f.stream_id = stream_id;
  f.channel_id = mesh::kMediaChannelAudio;
  f.channel_type = mesh::MediaChannelTypeFor(mesh::kMediaChannelAudio);
  f.seq = 9;
  f.mark = 0;
  f.capture_ts = 180;
  f.instance = kPinInstance;
  return f;
}

std::vector<uint8_t> SealedPin(const std::string& context, const uint32_t stream_id) {
  mesh::MediaDataFrame f = PinFrame(stream_id);
  EXPECT_TRUE(mesh::SealMediaFrame(kPinKey, context, kPinEpoch, f, kPinPayload));
  return mesh::EncodeMediaDataFrame(f);
}

void ExpectOpensToThePayload(const std::string& context, const std::vector<uint8_t>& wire, const uint32_t stream_id) {
  auto frame = mesh::DecodeMediaDataFrame(wire);
  ASSERT_TRUE(frame) << frame.error().message;
  EXPECT_EQ(frame->stream_id, stream_id);
  EXPECT_EQ(frame->channel_id, mesh::kMediaChannelAudio);
  EXPECT_EQ(frame->seq, 9u);
  EXPECT_EQ(frame->capture_ts, 180u);
  EXPECT_EQ(frame->instance, kPinInstance);
  auto opened = mesh::OpenMediaFrame(kPinKey, context, kPinEpoch, *frame);
  ASSERT_TRUE(opened) << opened.error().message;
  EXPECT_EQ(*opened, kPinPayload);
}

// The nonce: channel, stream, instance, seq, epoch, then zeros (big endian).
TEST(CallMediaFrameCryptoTest, TheNonceIsDerivedAndPinned) {
  const auto nonce = mesh::MediaFrameNonce(mesh::kMediaChannelAudio, 2267157479u, kPinInstance, 9, kPinEpoch);
  EXPECT_EQ(Hex({nonce.begin(), nonce.end()}),
            "00"
            "872213e7"
            "0123456789abcdef"
            "00000009"
            "00000003"
            "000000");
  const auto pair = mesh::MediaFrameNonce(mesh::kMediaChannelAudio, 0, kPinInstance, 9, kPinEpoch);
  EXPECT_EQ(Hex({pair.begin(), pair.end()}),
            "00"
            "00000000"
            "0123456789abcdef"
            "00000009"
            "00000003"
            "000000");
}

// A hop's frame: the publisher's stream (PublisherStreamIdForIdentity("alice")), sealed for `call-media-sfu|<id>`.
TEST(CallMediaFrameCryptoTest, ASealedHopFrameIsPinned) {
  const std::string context = CallMediaSfuContext("call:pin");
  const std::vector<uint8_t> wire = SealedPin(context, 2267157479u);
  EXPECT_EQ(Hex(wire),
            "40"                                 // version 4, Forward, no mark
            "00"                                 // channel: audio
            "872213e7"                           // stream
            "00000009"                           // seq
            "000000b4"                           // capture_ts 180
            "0123456789abcdef"                   // instance
            "00"                                 // no extensions
            "a6284baf"                           // the payload, sealed
            "ef0db7617fb2ceb00a1e0dd25ec5b19b"); // the tag
  EXPECT_EQ(SealedPin(context, 2267157479u), wire) << "the same inputs seal to the same bytes";
  ExpectOpensToThePayload(context, wire, 2267157479u);
}

// The pair's frame (a 1:1 call's leg): stream 0, sealed for `call-media|<id>`.
TEST(CallMediaFrameCryptoTest, ASealedPairFrameIsPinned) {
  const std::string context = CallMediaDirectContext("call:pin");
  const std::vector<uint8_t> wire = SealedPin(context, 0);
  EXPECT_EQ(Hex(wire),
            "40"                                 // version 4, Forward, no mark
            "00"                                 // channel: audio
            "00000000"                           // stream 0: the pair
            "00000009"                           // seq
            "000000b4"                           // capture_ts 180
            "0123456789abcdef"                   // instance
            "00"                                 // no extensions
            "7fae8e51"                           // the payload, sealed
            "a330a63d5db8b4a7a8f3b9df46e6df5c"); // the tag
  EXPECT_EQ(SealedPin(context, 0), wire) << "the same inputs seal to the same bytes";
  ExpectOpensToThePayload(context, wire, 0);
}

} // namespace
} // namespace pbr

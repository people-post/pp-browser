#include "feature/calls/CallHopMediaChannel.h"
#include "lib/media/MediaEngineAdapter.h"
#include "domain/call_media/MonotonicNowClock.h"
#include "amp/L1/Clock.h"

#include "domain/call_media/CallMediaFrameCrypto.h"
#include "mesh/l4/shared/MediaFrame.h"
#include "mesh/types/MediaChannel.h"
#include "common/MeshAlias.h"
#include "common/Utilities.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace pbr {
namespace {

// V057 6: the group path's data plane keeps the publisher streams and the live key ring for its call.
class CallHopMediaChannelTest : public ::testing::Test {
protected:
  void SetUp() override {
    engine_.SetSkipDeviceOpenForTest(true);
    channel_ = std::make_shared<CallHopMediaChannel>("call:hop", std::make_shared<CallEngine>("call:hop", port_),
                                                     relay_, MonotonicNowClock::Process());
  }
  void TearDown() override { engine_.Stop(); }

  MediaEngine engine_;
  MediaEngineAdapter port_{engine_};
  std::shared_ptr<CallHopRelaySend> relay_ = std::make_shared<CallHopRelaySend>();
  std::shared_ptr<CallHopMediaChannel> channel_;
};

TEST_F(CallHopMediaChannelTest, StreamsAreKeptUntilTheHopIsLeft) {
  channel_->SetLocalStreamId(7);
  channel_->AddRemoteStream(11);
  channel_->AddRemoteStream(12);
  channel_->AddRemoteStream(11);
  EXPECT_EQ(channel_->LocalStreamId(), 7u);
  EXPECT_EQ(channel_->RemoteStreamCount(), 2u) << "a stream announced twice is one stream";
  auto remote = channel_->RemoteStreams();
  std::sort(remote.begin(), remote.end());
  EXPECT_EQ(remote, (std::vector<uint32_t>{11, 12}));

  channel_->ResetStreams();
  EXPECT_EQ(channel_->LocalStreamId(), 0u);
  EXPECT_EQ(channel_->RemoteStreamCount(), 0u);
}

TEST_F(CallHopMediaChannelTest, AStreamAsksForItsKeyframeOnce) {
  EXPECT_TRUE(channel_->FirstVideoRefresh(11));
  EXPECT_FALSE(channel_->FirstVideoRefresh(11));
  EXPECT_TRUE(channel_->FirstVideoRefresh(12));
}

TEST_F(CallHopMediaChannelTest, ARotationReachesOnlyALiveRing) {
  channel_->InstallKey(2, ByteVector(32, 0x22)); // no attach yet: nothing to rotate
  EXPECT_FALSE(channel_->HasLiveKeys());
  auto keys = std::make_shared<SfuKeyRing>();
  keys->Install(1, ByteVector(32, 0x11), 1000);
  channel_->MakeLive(keys);
  ASSERT_TRUE(channel_->HasLiveKeys());
  channel_->InstallKey(2, ByteVector(32, 0x22));
  EXPECT_EQ(keys->Current(util::MonotonicNowMs()).epoch, 2u) << "the committed attach's ring takes the rotation";
}

// --- B003: no cleartext media path ----------------------------------------------------------------------

/** A relay client that keeps what is sent on it. */
class SentFramesRelay final : public mesh::IMediaRelayClient {
public:
  Roe<std::string> LocalPeerIdBase58() const override { return std::string("12D3KooWLocal"); }
  bool IsStarted() const override { return true; }
  mesh::MediaRelayRoe<mesh::MediaRelayQuote> RequestQuote(const std::string& /*hop*/,
                                                          const mesh::MediaRelayQuoteRequest& /*request*/,
                                                          int /*timeout_ms*/) override {
    return mesh::MediaRelayFailure::Of(mesh::MediaRelayErr::Generic, "unused");
  }
  mesh::MediaRelayRoe<mesh::MediaRelayAttachResult> AcceptAndAttach(
      const std::string& /*hop*/, const std::string& /*quote_id*/, const std::string& /*session_id*/,
      const std::string& /*auth*/, std::function<void(mesh::MediaDataFrame)> /*on*/, int /*timeout_ms*/) override {
    return mesh::MediaRelayFailure::Of(mesh::MediaRelayErr::Generic, "unused");
  }
  void StartClientFrameReader() override {}
  mesh::MediaRelayRoe<mesh::MediaRelayAttachResult> AttachAsLocalHop(
      const std::string& /*session_id*/, std::function<void(mesh::MediaDataFrame)> /*on_frame*/) override {
    return mesh::MediaRelayFailure::Of(mesh::MediaRelayErr::Generic, "unused");
  }
  mesh::MediaRelayRoe<void> Subscribe(uint32_t /*stream_id*/, uint16_t /*channel_id*/) override { return {}; }
  mesh::MediaRelayRoe<void> Unsubscribe(uint32_t /*stream_id*/, uint16_t /*channel_id*/) override { return {}; }
  mesh::MediaRelayRoe<void> SendFrame(const mesh::MediaDataFrame& frame) override {
    sent.push_back(frame);
    return {};
  }
  void Detach() override {}
  bool IsAttached() const override { return true; }
  bool IsLocalHopAttached() const override { return false; }

  std::vector<mesh::MediaDataFrame> sent;
};

MediaEngine::MediaPacket AudioPacket(const uint32_t seq) {
  MediaEngine::MediaPacket pkt;
  pkt.channel_id = mesh::kMediaChannelAudio;
  pkt.seq = seq;
  pkt.instance = 0xBB;
  pkt.capture_ts = seq * 20;
  pkt.payload = {0xF8}; // one Opus TOC byte
  return pkt;
}

TEST_F(CallHopMediaChannelTest, NoKeyNothingIsSent) {
  SentFramesRelay relay;
  relay_->Set(&relay);
  channel_->SetLocalStreamId(7);
  auto keys = std::make_shared<SfuKeyRing>(); // a ring that holds no key yet
  channel_->MakeLive(keys);
  const MediaEngine::PacketSendFn send = channel_->MakeSendFn();
  send(AudioPacket(1));
  EXPECT_TRUE(relay.sent.empty()) << "a packet with no key to seal it is dropped, never sent in clear";

  keys->Install(1, ByteVector(32, 0x11), util::MonotonicNowMs());
  send(AudioPacket(2));
  ASSERT_EQ(relay.sent.size(), 1u);
  EXPECT_TRUE(mesh::OpenMediaFrame(ByteVector(32, 0x11), CallMediaSfuContext("call:hop"), 1, relay.sent[0]))
      << "sealed once the key is there";
  relay_->Set(nullptr);
}

// The hop path's own send, byte for byte (live-sessions S2, LS004): for these fixed inputs it puts out exactly the
// sealed hop frame live pins in call_media_frame_crypto_test (ASealedHopFrameIsPinned), so a move of the path that
// changes the frame's header, its stream, its context or its seal fails here.
TEST_F(CallHopMediaChannelTest, ItsSealedFrameIsTheOnePinned) {
  SentFramesRelay relay;
  relay_->Set(&relay);
  auto channel = std::make_shared<CallHopMediaChannel>("call:pin", std::make_shared<CallEngine>("call:pin", port_),
                                                       relay_, MonotonicNowClock::Process());
  channel->SetLocalStreamId(2267157479u); // PublisherStreamIdForIdentity("alice")
  auto keys = std::make_shared<SfuKeyRing>();
  keys->Install(3, ByteVector(32, 0x42), util::MonotonicNowMs()); // a key taken from a peer: it seals at once
  channel->MakeLive(keys);
  MediaEngine::MediaPacket pkt;
  pkt.channel_id = mesh::kMediaChannelAudio;
  pkt.seq = 9;
  pkt.mark = 0;
  pkt.instance = 0x0123456789ABCDEFull;
  pkt.capture_ts = 180;
  pkt.payload = {0xF8, 0x01, 0x02, 0x03};
  channel->MakeSendFn()(pkt);
  ASSERT_EQ(relay.sent.size(), 1u);
  const std::vector<uint8_t> wire = mesh::EncodeMediaDataFrame(relay.sent[0]);
  std::string hex;
  for (const uint8_t b : wire) {
    static constexpr char kDigits[] = "0123456789abcdef";
    hex.push_back(kDigits[b >> 4]);
    hex.push_back(kDigits[b & 0x0F]);
  }
  EXPECT_EQ(hex,
            "4000872213e700000009000000b40123456789abcdef00"
            "a6284bafef0db7617fb2ceb00a1e0dd25ec5b19b");
  relay_->Set(nullptr);
}

TEST_F(CallHopMediaChannelTest, ASendWithNoRelayClientIsACountedDrop) {
  // S0 (#890): the device's relay deps cleared under the call (a mesh stop) — every send the engine makes meanwhile is
  // a counted drop, as one the client refuses is. The engine runs the call (its own sends go elsewhere).
  ASSERT_TRUE(engine_.StartDuplex("call:hop", [](const MediaEngine::MediaPacket& /*pkt*/) {}));
  channel_->SetLocalStreamId(7);
  auto keys = std::make_shared<SfuKeyRing>();
  keys->Install(1, ByteVector(32, 0x11), util::MonotonicNowMs());
  channel_->MakeLive(keys);
  const MediaEngine::PacketSendFn send = channel_->MakeSendFn();
  const uint64_t before = engine_.HealthSnapshot().outbound_drops;
  for (uint32_t seq = 1; seq <= 5; ++seq) {
    send(AudioPacket(seq));
  }
  EXPECT_EQ(engine_.HealthSnapshot().outbound_drops - before, 5u) << "no client: each send counted";

  SentFramesRelay relay;
  relay_->Set(&relay);
  send(AudioPacket(6));
  ASSERT_EQ(relay.sent.size(), 1u);
  relay_->Set(nullptr); // the deps change again
  send(AudioPacket(7));
  send(AudioPacket(8));
  EXPECT_EQ(engine_.HealthSnapshot().outbound_drops - before, 7u);
  EXPECT_EQ(relay.sent.size(), 1u);
}

TEST_F(CallHopMediaChannelTest, NoKeyNoFrameIsTaken) {
  // The engine runs the call: a frame it takes shows as a remote stream.
  ASSERT_TRUE(engine_.StartDuplex("call:hop", [](const MediaEngine::MediaPacket& /*pkt*/) {}));
  channel_->AddRemoteStream(11);
  auto sink = channel_->MakeFrameSink(std::make_shared<SfuKeyRing>(), std::make_shared<std::atomic<bool>>(true));
  mesh::MediaDataFrame frame;
  frame.stream_id = 11;
  frame.channel_id = mesh::kMediaChannelAudio;
  frame.seq = 1;
  frame.instance = 0xAA;
  frame.payload = {0xF8}; // in clear
  sink(frame);
  EXPECT_TRUE(engine_.HealthSnapshot().streams.empty()) << "a frame no key opens never reaches the engine";
  EXPECT_EQ(channel_->UnopenedFrames(), 1u) << "it is noted as a frame no key of the ring opened";
}

// --- V067: which frames say a publisher is alive ------------------------------------------------------

class HopFrameLivenessTest : public CallHopMediaChannelTest {
protected:
  void SetUp() override {
    CallHopMediaChannelTest::SetUp();
    keys_->Install(1, key_, 1000);
    sink_ = channel_->MakeFrameSink(keys_, std::make_shared<std::atomic<bool>>(true));
    channel_->AddRemoteStream(11);
  }
  /** A frame of stream 11 as its publisher sealed it under `key`. */
  mesh::MediaDataFrame Sealed(const uint32_t seq, const ByteVector& key, const uint32_t stream = 11,
                              const uint32_t epoch = 1) {
    mesh::MediaDataFrame frame;
    frame.stream_id = stream;
    frame.channel_id = 0;
    frame.seq = seq;
    frame.instance = 0xAA;
    frame.capture_ts = seq * 40;
    EXPECT_TRUE(
        mesh::SealMediaFrame(key, CallMediaSfuContext("call:hop"), epoch, frame, std::vector<uint8_t>{1, 2, 3}));
    return frame;
  }
  void Arrives(const mesh::MediaDataFrame& frame) {
    std::this_thread::sleep_for(std::chrono::milliseconds(3)); // a later wall ms than the frame before
    sink_(frame);
  }

  ByteVector key_ = ByteVector(32, 0x11);
  std::shared_ptr<SfuKeyRing> keys_ = std::make_shared<SfuKeyRing>();
  std::function<void(mesh::MediaDataFrame)> sink_;
};

TEST_F(HopFrameLivenessTest, AFrameThatOpensAndAdvancesSaysItsPublisherIsAlive) {
  EXPECT_EQ(channel_->LastFreshFrameMs(11), 0) << "nothing heard yet";
  Arrives(Sealed(5, key_));
  const int64_t first = channel_->LastFreshFrameMs(11);
  EXPECT_GT(first, 0);
  Arrives(Sealed(6, key_));
  EXPECT_GT(channel_->LastFreshFrameMs(11), first);
}

TEST_F(HopFrameLivenessTest, AReplayedOrOldFrameSaysNothing) {
  const mesh::MediaDataFrame frame = Sealed(5, key_);
  Arrives(frame);
  const int64_t heard = channel_->LastFreshFrameMs(11);
  Arrives(frame); // the hop sends it again
  Arrives(Sealed(4, key_));
  EXPECT_EQ(channel_->LastFreshFrameMs(11), heard) << "the hop can repeat a frame, not make one";
}

TEST_F(HopFrameLivenessTest, AFrameThatDoesNotOpenSaysNothing) {
  EXPECT_EQ(channel_->LastUnopenedFrameMs(), 0);
  Arrives(Sealed(5, ByteVector(32, 0x99))); // not the call's key: the hop (or anyone) made it up
  EXPECT_EQ(channel_->LastFreshFrameMs(11), 0);
  EXPECT_GT(channel_->LastUnopenedFrameMs(), 0) << "but that one came (V067: the others may hold a key we lack)";
  EXPECT_EQ(channel_->UnopenedFrames(), 1u);
}

TEST_F(HopFrameLivenessTest, AFrameOfAStreamLetGoThatDoesNotOpenIsStillNoted) {
  channel_->DropRemoteStream(11); // taken as gone here, while they took us as gone and moved the key on
  Arrives(Sealed(5, ByteVector(32, 0x99)));
  EXPECT_GT(channel_->LastUnopenedFrameMs(), 0) << "how a device left alone learns the others are still there";
}

// --- V068: a rotation this device minted seals once the others hold the key -----------------------------

TEST_F(HopFrameLivenessTest, AFrameUnderOurNewEpochTellsTheHeldRotationItsSenderHoldsIt) {
  const ByteVector rotated(32, 0x22);
  keys_->Install(2, rotated, util::MonotonicNowMs(), {11});
  EXPECT_EQ(keys_->Current(util::MonotonicNowMs()).epoch, 1u) << "stream 11 has not shown it holds epoch 2";
  Arrives(Sealed(5, key_)); // still the old epoch: it says nothing
  EXPECT_EQ(keys_->Current(util::MonotonicNowMs()).epoch, 1u);
  Arrives(Sealed(6, rotated, 11, 2));
  EXPECT_EQ(keys_->Current(util::MonotonicNowMs()).epoch, 2u);
  EXPECT_EQ(channel_->UnopenedFrames(), 0u) << "both epochs opened";
}

TEST_F(HopFrameLivenessTest, AStreamNotWantedSaysNothing) {
  Arrives(Sealed(5, key_, /*stream=*/12)); // never subscribed
  EXPECT_EQ(channel_->LastFreshFrameMs(12), 0);
  Arrives(Sealed(5, key_));
  ASSERT_GT(channel_->LastFreshFrameMs(11), 0);
  channel_->DropRemoteStream(11); // its publisher left
  EXPECT_EQ(channel_->LastFreshFrameMs(11), 0);
  EXPECT_EQ(channel_->RemoteStreamCount(), 0u);
  Arrives(Sealed(6, key_));
  EXPECT_EQ(channel_->LastFreshFrameMs(11), 0) << "what the hop still forwards of it is dropped";
  EXPECT_TRUE(channel_->FirstVideoRefresh(11)) << "a rejoin asks for its keyframe again";
}

// --- live-sessions S2: the channel counts on its path's clock -------------------------------------------------

/** The channel on a manual clock: when it notes a frame and which key it seals with is that clock's alone. */
class HopChannelOnAManualClockTest : public HopFrameLivenessTest {
protected:
  void SetUp() override {
    HopFrameLivenessTest::SetUp();
    channel_ = std::make_shared<CallHopMediaChannel>("call:hop", std::make_shared<CallEngine>("call:hop", port_),
                                                     relay_, clock_);
    sink_ = channel_->MakeFrameSink(keys_, std::make_shared<std::atomic<bool>>(true));
    channel_->AddRemoteStream(11);
  }
  void TearDown() override {
    sink_ = nullptr; // the channel and what it built go before the clock they read
    channel_.reset();
    HopFrameLivenessTest::TearDown();
  }

  pp::adp::VirtualClock clock_{50'000};
};

TEST_F(HopChannelOnAManualClockTest, AFrameIsNotedAtTheChannelsTime) {
  sink_(Sealed(5, key_));
  EXPECT_EQ(channel_->LastFreshFrameMs(11), 50'000);
  clock_.Advance(40); // one audio frame later (V067 1), and no real time passed
  sink_(Sealed(6, key_));
  EXPECT_EQ(channel_->LastFreshFrameMs(11), 50'040);
  clock_.Advance(40);
  sink_(Sealed(7, ByteVector(32, 0x99))); // a key the ring lacks
  EXPECT_EQ(channel_->LastUnopenedFrameMs(), 50'080);
  EXPECT_EQ(channel_->LastFreshFrameMs(11), 50'040);
}

TEST_F(HopChannelOnAManualClockTest, ARotationWeMintedSealsAtItsHoldBound) {
  SentFramesRelay relay;
  relay_->Set(&relay);
  channel_->SetLocalStreamId(7);
  channel_->MakeLive(keys_);
  const ByteVector rotated(32, 0x22);
  channel_->InstallKey(2, rotated, {11}); // stream 11 never shows it holds epoch 2: the hold runs to its bound
  const MediaEngine::PacketSendFn send = channel_->MakeSendFn();

  clock_.Advance(SfuKeyRing::kSealHoldMaxMs - 1);
  send(AudioPacket(1));
  clock_.Advance(1);
  send(AudioPacket(2));
  relay_->Set(nullptr);

  ASSERT_EQ(relay.sent.size(), 2u);
  const std::string context = CallMediaSfuContext("call:hop");
  EXPECT_TRUE(mesh::OpenMediaFrame(key_, context, 1, relay.sent[0])) << "1 ms short of the bound: the old epoch";
  EXPECT_TRUE(mesh::OpenMediaFrame(rotated, context, 2, relay.sent[1])) << "at the bound: the new one";
}

} // namespace
} // namespace pbr

#include "feature/live/LiveFrameChannel.h"
#include "feature/live/testing/FakeSessionEngine.h"
#include "domain/transport/MonotonicNowClock.h"
#include "amp/L1/Clock.h"

#include "mesh/l4/shared/MediaFrame.h"
#include "mesh/types/MediaChannel.h"
#include "common/MeshAlias.h"
#include "common/Utilities.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pbr {
namespace {

/**
 * The relay seat's frame context as calls passes it in (calls' CallMediaSfuContext, its wire): the input of the sealed
 * frame pinned below and in live_frame_crypto_test.
 */
std::string RelayContext(const std::string& id) {
  return "call-media-sfu|" + id;
}

using live_testing::FakeSessionEngine;

// V057 6 / live-sessions S3: a relay seat's data plane keeps the publisher streams and the session's key ring live;
// calls' group path runs it under the call's frame context ("call-media-sfu|<call id>").
class LiveFrameChannelTest : public ::testing::Test {
protected:
  void SetUp() override { channel_ = MakeChannel("call:hop", MonotonicNowClock::Process()); }

  std::shared_ptr<LiveFrameChannel> MakeChannel(const std::string& session_id, const pp::adp::Clock& clock) {
    return std::make_shared<LiveFrameChannel>(session_id, RelayContext(session_id),
                                              std::make_shared<LiveEngineHandle>(session_id, engine_), nullptr, clock);
  }
  /** The device's relay client now carries `channel`'s frames (a port onto it, as CallHopService opens one). */
  void UseRelay(mesh::IMediaRelayClient& relay, LiveFrameChannel& channel) {
    port_ = LiveSendPort::ToRelay(relay);
    channel.SetSendPort(port_);
  }
  void UseRelay(mesh::IMediaRelayClient& relay) { UseRelay(relay, *channel_); }
  /** The relay deps change (a mesh stop): the client's port closes first, then the channel is told. */
  void DropRelay(LiveFrameChannel& channel) {
    if (port_) {
      port_->Close();
    }
    channel.SetSendPort(nullptr);
  }
  void DropRelay() { DropRelay(*channel_); }

  FakeSessionEngine engine_;
  std::shared_ptr<LiveSendPort> port_;
  std::shared_ptr<LiveFrameChannel> channel_;
};

TEST_F(LiveFrameChannelTest, StreamsAreKeptUntilTheRelayIsLeft) {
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

TEST_F(LiveFrameChannelTest, AStreamAsksForItsKeyframeOnce) {
  EXPECT_TRUE(channel_->FirstVideoRefresh(11));
  EXPECT_FALSE(channel_->FirstVideoRefresh(11));
  EXPECT_TRUE(channel_->FirstVideoRefresh(12));
}

TEST_F(LiveFrameChannelTest, ARotationReachesOnlyALiveRing) {
  channel_->InstallKey(2, ByteVector(32, 0x22)); // no attach yet: nothing to rotate
  EXPECT_FALSE(channel_->HasLiveKeys());
  auto keys = std::make_shared<LiveKeyRing>();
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

MediaPacket AudioPacket(const uint32_t seq) {
  MediaPacket pkt;
  pkt.channel_id = mesh::kMediaChannelAudio;
  pkt.seq = seq;
  pkt.instance = 0xBB;
  pkt.capture_ts = seq * 20;
  pkt.payload = {0xF8}; // one Opus TOC byte
  return pkt;
}

TEST_F(LiveFrameChannelTest, NoKeyNothingIsSent) {
  SentFramesRelay relay;
  UseRelay(relay);
  channel_->SetLocalStreamId(7);
  auto keys = std::make_shared<LiveKeyRing>(); // a ring that holds no key yet
  channel_->MakeLive(keys);
  const MediaPacketSendFn send = channel_->MakeSendFn();
  send(AudioPacket(1));
  EXPECT_TRUE(relay.sent.empty()) << "a packet with no key to seal it is dropped, never sent in clear";

  keys->Install(1, ByteVector(32, 0x11), util::MonotonicNowMs());
  send(AudioPacket(2));
  ASSERT_EQ(relay.sent.size(), 1u);
  EXPECT_TRUE(mesh::OpenMediaFrame(ByteVector(32, 0x11), RelayContext("call:hop"), 1, relay.sent[0]))
      << "sealed once the key is there";
  DropRelay();
}

// The hop path's own send, byte for byte (live-sessions S2, LS004): for these fixed inputs it puts out exactly the
// sealed hop frame live pins in live_frame_crypto_test (ASealedRelayFrameIsPinned), so a move of the path that
// changes the frame's header, its stream, its context or its seal fails here.
TEST_F(LiveFrameChannelTest, ItsSealedFrameIsTheOnePinned) {
  SentFramesRelay relay;
  auto channel = MakeChannel("call:pin", MonotonicNowClock::Process());
  UseRelay(relay, *channel);
  channel->SetLocalStreamId(2267157479u); // PublisherStreamIdForIdentity("alice")
  auto keys = std::make_shared<LiveKeyRing>();
  keys->Install(3, ByteVector(32, 0x42), util::MonotonicNowMs()); // a key taken from a peer: it seals at once
  channel->MakeLive(keys);
  MediaPacket pkt;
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
  DropRelay(*channel);
}

TEST_F(LiveFrameChannelTest, ASendWithNoRelayClientIsACountedDrop) {
  // S0 (#890): the device's relay deps cleared under the call (a mesh stop) — every send the engine makes meanwhile is
  // a counted drop, as one the client refuses is. The engine runs the call (its own sends go elsewhere).
  ASSERT_TRUE(engine_.StartDuplex("call:hop", {}));
  channel_->SetLocalStreamId(7);
  auto keys = std::make_shared<LiveKeyRing>();
  keys->Install(1, ByteVector(32, 0x11), util::MonotonicNowMs());
  channel_->MakeLive(keys);
  const MediaPacketSendFn send = channel_->MakeSendFn();
  const uint64_t before = engine_.Drops();
  for (uint32_t seq = 1; seq <= 5; ++seq) {
    send(AudioPacket(seq));
  }
  EXPECT_EQ(engine_.Drops() - before, 5u) << "no client: each send counted";

  SentFramesRelay relay;
  UseRelay(relay);
  send(AudioPacket(6));
  ASSERT_EQ(relay.sent.size(), 1u);
  DropRelay(); // the deps change again
  send(AudioPacket(7));
  send(AudioPacket(8));
  EXPECT_EQ(engine_.Drops() - before, 7u);
  EXPECT_EQ(relay.sent.size(), 1u);
}

TEST_F(LiveFrameChannelTest, NoKeyNoFrameIsTaken) {
  // The engine runs the call: a frame it takes shows as a remote stream.
  ASSERT_TRUE(engine_.StartDuplex("call:hop", {}));
  channel_->AddRemoteStream(11);
  auto sink = channel_->MakeFrameSink(std::make_shared<LiveKeyRing>(), std::make_shared<std::atomic<bool>>(true));
  mesh::MediaDataFrame frame;
  frame.stream_id = 11;
  frame.channel_id = mesh::kMediaChannelAudio;
  frame.seq = 1;
  frame.instance = 0xAA;
  frame.payload = {0xF8}; // in clear
  sink(frame);
  EXPECT_TRUE(engine_.Inbound().empty()) << "a frame no key opens never reaches the engine";
  EXPECT_EQ(channel_->UnopenedFrames(), 1u) << "it is noted as a frame no key of the ring opened";
}

// --- V067: which frames say a publisher is alive ------------------------------------------------------

class RelayFrameLivenessTest : public LiveFrameChannelTest {
protected:
  void SetUp() override {
    LiveFrameChannelTest::SetUp();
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
    EXPECT_TRUE(mesh::SealMediaFrame(key, RelayContext("call:hop"), epoch, frame, std::vector<uint8_t>{1, 2, 3}));
    return frame;
  }
  void Arrives(const mesh::MediaDataFrame& frame) {
    std::this_thread::sleep_for(std::chrono::milliseconds(3)); // a later wall ms than the frame before
    sink_(frame);
  }

  ByteVector key_ = ByteVector(32, 0x11);
  std::shared_ptr<LiveKeyRing> keys_ = std::make_shared<LiveKeyRing>();
  std::function<void(mesh::MediaDataFrame)> sink_;
};

TEST_F(RelayFrameLivenessTest, AFrameThatOpensAndAdvancesSaysItsPublisherIsAlive) {
  EXPECT_EQ(channel_->LastFreshFrameMs(11), 0) << "nothing heard yet";
  Arrives(Sealed(5, key_));
  const int64_t first = channel_->LastFreshFrameMs(11);
  EXPECT_GT(first, 0);
  Arrives(Sealed(6, key_));
  EXPECT_GT(channel_->LastFreshFrameMs(11), first);
}

TEST_F(RelayFrameLivenessTest, AReplayedOrOldFrameSaysNothing) {
  const mesh::MediaDataFrame frame = Sealed(5, key_);
  Arrives(frame);
  const int64_t heard = channel_->LastFreshFrameMs(11);
  Arrives(frame); // the hop sends it again
  Arrives(Sealed(4, key_));
  EXPECT_EQ(channel_->LastFreshFrameMs(11), heard) << "the hop can repeat a frame, not make one";
}

TEST_F(RelayFrameLivenessTest, AFrameThatDoesNotOpenSaysNothing) {
  EXPECT_EQ(channel_->LastUnopenedFrameMs(), 0);
  Arrives(Sealed(5, ByteVector(32, 0x99))); // not the call's key: the hop (or anyone) made it up
  EXPECT_EQ(channel_->LastFreshFrameMs(11), 0);
  EXPECT_GT(channel_->LastUnopenedFrameMs(), 0) << "but that one came (V067: the others may hold a key we lack)";
  EXPECT_EQ(channel_->UnopenedFrames(), 1u);
}

TEST_F(RelayFrameLivenessTest, AFrameOfAStreamLetGoThatDoesNotOpenIsStillNoted) {
  channel_->DropRemoteStream(11); // taken as gone here, while they took us as gone and moved the key on
  Arrives(Sealed(5, ByteVector(32, 0x99)));
  EXPECT_GT(channel_->LastUnopenedFrameMs(), 0) << "how a device left alone learns the others are still there";
}

// --- V068: a rotation this device minted seals once the others hold the key -----------------------------

TEST_F(RelayFrameLivenessTest, AFrameUnderOurNewEpochTellsTheHeldRotationItsSenderHoldsIt) {
  const ByteVector rotated(32, 0x22);
  keys_->Install(2, rotated, util::MonotonicNowMs(), {11});
  EXPECT_EQ(keys_->Current(util::MonotonicNowMs()).epoch, 1u) << "stream 11 has not shown it holds epoch 2";
  Arrives(Sealed(5, key_)); // still the old epoch: it says nothing
  EXPECT_EQ(keys_->Current(util::MonotonicNowMs()).epoch, 1u);
  Arrives(Sealed(6, rotated, 11, 2));
  EXPECT_EQ(keys_->Current(util::MonotonicNowMs()).epoch, 2u);
  EXPECT_EQ(channel_->UnopenedFrames(), 0u) << "both epochs opened";
}

TEST_F(RelayFrameLivenessTest, AStreamNotWantedSaysNothing) {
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
class RelayChannelOnAManualClockTest : public RelayFrameLivenessTest {
protected:
  void SetUp() override {
    RelayFrameLivenessTest::SetUp();
    channel_ = MakeChannel("call:hop", clock_);
    sink_ = channel_->MakeFrameSink(keys_, std::make_shared<std::atomic<bool>>(true));
    channel_->AddRemoteStream(11);
  }
  void TearDown() override {
    sink_ = nullptr; // the channel and what it built go before the clock they read
    channel_.reset();
    RelayFrameLivenessTest::TearDown();
  }

  pp::adp::VirtualClock clock_{50'000};
};

TEST_F(RelayChannelOnAManualClockTest, AFrameIsNotedAtTheChannelsTime) {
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

TEST_F(RelayChannelOnAManualClockTest, ARotationWeMintedSealsAtItsHoldBound) {
  SentFramesRelay relay;
  UseRelay(relay);
  channel_->SetLocalStreamId(7);
  channel_->MakeLive(keys_);
  const ByteVector rotated(32, 0x22);
  channel_->InstallKey(2, rotated, {11}); // stream 11 never shows it holds epoch 2: the hold runs to its bound
  const MediaPacketSendFn send = channel_->MakeSendFn();

  clock_.Advance(LiveKeyRing::kSealHoldMaxMs - 1);
  send(AudioPacket(1));
  clock_.Advance(1);
  send(AudioPacket(2));
  DropRelay();

  ASSERT_EQ(relay.sent.size(), 2u);
  const std::string context = RelayContext("call:hop");
  EXPECT_TRUE(mesh::OpenMediaFrame(key_, context, 1, relay.sent[0])) << "1 ms short of the bound: the old epoch";
  EXPECT_TRUE(mesh::OpenMediaFrame(rotated, context, 2, relay.sent[1])) << "at the bound: the new one";
}

// --- DESIGN § Threads rule 4: a transport is reached through a closable port (#890, #912) ---------------------------

TEST(LiveSendPortTest, ACloseWaitsOutASendInFlightAndNothingGoesAfter) {
  std::mutex mu;
  std::condition_variable cv;
  bool inside = false;
  bool let_go = false;
  std::atomic<int> taken{0};
  auto port = std::make_shared<LiveSendPort>([&](const mesh::MediaDataFrame&) {
    std::unique_lock lock(mu);
    inside = true;
    cv.notify_all();
    cv.wait(lock, [&] { return let_go; }); // the transport is slow to take this one
    ++taken;
    return true;
  });
  std::thread sender([&] { EXPECT_TRUE(port->Send(mesh::MediaDataFrame{})); });
  {
    std::unique_lock lock(mu);
    cv.wait(lock, [&] { return inside; });
  }
  std::atomic<bool> closed{false};
  std::thread closer([&] {
    port->Close();
    closed = true;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_FALSE(closed.load()) << "the close returned while a frame was on its way to the transport";
  {
    std::lock_guard lock(mu);
    let_go = true;
  }
  cv.notify_all();
  sender.join();
  closer.join();
  EXPECT_TRUE(closed.load());
  EXPECT_FALSE(port->IsOpen());
  EXPECT_FALSE(port->Send(mesh::MediaDataFrame{})) << "a closed port takes nothing";
  EXPECT_EQ(taken.load(), 1);
}

/** A relay client that counts what it takes from any thread, and what it took once it was let go. */
class CountingRelay final : public mesh::IMediaRelayClient {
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
  mesh::MediaRelayRoe<void> SendFrame(const mesh::MediaDataFrame& /*frame*/) override {
    if (released.load()) {
      ++after_release;
    }
    ++sent;
    return {};
  }
  void Detach() override {}
  bool IsAttached() const override { return true; }
  bool IsLocalHopAttached() const override { return false; }

  std::atomic<bool> released{true};
  std::atomic<uint64_t> sent{0};
  std::atomic<uint64_t> after_release{0};
};

TEST_F(LiveFrameChannelTest, DataThreadsRaceTheOwnersChanges) {
  // The engine's capture thread sends and the relay's I/O thread delivers while the owner swaps the view (streams in
  // and out, the relay's port closed and a new one opened, as a mesh rewire does). No frame reaches a client once its
  // port closed (#890), every send is either taken or a counted drop (#912), and nothing races (TSan).
  ASSERT_TRUE(engine_.StartDuplex("call:hop", {}));
  channel_->SetLocalStreamId(7);
  auto keys = std::make_shared<LiveKeyRing>();
  const ByteVector key(32, 0x11);
  keys->Install(1, key, util::MonotonicNowMs());
  channel_->MakeLive(keys);
  channel_->AddRemoteStream(11);
  auto sink = channel_->MakeFrameSink(keys, std::make_shared<std::atomic<bool>>(true));
  const MediaPacketSendFn send = channel_->MakeSendFn();
  CountingRelay relays[2];
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> sends{0};
  const uint64_t drops_before = engine_.Drops();
  std::thread capture([&] {
    for (uint32_t seq = 1; !stop.load(); ++seq) {
      send(AudioPacket(seq));
      ++sends;
    }
  });
  std::thread io([&] {
    for (uint32_t seq = 1; !stop.load(); ++seq) {
      mesh::MediaDataFrame frame;
      frame.stream_id = 11;
      frame.channel_id = 0;
      frame.seq = seq;
      frame.instance = 0xAA;
      if (mesh::SealMediaFrame(key, RelayContext("call:hop"), 1, frame, std::vector<uint8_t>{1, 2, 3})) {
        sink(frame);
      }
    }
  });
  for (int i = 0; i < 300; ++i) {
    CountingRelay& next = relays[i % 2];
    next.released = false;
    UseRelay(next);
    channel_->DropRemoteStream(11);
    channel_->AddRemoteStream(11);
    (void)channel_->LastFreshFrameMs(11);
    std::this_thread::sleep_for(std::chrono::microseconds(200));
    port_->Close(); // the deps change: a frame on its way to `next` is waited out
    next.released = true;
    channel_->SetSendPort(nullptr);
  }
  stop = true;
  capture.join();
  io.join();
  EXPECT_EQ(relays[0].after_release.load() + relays[1].after_release.load(), 0u) << "a released client took a frame";
  const uint64_t taken = relays[0].sent.load() + relays[1].sent.load();
  EXPECT_GT(taken, 0u);
  EXPECT_EQ(taken + (engine_.Drops() - drops_before), sends.load()) << "every send is taken or a counted drop";
}

} // namespace
} // namespace pbr

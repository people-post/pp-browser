#include "feature/broadcast/BroadcasterWorkflow.h"
#include "feature/broadcast/tests/broadcast_test_fakes.h"
#include "common/runtime/OwnerOutbox.h"
#include "common/PbrCompat.h"

#include "lib/media/MediaDeviceArbiter.h"
#include "lib/media/VideoCodecUnavailable.h"
#include "mesh/l4/shared/MediaFrame.h"
#include "lib/broadcast/BroadcastMedia.h"
#include "lib/broadcast/BroadcastRecovery.h"
#include "common/MeshAlias.h"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <deque>
#include <string>
#include <thread>
#include <vector>

namespace pbr {
namespace {

using Phase = BroadcasterWorkflow::Phase;
using test::FakeDial;
using test::FakeRelay;

constexpr const char* kSelf = "12D3KooWPublisher";
constexpr const char* kProgram = "show-9";

class BroadcasterWorkflowTest : public ::testing::Test {
protected:
  void SetUp() override {
    engine_.SetVideoCodecFactoryForTest([]() { return MakeUnavailableVideoCodec("test"); });
    workflow_ = std::make_unique<BroadcasterWorkflow>(Ports());
    // The fixture plays the runner: the workflow's events come back through `ui_`.
    workflow_->SetOutbox(
        MakeOwnerOutbox<BroadcasterEvent>(tasks_, [this](BroadcasterEvent& event) { workflow_->Handle(event); }));
  }
  void TearDown() override {
    workflow_.reset();
    engine_.Stop();
  }

  BroadcasterPorts Ports() {
    BroadcasterPorts p;
    p.local_peer_id = []() { return std::string(kSelf); };
    p.new_media_key = [this]() { return key_; };
    p.new_join_handle = [](const std::string& program) { return "live:" + program + ":1"; };
    p.put_program_key = [this](const std::string& program, const std::string& join, BroadcastProgramKey key) {
      keys_.push_back({program, join, key});
    };
    p.clear_program_key = [this](const std::string& program, const std::string& join) {
      cleared_.push_back(program + "|" + join);
    };
    p.announce = [this](const BroadcastTipDraft& draft, std::function<void(Roe<void>)> on_done) {
      tips_.push_back(draft);
      on_done(announce_fails_ ? Roe<void>(Error("peer-announce not ready")) : Roe<void>());
    };
    p.relay.relay = &relay_;
    p.relay.dial = &dial_;
    p.engine = &engine_;
    p.video_offer = video_offer_;
    p.hop_multiaddr = hop_multiaddr_;
    return p;
  }

  /** What is queued, and the timers due within 10 s (a back-off, not a 30 s window: B010). */
  void Drain() { owner_.RunFor(10'000); }

  bool WaitFrames(size_t n) {
    for (int i = 0; i < 400; ++i) {
      if (relay_.SentFrames().size() >= n) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  }

  std::vector<BroadcastTipDraft> LiveTips() const {
    std::vector<BroadcastTipDraft> out;
    for (const auto& tip : tips_) {
      if (tip.state == PeerAnnounceState::Live) {
        out.push_back(tip);
      }
    }
    return out;
  }

  struct PutKey {
    std::string program, join;
    BroadcastProgramKey key;
  };

  ByteVector key_ = ByteVector(32, 0x77);
  bool announce_fails_ = false;
  std::vector<PutKey> keys_;
  std::vector<std::string> cleared_;
  std::vector<BroadcastTipDraft> tips_;
  std::deque<std::function<void()>> ui_;
  test::ManualClockOwnerExecutor owner_{ui_};
  OwnerTasks tasks_{owner_};
  /** What this "device" can produce (B009); tests rebuild the workflow to change it. */
  mesh::MediaRelayVideoOffer video_offer_{{mesh::kDefaultVideoLevel}, 1};
  /** The hops' dial hints (none: the mesh finds its way); tests rebuild the workflow to set it. */
  std::function<std::string(const std::string&)> hop_multiaddr_;
  void RebuildWithOffer(mesh::MediaRelayVideoOffer offer) {
    video_offer_ = std::move(offer);
    workflow_ = std::make_unique<BroadcasterWorkflow>(Ports());
    workflow_->SetOutbox(
        MakeOwnerOutbox<BroadcasterEvent>(tasks_, [this](BroadcasterEvent& event) { workflow_->Handle(event); }));
  }
  MediaDeviceArbiter devices_{CreateNullMediaDeviceBackend()};
  MediaEngine engine_{devices_};
  FakeDial dial_;
  FakeRelay relay_;
  std::unique_ptr<BroadcasterWorkflow> workflow_;
};

TEST_F(BroadcasterWorkflowTest, GoLivePublishesSealedFramesAndAnnounces) {
  ASSERT_TRUE(workflow_->GoLive({"topic", kProgram, {"hop1", "hop2"}}));
  Drain();
  const auto status = workflow_->CurrentStatus();
  ASSERT_EQ(status.phase, Phase::Live) << status.error;
  EXPECT_EQ(status.hop, "hop1");
  EXPECT_EQ(relay_.attached_hop, "hop1");
  EXPECT_EQ(relay_.last_quote.want_down_bps, 0) << "publish-only";
  EXPECT_TRUE(relay_.subscriptions.empty());

  ASSERT_FALSE(keys_.empty());
  EXPECT_EQ(keys_.back().key.hop_peer_id, "hop1") << "tickets point at the carrying hop";
  EXPECT_EQ(keys_.back().key.media_key, key_);
  EXPECT_EQ(keys_.back().key.publisher_peer_id, kSelf);
  const auto live = LiveTips();
  ASSERT_EQ(live.size(), 1u);
  EXPECT_EQ(live[0].join_handle, status.join_handle);
  EXPECT_EQ(live[0].hop_peer_id, "hop1");
  EXPECT_EQ(live[0].l1_hop_peer_ids, std::vector<std::string>{"hop2"});

  EXPECT_EQ(engine_.ActiveSpec(), MediaEngine::SessionSpec::CaptureOnly());
  EXPECT_TRUE(devices_.Holders(MediaDeviceKind::Speaker).empty()) << "a broadcaster never plays";
  ASSERT_TRUE(WaitFrames(3)) << "capture (silence without a device) is sealed and sent";
  const uint32_t stream = BroadcastPublisherStreamId(kSelf);
  const auto frame = relay_.SentFrames().front();
  EXPECT_EQ(frame.stream_id, stream);
  EXPECT_EQ(frame.channel_id, mesh::kMediaChannelAudio);
  EXPECT_EQ(frame.channel_type, mesh::MediaChannelType::Forward) << "the relay QoS class follows the channel";
  EXPECT_NE(frame.instance, 0u) << "the engine's sender instance rides in the clear header";
  auto opened = mesh::OpenMediaFrame(key_, BroadcastMediaFrameContext(kProgram, status.join_handle), 1, frame);
  EXPECT_TRUE(opened) << "viewers open it with the broadcast label";
  EXPECT_FALSE(mesh::OpenMediaFrame(key_, std::string("call-media-sfu|") + kProgram, 1, frame))
      << "never under a call's label";
  EXPECT_GE(workflow_->CurrentStatus().frames_sent, 3u);
}

// B009: a desktop offers both levels and publishes the one the relay answers; the tip names it.
TEST_F(BroadcasterWorkflowTest, DesktopPublishesTheLevelTheRelayCarries) {
  RebuildWithOffer({{1, 2}, 1});
  relay_.video_policies["hop1"] = mesh::MediaRelayVideoPolicy{{2}, 1, false};
  BroadcastLiveRequest request{"topic", kProgram, {"hop1"}};
  request.video = true;
  ASSERT_TRUE(workflow_->GoLive(request));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Live) << workflow_->CurrentStatus().error;
  EXPECT_EQ(relay_.last_quote.video_levels, (std::vector<uint8_t>{1, 2})) << "the device's offer";
  EXPECT_GT(relay_.last_quote.want_up_bps, 64000) << "the quote asks for the video's uplink too";
  EXPECT_EQ(workflow_->CurrentStatus().video_level, 2);
  EXPECT_EQ(engine_.VideoLevel(), 2);
  const auto live = LiveTips();
  ASSERT_EQ(live.size(), 1u);
  EXPECT_EQ(live[0].video_levels, std::vector<int>{2});
}

// A broadcaster asks the relay for a publisher's seat: every field of the attach request, pinned (CR029 4d).
TEST_F(BroadcasterWorkflowTest, AttachAsksForAPublishersSeatAudioOnly) {
  hop_multiaddr_ = [](const std::string& hop) { return "/ip4/10.0.0.9/tcp/4001/p2p/" + hop; };
  RebuildWithOffer(video_offer_);
  ASSERT_TRUE(workflow_->GoLive({"topic", kProgram, {"hop1"}}));
  Drain();
  const auto status = workflow_->CurrentStatus();
  ASSERT_EQ(status.phase, Phase::Live) << status.error;
  const std::string join = "live:" + std::string(kProgram) + ":1";
  ASSERT_EQ(status.join_handle, join);
  EXPECT_EQ(relay_.last_quote_hop, "hop1");
  EXPECT_EQ(relay_.attach_hops, std::vector<std::string>{"hop1"});
  EXPECT_EQ(dial_.registered["hop1"], "/ip4/10.0.0.9/tcp/4001/p2p/hop1") << "the request's dial hint";
  EXPECT_EQ(relay_.last_session, join);
  EXPECT_EQ(relay_.last_auth, join);
  EXPECT_EQ(relay_.last_quote.session_id, join);
  EXPECT_EQ(relay_.last_quote.participants, 1);
  EXPECT_EQ(relay_.last_quote.want_up_bps, 64000) << "audio's uplink";
  EXPECT_EQ(relay_.last_quote.want_down_bps, 0) << "a publisher receives nothing";
  EXPECT_TRUE(relay_.last_quote.video_levels.empty()) << "audio only: no video offer";
  EXPECT_EQ(relay_.last_quote.video_parallel, 1);
}

TEST_F(BroadcasterWorkflowTest, AttachAsksForAPublishersSeatWithItsTopVideoLevel) {
  RebuildWithOffer({{1, 2}, 2});
  BroadcastLiveRequest request{"topic", kProgram, {"hop1"}};
  request.video = true;
  ASSERT_TRUE(workflow_->GoLive(request));
  Drain();
  const auto status = workflow_->CurrentStatus();
  ASSERT_EQ(status.phase, Phase::Live) << status.error;
  EXPECT_EQ(relay_.last_quote_hop, "hop1");
  EXPECT_TRUE(dial_.registered.empty()) << "no dial hint: none registered";
  EXPECT_EQ(relay_.last_session, status.join_handle);
  EXPECT_EQ(relay_.last_auth, status.join_handle);
  EXPECT_EQ(relay_.last_quote.session_id, status.join_handle);
  EXPECT_EQ(relay_.last_quote.participants, 1);
  EXPECT_EQ(relay_.last_quote.want_up_bps, 64000 + 1'200'000) << "audio + the top level's (2: 720p)";
  EXPECT_EQ(relay_.last_quote.want_down_bps, 0);
  EXPECT_EQ(relay_.last_quote.video_levels, (std::vector<uint8_t>{1, 2})) << "the device's offer";
  EXPECT_EQ(relay_.last_quote.video_parallel, 2);
}

TEST_F(BroadcasterWorkflowTest, PhoneOnAHighLevelRelayPublishesItsOwnLevel) {
  RebuildWithOffer({{1}, 1});
  relay_.video_policies["hop1"] = mesh::MediaRelayVideoPolicy{{2}, 1, false};
  BroadcastLiveRequest request{"topic", kProgram, {"hop1"}};
  request.video = true;
  ASSERT_TRUE(workflow_->GoLive(request));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Live);
  EXPECT_EQ(workflow_->CurrentStatus().video_level, 1) << "the relay carries the phone's level";
  ASSERT_EQ(LiveTips().size(), 1u);
  EXPECT_EQ(LiveTips()[0].video_levels, std::vector<int>{1});
}

TEST_F(BroadcasterWorkflowTest, AudioOnlyShowOffersNoVideo) {
  RebuildWithOffer({{1, 2}, 1});
  ASSERT_TRUE(workflow_->GoLive({"topic", kProgram, {"hop1"}}));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Live);
  EXPECT_TRUE(relay_.last_quote.video_levels.empty());
  EXPECT_EQ(workflow_->CurrentStatus().video_level, 0);
  ASSERT_EQ(LiveTips().size(), 1u);
  EXPECT_TRUE(LiveTips()[0].video_levels.empty());
}

TEST_F(BroadcasterWorkflowTest, StrictRelayWithoutTheLevelIsSkippedForTheNext) {
  RebuildWithOffer({{1}, 1});
  relay_.video_policies["hop1"] = mesh::MediaRelayVideoPolicy{{2}, 1, /*strict=*/true};
  BroadcastLiveRequest request{"topic", kProgram, {"hop1", "hop2"}};
  request.video = true;
  ASSERT_TRUE(workflow_->GoLive(request));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Live);
  EXPECT_EQ(workflow_->CurrentStatus().hop, "hop2") << "a refusing relay is like an unreachable one";
  EXPECT_EQ(workflow_->CurrentStatus().video_level, 1);
}

TEST_F(BroadcasterWorkflowTest, UnreachableFirstRelayFallsBackAndTheTipNamesTheCarrier) {
  relay_.failing_hops["hop1"] = true;
  ASSERT_TRUE(workflow_->GoLive({"topic", kProgram, {"hop1", "hop2"}}));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Live);
  EXPECT_EQ(workflow_->CurrentStatus().hop, "hop2");
  ASSERT_EQ(LiveTips().size(), 1u);
  EXPECT_EQ(LiveTips()[0].hop_peer_id, "hop2");
  EXPECT_EQ(keys_.back().key.hop_peer_id, "hop2");
}

TEST_F(BroadcasterWorkflowTest, NoRelayAcceptsFailsWithoutAnnouncingAndClearsTheKey) {
  relay_.failing_hops["hop1"] = true;
  ASSERT_TRUE(workflow_->GoLive({"topic", kProgram, {"hop1"}}));
  Drain();
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Failed);
  EXPECT_NE(workflow_->CurrentStatus().error.find("no media relay accepted"), std::string::npos);
  EXPECT_TRUE(tips_.empty()) << "never announced a show nobody can reach";
  EXPECT_EQ(cleared_.size(), 1u);
  EXPECT_FALSE(engine_.IsActive());
}

TEST_F(BroadcasterWorkflowTest, RelayLossReattachesTheSameHopWithoutReannouncing) {
  ASSERT_TRUE(workflow_->GoLive({"topic", kProgram, {"hop1", "hop2"}}));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Live);
  relay_.Lose();
  Drain();
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Live);
  EXPECT_EQ(workflow_->CurrentStatus().hop, "hop1");
  EXPECT_EQ(workflow_->CurrentStatus().reattaches, 1);
  EXPECT_EQ(LiveTips().size(), 1u) << "same hop: the tip is still right";
  EXPECT_TRUE(engine_.IsActive()) << "capture survives a re-attach";
}

// Live-sessions S2 (LS004): broadcast's recovery rule, as the traces depend on it (B010, lib/broadcast/BroadcastRecovery.h).
// Each recovery pass waits 0.5, 1, 2, 4 s, then 5 s; the steps start over only after 30 s Live since the last recovery;
// relay loss never ends the show (only End does). BroadcastRecoveryTest pins the same on the simulator.
TEST_F(BroadcasterWorkflowTest, TheLossBudgetIsPinned) {
  using std::chrono::milliseconds;
  EXPECT_EQ(kBroadcastRecoveryBackoffSteps, (std::array<milliseconds, 4>{milliseconds(500), milliseconds(1'000),
                                                                         milliseconds(2'000), milliseconds(4'000)}));
  EXPECT_EQ(kBroadcastRecoveryBackoffCap, milliseconds(5'000));
  EXPECT_EQ(kBroadcastRecoveryStableWindow, std::chrono::seconds(30));
  ASSERT_TRUE(workflow_->GoLive({"topic", kProgram, {"hop1"}}));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Live);
  // Lost right after each re-attach: the waits grow.
  std::vector<int64_t> waits;
  for (int loss = 1; loss <= 6; ++loss) {
    const int64_t lost_at = owner_.NowMs();
    relay_.Lose();
    Drain();
    waits.push_back(owner_.NowMs() - lost_at);
    EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Live) << "loss " << loss;
    EXPECT_EQ(workflow_->CurrentStatus().reattaches, loss);
  }
  EXPECT_EQ(waits, (std::vector<int64_t>{500, 1'000, 2'000, 4'000, 5'000, 5'000}));
  // 30 s Live: the next loss waits the first step again.
  owner_.Advance(30'000);
  int64_t lost_at = owner_.NowMs();
  relay_.Lose();
  Drain();
  EXPECT_EQ(owner_.NowMs() - lost_at, 500);
  // No hop takes it for a minute: still recovering, a pass every 5 s; back when the hop is.
  relay_.failing_hops["hop1"] = true;
  const size_t attaches = relay_.attach_hops.size();
  relay_.Lose();
  owner_.Advance(60'000);
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Recovering) << workflow_->CurrentStatus().error;
  EXPECT_EQ(relay_.attach_hops.size() - attaches, 13u) << "1 s, 2 s, 4 s, then every 5 s";
  relay_.failing_hops.erase("hop1");
  owner_.Advance(5'000);
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Live);
}

TEST_F(BroadcasterWorkflowTest, LossOnADeadHopMovesAndReannouncesTheNewHop) {
  ASSERT_TRUE(workflow_->GoLive({"topic", kProgram, {"hop1", "hop2"}}));
  Drain();
  relay_.failing_hops["hop1"] = true;
  relay_.Lose();
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Live);
  EXPECT_EQ(workflow_->CurrentStatus().hop, "hop2");
  const auto live = LiveTips();
  ASSERT_EQ(live.size(), 2u);
  EXPECT_EQ(live.back().hop_peer_id, "hop2");
  EXPECT_EQ(keys_.back().key.hop_peer_id, "hop2");
}

TEST_F(BroadcasterWorkflowTest, EndAnnouncesEndedClearsTheKeyAndStopsSending) {
  ASSERT_TRUE(workflow_->GoLive({"topic", kProgram, {"hop1"}}));
  Drain();
  ASSERT_TRUE(WaitFrames(1));
  const std::string join = workflow_->CurrentStatus().join_handle;
  workflow_->End();
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Idle);
  ASSERT_FALSE(tips_.empty());
  EXPECT_EQ(tips_.back().state, PeerAnnounceState::Ended);
  EXPECT_EQ(tips_.back().join_handle, join);
  EXPECT_EQ(cleared_, std::vector<std::string>{std::string(kProgram) + "|" + join});
  EXPECT_FALSE(relay_.attached.load());
  EXPECT_FALSE(engine_.IsActive());
  EXPECT_TRUE(relay_.observers.empty());
  const size_t after = relay_.SentFrames().size();
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  EXPECT_EQ(relay_.SentFrames().size(), after);
}

TEST_F(BroadcasterWorkflowTest, RelayHeldByACallIsRefusedClearly) {
  relay_.attached = true;
  ASSERT_TRUE(workflow_->GoLive({"topic", kProgram, {"hop1"}}));
  Drain();
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Failed);
  EXPECT_EQ(workflow_->CurrentStatus().error, "media relay client in use by a call");
  EXPECT_EQ(relay_.detaches, 0);
}

TEST_F(BroadcasterWorkflowTest, LateAttachAfterEndIsDetached) {
  relay_.hold_attach = true;
  ASSERT_TRUE(workflow_->GoLive({"topic", kProgram, {"hop1"}}));
  Drain();
  workflow_->End();
  relay_.held();
  Drain();
  EXPECT_FALSE(relay_.attached.load());
  EXPECT_TRUE(tips_.empty());
}

TEST_F(BroadcasterWorkflowTest, UnpublishableTipFailsTheGoLive) {
  announce_fails_ = true;
  ASSERT_TRUE(workflow_->GoLive({"topic", kProgram, {"hop1"}}));
  Drain();
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Failed);
  EXPECT_NE(workflow_->CurrentStatus().error.find("live tip not published"), std::string::npos);
  EXPECT_FALSE(relay_.attached.load());
}

TEST_F(BroadcasterWorkflowTest, UnusableRequestsAreRefused) {
  EXPECT_FALSE(workflow_->GoLive({"topic", "", {"hop1"}}));
  EXPECT_FALSE(workflow_->GoLive({"topic", kProgram, {}}));
  key_ = ByteVector(16, 1);
  EXPECT_FALSE(workflow_->GoLive({"topic", kProgram, {"hop1"}}));
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Idle);
}

} // namespace
} // namespace pbr

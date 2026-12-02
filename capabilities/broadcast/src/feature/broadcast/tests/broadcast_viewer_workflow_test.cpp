#include "feature/broadcast/BroadcastHub.h"
#include "feature/broadcast/BroadcastViewerWorkflow.h"

#include "lib/media/VideoCodecUnavailable.h"
#include "mesh/l4/shared/MediaFrame.h"
#include "lib/broadcast/BroadcastJoinTicket.h"
#include "lib/broadcast/BroadcastMedia.h"
#include "lib/broadcast/BroadcastRecovery.h"
#include "foundation/crypto/MlDsa.h"
#include "feature/broadcast/tests/broadcast_test_fakes.h"

#include "common/runtime/AppRuntime.h"
#include "common/media/MediaSessionsOwner.h"
#include "common/runtime/OwnerOutbox.h"
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

#include <gtest/gtest.h>
#include <opus.h>

#include <array>
#include <chrono>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace pbr {
namespace {

using test::FakeDial;
using test::FakeRelay;
using test::OpusFrame;

using Phase = BroadcastViewerWorkflow::Phase;

constexpr const char* kPublisher = "12D3KooWPublisher";
constexpr const char* kViewer = "12D3KooWViewer";
constexpr const char* kProgram = "show-1";
constexpr const char* kJoin = "live:show-1";
constexpr int64_t kNow = 1'900'000'000'000;

class BroadcastViewerWorkflowTest : public ::testing::Test {
protected:
  void SetUp() override {
    auto keys = MlDsa::GenerateKeyPair();
    ASSERT_TRUE(keys);
    publisher_keys_ = *keys;
    media_key_.assign(32, 0x5a);
    engine_.SetVideoCodecFactoryForTest([]() { return MakeUnavailableVideoCodec("test"); });
    workflow_ = std::make_unique<BroadcastViewerWorkflow>(Ports());
    // The fixture plays the runner: the workflow's events come back through `ui_`.
    workflow_->SetOutbox(
        MakeOwnerOutbox<ViewerEvent>(tasks_, [this](ViewerEvent& event) { workflow_->Handle(event); }));
  }
  void TearDown() override {
    workflow_.reset();
    engine_.Stop();
  }

  /** B009: this viewer's level preference; rebuilds the workflow with it. */
  void PreferVideoLevel(const int level) {
    preferred_video_level_ = level;
    workflow_ = std::make_unique<BroadcastViewerWorkflow>(Ports());
    workflow_->SetOutbox(
        MakeOwnerOutbox<ViewerEvent>(tasks_, [this](ViewerEvent& event) { workflow_->Handle(event); }));
  }
  int preferred_video_level_ = mesh::kDefaultVideoLevel;
  /** The hops' dial hints (none: the mesh finds its way); set before PreferVideoLevel rebuilds the workflow. */
  std::function<std::string(const std::string&)> hop_multiaddr_;

  BroadcastViewerPorts Ports() {
    BroadcastViewerPorts p;
    p.local_peer_id = []() { return std::string(kViewer); };
    p.publisher_key = [this](const std::string& peer) -> std::optional<ByteVector> {
      return peer == kPublisher ? std::optional<ByteVector>(verify_key_ ? *verify_key_ : publisher_keys_.public_key)
                                : std::nullopt;
    };
    p.reach_peer = [this](const std::string& peer, std::function<void(mesh::PeerReachCoordinator::ReachRoe)> done) {
      reached_.push_back(peer);
      if (publisher_reachable_) {
        done(mesh::PeerReachResult{});
      } else {
        done(mesh::PeerReachCoordinator::Failure::Of(mesh::PeerReachCoordinator::Err::NotConnected, "no link"));
      }
    };
    p.request_ticket = [this](const std::string& /*publisher*/, const BroadcastTicketRequest& req,
                              std::function<void(Roe<BroadcastTicketResponse>)> done) {
      ticket_requests_.push_back(req);
      BroadcastTicketResponse response;
      if (refuse_ticket_) {
        response.error = "not live";
        done(response);
        return;
      }
      BroadcastJoinTicketDraft draft;
      draft.publisher_peer_id = kPublisher;
      draft.program_id = kProgram;
      draft.join_handle = kJoin;
      draft.viewer_peer_id = req.viewer_peer_id;
      draft.hop_peer_id = ticket_hop_;
      draft.expires_at_ms = kNow + 60'000;
      auto ticket = MintBroadcastJoinTicket(draft, media_key_, publisher_keys_.secret_key);
      ASSERT_TRUE(ticket) << ticket.error().message;
      response.ok = true;
      response.ticket = *ticket;
      done(response);
    };
    p.request_admission = [this](const std::string& hop, const BroadcastViewerAttachRequest& req,
                                 std::function<void(Roe<BroadcastViewerAttachResult>)> done) {
      admissions_.emplace_back(hop, req);
      auto it = admission_.find(hop);
      if (it == admission_.end()) {
        done(Error("protocol not supported"));
        return;
      }
      done(it->second);
    };
    p.relay.relay = &relay_;
    p.relay.dial = &dial_;
    p.engine = &engine_;
    p.now_ms = []() { return kNow; };
    p.preferred_video_level = preferred_video_level_;
    p.hop_multiaddr = hop_multiaddr_;
    return p;
  }

  /** What is queued, and the timers due within 10 s (a back-off, not a 30 s window: B010). */
  void Drain() { owner_.RunFor(10'000); }

  static BroadcastWatchTarget Target(std::vector<std::string> hops) {
    return BroadcastWatchTarget{kPublisher, kProgram, kJoin, std::move(hops)};
  }
  static BroadcastViewerAttachResult Admit(const std::string& hop) {
    BroadcastViewerAttachResult r;
    r.action = BroadcastLadderViewerAction::Admit;
    r.admitted_hop_peer_id = hop;
    return r;
  }
  static BroadcastViewerAttachResult Redirect(std::vector<std::string> to) {
    BroadcastViewerAttachResult r;
    r.action = BroadcastLadderViewerAction::Redirect;
    r.redirect_peer_ids = std::move(to);
    r.redirect_budget_remaining = 7;
    return r;
  }
  static BroadcastViewerAttachResult Refuse(std::string reason) {
    BroadcastViewerAttachResult r;
    r.action = BroadcastLadderViewerAction::Refuse;
    r.refuse_reason = std::move(reason);
    return r;
  }

  mesh::MediaDataFrame SealedFrame(const std::string& context, uint32_t seq,
                                   uint32_t stream = BroadcastPublisherStreamId(kPublisher)) {
    mesh::MediaDataFrame f;
    f.stream_id = stream;
    f.channel_id = 0;
    f.channel_type = mesh::MediaChannelType::Forward;
    f.seq = seq;
    f.instance = 0x5eed;
    EXPECT_TRUE(mesh::SealMediaFrame(media_key_, context, 1, f, opus_));
    return f;
  }

  const std::string context_ = BroadcastMediaFrameContext(kProgram, kJoin);
  const std::vector<uint8_t> opus_ = OpusFrame();
  MlDsaKeyPair publisher_keys_;
  std::optional<ByteVector> verify_key_;
  ByteVector media_key_;
  bool publisher_reachable_ = true;
  bool refuse_ticket_ = false;
  std::string ticket_hop_;
  std::map<std::string, Roe<BroadcastViewerAttachResult>> admission_;
  std::vector<std::string> reached_;
  std::vector<BroadcastTicketRequest> ticket_requests_;
  std::vector<std::pair<std::string, BroadcastViewerAttachRequest>> admissions_;
  std::deque<std::function<void()>> ui_;
  test::ManualClockOwnerExecutor owner_{ui_};
  OwnerTasks tasks_{owner_};
  MediaDeviceArbiter devices_{CreateNullMediaDeviceBackend()};
  MediaEngine engine_{devices_};
  FakeDial dial_;
  FakeRelay relay_;
  std::unique_ptr<BroadcastViewerWorkflow> workflow_;
};

TEST_F(BroadcastViewerWorkflowTest, AdmittedViewerListensReceiveOnlyOnThePublisherStream) {
  admission_.emplace("hop1", Admit("hop1"));
  ASSERT_TRUE(workflow_->Watch(Target({"hop1"})));
  Drain();
  const auto& status = workflow_->CurrentStatus();
  ASSERT_EQ(status.phase, Phase::Listening) << status.error;
  EXPECT_EQ(status.hop, "hop1");
  EXPECT_EQ(reached_, std::vector<std::string>{kPublisher}) << "ticket fetched from the publisher";
  ASSERT_EQ(ticket_requests_.size(), 1u);
  EXPECT_EQ(ticket_requests_[0].viewer_peer_id, kViewer);
  ASSERT_EQ(admissions_.size(), 1u);
  EXPECT_FALSE(admissions_[0].second.ticket_json.empty()) << "hop verifies the ticket";
  EXPECT_EQ(relay_.last_session, kJoin);
  EXPECT_EQ(relay_.last_quote.want_up_bps, 0) << "receive-only";
  EXPECT_EQ(relay_.subscriptions,
            (std::vector<std::pair<uint32_t, uint16_t>>{{BroadcastPublisherStreamId(kPublisher), 0}}));
  EXPECT_EQ(engine_.ActiveSpec(), MediaEngine::SessionSpec::PlaybackOnly());
  EXPECT_TRUE(devices_.Holders(MediaDeviceKind::Mic).empty()) << "a viewer never takes the mic";

  relay_.sink(SealedFrame(context_, 1));
  relay_.sink(SealedFrame(context_, 2));
  EXPECT_GE(engine_.HealthSnapshot().rx_audio_frames, 2u);
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  EXPECT_TRUE(relay_.SentFrames().empty()) << "a viewer never publishes";
}

// B009: the viewer subscribes to the published level nearest its preference, next to audio.
TEST_F(BroadcastViewerWorkflowTest, WatchesThePublishedVideoLevelNearestItsPreference) {
  PreferVideoLevel(2);
  admission_.emplace("hop1", Admit("hop1"));
  auto target = Target({"hop1"});
  target.video_levels = {1, 2};
  ASSERT_TRUE(workflow_->Watch(target));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Listening) << workflow_->CurrentStatus().error;
  EXPECT_EQ(workflow_->CurrentStatus().video_level, 2);
  const uint32_t stream = BroadcastPublisherStreamId(kPublisher);
  EXPECT_EQ(relay_.subscriptions, (std::vector<std::pair<uint32_t, uint16_t>>{{stream, mesh::kMediaChannelAudio},
                                                                              {stream, mesh::VideoChannel(2)}}));
  EXPECT_GT(relay_.last_quote.want_down_bps, 64000) << "the quote asks for the video's downlink too";
  EXPECT_TRUE(relay_.last_quote.video_levels.empty()) << "a viewer publishes nothing";
}

// A viewer asks the relay for a subscriber's seat: every field of the attach request, pinned (CR029 4d).
TEST_F(BroadcastViewerWorkflowTest, AttachAsksForASubscribersSeatAudioOnly) {
  hop_multiaddr_ = [](const std::string& hop) { return "/ip4/10.0.0.9/tcp/4001/p2p/" + hop; };
  PreferVideoLevel(2);
  admission_.emplace("hop1", Admit("hop1"));
  ASSERT_TRUE(workflow_->Watch(Target({"hop1"})));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Listening) << workflow_->CurrentStatus().error;
  ASSERT_EQ(workflow_->CurrentStatus().video_level, 0);
  EXPECT_EQ(relay_.last_quote_hop, "hop1");
  EXPECT_EQ(relay_.attach_hops, std::vector<std::string>{"hop1"});
  EXPECT_EQ(dial_.registered["hop1"], "/ip4/10.0.0.9/tcp/4001/p2p/hop1") << "the request's dial hint";
  EXPECT_EQ(relay_.last_session, kJoin);
  EXPECT_EQ(relay_.last_auth, kJoin);
  EXPECT_EQ(relay_.last_quote.session_id, kJoin);
  EXPECT_EQ(relay_.last_quote.participants, 1);
  EXPECT_EQ(relay_.last_quote.want_up_bps, 0) << "a subscriber sends nothing";
  EXPECT_EQ(relay_.last_quote.want_down_bps, 64000) << "audio's downlink";
  EXPECT_TRUE(relay_.last_quote.video_levels.empty()) << "a viewer publishes nothing";
  EXPECT_EQ(relay_.last_quote.video_parallel, 1);
}

TEST_F(BroadcastViewerWorkflowTest, AttachAsksForASubscribersSeatWithItsVideoLevel) {
  PreferVideoLevel(2);
  admission_.emplace("hop1", Admit("hop1"));
  auto target = Target({"hop1"});
  target.video_levels = {1, 2};
  ASSERT_TRUE(workflow_->Watch(target));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Listening) << workflow_->CurrentStatus().error;
  ASSERT_EQ(workflow_->CurrentStatus().video_level, 2);
  EXPECT_EQ(relay_.last_quote_hop, "hop1");
  EXPECT_TRUE(dial_.registered.empty()) << "no dial hint: none registered";
  EXPECT_EQ(relay_.last_session, kJoin);
  EXPECT_EQ(relay_.last_auth, kJoin);
  EXPECT_EQ(relay_.last_quote.session_id, kJoin);
  EXPECT_EQ(relay_.last_quote.participants, 1);
  EXPECT_EQ(relay_.last_quote.want_up_bps, 0);
  EXPECT_EQ(relay_.last_quote.want_down_bps, 64000 + 1'200'000) << "audio + its level's (2: 720p)";
  EXPECT_TRUE(relay_.last_quote.video_levels.empty());
  EXPECT_EQ(relay_.last_quote.video_parallel, 1);
}

TEST_F(BroadcastViewerWorkflowTest, AudioOnlyProgramSubscribesAudioOnly) {
  PreferVideoLevel(2);
  admission_.emplace("hop1", Admit("hop1"));
  ASSERT_TRUE(workflow_->Watch(Target({"hop1"})));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Listening);
  EXPECT_EQ(workflow_->CurrentStatus().video_level, 0);
  EXPECT_EQ(relay_.subscriptions.size(), 1u);
}

TEST_F(BroadcastViewerWorkflowTest, FramesUnderAnotherLabelOrStreamNeverReachTheEngine) {
  admission_.emplace("hop1", Admit("hop1"));
  ASSERT_TRUE(workflow_->Watch(Target({"hop1"})));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Listening);
  relay_.sink(SealedFrame("call-media-sfu|" + std::string(kJoin), 1));
  relay_.sink(SealedFrame(context_, 2, /*stream=*/4242));
  EXPECT_EQ(engine_.HealthSnapshot().rx_audio_frames, 0u);
}

TEST_F(BroadcastViewerWorkflowTest, RedirectIsFollowedWithAPathStamp) {
  admission_.emplace("l1", Redirect({"child"}));
  admission_.emplace("child", Admit("child"));
  ASSERT_TRUE(workflow_->Watch(Target({"l1"})));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Listening) << workflow_->CurrentStatus().error;
  EXPECT_EQ(relay_.attached_hop, "child");
  ASSERT_EQ(admissions_.size(), 2u);
  EXPECT_EQ(admissions_[1].second.path_stamp, std::vector<std::string>{"l1"});
}

TEST_F(BroadcastViewerWorkflowTest, HopWithoutAdmissionServiceIsAttachedDirectly) {
  ASSERT_TRUE(workflow_->Watch(Target({"plain-relay"})));
  Drain();
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Listening);
  EXPECT_EQ(relay_.attached_hop, "plain-relay");
}

TEST_F(BroadcastViewerWorkflowTest, TicketHopIsTriedAfterTheTipHops) {
  admission_.emplace("tip-hop", Refuse("full"));
  ticket_hop_ = "ticket-hop";
  ASSERT_TRUE(workflow_->Watch(Target({"tip-hop"})));
  Drain();
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Listening);
  EXPECT_EQ(relay_.attached_hop, "ticket-hop");
}

TEST_F(BroadcastViewerWorkflowTest, AttachFailureMovesToTheNextHop) {
  relay_.failing_hops["dead"] = true;
  ASSERT_TRUE(workflow_->Watch(Target({"dead", "alive"})));
  Drain();
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Listening);
  EXPECT_EQ(relay_.attach_hops, (std::vector<std::string>{"dead", "alive"}));
}

TEST_F(BroadcastViewerWorkflowTest, RefusedEverywhereFailsWithTheReason) {
  admission_.emplace("h1", Refuse("banned"));
  ASSERT_TRUE(workflow_->Watch(Target({"h1"})));
  Drain();
  const auto& status = workflow_->CurrentStatus();
  EXPECT_EQ(status.phase, Phase::Failed);
  EXPECT_NE(status.error.find("banned"), std::string::npos) << status.error;
  EXPECT_FALSE(engine_.IsActive());
}

TEST_F(BroadcastViewerWorkflowTest, TicketProblemsFailBeforeAnyRelayWork) {
  refuse_ticket_ = true;
  ASSERT_TRUE(workflow_->Watch(Target({"h1"})));
  Drain();
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Failed);
  EXPECT_NE(workflow_->CurrentStatus().error.find("not live"), std::string::npos);

  refuse_ticket_ = false;
  auto other = MlDsa::GenerateKeyPair();
  ASSERT_TRUE(other);
  verify_key_ = other->public_key; // announce key does not match the ticket signer
  ASSERT_TRUE(workflow_->Watch(Target({"h1"})));
  Drain();
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Failed);
  EXPECT_NE(workflow_->CurrentStatus().error.find("ticket rejected"), std::string::npos)
      << workflow_->CurrentStatus().error;

  verify_key_.reset();
  publisher_reachable_ = false;
  ASSERT_TRUE(workflow_->Watch(Target({"h1"})));
  Drain();
  EXPECT_NE(workflow_->CurrentStatus().error.find("publisher unreachable"), std::string::npos);
  EXPECT_TRUE(relay_.attach_hops.empty());
}

TEST_F(BroadcastViewerWorkflowTest, RelayHeldByACallIsRefusedClearly) {
  relay_.attached = true;
  ASSERT_TRUE(workflow_->Watch(Target({"h1"})));
  Drain();
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Failed);
  EXPECT_EQ(workflow_->CurrentStatus().error, "media relay client in use by a call");
  EXPECT_EQ(relay_.detaches, 0) << "never detaches a session it does not own";
}

TEST_F(BroadcastViewerWorkflowTest, RelayLossReadmitsAndStopsAfterThirtySecondsWithoutMedia) {
  ASSERT_TRUE(workflow_->Watch(Target({"h1"})));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Listening);
  relay_.Lose();
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Listening) << "loss is handled on UI";
  Drain();
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Listening);
  EXPECT_EQ(workflow_->CurrentStatus().recoveries, 1);
  EXPECT_TRUE(engine_.IsActive()) << "playback session survives a re-admission";

  relay_.failing_hops["h1"] = true;
  relay_.Lose();
  Drain();
  EXPECT_NE(workflow_->CurrentStatus().phase, Phase::Failed) << "a re-admission no relay takes is retried (B010)";
  owner_.Advance(30'000);
  const auto& status = workflow_->CurrentStatus();
  EXPECT_EQ(status.phase, Phase::Failed);
  EXPECT_EQ(status.error.rfind("stream interrupted", 0), 0u) << status.error;
  EXPECT_FALSE(engine_.IsActive());
}

// Live-sessions S2 (LS004): broadcast's recovery rule, as the traces depend on it (B010, lib/broadcast/BroadcastRecovery.h).
// Each re-admission waits 0.5, 1, 2, 4 s, then 5 s; the steps start over only after 30 s Listening since the last
// recovery; 30 s without media end the watch ("stream interrupted"). BroadcastRecoveryTest pins the same on the
// simulator.
TEST_F(BroadcastViewerWorkflowTest, TheLossBudgetIsPinned) {
  using std::chrono::milliseconds;
  EXPECT_EQ(kBroadcastRecoveryBackoffSteps, (std::array<milliseconds, 4>{milliseconds(500), milliseconds(1'000),
                                                                         milliseconds(2'000), milliseconds(4'000)}));
  EXPECT_EQ(kBroadcastRecoveryBackoffCap, milliseconds(5'000));
  EXPECT_EQ(kBroadcastRecoveryStableWindow, std::chrono::seconds(30));
  EXPECT_EQ(kBroadcastViewerGiveUp, milliseconds(kCallMediaReconnectWindowMs)) << "calls' window (V067, K008)";
  EXPECT_EQ(kBroadcastViewerGiveUp, std::chrono::seconds(30));
  ASSERT_TRUE(workflow_->Watch(Target({"h1"})));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Listening);
  std::vector<int64_t> waits;
  for (int loss = 1; loss <= 6; ++loss) {
    const int64_t lost_at = owner_.NowMs();
    relay_.Lose();
    Drain();
    waits.push_back(owner_.NowMs() - lost_at);
    EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Listening) << "loss " << loss;
    EXPECT_EQ(workflow_->CurrentStatus().recoveries, loss);
  }
  EXPECT_EQ(waits, (std::vector<int64_t>{500, 1'000, 2'000, 4'000, 5'000, 5'000}));
  owner_.Advance(30'000);
  const int64_t lost_at = owner_.NowMs();
  relay_.Lose();
  Drain();
  EXPECT_EQ(owner_.NowMs() - lost_at, 500) << "30 s listening: the first step again";
  // No relay takes it: re-admitted until 30 s without media, then the watch stops.
  relay_.failing_hops["h1"] = true;
  relay_.Lose();
  owner_.Advance(29'999);
  EXPECT_NE(workflow_->CurrentStatus().phase, Phase::Failed);
  owner_.Advance(1);
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Failed);
  EXPECT_EQ(workflow_->CurrentStatus().error.rfind("stream interrupted", 0), 0u) << workflow_->CurrentStatus().error;
}

// A call attaching takes the single relay client session: the viewer stops with a clear reason
// instead of listening to silence.
TEST_F(BroadcastViewerWorkflowTest, ACallTakingTheRelayStopsTheViewerClearly) {
  ASSERT_TRUE(workflow_->Watch(Target({"h1"})));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Listening);
  const int detaches = relay_.detaches;
  relay_.Lose(mesh::MediaRelayClientLoss::Replaced);
  Drain();
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Failed);
  EXPECT_EQ(workflow_->CurrentStatus().error, "media relay client in use by a call");
  EXPECT_EQ(relay_.detaches, detaches) << "never detaches the call's session";
  EXPECT_FALSE(engine_.IsActive());
}

TEST_F(BroadcastViewerWorkflowTest, StopDetachesStopsPlaybackAndDropsLateCompletions) {
  ASSERT_TRUE(workflow_->Watch(Target({"h1"})));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Listening);
  auto sink = relay_.sink;
  workflow_->Stop();
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Idle);
  EXPECT_EQ(relay_.detaches, 1);
  EXPECT_FALSE(engine_.IsActive());
  EXPECT_TRUE(relay_.observers.empty());
  sink(SealedFrame(context_, 9)); // a frame already in flight
  EXPECT_EQ(engine_.HealthSnapshot().rx_audio_frames, 0u);
}

// Stop while AcceptAndAttach is on the wire: the late success must not leave the client attached.
TEST_F(BroadcastViewerWorkflowTest, LateAttachAfterStopIsDetached) {
  relay_.hold_attach = true;
  ASSERT_TRUE(workflow_->Watch(Target({"h1"})));
  Drain();
  ASSERT_EQ(workflow_->CurrentStatus().phase, Phase::Attaching);
  workflow_->Stop();
  relay_.held();
  Drain();
  EXPECT_FALSE(relay_.attached);
  EXPECT_EQ(relay_.detaches, 1);
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Idle);
}

TEST_F(BroadcastViewerWorkflowTest, PaidRelayQuotesAreDeclined) {
  relay_.rate = 0.5;
  ASSERT_TRUE(workflow_->Watch(Target({"h1"})));
  Drain();
  EXPECT_EQ(workflow_->CurrentStatus().phase, Phase::Failed);
  EXPECT_NE(workflow_->CurrentStatus().error.find("paid"), std::string::npos) << workflow_->CurrentStatus().error;
}

// The feature root: a Live tip in, a listening viewer out — no call objects anywhere.
TEST_F(BroadcastViewerWorkflowTest, HubWatchesALiveTipAndStopsOnDestruction) {
  admission_.emplace("hop", Admit("hop"));
  PeerAnnounceTip tip;
  tip.peer_id = kPublisher;
  tip.program_id = kProgram;
  tip.join_handle = kJoin;
  tip.state = PeerAnnounceState::Live;
  tip.hop_peer_id = "hop";
  {
    BroadcastHub hub(Ports(), devices_, {}, &owner_);
    int changes = 0;
    hub.SetOnChanged([&changes]() { ++changes; });
    // No runtime here: the hub runs on the test's queue and answers inline.
    std::optional<Roe<void>> watched;
    hub.WatchLive(tip, [&watched](Roe<void> result) { watched = std::move(result); });
    Drain();
    ASSERT_TRUE(watched && *watched);
    EXPECT_TRUE(hub.IsWatching());
    EXPECT_EQ(hub.Viewer().phase, Phase::Listening);
    EXPECT_GT(changes, 0);
    for (int i = 0; i < 400 && devices_.Holders(MediaDeviceKind::Speaker).empty(); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5)); // leased on the engine's device thread
    }
    EXPECT_EQ(devices_.Holders(MediaDeviceKind::Speaker), std::vector<std::string>{kJoin});
    tip.state = PeerAnnounceState::Ended;
    std::optional<Roe<void>> refused;
    hub.WatchLive(tip, [&refused](Roe<void> result) { refused = std::move(result); });
    Drain();
    ASSERT_TRUE(refused);
    EXPECT_FALSE(*refused) << "an ended program is not watchable";
    EXPECT_TRUE(hub.IsWatching()) << "a refused tip leaves the current watch alone";
  }
  EXPECT_FALSE(relay_.attached);
  EXPECT_TRUE(devices_.Holders(MediaDeviceKind::Speaker).empty());
}

// thread-ownership t2b-4: hub steps run on the media-sessions owner; the GUI reads a snapshot and
// hears results on UI; the workflows end on the owner when the hub goes.
TEST_F(BroadcastViewerWorkflowTest, HubStepsRunOnTheMediaSessionsOwner) {
  AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
  AppRuntime::InitializeUI();
  admission_.emplace("hop", Admit("hop"));
  PeerAnnounceTip tip;
  tip.peer_id = kPublisher;
  tip.program_id = kProgram;
  tip.join_handle = kJoin;
  tip.state = PeerAnnounceState::Live;
  tip.hop_peer_id = "hop";
  {
    BroadcastHub hub(Ports(), devices_);
    std::optional<Roe<void>> watched;
    bool answered_on_ui = false;
    hub.WatchLive(tip, [&](Roe<void> result) {
      watched = std::move(result);
      answered_on_ui = AppRuntime::CurrentlyOnUI();
    });
    EXPECT_FALSE(watched) << "the intent waits for the owner";
    EXPECT_EQ(hub.Viewer().phase, Phase::Idle) << "the snapshot is the owner's last step";
    AppRuntime::RunUIAndOwnerTasks();
    ASSERT_TRUE(watched && *watched);
    EXPECT_TRUE(answered_on_ui);
    EXPECT_NE(hub.Viewer().phase, Phase::Idle) << "published after the owner's step";
    Drain();
    AppRuntime::RunUIAndOwnerTasks();
    EXPECT_EQ(hub.Viewer().phase, Phase::Listening);
    EXPECT_TRUE(relay_.attached);
  }
  EXPECT_FALSE(relay_.attached) << "the watch ended on the owner before the hub went";
  AppRuntime::ShutdownUI();
  AppRuntime::Shutdown();
}

TEST(BroadcastWatchTargetTest, OnlyLiveProgramTipsAreWatchable) {
  PeerAnnounceTip tip;
  tip.peer_id = kPublisher;
  tip.program_id = kProgram;
  tip.join_handle = kJoin;
  tip.state = PeerAnnounceState::Live;
  tip.hop_peer_id = "hop";
  tip.l1_hop_peer_ids = {"hop", "l1b"};
  auto target = BroadcastWatchTargetFromTip(tip);
  ASSERT_TRUE(target);
  EXPECT_EQ(target->hops, (std::vector<std::string>{"hop", "l1b"}));
  tip.state = PeerAnnounceState::Scheduled;
  EXPECT_FALSE(BroadcastWatchTargetFromTip(tip));
  tip.state = PeerAnnounceState::Live;
  tip.kind = kPeerAnnounceKindLiveChat;
  EXPECT_FALSE(BroadcastWatchTargetFromTip(tip));
}

} // namespace
} // namespace pbr

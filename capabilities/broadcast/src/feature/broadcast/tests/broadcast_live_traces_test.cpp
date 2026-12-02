// live-sessions S2: golden traces of today's broadcast workflows on the deterministic simulator (pp_live_testing) —
// what the broadcaster and the viewer do over a simulated relay, per scenario (PHASES S2), in
// live_traces/broadcast_*.trace. Each later step keeps them equal or changes them in a named commit with the reason
// (LS004); PP_UPDATE_LIVE_TRACES=1 rewrites them. S6 moves both onto the live engine; these traces are its pins
// (B001, B004: a show never migrates and never rotates its key).
//
// The workflows run on the simulation's owner and clock; their relay client is the simulation's. Not traced: the
// broadcaster's frames — the engine's capture thread sends them, off the simulation's clock (the simulated client
// counts and drops them); the viewer's frames come from a scripted publisher on the same relay instead, and the trace
// counts what reached the viewer's client and what its engine took (frames that opened under the show's key).
#include "feature/broadcast/BroadcastViewerWorkflow.h"
#include "feature/broadcast/BroadcasterWorkflow.h"
#include "domain/call_media/testing/LiveSim.h"
#include "domain/call_media/testing/SimEngine.h"
#include "domain/call_media/testing/SimGolden.h"
#include "domain/call_media/testing/SimNet.h"
#include "domain/call_media/testing/SimPair.h"
#include "domain/call_media/testing/SimRelay.h"
#include "common/runtime/OwnerOutbox.h"
#include "common/runtime/OwnerTasks.h"
#include "lib/broadcast/BroadcastJoinTicket.h"
#include "lib/broadcast/BroadcastMedia.h"
#include "lib/media/MediaDeviceArbiter.h"
#include "lib/media/VideoCodecUnavailable.h"
#include "mesh/l4/shared/MediaFrame.h"
#include "mesh/media_plane/MediaRelayAttach.h"
#include "foundation/crypto/MlDsa.h"
#include "common/Utilities.h"

#include <gtest/gtest.h>

#include <map>
#include <memory>
#include <string>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {
namespace {

using live_testing::LiveSim;
using live_testing::SimDial;
using live_testing::SimLinkSpec;
using live_testing::SimNet;
using live_testing::SimPacket;
using live_testing::SimRelay;
using live_testing::SimRelayClient;
using live_testing::SimRelays;
using live_testing::SimRelaySpec;
using live_testing::SimSender;

constexpr char kRelay[] = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
constexpr char kRelay2[] = "12D3KooW9xCm2jWjNVrwh51SWCQBMYdMyeU3NpT85QhLVkF6PcNM";
constexpr char kPublisher[] = "12D3KooWA284B2yjxoAAqAFwwVj6eRQ8DogF3t8wdpMzZ8Hh8wh4";
constexpr char kViewer[] = "12D3KooWSimViewer";
constexpr char kProgram[] = "show-1";
constexpr char kJoin[] = "live:show-1:1";

::testing::AssertionResult MatchesGoldenTrace(const std::string& name, const std::string& trace) {
  const auto check = live_testing::CheckGoldenTrace(std::string(PP_LIVE_TRACES_DIR) + "/" + name + ".trace", trace);
  if (check.ok) {
    return ::testing::AssertionSuccess();
  }
  return ::testing::AssertionFailure() << check.message;
}

/** Two relays, the publisher's device P and the viewer's V, each with a path to both relays. */
class BroadcastTraceTest : public ::testing::Test {
protected:
  void SetUp() override {
    net_.AddEndpoint("relay", kRelay, "1.2.3.4");
    net_.AddEndpoint("relay2", kRelay2, "5.6.7.8");
    net_.AddEndpoint("P", kPublisher, "10.0.2.1");
    net_.AddEndpoint("V", kViewer, "10.0.2.2");
    relays_.Add(relay_);
    relays_.Add(relay2_);
    for (const std::string device : {"P", "V"}) {
      for (const std::string relay : {"relay", "relay2"}) {
        net_.Connect(device, relay, SimLinkSpec{25, 0, 0});
      }
    }
    engine_.SetVideoCodecFactoryForTest([]() { return MakeUnavailableVideoCodec("test"); });
  }

  void TearDown() override {
    publisher_send_.Stop();
    broadcaster_.reset();
    viewer_.reset();
    engine_.Stop();
    sim_.RunUntilIdle();
    relays_.Remove(relay_);
    relays_.Remove(relay2_);
  }

  std::string HopMultiaddr(const std::string& hop) {
    return "/ip4/" + net_.AddressOf(net_.EndpointOf(hop)) + "/udp/443/p2p/" + hop;
  }
  static std::string RelayName(const std::string& hop) {
    return hop == kRelay ? "relay" : hop == kRelay2 ? "relay2" : hop;
  }
  std::string Golden() { return sim_.Trace().GoldenText({"frame-in", "got ", "unopened"}); }

  // --- The broadcaster (P runs the workflow) --------------------------------------------------------------------

  void MakeBroadcaster() {
    BroadcasterPorts p;
    p.local_peer_id = []() { return std::string(kPublisher); };
    p.new_media_key = [this]() {
      sim_.Note("P", "new show key");
      return ByteVector(32, 0x77);
    };
    p.new_join_handle = [](const std::string& program) { return "live:" + program + ":1"; };
    p.put_program_key = [this](const std::string& program, const std::string&, BroadcastProgramKey key) {
      sim_.Note("P", "put key " + program + " epoch " + std::to_string(key.media_epoch) +
                         " hop=" + RelayName(key.hop_peer_id));
    };
    p.clear_program_key = [this](const std::string& program, const std::string&) {
      sim_.Note("P", "clear key " + program);
    };
    p.announce = [this](const BroadcastTipDraft& draft, std::function<void(Roe<void>)> on_done) {
      sim_.Note("P",
                std::string("tip ") + PeerAnnounceStateToString(draft.state) + " hop=" + RelayName(draft.hop_peer_id));
      on_done({});
    };
    p.relay.relay = &p_client_;
    p.relay.dial = &p_dial_;
    p.hop_multiaddr = [this](const std::string& hop) { return HopMultiaddr(hop); };
    p.engine = &engine_;
    broadcaster_ = std::make_unique<BroadcasterWorkflow>(std::move(p));
    broadcaster_->SetOutbox(
        MakeOwnerOutbox<BroadcasterEvent>(tasks_, [this](BroadcasterEvent& event) { broadcaster_->Handle(event); }));
    broadcaster_->SetOnStatusChanged([this]() {
      const auto status = broadcaster_->CurrentStatus();
      sim_.Note("P", std::string("phase ") + BroadcasterWorkflow::PhaseName(status.phase) +
                         (status.hop.empty() ? "" : " hop=" + RelayName(status.hop)));
      changes_.push_back(
          {sim_.ElapsedMs(), BroadcasterWorkflow::PhaseName(status.phase), RelayName(status.hop), status.reattaches});
    });
  }

  // --- The viewer (V runs the workflow; P is a scripted publisher) ------------------------------------------------

  void MakeViewer() {
    auto keys = MlDsa::GenerateKeyPair();
    ASSERT_TRUE(keys);
    publisher_keys_ = *keys;
    BroadcastViewerPorts p;
    p.local_peer_id = []() { return std::string(kViewer); };
    p.publisher_key = [this](const std::string& peer) -> std::optional<ByteVector> {
      return peer == kPublisher ? std::optional<ByteVector>(publisher_keys_.public_key) : std::nullopt;
    };
    p.reach_peer = [this](const std::string& peer, std::function<void(mesh::PeerReachCoordinator::ReachRoe)> done) {
      sim_.Note("V", "reach publisher");
      (void)peer;
      done(mesh::PeerReachResult{});
    };
    p.request_ticket = [this](const std::string&, const BroadcastTicketRequest& req,
                              std::function<void(Roe<BroadcastTicketResponse>)> done) {
      sim_.Note("V", "ticket");
      BroadcastJoinTicketDraft draft;
      draft.publisher_peer_id = kPublisher;
      draft.program_id = kProgram;
      draft.join_handle = kJoin;
      draft.viewer_peer_id = req.viewer_peer_id;
      draft.expires_at_ms = sim_.NowMs() + 600'000;
      auto ticket = MintBroadcastJoinTicket(draft, media_key_, publisher_keys_.secret_key);
      BroadcastTicketResponse response;
      response.ok = static_cast<bool>(ticket);
      if (ticket) {
        response.ticket = *ticket;
      }
      done(response);
    };
    p.request_admission = [this](const std::string& hop, const BroadcastViewerAttachRequest&,
                                 std::function<void(Roe<BroadcastViewerAttachResult>)> done) {
      sim_.Note("V", "admission " + RelayName(hop) + ": no admission service");
      done(Error("protocol not supported")); // the hop is attached directly
    };
    p.relay.relay = &v_client_;
    p.relay.dial = &v_dial_;
    p.hop_multiaddr = [this](const std::string& hop) { return HopMultiaddr(hop); };
    p.engine = &engine_;
    p.now_ms = sim_.NowFn();
    viewer_ = std::make_unique<BroadcastViewerWorkflow>(std::move(p));
    viewer_->SetOutbox(MakeOwnerOutbox<ViewerEvent>(tasks_, [this](ViewerEvent& event) { viewer_->Handle(event); }));
    viewer_->SetOnStatusChanged([this]() {
      const auto& status = viewer_->CurrentStatus();
      sim_.Note("V", std::string("phase ") + BroadcastViewerWorkflow::PhaseName(status.phase) +
                         (status.hop.empty() ? "" : " hop=" + RelayName(status.hop)) +
                         (status.recoveries > 0 ? " recoveries=" + std::to_string(status.recoveries) : ""));
      changes_.push_back({sim_.ElapsedMs(), BroadcastViewerWorkflow::PhaseName(status.phase), RelayName(status.hop),
                          status.recoveries});
    });
  }

  /** The scripted publisher takes its seat on `hop` and sends a sealed frame every 40 ms. */
  void PublishOn(const std::string& hop) {
    mesh::MediaRelayAttachPorts ports;
    ports.relay = &p_client_;
    ports.dial = &p_dial_;
    mesh::MediaRelayAttachRequest request;
    request.hop_peer_id = hop;
    request.hop_multiaddr = HopMultiaddr(hop);
    request.session_id = kJoin;
    request.auth = kJoin;
    request.quote.session_id = kJoin;
    std::optional<bool> seated;
    mesh::AttachToMediaRelayAsync(
        ports, request, {}, [&](mesh::MediaRelayRoe<mesh::MediaRelayAttached> r) { seated = static_cast<bool>(r); });
    ASSERT_TRUE(sim_.AdvanceUntil([&] { return seated.has_value(); }, 10'000));
    ASSERT_TRUE(*seated);
    if (!publisher_send_.Running()) {
      publisher_send_.Start();
    }
  }

  /** What reached V's relay client and what V's engine took since the last tally. */
  void TallyViewer() {
    const size_t in = sim_.Trace().Count("V", "frame-in");
    const MediaEngineHealth health = engine_.HealthSnapshot();
    const std::string took = !health.active ? std::string("engine stopped")
                                            : "engine took " + std::to_string(health.rx_audio_frames - rx_tallied_);
    sim_.Note("V", "frames P:" + std::to_string(in - frames_in_tallied_) + " " + took);
    frames_in_tallied_ = in;
    rx_tallied_ = health.active ? health.rx_audio_frames : 0;
  }

  /** Every status change of the workflow under test: when, its phase and hop, and its recoveries so far. */
  struct StatusChange {
    int64_t at_ms = 0;
    std::string phase;
    std::string hop;
    int recoveries = 0;
  };
  /**
   * The waits before each recovery pass: from the change that counted a recovery (the workflow backs off, Recovering)
   * to the next change (the pass starts: the broadcaster's attach, the viewer's admission).
   */
  std::vector<int64_t> RecoveryWaits() const {
    std::vector<int64_t> waits;
    int counted = 0;
    for (size_t i = 0; i < changes_.size(); ++i) {
      if (changes_[i].recoveries > counted) {
        counted = changes_[i].recoveries;
        if (changes_[i].phase == "Recovering" && i + 1 < changes_.size()) {
          waits.push_back(changes_[i + 1].at_ms - changes_[i].at_ms);
        }
      }
    }
    return waits;
  }

  LiveSim sim_{41, util::MonotonicNowMs()};
  SimNet net_{sim_};
  SimRelays relays_;
  SimRelay relay_{net_, SimRelaySpec{"relay"}};
  SimRelay relay2_{net_, SimRelaySpec{"relay2"}};
  SimRelayClient p_client_{net_, relays_, "P"};
  SimRelayClient v_client_{net_, relays_, "V"};
  SimDial p_dial_{net_, "P"};
  SimDial v_dial_{net_, "V"};
  pp::OwnerTasks tasks_{sim_.Owner()};
  MediaDeviceArbiter devices_{CreateNullMediaDeviceBackend()};
  MediaEngine engine_{devices_};
  ByteVector media_key_ = ByteVector(32, 0x5a);
  MlDsaKeyPair publisher_keys_;
  SimSender publisher_send_{
      sim_, "P", [this](const SimPacket& packet) {
        mesh::MediaDataFrame frame;
        frame.stream_id = BroadcastPublisherStreamId(kPublisher);
        frame.channel_id = packet.channel;
        frame.seq = packet.seq;
        frame.instance = packet.instance;
        frame.capture_ts = packet.capture_ts;
        if (mesh::SealMediaFrame(media_key_, BroadcastMediaFrameContext(kProgram, kJoin), 1, frame, packet.payload)) {
          (void)p_client_.SendFrame(frame);
        }
      }};
  std::vector<StatusChange> changes_;
  size_t frames_in_tallied_ = 0;
  uint64_t rx_tallied_ = 0;
  std::unique_ptr<BroadcasterWorkflow> broadcaster_;
  std::unique_ptr<BroadcastViewerWorkflow> viewer_;
};

TEST_F(BroadcastTraceTest, BroadcasterRelayLossAndReattach) {
  // A session drop re-attaches the same hop (no new tip); the hop gone moves the show to the next one and announces it
  // there. One key for the show throughout: no rotation, no migration but the re-attach (B001, B004).
  MakeBroadcaster();
  BroadcastLiveRequest request;
  request.topic_id = "topic-1";
  request.program_id = kProgram;
  request.hops = {kRelay, kRelay2};
  ASSERT_TRUE(broadcaster_->GoLive(request));
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return broadcaster_->CurrentStatus().phase == BroadcasterWorkflow::Phase::Live; },
                                10'000))
      << sim_.Trace().Text();
  sim_.Advance(2'000);
  relay_.DropSession(kPublisher);
  sim_.Advance(5'000);
  relay_.Gone();
  sim_.Advance(10'000);
  broadcaster_->End();
  sim_.Advance(1'000);
  EXPECT_TRUE(MatchesGoldenTrace("broadcast_broadcaster_relay_loss", Golden()));
}

TEST_F(BroadcastTraceTest, ViewerReadmission) {
  // The viewer listens through the relay; its session dropped, it is admitted again (backed off) and listens on; its
  // path to every relay gone, it re-admits ever more slowly (B010) until 30 s without media end the watch.
  MakeViewer();
  PublishOn(kRelay);
  BroadcastWatchTarget target{kPublisher, kProgram, kJoin, {kRelay}};
  ASSERT_TRUE(viewer_->Watch(target));
  ASSERT_TRUE(sim_.AdvanceUntil(
      [&] { return viewer_->CurrentStatus().phase == BroadcastViewerWorkflow::Phase::Listening; }, 10'000))
      << sim_.Trace().Text();
  sim_.Advance(2'000);
  TallyViewer();
  relay_.DropSession(kViewer);
  sim_.Advance(5'000);
  TallyViewer();
  net_.SetLinkUp("V", "relay", false);
  sim_.Advance(60'000);
  TallyViewer();
  EXPECT_TRUE(MatchesGoldenTrace("broadcast_viewer_readmission", Golden()));
}

// --- The recovery rule (peer-scoped-broadcast B010), on the same simulation -------------------------------------------
// A recovery retries its pass over the hops after 0.5, 1, 2, 4 s, then every 5 s (BroadcastRecoveryBackoff); the
// steps start over only once the show has been Live (the watch Listening) for 30 s since its last recovery. The
// broadcaster never ends the show on its own; the viewer stops after 30 s without media (kBroadcastViewerGiveUp).

class BroadcastRecoveryTest : public BroadcastTraceTest {
protected:
  void GoLive(std::vector<std::string> hops) {
    BroadcastLiveRequest request;
    request.topic_id = "topic-1";
    request.program_id = kProgram;
    request.hops = std::move(hops);
    ASSERT_TRUE(broadcaster_->GoLive(request));
    ASSERT_TRUE(sim_.AdvanceUntil([&] { return Broadcaster().phase == BroadcasterWorkflow::Phase::Live; }, 10'000))
        << sim_.Trace().Text();
  }
  BroadcasterWorkflow::Status Broadcaster() const { return broadcaster_->CurrentStatus(); }
  /** The publisher's session drops; true once the show is Live again after recovery `n`. */
  bool DropAndRecover(int n) {
    relay_.DropSession(kPublisher);
    return sim_.AdvanceUntil(
        [&] { return Broadcaster().phase == BroadcasterWorkflow::Phase::Live && Broadcaster().reattaches == n; },
        20'000);
  }

  void Watch() {
    PublishOn(kRelay);
    ASSERT_TRUE(viewer_->Watch(BroadcastWatchTarget{kPublisher, kProgram, kJoin, {kRelay}}));
    ASSERT_TRUE(sim_.AdvanceUntil([&] { return Viewer().phase == BroadcastViewerWorkflow::Phase::Listening; }, 10'000))
        << sim_.Trace().Text();
  }
  const BroadcastViewerWorkflow::Status& Viewer() const { return viewer_->CurrentStatus(); }
  /** The viewer's session drops; true once it listens again after recovery `n`. */
  bool DropAndReadmit(int n) {
    relay_.DropSession(kViewer);
    return sim_.AdvanceUntil(
        [&] { return Viewer().phase == BroadcastViewerWorkflow::Phase::Listening && Viewer().recoveries == n; },
        20'000);
  }
  /** When the workflow first went to `phase` (-1: never). */
  int64_t FirstAt(const std::string& phase) const {
    for (const auto& change : changes_) {
      if (change.phase == phase) {
        return change.at_ms;
      }
    }
    return -1;
  }
};

TEST_F(BroadcastRecoveryTest, AShowSurvivesAMinuteWithoutAnyRelayAndResumesWhenOneIsBack) {
  MakeBroadcaster();
  GoLive({kRelay, kRelay2});
  sim_.Advance(1'000);
  relay_.Gone();
  relay2_.Gone();
  sim_.Advance(60'000);
  EXPECT_EQ(Broadcaster().phase, BroadcasterWorkflow::Phase::Recovering) << sim_.Trace().Text();
  EXPECT_EQ(Broadcaster().error, "");
  relay_.Back();
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return Broadcaster().phase == BroadcasterWorkflow::Phase::Live; }, 20'000))
      << sim_.Trace().Text();
  EXPECT_EQ(Broadcaster().hop, kRelay);
  EXPECT_EQ(RecoveryWaits(), (std::vector<int64_t>{500, 1000, 2000, 4000, 5000, 5000}))
      << "each pass tries both hops (5 s each); the waits grow to 5 s and stay there";
  EXPECT_EQ(FirstAt("Failed"), -1);
}

TEST_F(BroadcastRecoveryTest, AFlappingRelayIsRetriedEverMoreSlowlyUntilThirtySecondsLive) {
  MakeBroadcaster();
  GoLive({kRelay});
  for (int loss = 1; loss <= 6; ++loss) {
    sim_.Advance(1'000);
    ASSERT_TRUE(DropAndRecover(loss)) << "loss " << loss << "\n" << sim_.Trace().Text();
  }
  sim_.Advance(29'000);
  ASSERT_TRUE(DropAndRecover(7)) << "29 s Live: the steps go on";
  sim_.Advance(31'000);
  ASSERT_TRUE(DropAndRecover(8)) << "31 s Live: the steps start over";
  sim_.Advance(1'000);
  ASSERT_TRUE(DropAndRecover(9));
  EXPECT_EQ(Broadcaster().phase, BroadcasterWorkflow::Phase::Live);
  EXPECT_EQ(RecoveryWaits(), (std::vector<int64_t>{500, 1000, 2000, 4000, 5000, 5000, 5000, 500, 1000}));
}

TEST_F(BroadcastRecoveryTest, AViewerWithoutMediaForThirtySecondsStops) {
  MakeViewer();
  Watch();
  sim_.Advance(1'000);
  net_.SetLinkUp("V", "relay", false);
  sim_.Advance(60'000);
  EXPECT_EQ(Viewer().phase, BroadcastViewerWorkflow::Phase::Failed) << sim_.Trace().Text();
  EXPECT_EQ(Viewer().error.rfind("stream interrupted", 0), 0u) << Viewer().error;
  EXPECT_EQ(FirstAt("Failed") - FirstAt("Recovering"), 30'000) << sim_.Trace().Text();
  EXPECT_EQ(RecoveryWaits(), (std::vector<int64_t>{500, 1000, 2000, 4000, 2500}))
      << "re-admissions after 0.5, 1, 2 and 4 s; the 5 s wait is cut short when the 30 s are up";
}

TEST_F(BroadcastRecoveryTest, AViewerWhoseMediaReturnsWithinThirtySecondsListensOn) {
  MakeViewer();
  Watch();
  sim_.Advance(1'000);
  net_.SetLinkUp("V", "relay", false);
  sim_.Advance(20'000);
  net_.SetLinkUp("V", "relay", true);
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return Viewer().phase == BroadcastViewerWorkflow::Phase::Listening; }, 15'000))
      << sim_.Trace().Text();
  const int64_t back = sim_.ElapsedMs();
  EXPECT_LT(back - FirstAt("Recovering"), 30'000);
  sim_.Advance(60'000);
  EXPECT_EQ(Viewer().phase, BroadcastViewerWorkflow::Phase::Listening) << sim_.Trace().Text();
  EXPECT_EQ(RecoveryWaits(), (std::vector<int64_t>{500, 1000, 2000, 4000}));
  EXPECT_EQ(FirstAt("Failed"), -1);
}

TEST_F(BroadcastRecoveryTest, AFlappingViewerIsReadmittedEverMoreSlowly) {
  MakeViewer();
  Watch();
  for (int loss = 1; loss <= 5; ++loss) {
    sim_.Advance(1'000);
    ASSERT_TRUE(DropAndReadmit(loss)) << "loss " << loss << "\n" << sim_.Trace().Text();
  }
  sim_.Advance(31'000);
  ASSERT_TRUE(DropAndReadmit(6)) << "31 s listening: the steps start over";
  EXPECT_EQ(Viewer().phase, BroadcastViewerWorkflow::Phase::Listening);
  EXPECT_EQ(RecoveryWaits(), (std::vector<int64_t>{500, 1000, 2000, 4000, 5000, 500}));
}

} // namespace
} // namespace pbr

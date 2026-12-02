// live-sessions S2: today's call paths on the deterministic simulator (pp_live_testing). The 1:1 path (CallDirectPath)
// over the simulated pair transport, dial registry and circuit reach; the group path (CallHopPath) over the simulated
// relay and its client — each on the simulation's manual clock, owner and lane, its reports and the frames each
// participant got in the simulation's trace. The paths are as the product builds them; only the network, the engine's
// sender and the peers are the simulation's. The golden traces (the next step) are built on these fixtures.
//
// What stays real: the media engine (its devices skipped). It paces its own silence on its threads; those sends are
// not the simulation's (they are counted and dropped by the fakes), so the frames here come from each participant's
// simulated 40 ms sender: the device's own through the path's send function (the hop channel's) or its transport.
#include "lib/calls/testing/InMemoryCallStores.h"
#include "feature/calls/CallDirectPath.h"
#include "feature/calls/CallHopPath.h"
#include "feature/calls/CallHopRelayDeps.h"
#include "feature/calls/LiveCallMedia.h"
#include "feature/calls/tests/call_direct_driver_fake.h"
#include "feature/calls/tests/calls_on_owner.h"
#include "domain/call_media/CallMediaFrameCrypto.h"
#include "domain/call_media/testing/LiveSim.h"
#include "domain/call_media/testing/SimEngine.h"
#include "domain/call_media/testing/SimNet.h"
#include "domain/call_media/testing/SimPair.h"
#include "domain/call_media/testing/SimRelay.h"
#include "common/media/MediaRelayStream.h"
#include "common/runtime/OwnerOutbox.h"
#include "lib/calls/CallLifecycleTypes.h"
#include "lib/calls/ICallMediaKeyStore.h"
#include "lib/calls/ICallSessionStore.h"
#include "lib/live/CallDirectPlannerLogic.h"
#include "lib/live/CallHopPlannerLogic.h"
#include "lib/media/MediaEngine.h"
#include "lib/people/ContactsStore.h"
#include "mesh/l4/shared/MediaFrame.h"
#include "mesh/media_plane/MediaRelayAttach.h"
#include "foundation/crypto/CryptoConstants.h"
#include "common/Utilities.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {
namespace {

using live_testing::LiveSim;
using live_testing::SimAppRuntime;
using live_testing::SimCircuitReach;
using live_testing::SimDial;
using live_testing::SimLinkSpec;
using live_testing::SimNet;
using live_testing::SimPacket;
using live_testing::SimPairs;
using live_testing::SimPairTransport;
using live_testing::SimReceiver;
using live_testing::SimRelay;
using live_testing::SimRelayClient;
using live_testing::SimRelays;
using live_testing::SimRelaySpec;
using live_testing::SimSender;

ByteVector CallKey() {
  ByteVector key(32);
  for (size_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<uint8_t>(0x10 + i);
  }
  return key;
}

/** A component's events, back to it on the simulation's owner (the test plays its parent). */
template <typename Event>
class SimOutbox {
public:
  SimOutbox(LiveSim& sim, std::function<void(Event&)> handle) : tasks_(sim.Owner()), handle_(std::move(handle)) {}
  OwnerOutbox<Event> Get() {
    return MakeOwnerOutbox<Event>(tasks_, [this](Event& event) { handle_(event); });
  }

private:
  pp::OwnerTasks tasks_;
  std::function<void(Event&)> handle_;
};

/** The engine's packet for the simulation's. */
MediaEngine::MediaPacket ToMediaPacket(const SimPacket& packet) {
  MediaEngine::MediaPacket out;
  out.channel_id = packet.channel;
  out.seq = packet.seq;
  out.instance = packet.instance;
  out.capture_ts = packet.capture_ts;
  out.payload = packet.payload;
  return out;
}

// --- The 1:1 path ----------------------------------------------------------------------------------------------------

/** The device as the 1:1 path sees it (as call_direct_path_test's host): one call, its peer "account:peer". */
class PairHost final : public CallDirectPathQueries {
public:
  const LiveCall* LiveCallOf(const std::string& call_id) const override { return live.Find(call_id); }
  CallMedia* CallMediaOf(const std::string& call_id) override {
    if (!live.Find(call_id)) {
      live.AdmitPlaced(call_id, {"account:peer"});
    }
    return call_media.Media(call_id);
  }
  Roe<std::optional<std::string>> PeerIdentityForCall(const std::string& /*call_id*/) const override {
    return std::optional<std::string>("account:peer");
  }
  Roe<std::optional<std::string>> RelayIdentityForMeshPeerId(const std::string& /*call_id*/,
                                                             const std::string& /*peer_id*/) const override {
    return std::optional<std::string>("account:peer");
  }
  Roe<std::optional<std::string>> MeshPeerIdForAccount(const std::string& account) const override {
    return account == "account:peer" ? std::optional<std::string>("peerB") : std::optional<std::string>{};
  }
  LiveCalls live;
  LiveCallMedia call_media{live};
};

std::string DirectReportText(const DirectReport& report) {
  return std::visit(
      [](const auto& r) -> std::string {
        using R = std::decay_t<decltype(r)>;
        if constexpr (std::is_same_v<R, direct_report::Progress>) {
          return std::string("report progress ") + CallDirectPlannerPhaseName(r.phase);
        } else if constexpr (std::is_same_v<R, direct_report::Connected>) {
          return "report connected";
        } else if constexpr (std::is_same_v<R, direct_report::HandedToHop>) {
          return "report handed-to-hop";
        } else if constexpr (std::is_same_v<R, direct_report::ConnectFailed>) {
          return "report connect-failed";
        } else if constexpr (std::is_same_v<R, direct_report::Dropped>) {
          return "report dropped";
        } else if constexpr (std::is_same_v<R, direct_report::PeerEnded>) {
          return "report peer-ended";
        } else if constexpr (std::is_same_v<R, direct_report::GaveUpReaching>) {
          return "report gave-up-reaching";
        } else if constexpr (std::is_same_v<R, direct_report::PeerReconnected>) {
          return "report peer-reconnected";
        } else if constexpr (std::is_same_v<R, direct_report::MediaAttempted>) {
          return "report media-attempted";
        } else if constexpr (std::is_same_v<R, direct_report::MediaDeferred>) {
          return "report media-deferred";
        } else if constexpr (std::is_same_v<R, direct_report::MediaKeyReady>) {
          return "report media-key-ready";
        } else if constexpr (std::is_same_v<R, direct_report::Changed>) {
          return "report changed";
        } else if constexpr (std::is_same_v<R, direct_report::MediaError>) {
          return "report media-error";
        } else if constexpr (std::is_same_v<R, direct_report::MediaKeyResendWanted>) {
          return "report key-resend-wanted";
        } else if constexpr (std::is_same_v<R, direct_report::InboxSyncWanted>) {
          return "report inbox-sync-wanted";
        } else {
          return "report inbound-hello";
        }
      },
      report);
}

/**
 * Device A runs the call's 1:1 path (the offerer) on the simulated pair transport, dial registry and circuit reach; B
 * is a scripted peer: its transport answers the hello with the call's key and records A's frames. Each sends a frame
 * every 40 ms once connected (A's through its transport, where the path's send function puts the engine's).
 */
class PairOnTheSimulatorTest : public ::testing::Test {
protected:
  static constexpr char kCall[] = "call:sim-pair";

  void SetUp() override {
    net_.AddEndpoint("A", "peerA", "203.0.113.1"); // public: a reach dials it at once (a private one parks first)
    net_.AddEndpoint("B", "peerB", "203.0.113.2");
    net_.AddAlias("B", "account:peer");
    net_.Connect("A", "B", SimLinkSpec{20, 0, 0});
    dial_.SetDialable("peerB");

    ASSERT_TRUE(keys_.SetDek(ByteVector(kDataEncryptionKeySize, 0x5a)));
    ASSERT_TRUE(keys_.PutEpochKey(kCall, 1, CallKey()));
    media_.SetSkipDeviceOpenForTest(true);
    host_.call_media.BindMediaResources(&media_, nullptr);
    SeedActiveCall();

    b_.SetInboundHandler(AnswerInline([this](CallMediaDirectConnectParams& params, CallMediaDirectCallbacks& cbs) {
      params.media_key = CallKey();
      cbs.on_media = [this](uint8_t, const CallMediaFrameInfo&, const std::vector<uint8_t>& payload) {
        b_got_.Deliver(payload);
      };
      cbs.on_connected = [this] { sim_.Note("B", "connected"); };
      cbs.on_path_lost = [this] { sim_.Note("B", "path lost"); };
      cbs.on_path_changed = [this](CallMediaLinkKind) { sim_.Note("B", "path changed"); };
    }));

    bridge_ = std::make_unique<CallDirectPath>(
        kCall, host_, sessions_, keys_, std::make_shared<CallEngine>(kCall, media_), a_,
        mesh::PeerReachPorts{&dial_, &circuit_, sim_.Lane(), {}, sim_.NowFn()}, sim_.Clock(), sim_.Clock());
    CallDirectArmingPorts arming;
    arming.direct_ops_allowed = [this]() { return host_.live.AllowsDirectPath(); };
    arming.arming_debug_name = [this]() { return CallMediaStatusName(host_.live.Status()); };
    bridge_->SetDirectArmingPorts(std::move(arming));
    bridge_->SetOutbox(events_.Get());
    bridge_->SetReports(reports_.Get());
  }

  void TearDown() override {
    a_send_.Stop();
    b_send_.Stop();
    OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
    media_.Stop(); // its send function points into the path
    sim_.RunUntilIdle();
    bridge_.reset();
  }

  void SeedActiveCall() {
    CallSession session;
    session.call_id = kCall;
    session.origin_thread_id = "thread:1";
    session.media_mode = CallMediaMode::Voice;
    session.state = CallSessionState::Active;
    session.created_at = 1;
    session.media_epoch = 1;
    session.media_key_id = "mk:1";
    ASSERT_TRUE(sessions_.UpsertSession(session));
    for (const auto& [identity, joined_at] :
         std::vector<std::pair<std::string, int64_t>>{{"account:local", 1}, {"account:peer", 2}}) {
      CallParticipant participant;
      participant.call_id = kCall;
      participant.identity = identity;
      participant.state = CallParticipantState::Joined;
      participant.joined_at = joined_at;
      ASSERT_TRUE(sessions_.UpsertParticipant(participant));
    }
  }

  /** We placed the call; its 1:1 path starts as the offerer. */
  void PlaceAndStart() {
    host_.live.AdmitPlaced(kCall, {"account:peer"});
    host_.live.NoteOutboundStarted(kCall);
    host_.live.SetMediaStatus(kCall, CallMediaStatus::DirectConnecting, "test");
    OnCallsOwner([&] { (void)bridge_->ScheduleStartMediaAsOfferer(kCall, "account:peer"); });
  }
  bool DirectLive() const { return host_.live.Status() == CallMediaStatus::DirectLive; }

  LiveSim sim_{21, util::MonotonicNowMs()}; // the engine's own times are on the process's clock
  SimAppRuntime app_{sim_};
  SimNet net_{sim_};
  SimPairs pairs_;
  SimPairTransport a_{net_, pairs_, "A"};
  SimPairTransport b_{net_, pairs_, "B"};
  SimDial dial_{net_, "A"};
  SimCircuitReach circuit_{net_, "A"};
  SimReceiver b_got_{sim_, "B"};
  SimSender a_send_{
      sim_, "A", [this](const SimPacket& p) { (void)a_.SendMedia(0, p.payload, p.seq, 0, p.instance, p.capture_ts); }};
  SimSender b_send_{
      sim_, "B", [this](const SimPacket& p) { (void)b_.SendMedia(0, p.payload, p.seq, 0, p.instance, p.capture_ts); }};

  InMemoryCallSessionStore sessions_;
  InMemoryCallMediaKeyStore keys_;
  MediaEngine media_;
  PairHost host_;
  SimOutbox<DirectPathEvent> events_{sim_, [this](DirectPathEvent& event) {
                                       if (bridge_) {
                                         bridge_->Handle(event);
                                       }
                                     }};
  /** The path's reports, taken as CallSessionManager takes them, each in the trace. */
  SimOutbox<DirectReport> reports_{sim_, [this](DirectReport& report) {
                                     sim_.Note("A", DirectReportText(report));
                                     std::visit(
                                         [&](const auto& r) {
                                           using R = std::decay_t<decltype(r)>;
                                           if constexpr (std::is_same_v<R, direct_report::Progress>) {
                                             host_.live.ReportDirectProgress(r.call_id, r.phase);
                                           } else if constexpr (std::is_same_v<R, direct_report::Connected>) {
                                             host_.live.NoteMediaConnected(r.call_id);
                                           } else if constexpr (std::is_same_v<R, direct_report::ConnectFailed>) {
                                             host_.live.NoteMediaFailed(r.call_id);
                                           } else if constexpr (std::is_same_v<R, direct_report::Dropped>) {
                                             host_.live.NoteMediaDropped(r.call_id);
                                           } else if constexpr (std::is_same_v<R, direct_report::MediaAttempted>) {
                                             host_.live.NoteMediaAttempted(r.call_id);
                                           }
                                         },
                                         report);
                                   }};
  std::unique_ptr<CallDirectPath> bridge_;
};

TEST_F(PairOnTheSimulatorTest, APairConnectsDirectAndFramesFlowBothWays) {
  PlaceAndStart();
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return DirectLive(); }, 5'000)) << sim_.Trace().Text();
  EXPECT_EQ(a_.ActiveLinkKind(), CallMediaLinkKind::Direct);
  EXPECT_GE(sim_.Trace().Count("A", "report connected"), 1u);
  EXPECT_EQ(sim_.Trace().Count("B", "connected"), 1u);
  EXPECT_EQ(sim_.Trace().Count("A", "dialed B"), 1u) << "an open pair: the dial reached it";

  const size_t a_got_before = sim_.Trace().Count("A", "frame-in from=B");
  a_send_.Start();
  b_send_.Start();
  sim_.Advance(1'000);
  EXPECT_EQ(b_got_.From("A"), 25u) << "26 sent (0..1000 ms), the last still on its way";
  EXPECT_EQ(sim_.Trace().Count("A", "frame-in from=B") - a_got_before, 25u);
  EXPECT_EQ(sim_.Trace().Count("A", "report dropped"), 0u);
}

TEST_F(PairOnTheSimulatorTest, ALinkThatGoesAndComesBackIsReconnectedOnManualTime) {
  PlaceAndStart();
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return DirectLive(); }, 5'000)) << sim_.Trace().Text();
  a_send_.Start();
  sim_.Advance(400);
  const size_t before = b_got_.From("A");
  ASSERT_GT(before, 0u);

  const size_t connected = sim_.Trace().Count("A", "report connected");
  net_.SetLinkUp("A", "B", false);
  sim_.Advance(1'500);
  EXPECT_EQ(sim_.Trace().Count("A", "path lost"), 1u);
  EXPECT_EQ(sim_.Trace().Count("A", "report progress Reconnecting"), 1u)
      << sim_.Trace().TextWithout({"frame-in", "got"});
  EXPECT_EQ(b_got_.From("A"), before) << "nothing crosses a path that is down";

  net_.SetLinkUp("A", "B", true);
  ASSERT_TRUE(
      sim_.AdvanceUntil([&] { return DirectLive() && a_.ActiveLinkKind() == CallMediaLinkKind::Direct; }, 25'000))
      << sim_.Trace().TextWithout({"frame-in", "got"});
  EXPECT_EQ(sim_.Trace().Count("A", "migrated"), 1u) << "the offerer moved the call onto the link it reached again";
  EXPECT_EQ(sim_.Trace().Count("B", "path changed"), 1u);
  EXPECT_EQ(sim_.Trace().Count("A", "report connected"), connected + 1);
  sim_.Advance(100); // a frame A sent before its end was back is lost: count from here
  const size_t after = b_got_.From("A");
  sim_.Advance(400);
  EXPECT_EQ(b_got_.From("A"), after + 10) << "frames flow again";
  EXPECT_EQ(sim_.Trace().Count("A", "report dropped"), 0u);
}

// --- The group path ------------------------------------------------------------------------------------------------

/** The rows' writer as the hop path sees it (as call_hop_path_test's). */
class StoreSessionNotes final : public ICallSessionNotes {
public:
  explicit StoreSessionNotes(const ICallSessionStore& sessions) : sessions_(sessions) {}
  void NoteCallHop(const std::string& call_id, const std::string& hop_peer_id) override {
    auto session = sessions_.LoadSession(call_id);
    if (session && session->has_value()) {
      (*session)->sfu_hint = hop_peer_id.empty() ? std::nullopt : std::optional<std::string>(hop_peer_id);
      (void)sessions_.UpsertSession(**session);
    }
  }
  void NotePlannedHop(const std::string& call_id, const CallPlannedHop& hop) override {
    auto session = sessions_.LoadSession(call_id);
    if (session && session->has_value()) {
      (*session)->planned_hop = hop;
      (void)sessions_.UpsertSession(**session);
    }
  }
  void NoteParticipantLeft(const std::string& call_id, const std::string& identity) override {
    CallParticipant row;
    row.call_id = call_id;
    row.identity = identity;
    row.state = CallParticipantState::Left;
    (void)sessions_.UpsertParticipant(row);
  }

private:
  const ICallSessionStore& sessions_;
};

std::string HopReportText(const HopReport& report) {
  return std::visit(
      [](const auto& r) -> std::string {
        using R = std::decay_t<decltype(r)>;
        if constexpr (std::is_same_v<R, hop_report::Progress>) {
          return std::string("report progress ") + CallHopPlannerPhaseName(r.phase);
        } else if constexpr (std::is_same_v<R, hop_report::Changed>) {
          return "report changed";
        } else if constexpr (std::is_same_v<R, hop_report::MediaError>) {
          return "report media-error";
        } else if constexpr (std::is_same_v<R, hop_report::Activity>) {
          return "report activity";
        } else if constexpr (std::is_same_v<R, hop_report::MediaAttempted>) {
          return "report media-attempted";
        } else if constexpr (std::is_same_v<R, hop_report::InboxSyncWanted>) {
          return "report inbox-sync-wanted";
        } else if constexpr (std::is_same_v<R, hop_report::LeaveWanted>) {
          return "report leave-wanted";
        } else if constexpr (std::is_same_v<R, hop_report::ParticipantLost>) {
          return "report participant-lost " + r.identity;
        } else {
          return "report rejoin-wanted";
        }
      },
      report);
}

/**
 * Device C runs the call's group path (a guest, account:C) and attaches through the simulated relay's client; A and B
 * are scripted members already seated there, each publishing on its stream a frame sealed with the call's key every
 * 40 ms and opening what the relay forwards them. C's frames come from its own simulated sender through the hop
 * channel's send function (the one the engine is given): sealed with the call's ring, as the engine's would be.
 */
class HopOnTheSimulatorTest : public ::testing::Test {
protected:
  static constexpr char kCall[] = "call:sim-hop";
  static constexpr char kHop[] = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";

  struct Member {
    std::string identity;
    std::unique_ptr<SimRelayClient> client;
    std::unique_ptr<SimDial> dial;
    std::unique_ptr<SimReceiver> got;
    std::unique_ptr<SimSender> sender;
  };

  void SetUp() override {
    data_dir_ = std::filesystem::temp_directory_path() / ("pp_live_sim_" + util::GenerateUuid());
    std::filesystem::create_directories(data_dir_);
    contacts_ = std::make_unique<ContactsStore>(data_dir_.string());
    hops_ = std::make_unique<CallHopService>(sessions_, *contacts_);

    net_.AddEndpoint("relay", kHop, "1.2.3.4");
    relays_.Add(relay_);
    for (const std::string name : {"A", "B", "C"}) {
      net_.AddEndpoint(name, "12D3KooWSim" + name, "10.0.1." + std::to_string(name[0] - 'A' + 1));
      net_.Connect(name, "relay", SimLinkSpec{25, 0, 0});
    }
    ASSERT_TRUE(keys_.SetDek(ByteVector(kDataEncryptionKeySize, 0x5a)));
    ASSERT_TRUE(keys_.PutEpochKey(kCall, 1, CallKey()));
    SeedJoinedCall();
    media_.SetSkipDeviceOpenForTest(true);
    host_.call_media.BindMediaResources(&media_, nullptr);
    host_.call_media.BindDirectPathFactory(test::ForwardTo(direct_));

    // C: the device under test.
    c_client_ = std::make_unique<SimRelayClient>(net_, relays_, "C");
    CallHopMediaRelayDeps deps;
    deps.relay = c_client_.get();
    deps.dial = &c_dial_;
    deps.prefer_local_as_hop = false;
    hops_->SetMediaRelayDeps(std::move(deps));
    topo_ = std::make_unique<CallHopPath>(kCall, sessions_, notes_, *contacts_,
                                          std::make_shared<CallEngine>(kCall, media_), *hops_, sim_.Clock());
    topo_->SetOutbox(events_.Get());
    topo_->SetReports(reports_.Get());
    topo_->SetMediaKeyStore(&keys_);
    topo_->SetHostPorts(HostPorts());
    topo_->OnRelayDepsChanged();

    for (const std::string name : {"A", "B"}) {
      AddMember(name);
    }
  }

  void TearDown() override {
    for (auto& [name, member] : members_) {
      (void)name;
      member.sender->Stop();
    }
    if (c_send_) {
      c_send_->Stop();
    }
    topo_->SetHopArmingPorts({});
    media_.Stop(); // the engine's send function holds the hop channel
    sim_.RunUntilIdle();
    topo_->UnwatchRelay();
    topo_.reset();
    hops_.reset();
    c_client_.reset();
    members_.clear();
    relays_.Remove(relay_);
    contacts_.reset();
    std::filesystem::remove_all(data_dir_);
  }

  void SeedJoinedCall() {
    CallSession session;
    session.call_id = kCall;
    session.origin_thread_id = "thread-1";
    session.media_mode = CallMediaMode::Voice;
    session.state = CallSessionState::Active;
    session.created_at = 1000;
    session.media_epoch = 1;
    session.media_key_id = "mk:1";
    ASSERT_TRUE(sessions_.UpsertSession(session));
    int64_t joined_at = 1000;
    for (const std::string identity : {"account:A", "account:B", "account:C"}) {
      CallParticipant participant;
      participant.call_id = kCall;
      participant.identity = identity;
      participant.state = CallParticipantState::Joined;
      participant.joined_at = joined_at++;
      ASSERT_TRUE(sessions_.UpsertParticipant(participant));
    }
  }

  CallHopPath::HostPorts HostPorts() {
    CallHopPath::HostPorts ports;
    ports.call_media = [this](const std::string& call_id) {
      if (!host_.live.Find(call_id)) {
        host_.live.AdmitPlaced(call_id, {});
      }
      return host_.call_media.Media(call_id);
    };
    ports.local_account_identity = []() -> Roe<std::string> { return std::string("account:C"); };
    ports.fan_out_joined = [this](const std::string&, CallControlType, const std::string&, const std::string&,
                                  const std::string&) -> Roe<void> {
      sim_.Note("C", "fan-out");
      return {};
    };
    ports.send_direct = [](const std::string&, CallControlType, const std::string&, const std::string&) -> Roe<void> {
      return {};
    };
    return ports;
  }

  /** A scripted member `name` (account:<name>): seated on the relay, subscribed to the others, sealing its frames. */
  void AddMember(const std::string& name) {
    Member& member = members_[name];
    member.identity = "account:" + name;
    member.client = std::make_unique<SimRelayClient>(net_, relays_, name);
    member.dial = std::make_unique<SimDial>(net_, name);
    member.got = std::make_unique<SimReceiver>(sim_, name);
    SimReceiver* got = member.got.get();
    member.client->SetFrameTap([got](const mesh::MediaDataFrame& frame) {
      auto opened = mesh::OpenMediaFrame(CallKey(), CallMediaSfuContext(kCall), 1, frame);
      if (opened) {
        got->Deliver(*opened);
      } else {
        got->NoteUnopened();
      }
    });
    const uint32_t stream = PublisherStreamIdForIdentity(member.identity);
    SimRelayClient* client = member.client.get();
    member.sender = std::make_unique<SimSender>(sim_, name, [client, stream](const SimPacket& p) {
      mesh::MediaDataFrame frame;
      frame.stream_id = stream;
      frame.channel_id = p.channel;
      frame.seq = p.seq;
      frame.instance = p.instance;
      frame.capture_ts = p.capture_ts;
      if (mesh::SealMediaFrame(CallKey(), CallMediaSfuContext(kCall), 1, frame, p.payload)) {
        (void)client->SendFrame(frame);
      }
    });

    mesh::MediaRelayAttachPorts ports;
    ports.relay = client;
    ports.dial = member.dial.get();
    mesh::MediaRelayAttachRequest request;
    request.hop_peer_id = kHop;
    request.hop_multiaddr = std::string("/ip4/1.2.3.4/udp/443/p2p/") + kHop;
    request.session_id = kCall;
    request.auth = kCall;
    request.quote.session_id = kCall;
    std::optional<bool> attached;
    mesh::AttachToMediaRelayAsync(
        ports, request, {}, [&](mesh::MediaRelayRoe<mesh::MediaRelayAttached> r) { attached = static_cast<bool>(r); });
    ASSERT_TRUE(sim_.AdvanceUntil([&] { return attached.has_value(); }, 10'000));
    ASSERT_TRUE(*attached);
    client->StartClientFrameReader();
    for (const std::string other : {"account:A", "account:B", "account:C"}) {
      if (other != member.identity) {
        ASSERT_TRUE(client->Subscribe(PublisherStreamIdForIdentity(other), mesh::kMediaChannelAudio));
      }
    }
  }

  /** C attaches to the hop the call is on, as an inbound call_sfu_attach would have it. */
  Roe<void> AttachC() {
    CallSfuAttachDetail attach;
    attach.call_id = kCall;
    attach.hop_peer_id = kHop;
    attach.hop_multiaddr = std::string("/ip4/1.2.3.4/udp/443/p2p/") + kHop;
    std::optional<Roe<void>> done;
    OnCallsOwner([&] { topo_->AttachLocalToSfuAsync(kCall, attach, [&](Roe<void> r) { done = std::move(r); }); });
    if (!sim_.AdvanceUntil([&] { return done.has_value(); }, 20'000)) {
      return Error("the attach did not finish");
    }
    return *done;
  }

  /** C's engine port: its frames through the hop channel's send function (sealed with the call's ring). */
  void StartC() {
    MediaEngine::PacketSendFn send = topo_->MediaChannelForTest()->MakeSendFn();
    c_send_ = std::make_unique<SimSender>(sim_, "C", [send](const SimPacket& p) { send(ToMediaPacket(p)); });
    c_send_->Start();
  }

  LiveSim sim_{31, util::MonotonicNowMs()};
  SimAppRuntime app_{sim_};
  SimNet net_{sim_};
  SimRelays relays_;
  SimRelay relay_{net_, SimRelaySpec{"relay"}};
  SimDial c_dial_{net_, "C"};
  std::map<std::string, Member> members_;
  std::unique_ptr<SimSender> c_send_;

  std::filesystem::path data_dir_;
  InMemoryCallSessionStore sessions_;
  StoreSessionNotes notes_{sessions_};
  InMemoryCallMediaKeyStore keys_;
  std::unique_ptr<ContactsStore> contacts_;
  MediaEngine media_;
  struct Host {
    LiveCalls live;
    LiveCallMedia call_media{live};
  } host_;
  test::NullDirectDriver direct_;
  std::unique_ptr<CallHopService> hops_;
  std::unique_ptr<SimRelayClient> c_client_;
  SimOutbox<HopPathEvent> events_{sim_, [this](HopPathEvent& event) {
                                    if (topo_) {
                                      topo_->Handle(event);
                                    }
                                  }};
  SimOutbox<HopReport> reports_{sim_, [this](HopReport& report) {
                                  sim_.Note("C", HopReportText(report));
                                  if (const auto* progress = std::get_if<hop_report::Progress>(&report)) {
                                    host_.live.ReportHopProgress(progress->call_id, progress->phase);
                                  }
                                }};
  std::unique_ptr<CallHopPath> topo_;
};

TEST_F(HopOnTheSimulatorTest, AGuestAttachesThroughTheRelayAndEveryoneGetsEveryonesFrames) {
  ASSERT_TRUE(AttachC());
  ASSERT_TRUE(topo_->IsSfuAttached());
  EXPECT_EQ(relay_.SeatsOf(kCall), (std::vector<std::string>{"12D3KooWSimA", "12D3KooWSimB", "12D3KooWSimC"}));
  EXPECT_EQ(sim_.Trace().Count("C", "report media-attempted"), 1u);
  sim_.Advance(100); // C's subscriptions reach the relay

  StartC();
  for (auto& [name, member] : members_) {
    (void)name;
    member.sender->Start();
  }
  sim_.Advance(1'000);
  for (const std::string name : {"A", "B"}) {
    const SimReceiver& got = *members_[name].got;
    EXPECT_EQ(got.From("C"), 24u) << name << ": C's frames opened under the call's key (sent by 950 ms: 50 ms away)";
    EXPECT_EQ(got.From(name == std::string("A") ? "B" : "A"), 24u);
    EXPECT_EQ(got.Unopened(), 0u);
  }
  const auto channel = topo_->MediaChannelForTest();
  EXPECT_EQ(sim_.Trace().Count("C", "frame-in"), 48u) << "A's and B's, as the relay forwarded them";
  EXPECT_EQ(channel->UnopenedFrames(), 0u);
  EXPECT_GT(channel->LastFreshFrameMs(PublisherStreamIdForIdentity("account:A")), 0);
  EXPECT_GT(channel->LastFreshFrameMs(PublisherStreamIdForIdentity("account:B")), 0);
}

TEST_F(HopOnTheSimulatorTest, ADroppedRelaySessionIsReattachedOnManualTime) {
  ASSERT_TRUE(AttachC());
  sim_.Advance(100);
  StartC();
  members_["A"].sender->Start();
  sim_.Advance(400);
  const int attaches = c_client_->AttachCalls();

  relay_.DropSession("12D3KooWSimC");
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return c_client_->AttachCalls() > attaches && c_client_->IsAttached(); }, 10'000))
      << sim_.Trace().TextWithout({"frame-in", "got"});
  EXPECT_EQ(sim_.Trace().Count("C", "session lost"), 1u);
  EXPECT_EQ(c_client_->ReaderStarts(), 2);
  sim_.Advance(200);
  const size_t a_had = members_["A"].got->From("C");
  sim_.Advance(400);
  EXPECT_EQ(members_["A"].got->From("C"), a_had + 10) << "C's frames reach A again";
  EXPECT_EQ(members_["A"].got->Unopened(), 0u);
}

} // namespace
} // namespace pbr

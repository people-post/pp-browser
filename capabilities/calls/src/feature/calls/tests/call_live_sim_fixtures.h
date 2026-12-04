#pragma once

// live-sessions S2: the fixtures that run today's call paths on the deterministic simulator (pp_live_testing) — the
// 1:1 path (CallDirectPath) over the simulated pair transport, dial registry and circuit reach; the group path
// (CallHopPath) over the simulated relay and its client — each on the simulation's manual clock, owner and lane, its
// reports and the frames each participant got in the simulation's trace. Shared by call_live_sim_test (the simulator
// under the paths) and call_live_traces_*_test (the golden traces of today's behaviour).
//
// What stays real: the media engine (its devices skipped). It paces its own silence on its threads; those sends are
// not the simulation's (the pair fakes count and drop them; on the hop they go nowhere, see StartC), so the frames here
// come from each participant's simulated 40 ms sender: the device's own through the path's send function (the hop
// channel's) or its transport.
#include "lib/calls/testing/InMemoryCallStores.h"
#include "feature/calls/CallDirectPath.h"
#include "feature/calls/CallHopPath.h"
#include "feature/calls/CallHopRelayDeps.h"
#include "feature/calls/CallLivePolicy.h"
#include "feature/calls/LiveCallMedia.h"
#include "feature/calls/tests/call_direct_driver_fake.h"
#include "feature/calls/tests/calls_on_owner.h"
#include "lib/calls/CallMediaFrameContext.h"
#include "feature/live/testing/LiveSim.h"
#include "feature/live/testing/SimEngine.h"
#include "feature/live/testing/SimNet.h"
#include "feature/live/testing/SimPair.h"
#include "feature/live/testing/SimRelay.h"
#include "common/live/MediaRelayStream.h"
#include "common/runtime/OwnerOutbox.h"
#include "lib/calls/CallLifecycleTypes.h"
#include "lib/calls/CallSessionQueries.h"
#include "lib/calls/ICallMediaKeyStore.h"
#include "lib/calls/ICallSessionStore.h"
#include "lib/live/LivePairPlanner.h"
#include "lib/live/LiveRelayPlanner.h"
#include "lib/media/MediaEngine.h"
#include "lib/media/MediaEngineAdapter.h"
#include "core/people/ContactsStore.h"
#include "mesh/l4/shared/MediaFrame.h"
#include "mesh/media_plane/MediaRelayAttach.h"
#include "core/crypto/CryptoConstants.h"
#include "common/Utilities.h"
#include "feature/live/testing/SimGolden.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr::live_sim {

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

inline ByteVector CallKey() {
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
inline MediaEngine::MediaPacket ToMediaPacket(const SimPacket& packet) {
  MediaEngine::MediaPacket out;
  out.channel_id = packet.channel;
  out.seq = packet.seq;
  out.instance = packet.instance;
  out.capture_ts = packet.capture_ts;
  out.payload = packet.payload;
  return out;
}

// --- Golden traces ---------------------------------------------------------------------------------------------------

/** The per-frame lines a golden trace leaves out: `FrameTally` counts them instead. */
inline const std::vector<std::string>& PerFrameLines() {
  static const std::vector<std::string> kLines{"frame-in", "got ", "unopened"};
  return kLines;
}

/**
 * Frames delivered per participant, at the level a golden trace compares (DESIGN § The fake-network simulator): at
 * each `Note`, for each participant named, the frames that reached its transport or relay client since the last note,
 * by sender (`frames A:25 B:24`), and the frames its engine port could not open (`unopened:3`). A frame lost or
 * reordered inside a window leaves the trace alone unless the count changes; the count is what the call heard.
 */
class FrameTally {
public:
  explicit FrameTally(LiveSim& sim) : sim_(sim) {}
  /** A relay frame on `stream` is `name`'s (the publisher's stream id). */
  void NameStream(uint32_t stream, std::string name) { streams_[std::to_string(stream)] = std::move(name); }

  void Note(const std::vector<std::string>& participants) {
    const auto& lines = sim_.Trace().Lines();
    std::map<std::string, std::map<std::string, size_t>> frames;
    std::map<std::string, size_t> unopened;
    for (size_t i = from_; i < lines.size(); ++i) {
      const auto& line = lines[i];
      if (line.what.rfind("frame-in from=", 0) == 0) {
        const std::string rest = line.what.substr(14);
        ++frames[line.who][rest.substr(0, rest.find(' '))];
      } else if (line.what.rfind("frame-in stream=", 0) == 0) {
        const std::string rest = line.what.substr(16);
        const std::string stream = rest.substr(0, rest.find(' '));
        auto named = streams_.find(stream);
        ++frames[line.who][named == streams_.end() ? "stream" + stream : named->second];
      } else if (line.what == "unopened") {
        ++unopened[line.who];
      }
    }
    for (const std::string& who : participants) {
      std::string what = "frames";
      for (const auto& [sender, n] : frames[who]) {
        what += " " + sender + ":" + std::to_string(n);
      }
      if (frames[who].empty()) {
        what += " none";
      }
      if (unopened[who] > 0) {
        what += " unopened:" + std::to_string(unopened[who]);
      }
      sim_.Note(who, what);
    }
    from_ = sim_.Trace().Lines().size();
  }

private:
  LiveSim& sim_;
  std::map<std::string, std::string> streams_;
  size_t from_ = 0;
};

/** A participant's sender state (V060) as a person line says it: what is set, comma-separated; `-` for none. */
inline std::string SenderStateText(const CallParticipantMedia& media) {
  std::string text;
  const auto add = [&text](bool on, const char* what) {
    if (on) {
      text += (text.empty() ? "" : ",") + std::string(what);
    }
  };
  add(media.audio_muted, "muted");
  add(media.video_enabled, "camera");
  add(media.on_hold, "hold");
  add(media.video_paused, "paused");
  return text.empty() ? "-" : text;
}

/** A sender state (live's, as calls' roster gave it) as the person lines say it. */
inline std::string SenderStateText(const LiveSenderState& sender) {
  CallParticipantMedia media;
  media.audio_muted = sender.muted;
  media.video_enabled = sender.camera;
  media.on_hold = sender.on_hold;
  media.video_paused = sender.camera_paused;
  return SenderStateText(media);
}

/**
 * live-sessions S5c's per-participant pin: each remote participant of `call_id` as the call screen's sources give them,
 * one line each into `who`'s trace — `person <id> stream=<n> sender=<muted,camera,hold,paused | -> <heard | quiet>`.
 * Pinned (step 1) from the screen's sources before S5c: the joined rows (who, and their sender state, V060), the stream
 * id the screen hashed from the identity, and the quiet list its snapshot carried (V067). Since step 4 the screen reads
 * the call's live session's view (`view`): the rows still say who is in the call, and each person's stream, sender
 * state and quiet are the view's — `stream=none` when the session does not hold them, and a `people:` line when it
 * holds anyone else. The lines stayed equal.
 */
inline void NotePeople(LiveSim& sim, const std::string& who, const ICallSessionReader& sessions,
                       const std::string& call_id, const std::string& local, const LiveSessionView& view) {
  auto rows = call_queries::JoinedParticipants(sessions, call_id);
  if (!rows) {
    sim.Note(who, "people unreadable");
    return;
  }
  size_t others = 0;
  for (const CallParticipant& row : *rows) {
    if (row.identity == local) {
      continue;
    }
    ++others;
    const LiveParticipantView* person = view.Find(row.identity);
    if (!person) {
      sim.Note(who, "person " + row.identity + " stream=none");
      continue;
    }
    sim.Note(who, "person " + row.identity + " stream=" + std::to_string(person->stream_id) +
                      " sender=" + SenderStateText(person->sender) + (person->quiet ? " quiet" : " heard"));
  }
  if (view.participants.size() != others) {
    sim.Note(who, "people: the session holds " + std::to_string(view.participants.size()));
  }
}

/**
 * What calls' workflow does on each roster change (LS007): `session` admits each other joined participant of `call_id`
 * by the rows (`local` aside) with their sender state (V060), and removes anyone it holds who is not among them.
 */
inline void TellSessionWhoIsIn(LiveSession& session, const ICallSessionReader& sessions, const std::string& call_id,
                               const std::string& local) {
  auto rows = call_queries::JoinedParticipants(sessions, call_id);
  if (!rows) {
    return;
  }
  session.SetSelf(local);
  std::vector<std::string> others;
  for (const CallParticipant& row : *rows) {
    if (row.identity != local) {
      others.push_back(row.identity);
    }
  }
  for (const LiveParticipant* participant : session.Participants().InSession()) {
    if (std::find(others.begin(), others.end(), participant->Id()) == others.end()) {
      session.Remove(participant->Id());
    }
  }
  for (const CallParticipant& row : *rows) {
    if (row.identity != local) {
      session.Admit(row.identity);
      session.SetSenderState(row.identity,
                             LiveSenderState{row.media.audio_muted, row.media.video_enabled, row.media.on_hold,
                                             row.media.video_paused}); // V060: what their roster row says
    }
  }
}

/** `trace` (`SimTrace::GoldenText`) against `live_traces/<name>.trace` beside these tests (PP_UPDATE_LIVE_TRACES=1). */
inline ::testing::AssertionResult MatchesGoldenTrace(const std::string& name, const std::string& trace) {
  const auto check = live_testing::CheckGoldenTrace(std::string(PP_LIVE_TRACES_DIR) + "/" + name + ".trace", trace);
  if (check.ok) {
    return ::testing::AssertionSuccess();
  }
  return ::testing::AssertionFailure() << check.message;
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

inline std::string DirectReportText(const DirectReport& report) {
  return std::visit(
      [](const auto& r) -> std::string {
        using R = std::decay_t<decltype(r)>;
        if constexpr (std::is_same_v<R, direct_report::Progress>) {
          return std::string("report progress ") + LivePairPlannerPhaseName(r.phase);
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
    host_.call_media.BindMediaResources(&media_port_, nullptr);
    SeedActiveCall();
    live_sim::TellSessionWhoIsIn(live_session_, sessions_, kCall, "account:local"); // as calls' workflow would

    b_.SetInboundHandler(AnswerInline([this](LivePairConnectParams& params, LivePairCallbacks& cbs) {
      params.media_key = CallKey();
      cbs.on_media = [this](uint8_t, const LiveFrameInfo&, const std::vector<uint8_t>& payload) {
        b_got_.Deliver(payload);
      };
      cbs.on_connected = [this] { sim_.Note("B", "connected"); };
      cbs.on_path_lost = [this] { sim_.Note("B", "path lost"); };
      cbs.on_path_changed = [this](LiveLinkKind) { sim_.Note("B", "path changed"); };
    }));

    bridge_ = std::make_unique<CallDirectPath>(kCall, host_, sessions_, keys_, live_session_, a_,
                                               mesh::PeerReachPorts{&dial_, &circuit_, sim_.Lane(), {}, sim_.NowFn()},
                                               sim_.Clock(), sim_.Clock());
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
    OnCallsOwner([&] { bridge_.reset(); }); // its connect coordinator aborts on the calls owner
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
  MediaEngineAdapter media_port_{media_};
  PairHost host_;
  /** A's call's live session (CallMedia's in the product): the engine handle and the pair path; outlives the path. */
  LiveSession live_session_{kCall, media_port_, CallLivePolicy::Unbound()};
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
    if (on_participant_written) {
      on_participant_written(call_id);
    }
  }
  /** A participant row was written (the test, playing calls' workflow, tells the call's session who is in). */
  std::function<void(const std::string& call_id)> on_participant_written;

private:
  const ICallSessionStore& sessions_;
};

inline std::string HopReportText(const HopReport& report) {
  return std::visit(
      [](const auto& r) -> std::string {
        using R = std::decay_t<decltype(r)>;
        if constexpr (std::is_same_v<R, hop_report::Progress>) {
          return std::string("report progress ") + LiveRelayPlannerPhaseName(r.phase);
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
    /** The call's keys it holds, by epoch (a rotation adds one); it seals with `seal_epoch`'s. */
    std::map<uint32_t, ByteVector> keys{{1, CallKey()}};
    uint32_t seal_epoch = 1;
    /** Frames it opened, by sender and the epoch whose key opened them. */
    std::map<std::string, std::map<uint32_t, size_t>> opened;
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
    TellSessionWhoIsIn();
    notes_.on_participant_written = [this](const std::string&) { TellSessionWhoIsIn(); };
    media_.SetSkipDeviceOpenForTest(true);
    host_.call_media.BindMediaResources(&media_port_, nullptr);
    host_.call_media.BindDirectPathFactory(test::ForwardTo(direct_));

    // C: the device under test.
    c_client_ = std::make_unique<SimRelayClient>(net_, relays_, "C");
    CallHopMediaRelayDeps deps;
    deps.relay = c_client_.get();
    deps.dial = &c_dial_;
    deps.prefer_local_as_hop = false;
    hops_->SetMediaRelayDeps(std::move(deps));
    live_policy_.SetRanking(&hops_->Ranking());
    topo_ = std::make_unique<CallHopPath>(kCall, sessions_, notes_, *contacts_, live_session_, *hops_, sim_.Clock());
    topo_->SetOutbox(events_.Get());
    topo_->SetReports(reports_.Get());
    live_session_.SetOutbox(live_events_.Get()); // CallMedia's in the product: the session's events to C's path
    topo_->SetMediaKeyStore(&keys_);
    topo_->SetHostPorts(HostPorts());
    topo_->OnRelayDepsChanged();

    if (seat_members_at_setup_) {
      for (const std::string name : {"A", "B"}) {
        AddMember(name);
      }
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
      // A's sender state as its roster fan-out left it (V060): S5c's per-participant lines carry it.
      participant.media.audio_muted = identity == "account:A";
      participant.media.on_hold = identity == "account:A";
      ASSERT_TRUE(sessions_.UpsertParticipant(participant));
    }
  }

  /** C's call's session hears who is in from the rows, as calls' workflow would tell it after each write. */
  void TellSessionWhoIsIn() { live_sim::TellSessionWhoIsIn(live_session_, sessions_, kCall, "account:C"); }

  CallHopPath::HostPorts HostPorts() {
    CallHopPath::HostPorts ports;
    ports.call_media = [this](const std::string& call_id) {
      if (!host_.live.Find(call_id)) {
        host_.live.AdmitPlaced(call_id, {});
      }
      return host_.call_media.Media(call_id);
    };
    ports.local_account_identity = []() -> Roe<std::string> { return std::string("account:C"); };
    ports.fan_out_joined = [this](const std::string&, CallControlType type, const std::string& detail_json,
                                  const std::string&, const std::string&) -> Roe<void> {
      sim_.Note("C", "fan-out " + CallControlTypeToWire(type) + HopNamed(detail_json));
      if (on_fan_out_) {
        on_fan_out_(type, detail_json);
      }
      return {};
    };
    ports.send_direct = [this](const std::string& peer_identity, CallControlType type, const std::string& detail_json,
                               const std::string&) -> Roe<void> {
      sim_.Note("C", "send " + peer_identity + " " + CallControlTypeToWire(type) + HopNamed(detail_json));
      if (on_send_direct_) {
        on_send_direct_(peer_identity, type, detail_json);
      }
      return {};
    };
    return ports;
  }

  /** A scripted member `name` (account:<name>): seated on the relay, subscribed to the others, sealing its frames. */
  void AddMember(const std::string& name) {
    MakeMember(name);
    std::optional<bool> seated;
    SeatMember(name, kHop, [&](bool ok) { seated = ok; });
    ASSERT_TRUE(sim_.AdvanceUntil([&] { return seated.has_value(); }, 10'000));
    ASSERT_TRUE(*seated);
  }

  /** The multiaddr a hop is dialed at (its endpoint's address in the simulation). */
  std::string HopMultiaddr(const std::string& hop_peer_id) {
    return "/ip4/" + net_.AddressOf(net_.EndpointOf(hop_peer_id)) + "/udp/443/p2p/" + hop_peer_id;
  }

  /** Member `name`'s device: its relay client and dial registry, its key ring and sender; not seated anywhere yet. */
  void MakeMember(const std::string& name) {
    Member& member = members_[name];
    member.identity = "account:" + name;
    member.client = std::make_unique<SimRelayClient>(net_, relays_, name);
    member.dial = std::make_unique<SimDial>(net_, name);
    member.got = std::make_unique<SimReceiver>(sim_, name);
    SimReceiver* got = member.got.get();
    Member* self = &member; // members_ is a map: its elements stay put
    member.client->SetFrameTap([got, self](const mesh::MediaDataFrame& frame) {
      for (auto it = self->keys.rbegin(); it != self->keys.rend(); ++it) { // the newest key first
        if (auto opened = mesh::OpenMediaFrame(it->second, CallMediaSfuContext(kCall), it->first, frame)) {
          std::string sender;
          uint32_t seq = 0;
          if (SimSender::ParsePayload(*opened, sender, seq)) {
            ++self->opened[sender][it->first];
          }
          got->Deliver(*opened);
          return;
        }
      }
      got->NoteUnopened();
    });
    const uint32_t stream = PublisherStreamIdForIdentity(member.identity);
    SimRelayClient* client = member.client.get();
    member.sender = std::make_unique<SimSender>(sim_, name, [client, stream, self](const SimPacket& p) {
      mesh::MediaDataFrame frame;
      frame.stream_id = stream;
      frame.channel_id = p.channel;
      frame.seq = p.seq;
      frame.instance = p.instance;
      frame.capture_ts = p.capture_ts;
      if (mesh::SealMediaFrame(self->keys[self->seal_epoch], CallMediaSfuContext(kCall), self->seal_epoch, frame,
                               p.payload)) {
        (void)client->SendFrame(frame);
      }
    });
  }

  /**
   * Member `name` attaches to the hop `hop_peer_id` (its relay client's one session: an earlier one is replaced), then
   * reads frames and subscribes to the others' streams. `done` hears whether it is seated (on the simulation's owner).
   */
  void SeatMember(const std::string& name, const std::string& hop_peer_id, std::function<void(bool)> done = {}) {
    Member& member = members_[name];
    mesh::MediaRelayAttachPorts ports;
    ports.relay = member.client.get();
    ports.dial = member.dial.get();
    mesh::MediaRelayAttachRequest request;
    request.hop_peer_id = hop_peer_id;
    request.hop_multiaddr = HopMultiaddr(hop_peer_id);
    request.session_id = kCall;
    request.auth = kCall;
    request.quote.session_id = kCall;
    Member* self = &member;
    mesh::AttachToMediaRelayAsync(
        ports, request, {}, [this, self, done = std::move(done)](mesh::MediaRelayRoe<mesh::MediaRelayAttached> r) {
          bool ok = static_cast<bool>(r);
          if (ok) {
            self->client->StartClientFrameReader();
            for (const std::string other : {"account:A", "account:B", "account:C"}) {
              if (other != self->identity) {
                ok = static_cast<bool>(
                         self->client->Subscribe(PublisherStreamIdForIdentity(other), mesh::kMediaChannelAudio)) &&
                     ok;
              }
            }
          } else {
            sim_.Note(self->client->Name(), "attach failed");
          }
          if (done) {
            done(ok);
          }
        });
  }

  /** ` hop=<relay>` when a signal's detail names a relay of the simulation (by its PeerId); empty otherwise. */
  std::string HopNamed(const std::string& detail_json) const {
    std::string named;
    for (const auto& [peer_id, endpoint] : hop_names_) {
      if (detail_json.find(peer_id) != std::string::npos) {
        named += " hop=" + endpoint;
      }
    }
    return named;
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

  /**
   * C's engine port: its frames through the hop channel's send function (sealed with the call's ring). The engine's
   * own sends (its silence keeper, on a real thread) go nowhere from here: C's frames, and the drops the channel counts
   * for them, are the simulated sender's alone.
   */
  void StartC() {
    if (media_.HealthSnapshot().active && media_.ActiveSessionId() == kCall) {
      (void)media_.StartDuplex(kCall, [](const MediaEngine::MediaPacket& /*pkt*/) {}); // the same session: send swapped
    }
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
  /** False: the members are made but seated by the test (an owner's scenario seats them on its fan-out). */
  bool seat_members_at_setup_ = true;
  /** Relay PeerIds the trace names by endpoint. */
  std::map<std::string, std::string> hop_names_{{kHop, "relay"}};
  /** What C's path fans out to the joined, and sends to one of them (the scripted members may act on it). */
  std::function<void(CallControlType, const std::string& detail_json)> on_fan_out_;
  std::function<void(const std::string& peer_identity, CallControlType, const std::string& detail_json)>
      on_send_direct_;
  std::unique_ptr<SimSender> c_send_;

  std::filesystem::path data_dir_;
  InMemoryCallSessionStore sessions_;
  StoreSessionNotes notes_{sessions_};
  InMemoryCallMediaKeyStore keys_;
  std::unique_ptr<ContactsStore> contacts_;
  MediaEngine media_;
  MediaEngineAdapter media_port_{media_};
  /** Calls' answers to live's policy port, as the device holds them (its ranking set once the hop service is built). */
  CallLivePolicy live_policy_;
  /** C's call's live session: the topology's engine handle, key ring and participant clocks; outlives it. */
  LiveSession live_session_{kCall, media_port_, live_policy_};
  struct Host {
    LiveCalls live;
    LiveCallMedia call_media{live};
  } host_;
  test::NullDirectDriver direct_;
  std::unique_ptr<CallHopService> hops_;
  std::unique_ptr<SimRelayClient> c_client_;
  /** C's session's events (what its relay path finds), to C's path as CallMedia routes them. */
  SimOutbox<LiveEvent> live_events_{sim_, [this](LiveEvent& event) {
                                      if (topo_) {
                                        topo_->HandleLiveEvent(event);
                                      }
                                    }};
  SimOutbox<HopPathEvent> events_{sim_, [this](HopPathEvent& event) {
                                    if (topo_) {
                                      topo_->Handle(event);
                                    }
                                  }};
  /** Who C's path took as quiet (V067), as its last `changed` report left it. */
  std::vector<std::string> quiet_noted_;
  SimOutbox<HopReport> reports_{sim_, [this](HopReport& report) {
                                  sim_.Note("C", HopReportText(report));
                                  if (const auto* progress = std::get_if<hop_report::Progress>(&report)) {
                                    host_.live.ReportHopProgress(progress->call_id, progress->phase);
                                  }
                                  if (std::holds_alternative<hop_report::Changed>(report) && topo_ &&
                                      live_session_.Liveness().Quiet() != quiet_noted_) {
                                    quiet_noted_ = live_session_.Liveness().Quiet();
                                    std::string quiet;
                                    for (const std::string& identity : quiet_noted_) {
                                      quiet += " " + identity;
                                    }
                                    sim_.Note("C", "quiet" + (quiet.empty() ? std::string(" none") : quiet));
                                  }
                                }};
  std::unique_ptr<CallHopPath> topo_;
};

} // namespace pbr::live_sim

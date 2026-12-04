// live-sessions S5c's screen pin: what the call screen shows of each person (`CallScreen::Member`), on the real call
// stack over fixed rows — a 1:1 call, a group's call, a guest in it, and someone quiet. The rows come in as the wire
// brings them (an invite, then the inviter's `call_roster` with each person's sender state, V060); the quiet list is
// played into the snapshot as the group path would report it (V067). S5c's steps move where the screen reads people
// from (the session's participants, LS007); every expectation here stays as it is.
//
// Media runs with its devices skipped (SetSkipDeviceOpenForTest): no microphone or camera is opened.
#include "feature/presenters/CallPresenter.h"

#include "domain/transport/ILiveTransport.h"
#include "feature/calls/CallStack.h"
#include "feature/calls/CallUiBackend.h"
#include "lib/calls/CallControlCodec.h"
#include "lib/calls/CallTypes.h"
#include "lib/calls/testing/InMemoryCallStores.h"
#include "lib/conversation/testing/FakeLiveSessionConversation.h"
#include "lib/conversation/testing/InMemoryConversationStore.h"
#include "core/people/ContactsStore.h"
#include "core/people/IdentityStore.h"
#include "core/crypto/CryptoConstants.h"
#include "core/crypto/CryptoUtil.h"
#include "core/types/MeshConfig.h"
#include "common/live/MediaRelayStream.h"
#include "common/live/MediaSessionsOwner.h"
#include "common/runtime/AppRuntime.h"
#include "common/thread/ThreadRecordTypes.h"
#include "common/Utilities.h"

#include <gtest/gtest.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {
namespace {

ByteVector TestDek() {
  ByteVector dek(kDataEncryptionKeySize);
  for (size_t i = 0; i < dek.size(); ++i) {
    dek[i] = static_cast<uint8_t>(0xd0 + i);
  }
  return dek;
}

ByteVector TestMediaKey() {
  ByteVector key(32);
  for (size_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<uint8_t>(0x30 + i);
  }
  return key;
}

class FakeDialRegistry final : public mesh::IDialRegistry {
public:
  Roe<void> RegisterEndpoint(const std::string& peer_key, const std::string& multiaddr) override {
    endpoints[peer_key] = multiaddr;
    return {};
  }
  bool IsDialable(const std::string& peer_key) const override {
    return endpoints.count(peer_key) > 0 || connected.count(peer_key) > 0;
  }
  bool IsConnected(const std::string& peer_key) const override { return connected.count(peer_key) > 0; }
  std::optional<std::string> PreferredMultiaddr(const std::string& peer_key) const override {
    const auto it = endpoints.find(peer_key);
    return it != endpoints.end() ? std::optional<std::string>(it->second) : std::nullopt;
  }
  void ClearDialBackoff(const std::string& /*peer_key*/) override {}
  void AbortInflightDial(const std::string& /*peer_key*/) override {}
  void ClearPeerCircuitHop(const std::string& /*peer_key*/) override {}

  std::unordered_map<std::string, std::string> endpoints;
  std::unordered_map<std::string, bool> connected;
};

/** The 1:1 media link: connects at once. */
class FakeCallMediaTransport final : public ILiveTransport {
public:
  void Start() override {}
  void Stop() override {}
  void SetInboundHandler(LiveInboundHandler handler) override { inbound = std::move(handler); }
  void ClearInboundHandler() override { inbound = {}; }
  bool IsActive() const override { return active; }
  LivePairConnectParams ActiveParams() const override { return active_params; }
  LivePairSessionPhase Phase() const override {
    return active ? LivePairSessionPhase::MediaReady : LivePairSessionPhase::Idle;
  }
  void Detach(const std::string& /*call_id*/) override { active = false; }
  void DetachAll() override { Detach({}); }
  void ConnectAsync(const LivePairConnectParams& params, LivePairCallbacks callbacks,
                    std::function<void(LiveTransportRoe)> on_done, int /*timeout_ms*/) override {
    active = true;
    active_params = params;
    if (callbacks.on_connected) {
      callbacks.on_connected();
    }
    if (on_done) {
      on_done({});
    }
  }
  LiveTransportRoe Connect(const LivePairConnectParams& params, LivePairCallbacks callbacks, int timeout_ms) override {
    LiveTransportRoe out;
    ConnectAsync(params, std::move(callbacks), [&](LiveTransportRoe r) { out = std::move(r); }, timeout_ms);
    return out;
  }
  Roe<void> SendAudio(const std::vector<uint8_t>& /*opus*/, uint32_t /*seq*/, uint8_t /*mark*/) override { return {}; }
  Roe<void> SendMedia(uint8_t /*channel*/, const std::vector<uint8_t>& /*payload*/, uint32_t /*seq*/, uint8_t /*mark*/,
                      uint64_t /*instance*/, uint32_t /*capture_ts*/) override {
    return {};
  }

  bool active = false;
  LivePairConnectParams active_params;
  LiveInboundHandler inbound;
};

/** One person as the screen shows them: every field of `CallScreen::Member`, compared whole. */
struct Shown {
  std::string identity;
  bool is_local = false;
  bool audio_muted = false;
  bool video_enabled = false;
  bool on_hold = false;
  bool video_paused = false;
  bool reconnecting = false;
  bool guest = false;
  std::string brought_by;
  bool can_remove = false;
  bool can_add_to_group = false;

  bool operator==(const Shown&) const = default;
};

void PrintTo(const Shown& s, std::ostream* os) {
  *os << "{" << s.identity << (s.is_local ? " local" : "") << (s.audio_muted ? " muted" : "")
      << (s.video_enabled ? " camera" : "") << (s.on_hold ? " hold" : "") << (s.video_paused ? " paused" : "")
      << (s.reconnecting ? " reconnecting" : "") << (s.guest ? " guest of " + s.brought_by : "")
      << (s.can_remove ? " can-remove" : "") << (s.can_add_to_group ? " can-add" : "") << "}";
}

/** By identity: the screen lists people in the rows' order (by identity), and this device's account is drawn anew. */
std::vector<Shown> ByIdentity(std::vector<Shown> people) {
  std::sort(people.begin(), people.end(), [](const Shown& a, const Shown& b) { return a.identity < b.identity; });
  return people;
}

std::vector<Shown> ShownOf(const CallScreen& screen) {
  std::vector<Shown> out;
  for (const CallScreen::Member& m : screen.members) {
    // The stream each person's tile shows: the one the screen always hashed from the identity (since S5c the call's
    // live session's, never hashed by the screen).
    EXPECT_EQ(m.stream_id, PublisherStreamIdForIdentity(m.identity)) << m.identity;
    out.push_back({m.identity, m.is_local, m.audio_muted, m.video_enabled, m.on_hold, m.video_paused, m.reconnecting,
                   m.guest, m.brought_by, m.can_remove, m.can_add_to_group});
  }
  EXPECT_EQ(out, ByIdentity(out)) << "the rows' order";
  return out;
}

class CallScreenMembersTest : public ::testing::Test {
protected:
  static constexpr char kGroup[] = "group:g";

  void SetUp() override {
    EnsureSodiumInit();
    AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
    AppRuntime::InitializeUI();

    data_dir_ = std::filesystem::temp_directory_path() / ("pp_call_members_" + util::GenerateUuid());
    std::filesystem::create_directories(data_dir_);
    store_ = std::make_unique<InMemoryConversationStore>();
    ASSERT_TRUE(store_->ListThreads());
    contacts_ = std::make_unique<ContactsStore>(data_dir_.string());
    identity_ = std::make_unique<IdentityStore>(data_dir_.string(), "call-members-test");
    ASSERT_TRUE(identity_->SetDek(TestDek()));
    auto loaded = identity_->LoadOrCreate();
    ASSERT_TRUE(loaded) << loaded.error().message;
    local_identity_ = loaded->account_id;

    stack_ = std::make_unique<CallStack>();
    ASSERT_TRUE(stack_->InitializeStores(InMemoryCallStores()));
    ui_ = std::make_unique<CallUiBackend>(*stack_);

    // The group's thread, and its roster as this device holds it (V062: who may bring, remove and add).
    conversation_ = std::make_shared<FakeLiveSessionConversation>();
    conversation_->group_thread = [](const std::string& group_id) -> std::optional<std::string> {
      return "thread:" + group_id;
    };
    conversation_->standing = [this](const std::string&,
                                     const std::string& account) -> std::optional<SessionGroupStanding> {
      auto it = standings_.find(account);
      return it == standings_.end() ? SessionGroupStanding{} : it->second;
    };

    CallStackDeps deps;
    deps.threads = store_.get();
    deps.transcript = store_.get();
    deps.contacts = contacts_.get();
    deps.account = identity_.get();
    deps.delivery.send_control = [](const std::string& /*peer*/, const ThreadMessage& /*control*/,
                                    bool /*urgent*/) -> Roe<void> { return {}; };
    deps.delivery.send_control_to_many = ControlSendsOneByOne(deps.delivery.send_control);
    deps.delivery.send_to_thread = [](const std::string& thread_id, const std::string& text,
                                      const SendRelayOptions& options) -> Roe<ThreadMessage> {
      ThreadMessage msg;
      msg.id = util::GenerateUuid();
      msg.thread_id = thread_id;
      msg.text = text;
      msg.sender_contact_id = kLocalSelfContactId;
      msg.content_type = options.content_type.value_or(ChatContentType::System);
      return msg;
    };
    deps.conversation = conversation_;
    deps.delivery.sync_inbox_from_wake = [](bool /*force*/) {};
    deps.mesh_config = []() { return std::make_shared<const MeshConfig>(); };
    deps.mesh = []() -> mesh::MeshHost* { return nullptr; };
    deps.list_directory_nodes = []() { return std::vector<mesh::MeshDirectoryNode>{}; };
    deps.list_dht_nodes = []() { return std::vector<mesh::MeshDirectoryNode>{}; };
    deps.seed_dial_ok = []() { return false; };
    deps.prefetch_peer_reachability = [](const std::string&) {};
    deps.sync_mobile_ephemeral_listen = []() {};
    deps.system_controls = &controls_;
    deps.connectivity = &connectivity_;
    deps.media_relay = &media_relay_;
    mesh::AddressDisclosurePolicy everyone;
    everyone.audience = mesh::DirectAudience::Everyone;
    disclosure_.Publish(everyone);
    deps.address_disclosure = &disclosure_;
    stack_->BuildSessions(deps);
    ASSERT_TRUE(ui_->Available());
    ASSERT_NE(stack_->Engine(), nullptr);
    stack_->Engine()->SetSkipDeviceOpenForTest(true); // never a real microphone or camera

    transport_ = std::make_unique<FakeCallMediaTransport>();
    dial_ = std::make_unique<FakeDialRegistry>();
    dial_->connected["account:peer"] = true;
    dial_->endpoints["account:peer"] = "/ip4/127.0.0.1/udp/47100/adp/2/p2p/12D3KooWPeer";
    stack_->BindTestMediaPath(transport_.get(), dial_.get());

    presenter_ = std::make_unique<CallPresenter>();
    CallFunctionalPorts ports;
    ports.initialized = []() { return true; };
    ports.backend = [this]() { return ui_.get(); };
    ports.local_account_identity = [this]() { return std::optional<std::string>(local_identity_); };
    presenter_->BindPorts(std::move(ports));
  }

  void TearDown() override {
    (void)AppRuntime::DrainWorkersThenUI(std::chrono::milliseconds(2000));
    if (stack_) {
      stack_->AbortCallMediaForShutdown();
      stack_->Shutdown();
    }
    ui_.reset();
    stack_.reset();
    transport_.reset();
    dial_.reset();
    AppRuntime::ShutdownUI();
    AppRuntime::Shutdown();
    presenter_.reset();
    identity_.reset();
    contacts_.reset();
    store_.reset();
    std::error_code ec;
    std::filesystem::remove_all(data_dir_, ec);
  }

  void DrainUntil(const std::function<bool()>& done, int max_ms = 4000) {
    for (int i = 0; i < std::max(1, max_ms / 10); ++i) {
      AppRuntime::RunUIAndOwnerTasks();
      if (done()) {
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    AppRuntime::RunUIAndOwnerTasks();
  }

  Roe<void> Ingest(const CallControlType type, const std::string& detail, const std::string& sender) {
    auto msg = CallControlCodec::BuildSystemMessage("thread:inbox", type, "call control", detail, sender);
    if (!msg) {
      return msg.error();
    }
    const auto family = controls_.Find(*msg);
    if (!family || !family->apply) {
      return Error("inbound not bound");
    }
    auto applied = family->apply(*msg, SystemControlContext{sender, std::nullopt, std::nullopt});
    AppRuntime::RunUIAndOwnerTasks();
    return applied;
  }

  /** account:peer rings this device (from the group `group_id`: a group's call), and the screen answers. */
  void InCall(const std::string& call_id, const std::optional<std::string>& group_id = std::nullopt) {
    CallInviteDetail invite;
    invite.call_id = call_id;
    invite.origin_group_id = group_id;
    invite.inviter_identity = "account:peer";
    invite.invitee_identity = local_identity_;
    invite.media_mode = CallMediaMode::Voice;
    invite.media_epoch = 1;
    invite.media_key_id = "mk:1";
    invite.expires_at = util::NowUnixMs() + kDefaultCallInviteTtlMs;
    auto detail = CallControlCodec::EncodeInvite(invite);
    ASSERT_TRUE(detail);
    ASSERT_TRUE(stack_->MediaKeys()->PutEpochKey(call_id, 1, TestMediaKey()));
    ASSERT_TRUE(Ingest(CallControlType::CallInvite, *detail, "account:peer"));
    presenter_->Refresh();
    DrainUntil([&]() { return presenter_->Screen().kind == CallScreen::Kind::Ringing; });
    ASSERT_EQ(presenter_->Screen().kind, CallScreen::Kind::Ringing);
    ASSERT_EQ(presenter_->Accept(/*voice_only=*/true, call_id), call_id);
    DrainUntil([&]() {
      presenter_->Tick();
      return presenter_->ActiveCallId() == call_id && presenter_->Screen().kind == CallScreen::Kind::InCall;
    });
    ASSERT_EQ(presenter_->Screen().kind, CallScreen::Kind::InCall);
  }

  /** The inviter's roster for `call_id` (V060: each person's sender state rides it). */
  void Roster(const std::string& call_id, std::vector<CallRosterEntry> entries) {
    CallRosterDetail roster;
    roster.call_id = call_id;
    roster.participants = std::move(entries);
    auto detail = CallControlCodec::EncodeRoster(roster);
    ASSERT_TRUE(detail);
    ASSERT_TRUE(Ingest(CallControlType::CallRoster, *detail, "account:peer"));
  }

  /**
   * The snapshot says `quiet` read "Reconnecting…" (V067), as the group path's liveness step leaves the call's session;
   * this device among them changes nothing (the session never holds it).
   */
  void PlayQuiet(std::vector<std::string> quiet) {
    std::optional<bool> set;
    ASSERT_TRUE(AppRuntime::PostTo(kMediaSessionsOwner, [this, &set, quiet = std::move(quiet)]() {
      stack_->SetUiStateTapForTest([quiet](CallUiState& state) {
        for (LiveParticipantView& person : state.session.participants) {
          person.quiet = std::find(quiet.begin(), quiet.end(), person.id) != quiet.end();
        }
      });
      stack_->PublishUiState();
      set = true;
    }));
    DrainUntil([&]() { return set.has_value(); });
    ASSERT_TRUE(set.has_value());
  }

  /** The snapshot's session does not hold `who` (the call's media not told of them yet); then a refresh. */
  void PlayUntold(const std::string& who) {
    std::optional<bool> set;
    ASSERT_TRUE(AppRuntime::PostTo(kMediaSessionsOwner, [this, &set, who]() {
      stack_->SetUiStateTapForTest([who](CallUiState& state) {
        auto& people = state.session.participants;
        people.erase(std::remove_if(people.begin(), people.end(),
                                    [&who](const LiveParticipantView& person) { return person.id == who; }),
                     people.end());
      });
      stack_->PublishUiState();
      set = true;
    }));
    DrainUntil([&]() { return set.has_value(); });
    ASSERT_TRUE(set.has_value());
  }

  /** The screen once the owner's queue is drained. */
  std::vector<Shown> Members() {
    DrainUntil([]() { return false; }, 100);
    presenter_->Refresh();
    AppRuntime::RunUIAndOwnerTasks();
    return ShownOf(presenter_->Screen());
  }

  static CallRosterEntry Entry(const std::string& identity, const std::string& brought_by = {}) {
    CallRosterEntry entry;
    entry.identity = identity;
    entry.brought_by = brought_by;
    return entry;
  }

  Shown Local() const { return {.identity = local_identity_, .is_local = true}; }

  SystemControlRegistry controls_;
  std::filesystem::path data_dir_;
  std::unique_ptr<InMemoryConversationStore> store_;
  std::unique_ptr<ContactsStore> contacts_;
  std::unique_ptr<IdentityStore> identity_;
  std::shared_ptr<FakeLiveSessionConversation> conversation_;
  std::map<std::string, SessionGroupStanding> standings_;
  mesh::MeshConnectivity connectivity_;
  mesh::MeshMediaRelay media_relay_{connectivity_};
  mesh::AddressDisclosureGate disclosure_;
  std::unique_ptr<CallStack> stack_;
  std::unique_ptr<CallUiBackend> ui_;
  std::unique_ptr<FakeCallMediaTransport> transport_;
  std::unique_ptr<FakeDialRegistry> dial_;
  std::unique_ptr<CallPresenter> presenter_;
  std::string local_identity_;
};

TEST_F(CallScreenMembersTest, OneToOneShowsThePeerAndTheirSenderState) {
  ASSERT_NO_FATAL_FAILURE(InCall("call:members-pair"));
  EXPECT_EQ(Members(), ByIdentity(std::vector<Shown>{{.identity = "account:peer"}, Local()}))
      << "as the invite left them";

  CallRosterEntry peer = Entry("account:peer");
  peer.audio_muted = true;
  peer.video_enabled = true;
  ASSERT_NO_FATAL_FAILURE(Roster("call:members-pair", {peer, Entry(local_identity_)}));
  EXPECT_EQ(Members(), ByIdentity(std::vector<Shown>{
                           {.identity = "account:peer", .audio_muted = true, .video_enabled = true}, Local()}));

  peer.audio_muted = false;
  peer.on_hold = true;
  peer.video_paused = true;
  ASSERT_NO_FATAL_FAILURE(Roster("call:members-pair", {peer, Entry(local_identity_)}));
  EXPECT_EQ(Members(),
            ByIdentity(std::vector<Shown>{
                {.identity = "account:peer", .video_enabled = true, .on_hold = true, .video_paused = true}, Local()}));
}

TEST_F(CallScreenMembersTest, AGroupsCallShowsEachPersonWithTheirOwnState) {
  standings_["account:peer"] = {.member = true, .may_bring_guest = true, .may_remove_guest = true};
  standings_["account:bob"] = {.member = true};
  standings_["account:carol"] = {.member = true};
  standings_[local_identity_] = {.member = true};
  ASSERT_NO_FATAL_FAILURE(InCall("call:members-group", std::string(kGroup)));

  CallRosterEntry bob = Entry("account:bob");
  bob.video_enabled = true;
  CallRosterEntry carol = Entry("account:carol");
  carol.audio_muted = true;
  carol.on_hold = true;
  ASSERT_NO_FATAL_FAILURE(Roster("call:members-group", {Entry("account:peer"), Entry(local_identity_), bob, carol}));
  EXPECT_EQ(Members(),
            ByIdentity(std::vector<Shown>{{.identity = "account:peer"},
                                          Local(),
                                          {.identity = "account:bob", .video_enabled = true},
                                          {.identity = "account:carol", .audio_muted = true, .on_hold = true}}));
}

TEST_F(CallScreenMembersTest, AGuestReadsAsTheGuestOfWhoBroughtThem) {
  standings_["account:peer"] = {.member = true, .may_bring_guest = true, .may_remove_guest = true};
  standings_["account:bob"] = {.member = true, .may_bring_guest = true};
  standings_[local_identity_] = {.member = true, .may_remove_guest = true, .may_invite_to_group = true};
  ASSERT_NO_FATAL_FAILURE(InCall("call:members-guest", std::string(kGroup)));

  CallRosterEntry erin = Entry("account:erin", "account:bob");
  erin.video_paused = true;
  ASSERT_NO_FATAL_FAILURE(
      Roster("call:members-guest", {Entry("account:peer"), Entry(local_identity_), Entry("account:bob"), erin}));
  EXPECT_EQ(Members(), ByIdentity(std::vector<Shown>{{.identity = "account:peer"},
                                                     Local(),
                                                     {.identity = "account:bob"},
                                                     {.identity = "account:erin",
                                                      .video_paused = true,
                                                      .guest = true,
                                                      .brought_by = "account:bob",
                                                      .can_remove = true,
                                                      .can_add_to_group = true}}));
}

TEST_F(CallScreenMembersTest, SomeoneQuietReadsReconnectingAndThisDeviceNever) {
  standings_["account:peer"] = {.member = true};
  standings_["account:bob"] = {.member = true};
  standings_[local_identity_] = {.member = true};
  ASSERT_NO_FATAL_FAILURE(InCall("call:members-quiet", std::string(kGroup)));
  CallRosterEntry bob = Entry("account:bob");
  bob.audio_muted = true;
  ASSERT_NO_FATAL_FAILURE(Roster("call:members-quiet", {Entry("account:peer"), Entry(local_identity_), bob}));

  ASSERT_NO_FATAL_FAILURE(PlayQuiet({"account:bob", local_identity_}));
  EXPECT_EQ(Members(),
            ByIdentity(std::vector<Shown>{{.identity = "account:peer"},
                                          Local(),
                                          {.identity = "account:bob", .audio_muted = true, .reconnecting = true}}))
      << "this device is never shown reconnecting to itself";

  ASSERT_NO_FATAL_FAILURE(PlayQuiet({}));
  EXPECT_EQ(Members(), ByIdentity(std::vector<Shown>{
                           {.identity = "account:peer"}, Local(), {.identity = "account:bob", .audio_muted = true}}))
      << "heard again";
}

// Someone the rows list and the call's session does not hold yet reads as their row says, on the stream their id gives
// (ShownOf checks it): what the screen showed before it read the session.
TEST_F(CallScreenMembersTest, SomeoneTheSessionWasNotToldOfReadsAsTheirRowSays) {
  standings_["account:peer"] = {.member = true};
  standings_["account:bob"] = {.member = true};
  standings_[local_identity_] = {.member = true};
  ASSERT_NO_FATAL_FAILURE(InCall("call:members-untold", std::string(kGroup)));
  CallRosterEntry bob = Entry("account:bob");
  bob.audio_muted = true;
  bob.video_paused = true;
  ASSERT_NO_FATAL_FAILURE(Roster("call:members-untold", {Entry("account:peer"), Entry(local_identity_), bob}));

  ASSERT_NO_FATAL_FAILURE(PlayUntold("account:bob"));
  EXPECT_EQ(Members(),
            ByIdentity(std::vector<Shown>{{.identity = "account:peer"},
                                          Local(),
                                          {.identity = "account:bob", .audio_muted = true, .video_paused = true}}));
}

} // namespace
} // namespace pbr

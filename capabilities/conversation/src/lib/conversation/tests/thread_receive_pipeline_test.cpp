// The receive pipeline's thread steps on their own (ThreadReceivePipeline), over the stores in memory, with the app's
// ports faked: a direct copy is stored with the row steps on each side of its append, in order; a row the steps refuse
// is not stored, its seq is consumed and the next message is in order; a group copy is read through the group copy
// reader. Envelopes are sealed and signed by delivery's own send code. The paths with messaging's row steps and group
// codec run through its receive pipeline in its tests.
#include "lib/conversation/ThreadReceivePipeline.h"
#include "lib/conversation/testing/InMemoryConversationStore.h"
#include "lib/conversation/testing/InMemoryGroupStores.h"
#include "lib/delivery/EnvelopeSigner.h"
#include "lib/delivery/OutboundMessage.h"
#include "core/people/tests/TestAccount.h"

#include "common/chat/RelayStreamKey.h"
#include "core/people/types/DirectoryJson.h"
#include "common/Utilities.h"

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "common/MeshAlias.h"
#include "common/PbrCompat.h"

namespace pbr {
namespace {

/** The row steps, recorded: each side's call, in order, and whether the row was in the store by then. */
class RecordedRowSteps final : public IInboundRowSteps {
public:
  explicit RecordedRowSteps(const IThreadStore& store) : store_(store) {}

  Roe<void> BeforeAppend(ThreadMessage& row, Pass& pass) override {
    calls.push_back("before " + row.id + (Stored(row) ? " stored" : ""));
    pass.found = std::make_unique<Found>();
    pass.quiet = quiet;
    if (refuse) {
      return Error("over the cap");
    }
    return {};
  }
  void AfterAppend(const ThreadMessage& stored, Pass& pass) override {
    calls.push_back("after " + stored.id + (Stored(stored) ? " stored" : "") + (pass.found ? " found" : ""));
  }

  std::vector<std::string> calls;
  bool refuse = false;
  bool quiet = false;

private:
  bool Stored(const ThreadMessage& row) const {
    auto has = store_.HasMessageId(row.thread_id, row.id);
    return has && *has;
  }

  const IThreadStore& store_;
};

/** A group copy reader that reads every copy as `copy` (the codec is messaging's). */
class FixedGroupCopies final : public IGroupCopyReader {
public:
  Roe<GroupCopyRead> Read(const RelayEnvelope& envelope, const std::string& /*local_account*/,
                          const PeerSessionKey& /*pair_key*/, IPeerSessionStore& /*psk_store*/,
                          const ByteVector& /*kem_private*/, AutoKeyRead* /*read*/) const override {
    ++reads;
    GroupCopyRead read = copy;
    read.message.id = envelope.message_id;
    return read;
  }

  GroupCopyRead copy;
  mutable int reads = 0;
};

/** One account with one device: its stores and, receiving, the thread steps over them. */
struct Side {
  Side() : keys(test::TestAccount::Make()), account(keys.account_id) {
    roster = std::make_unique<InMemoryGroupRosterStore>(store);
    psk = std::make_unique<InMemoryPeerSessions>(store);
    sender = std::make_unique<InboundSender>([this](const std::string& id) -> std::optional<AccountCard> {
      auto found = cards.find(id);
      return found == cards.end() ? std::nullopt : std::optional<AccountCard>(found->second);
    });
    local_keys = LocalKeys{[id = keys.account_id]() -> Roe<std::string> { return id; },
                           [kem = keys.kem_private]() -> Roe<ByteVector> { return kem; },
                           [peer_id = keys.device.peer_id]() -> Roe<std::string> { return peer_id; },
                           [kem = keys.device.kem_private]() -> Roe<ByteVector> { return kem; }};
    rows = std::make_unique<RecordedRowSteps>(store);
    threads = std::make_unique<ThreadReceivePipeline>(store, *sender, *psk, local_keys, *roster, *rows, group_copies);
  }

  void Know(const Side& peer) { cards[peer.account] = peer.keys.DeviceCard(); }

  Thread DirectThreadTo(const Side& peer) {
    DirectChatTarget target{.peer_identity_kind = ContactIdKindToString(mesh::ContactIdKind::Account),
                            .peer_identity_value = peer.account,
                            .channel = ThreadChannel::E2ePublic};
    auto thread = store.FindOrCreateDirectThread(target, "", "peer");
    EXPECT_TRUE(thread);
    return *thread;
  }

  /** `text` to `peer` on the public chat, as a direct send seals and signs it (its account copy). */
  RelayEnvelope Send(const Thread& thread, const Side& peer, const std::string& text) {
    auto appended = AppendOutboundMessage(
        store, store, NewOutboundMessage(thread.id, text, {}, util::GenerateUuid(), util::NowUnixMs()));
    EXPECT_TRUE(appended);
    auto sealed = SealDirectPayload(*appended, DirectChatTargetOf(thread), account, {}, *psk,
                                    [&peer](const PeerSessionKey&) -> Roe<ByteVector> { return peer.keys.kem_public; });
    EXPECT_TRUE(sealed);
    RelayEnvelope envelope =
        BuildDirectEnvelope(*appended, {}, EnvelopeSender{account, keys.device.peer_id}, thread.channel, peer.account,
                            {AccountCopy(*appended, std::move(*sealed))}, NextRelayOrderKey());
    Sign(envelope);
    return envelope;
  }

  void Sign(RelayEnvelope& envelope) const {
    envelope.sender_device = keys.device.peer_id;
    EXPECT_TRUE(
        EnvelopeSigner::Sign(envelope, [&](const std::vector<uint8_t>& bytes) { return keys.device.Sign(bytes); }));
  }

  ThreadReceiveOutcome ReceiveDirect(const RelayEnvelope& envelope) {
    ThreadReceiveOutcome outcome;
    threads->ProcessDirect(SelectRelayCopy(envelope, keys.device.peer_id).value(), account, false,
                           MessageTransport::Relay, outcome);
    return outcome;
  }

  test::TestAccount keys;
  std::string account;
  std::map<std::string, AccountCard> cards;
  InMemoryConversationStore store;
  std::unique_ptr<InMemoryGroupRosterStore> roster;
  std::unique_ptr<InMemoryPeerSessions> psk;
  std::unique_ptr<InboundSender> sender;
  LocalKeys local_keys;
  std::unique_ptr<RecordedRowSteps> rows;
  FixedGroupCopies group_copies;
  std::unique_ptr<ThreadReceivePipeline> threads;
};

class ThreadReceivePipelineTest : public ::testing::Test {
protected:
  void SetUp() override {
    bob_.Know(alice_);
    alices_chat_ = alice_.DirectThreadTo(bob_);
    bobs_chat_ = bob_.DirectThreadTo(alice_).id;
  }

  Side alice_;
  Side bob_;
  Thread alices_chat_;
  std::string bobs_chat_;
};

TEST_F(ThreadReceivePipelineTest, ADirectCopyIsStoredWithTheRowStepsOnEachSideOfItsAppend) {
  const RelayEnvelope envelope = alice_.Send(alices_chat_, bob_, "hello");
  bob_.rows->quiet = true;

  const ThreadReceiveOutcome outcome = bob_.ReceiveDirect(envelope);

  EXPECT_EQ(outcome.decision, IngestDecision::AcceptBootstrap); // the chat's first
  EXPECT_TRUE(outcome.sender_verified);
  EXPECT_TRUE(outcome.persisted);
  EXPECT_EQ(outcome.thread_id, bobs_chat_);
  ASSERT_TRUE(outcome.persisted_message);
  EXPECT_EQ(outcome.persisted_message->text, "hello");
  EXPECT_TRUE(outcome.suppress_inbox_chrome); // what the steps noted
  EXPECT_FALSE(outcome.receive_failure);
  EXPECT_EQ(bob_.rows->calls, (std::vector<std::string>{"before " + envelope.message_id,
                                                        "after " + envelope.message_id + " stored found"}));
}

TEST_F(ThreadReceivePipelineTest, ARowTheStepsRefuseIsNotStoredAndItsSeqIsConsumed) {
  const RelayEnvelope refused = alice_.Send(alices_chat_, bob_, "too many");
  const RelayEnvelope next = alice_.Send(alices_chat_, bob_, "next");
  bob_.rows->refuse = true;

  const ThreadReceiveOutcome outcome = bob_.ReceiveDirect(refused);

  EXPECT_EQ(outcome.decision, IngestDecision::HardReject);
  EXPECT_FALSE(outcome.persisted);
  EXPECT_EQ(outcome.receive_failure, ReceiveFailure::ReactionRejected);
  EXPECT_EQ(outcome.receive_failure_detail, "over the cap");
  EXPECT_EQ(outcome.receive_failure_thread_id, bobs_chat_);
  EXPECT_EQ(bob_.rows->calls, std::vector<std::string>{"before " + refused.message_id}); // no AfterAppend
  auto has = bob_.store.HasMessageId(bobs_chat_, refused.message_id);
  ASSERT_TRUE(has);
  EXPECT_FALSE(*has);

  // Its seq was closed as empty: the next message is in order, not a gap.
  bob_.rows->refuse = false;
  const ThreadReceiveOutcome after = bob_.ReceiveDirect(next);
  EXPECT_EQ(after.decision, IngestDecision::AcceptContiguous);
  EXPECT_TRUE(after.persisted);
}

TEST_F(ThreadReceivePipelineTest, AGroupCopyIsReadThroughTheGroupCopyReader) {
  const std::string group_id = "group-1";
  GroupMetadata metadata;
  metadata.group_id = group_id;
  metadata.owner_identity = alice_.account;
  metadata.title = "group";
  metadata.roster_epoch = 1;
  ASSERT_TRUE(bob_.roster->UpsertMetadata(metadata));
  for (const Side* side : {&alice_, &bob_}) {
    GroupRosterMember member;
    member.member_identity = side->account;
    member.contact_id = side->account;
    member.role = side == &alice_ ? MemberRole::Owner : MemberRole::Member;
    member.joined_at = 1;
    ASSERT_TRUE(bob_.roster->UpsertMember(group_id, member));
  }
  auto group_thread = bob_.store.FindOrCreateGroupThread(group_id, "group", {alice_.account, bob_.account});
  ASSERT_TRUE(group_thread);

  ThreadMessage message;
  message.id = util::GenerateUuid();
  message.text = "to the group";
  message.timestamp = util::NowUnixMs();
  bob_.group_copies.copy.group_id = group_id;
  bob_.group_copies.copy.message = message;
  bob_.group_copies.copy.message.content_type = ChatContentType::Text;
  // A well-formed sealed payload (the fake reader does not open it; messaging's codec seals a group copy).
  const RelayEnvelope sealed = alice_.Send(alices_chat_, bob_, "sealed elsewhere");
  const RelayCopy copy{.session_epoch = 1, .sender_seq = 1, .payload_b64 = sealed.body.e2e.copies.front().payload_b64};
  RelayEnvelope envelope =
      BuildGroupMemberEnvelope(message, {}, EnvelopeSender{alice_.account, alice_.keys.device.peer_id}, group_id,
                               bob_.account, {copy}, NextRelayOrderKey());
  alice_.Sign(envelope);

  ThreadReceiveOutcome outcome;
  bob_.threads->ProcessGroup(SelectRelayCopy(envelope, bob_.keys.device.peer_id).value(), bob_.account, false,
                             MessageTransport::Relay, outcome);

  EXPECT_EQ(bob_.group_copies.reads, 1);
  EXPECT_TRUE(outcome.persisted);
  EXPECT_EQ(outcome.thread_id, group_thread->id);
  ASSERT_TRUE(outcome.persisted_message);
  EXPECT_EQ(outcome.persisted_message->text, "to the group");
  EXPECT_EQ(bob_.rows->calls,
            (std::vector<std::string>{"before " + message.id, "after " + message.id + " stored found"}));
}

} // namespace
} // namespace pbr

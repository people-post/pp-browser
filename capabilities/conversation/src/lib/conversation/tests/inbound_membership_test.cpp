// The receive pipeline's membership step on its own (InboundMembership): which messages it takes, how its failures
// read, the groups a copy's sender shares with us and the one its stream id names, an owner's rename applied with
// its line (and one for a group we left ignored), and a copy whose sender holds a newer roster asking for a catch-up.
// The membership controls themselves run through messaging's receive pipeline (group_invite_ingest and the rest).
#include "lib/conversation/InboundMembership.h"
#include "lib/conversation/testing/InMemoryGroupStores.h"
#include "lib/conversation/testing/InMemoryConversationStore.h"

#include "common/chat/RelayStreamKey.h"

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

constexpr char kMe[] = "account:me";
constexpr char kOwner[] = "account:owner";
constexpr char kBob[] = "account:bob";

class InboundMembershipTest : public ::testing::Test {
protected:
  void SetUp() override {
    roster_ = std::make_unique<InMemoryGroupRosterStore>(threads_);
    local_keys_.account_id = []() -> Roe<std::string> { return std::string(kMe); };
    membership_ = std::make_unique<InboundMembership>(threads_, *roster_, sender_, local_keys_);
  }

  /** A group with its members and its chat; returns the chat's id. */
  std::string AddGroup(const std::string& group_id, const std::vector<std::string>& members) {
    GroupMetadata metadata;
    metadata.group_id = group_id;
    metadata.owner_identity = kOwner;
    metadata.title = "Group " + group_id;
    metadata.sync_state = GroupSyncState::Active;
    EXPECT_TRUE(roster_->UpsertMetadata(metadata));
    for (const std::string& identity : members) {
      GroupRosterMember member;
      member.member_identity = identity;
      EXPECT_TRUE(roster_->UpsertMember(group_id, member));
    }
    auto thread = threads_.FindOrCreateGroupThread(group_id, metadata.title, {});
    EXPECT_TRUE(thread);
    return thread ? thread->id : std::string();
  }

  /** A rename of `group_id` as it arrives in the direct chat with `actor`. */
  static ThreadMessage Rename(const std::string& group_id, const std::string& title, const std::string& actor) {
    auto detail = GroupMembershipCodec::EncodeGroupRenamed(group_id, title, 1, 2);
    EXPECT_TRUE(detail);
    auto message = GroupMembershipCodec::BuildSystemMessage("direct", GroupMembershipControlType::GroupRenamed,
                                                            "Group renamed", detail ? *detail : "{}", actor);
    EXPECT_TRUE(message);
    return message ? *message : ThreadMessage{};
  }

  std::string Title(const std::string& group_id) {
    auto metadata = roster_->LoadMetadata(group_id);
    return metadata && *metadata ? (*metadata)->title : std::string();
  }

  size_t Lines(const std::string& thread_id) {
    auto rows = threads_.GetMessages(thread_id);
    return rows ? rows->size() : 0;
  }

  InMemoryConversationStore threads_;
  std::unique_ptr<InMemoryGroupRosterStore> roster_;
  InboundSender sender_{[](const std::string&) { return std::optional<AccountCard>(); }};
  LocalKeys local_keys_;
  std::unique_ptr<InboundMembership> membership_;
};

TEST_F(InboundMembershipTest, OnlyMembershipControlsApplyOutOfOrder) {
  EXPECT_TRUE(InboundMembership::Applies(Rename("g1", "New", kOwner)));
  ThreadMessage text;
  text.content_type = ChatContentType::Text;
  text.payload_json = R"({"text":"hi"})";
  EXPECT_FALSE(InboundMembership::Applies(text));
}

TEST_F(InboundMembershipTest, AnInviteFromANonContactIsToldApart) {
  EXPECT_EQ(InboundMembership::FailureOf(Error(kGroupInviteNeedsContactError)),
            ReceiveFailure::GroupInviteNeedsContact);
  EXPECT_EQ(InboundMembership::FailureOf(Error("anything else")), ReceiveFailure::MembershipUpdateFailed);
}

TEST_F(InboundMembershipTest, SharedGroupsAreTheOnesBothAreOn) {
  AddGroup("both", {kOwner, kMe, kBob});
  AddGroup("mine", {kOwner, kMe});
  AddGroup("bobs", {kOwner, kBob});
  EXPECT_EQ(membership_->GroupsSharedWith(kBob, kMe), (std::vector<std::string>{"both"}));
  EXPECT_TRUE(membership_->GroupsSharedWith("", kMe).empty());
  EXPECT_TRUE(membership_->GroupsSharedWith(kBob, "").empty());
}

TEST_F(InboundMembershipTest, TheStreamIdNamesTheGroupAmongTheCandidates) {
  RelayEnvelope envelope;
  envelope.sender_contact_id = kBob;
  envelope.sender_device = "device-bob";
  envelope.stream_key = BuildGroupRelayStreamKey("g2", kBob, kMe, "device-bob");
  EXPECT_EQ(InboundMembership::GroupOfStream(envelope, {"g1", "g2"}, kMe), std::optional<std::string>("g2"));
  EXPECT_EQ(InboundMembership::GroupOfStream(envelope, {"g1"}, kMe), std::nullopt);
  envelope.stream_key.clear();
  EXPECT_EQ(InboundMembership::GroupOfStream(envelope, {"g1", "g2"}, kMe), std::nullopt);
}

TEST_F(InboundMembershipTest, TheOwnersRenameAppliesWithALine) {
  const std::string thread_id = AddGroup("g1", {kOwner, kMe});
  ThreadMessage message = Rename("g1", "Renamed", kOwner);
  MembershipOutcome outcome;
  ASSERT_TRUE(membership_->Apply(message, kOwner, &outcome));
  EXPECT_EQ(Title("g1"), "Renamed");
  EXPECT_EQ(Lines(thread_id), 1u);
  EXPECT_EQ(outcome.about_us, MembershipOutcome::AboutUs::None);

  ThreadMessage forged = Rename("g1", "Forged", kBob);
  EXPECT_FALSE(membership_->Apply(forged, kBob, &outcome)); // only the owner renames
  EXPECT_EQ(Title("g1"), "Renamed");
}

TEST_F(InboundMembershipTest, AnEventForAGroupWeLeftIsIgnored) {
  const std::string thread_id = AddGroup("left", {kOwner, kBob});
  ThreadMessage message = Rename("left", "Renamed", kOwner);
  EXPECT_TRUE(membership_->Apply(message, kOwner, nullptr));
  EXPECT_EQ(Title("left"), "Group left");
  EXPECT_EQ(Lines(thread_id), 0u);
}

TEST_F(InboundMembershipTest, ACopyWhoseSenderHoldsANewerRosterAsksForACatchUp) {
  AddGroup("g1", {kOwner, kMe, kBob});
  MembershipOutcome same;
  membership_->NoteCopyState("g1", GroupCopyState{}, kBob, same); // what we hold: nothing to ask
  EXPECT_FALSE(same.catch_up_group_id);

  MembershipOutcome newer;
  membership_->NoteCopyState("g1", GroupCopyState{.statement_epoch = 3, .changes_hash = {}}, kBob, newer);
  EXPECT_EQ(newer.catch_up_group_id, std::optional<std::string>("g1"));
  EXPECT_EQ(newer.catch_up_ask, kBob);
}

} // namespace
} // namespace pbr

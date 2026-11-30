// The receive pipeline's membership step on its own (InboundMembership): which messages it takes, how its failures
// read, the groups a copy's sender shares with us and the one its stream id names, an owner's rename applied with
// its line (and one for a group we left ignored), a copy whose sender holds a newer roster asking for a catch-up, and
// an owner's setting whose roster drops us (or leaves the owner changes to fold) telling the caller so, and a bare
// statement that leaves us out telling us we were removed (once; our own leave is no removal).
// The membership controls themselves run through messaging's receive pipeline (group_invite_ingest and the rest).
#include "lib/conversation/InboundMembership.h"
#include "lib/conversation/GroupRosterSyncCodec.h"
#include "lib/conversation/testing/InMemoryGroupStores.h"
#include "lib/conversation/testing/InMemoryConversationStore.h"
#include "lib/conversation/tests/GroupChangeTestKit.h"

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

// G017 with G018: an owner's role or preset change carries its signed roster, which applies with the changes held.
class GroupSettingTest : public ::testing::Test {
protected:
  test::Person& alice = test::Named("alice"); // the owner
  test::Person& bob = test::Named("bob");
  test::Person& carol = test::Named("carol");
  test::Person& erin = test::Named("erin");

  /** `local`'s device in the group (alice, bob, carol) at epoch 4 with no statement held, and its chat. */
  void Join(const std::string& local) {
    roster_ = std::make_unique<InMemoryGroupRosterStore>(threads_);
    local_keys_.account_id = [local]() -> Roe<std::string> { return local; };
    membership_ = std::make_unique<InboundMembership>(threads_, *roster_, sender_, local_keys_);
    GroupMetadata metadata;
    metadata.group_id = test::kGroupId;
    metadata.owner_identity = alice.Id();
    metadata.roster_epoch = 4;
    metadata.sync_state = GroupSyncState::Active;
    ASSERT_TRUE(roster_->UpsertMetadata(metadata));
    for (const auto& [identity, role] : {std::pair<std::string, MemberRole>{alice.Id(), MemberRole::Owner},
                                         {bob.Id(), MemberRole::Member},
                                         {carol.Id(), MemberRole::Member}}) {
      ASSERT_TRUE(roster_->UpsertMember(test::kGroupId, GroupRosterMember{.member_identity = identity, .role = role}));
    }
    auto thread = threads_.FindOrCreateGroupThread(test::kGroupId, "Weekend hike", {});
    ASSERT_TRUE(thread);
    group_thread_id_ = thread->id;
  }

  /** A change held as received ahead of the statement it builds on (not applied yet: no statement held). */
  void Hold(GroupChange change, const test::Person& signer) {
    change.signer_card = signer.Card();
    auto held = group_roster_sync::HoldChange(*roster_, change, sender_.AccountCards(), test::kNowMs);
    ASSERT_TRUE(held);
    ASSERT_EQ(*held, group_roster_sync::ChangeHeld::Proved);
  }

  /** The owner sets the preset to managed, with its roster at epoch 5 (alice, bob, carol) signed into the event. */
  Roe<void> ReceiveManaged(MembershipOutcome& outcome) {
    GroupRosterStatement draft;
    draft.roster_epoch = 5;
    draft.preset = GroupPreset::Managed;
    draft.members = {test::Row(alice.Id(), MemberRole::Owner), test::Row(bob.Id()), test::Row(carol.Id())};
    const std::string detail =
        group_roster_sync_codec::WithStatement(
            GroupMembershipCodec::EncodeGroupPresetChanged({test::kGroupId, GroupPreset::Managed, 5}).value(),
            test::SignedStatement(alice, draft))
            .value();
    ThreadMessage message =
        GroupMembershipCodec::BuildSystemMessage("direct", GroupMembershipControlType::GroupPresetChanged,
                                                 "Group set to managed", detail, alice.Id())
            .value();
    return membership_->Apply(message, alice.Id(), &outcome);
  }

  /** The owner's bare roster statement at `epoch` listing `members` (the owner first), as the direct chat carries it. */
  Roe<void> ReceiveStatement(const uint64_t epoch, const std::vector<std::string>& members,
                             MembershipOutcome& outcome) {
    GroupRosterStatement draft;
    draft.roster_epoch = epoch;
    draft.members = {test::Row(alice.Id(), MemberRole::Owner)};
    for (const std::string& identity : members) {
      draft.members.push_back(test::Row(identity));
    }
    ThreadMessage message =
        GroupMembershipCodec::BuildSystemMessage(
            "direct", GroupMembershipControlType::GroupRosterStatement, "Roster",
            group_roster_sync_codec::EncodeStatement(test::SignedStatement(alice, draft)), alice.Id())
            .value();
    return membership_->Apply(message, alice.Id(), &outcome);
  }

  /** The group chat's member_removed lines, as stored. */
  std::vector<GroupMembershipCodec::MemberRemovedPayload> RemovedLines() {
    std::vector<GroupMembershipCodec::MemberRemovedPayload> lines;
    auto rows = threads_.GetMessages(group_thread_id_);
    EXPECT_TRUE(rows);
    for (const ThreadMessage& row : rows ? *rows : std::vector<ThreadMessage>{}) {
      if (GroupMembershipCodec::ControlTypeFromMessage(row) == GroupMembershipControlType::MemberRemoved) {
        lines.push_back(GroupMembershipCodec::DecodeMemberRemovedFromMessage(row).value());
      }
    }
    return lines;
  }

  InMemoryConversationStore threads_;
  std::unique_ptr<InMemoryGroupRosterStore> roster_;
  InboundSender sender_{[](const std::string&) { return std::optional<AccountCard>(); }};
  LocalKeys local_keys_;
  std::unique_ptr<InboundMembership> membership_;
  std::string group_thread_id_;
};

TEST_F(GroupSettingTest, ASettingWhoseRosterDropsUsTellsUsWeWereRemoved) {
  Join(bob.Id());
  Hold(alice.Remove(bob.Id()), alice); // our removal came ahead of the roster it builds on
  MembershipOutcome outcome;
  ASSERT_TRUE(ReceiveManaged(outcome));
  EXPECT_FALSE(roster_->IsMember(test::kGroupId, bob.Id()).value());
  EXPECT_EQ(roster_->LoadMetadata(test::kGroupId).value()->sync_state, GroupSyncState::Removed);
  EXPECT_EQ(outcome.about_us, MembershipOutcome::AboutUs::Removed) << "the group's chat tells us, as a removal does";
  EXPECT_EQ(outcome.about_us_group_thread_id, group_thread_id_);
}

// G013 / G020 3: a newer owner statement that no longer lists us (our removal lost, or not here yet) is our removal,
// with no one named as its signer: the removed state and its line ("You were removed from the group").
TEST_F(GroupSettingTest, AStatementThatLeavesUsOutTellsUsWeWereRemoved) {
  Join(carol.Id());
  MembershipOutcome outcome;
  ASSERT_TRUE(ReceiveStatement(5, {bob.Id()}, outcome));
  EXPECT_FALSE(roster_->IsMember(test::kGroupId, carol.Id()).value());
  EXPECT_EQ(roster_->LoadMetadata(test::kGroupId).value()->sync_state, GroupSyncState::Removed);
  EXPECT_EQ(outcome.about_us, MembershipOutcome::AboutUs::Removed) << "the group's chat tells us, as a removal does";
  EXPECT_EQ(outcome.about_us_group_thread_id, group_thread_id_);
  const auto lines = RemovedLines();
  ASSERT_EQ(lines.size(), 1u) << "one line in the group's chat";
  EXPECT_EQ(lines[0].member_identity, carol.Id());
  EXPECT_EQ(lines[0].removed_by, "") << "who removed us is not known: \"You were removed from the group\"";
}

TEST_F(GroupSettingTest, TheRemovalComingAfterTheStatementAddsNoSecondLine) {
  Join(carol.Id());
  MembershipOutcome first;
  ASSERT_TRUE(ReceiveStatement(5, {bob.Id()}, first));
  ASSERT_EQ(first.about_us, MembershipOutcome::AboutUs::Removed);

  // The owner's removal of us at epoch 5 (member_removed with the statement), and an admin's remove change.
  GroupRosterStatement draft;
  draft.roster_epoch = 5;
  draft.members = {test::Row(alice.Id(), MemberRole::Owner), test::Row(bob.Id())};
  const std::string detail =
      group_roster_sync_codec::WithStatement(
          GroupMembershipCodec::EncodeMemberRemoved(test::kGroupId, carol.Id(), 5, alice.Id()).value(),
          test::SignedStatement(alice, draft))
          .value();
  ThreadMessage removed = GroupMembershipCodec::BuildSystemMessage("direct", GroupMembershipControlType::MemberRemoved,
                                                                   "Member removed", detail, alice.Id())
                              .value();
  MembershipOutcome second;
  ASSERT_TRUE(membership_->Apply(removed, alice.Id(), &second));
  EXPECT_EQ(second.about_us, MembershipOutcome::AboutUs::None);
  EXPECT_EQ(RemovedLines().size(), 1u);
}

TEST_F(GroupSettingTest, OurOwnLeaveFromASiblingIsNoRemoval) {
  Join(carol.Id());
  Hold(carol.Leave(), carol); // our other device left; its leave came ahead of the statement it builds on
  MembershipOutcome outcome;
  ASSERT_TRUE(ReceiveStatement(5, {bob.Id(), carol.Id()}, outcome));
  EXPECT_FALSE(roster_->IsMember(test::kGroupId, carol.Id()).value());
  EXPECT_EQ(outcome.about_us, MembershipOutcome::AboutUs::None);
  EXPECT_TRUE(RemovedLines().empty()) << "the leave's own line says we left";
}

TEST_F(GroupSettingTest, TheOwnersSiblingDevicesSettingFoldsTheChangesHeld) {
  Join(alice.Id());
  Hold(bob.Add(erin.Id()), bob); // a member's add on top of the statement, for the owner to fold
  MembershipOutcome outcome;
  ASSERT_TRUE(ReceiveManaged(outcome));
  EXPECT_EQ(outcome.fold_group_id, std::optional<std::string>(test::kGroupId));
  EXPECT_EQ(outcome.about_us, MembershipOutcome::AboutUs::None);
}

} // namespace
} // namespace pbr

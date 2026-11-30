#include "lib/messaging/GroupMembershipCodec.h"
#include "lib/messaging/GroupE2ePayloadCodec.h"
#include "lib/messaging/GroupTypes.h"
#include "lib/delivery/OutboundMessage.h"
#include "common/thread/ThreadTypes.h"
#include "common/ValueJson.h"

#include <gtest/gtest.h>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

std::string ControlPayload(const std::string& control_type, const std::string& detail) {
  Object payload;
  payload.set("control_type", control_type);
  payload.set("detail", detail);
  return DumpJson(payload);
}

TEST(GroupMembershipCodecTest, InviteRoundTrip) {
  GroupInvitePayload payload;
  payload.group_id = "group:test";
  payload.group_title = "Test Group";
  payload.inviter_identity = "account:alice";
  payload.invitee_identity = "account:bob";
  payload.invite_nonce = "nonce-1";
  payload.roster_epoch = 2;
  payload.actor_role = MemberRole::Owner;

  auto encoded = GroupMembershipCodec::EncodeInvite(payload);
  ASSERT_TRUE(encoded);
  auto decoded = GroupMembershipCodec::DecodeInvite(*encoded);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->group_id, payload.group_id);
  EXPECT_EQ(decoded->invitee_identity, payload.invitee_identity);
  EXPECT_EQ(decoded->roster_epoch, payload.roster_epoch);
}

TEST(GroupMembershipCodecTest, GroupPolicyRoundTrip) {
  GroupPolicy policy;
  policy.preset = GroupPreset::Managed;
  const std::string json = GroupMembershipCodec::EncodeGroupPolicy(policy);
  auto decoded = GroupMembershipCodec::DecodeGroupPolicy(json);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->preset, GroupPreset::Managed);
}

TEST(GroupMembershipCodecTest, BuildInviteChatActions) {
  GroupInvitePayload payload;
  payload.invite_nonce = "nonce-abc";
  payload.inviter_identity = "account:alice";
  const auto actions = GroupMembershipCodec::BuildInviteChatActions(payload);
  ASSERT_EQ(actions.size(), 3u);
  EXPECT_EQ(actions[0].label, "Accept");
  EXPECT_TRUE(actions[2].payload.has_value());
  EXPECT_NE(actions[2].payload->find("block_group_inviter"), std::string::npos);
}

TEST(GroupMembershipCodecTest, InviteResponseRoundTrip) {
  auto encoded = GroupMembershipCodec::EncodeInviteResponse("nonce-1", "group:test");
  ASSERT_TRUE(encoded);
  auto decoded = GroupMembershipCodec::DecodeInviteResponse(*encoded);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->first, "nonce-1");
  EXPECT_EQ(decoded->second, "group:test");
}

TEST(GroupMembershipCodecTest, DecodeInviteResponseFromMessage) {
  auto detail = GroupMembershipCodec::EncodeInviteResponse("nonce-xyz", "group:abc");
  ASSERT_TRUE(detail);
  ThreadMessage message;
  message.content_type = ChatContentType::System;
  message.payload_json = ControlPayload("group_invite_accept", *detail);
  auto decoded = GroupMembershipCodec::DecodeInviteResponseFromMessage(message);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->invite_nonce, "nonce-xyz");
  EXPECT_EQ(decoded->group_id, "group:abc");
  EXPECT_EQ(decoded->control_type, GroupMembershipControlType::GroupInviteAccept);

  message.payload_json = ControlPayload("group_invite_decline", *detail);
  auto declined = GroupMembershipCodec::DecodeInviteResponseFromMessage(message);
  ASSERT_TRUE(declined);
  EXPECT_EQ(declined->control_type, GroupMembershipControlType::GroupInviteDecline);
}

TEST(GroupMembershipCodecTest, InviteRefusedCarriesItsReason) {
  auto detail = GroupMembershipCodec::EncodeInviteRefused("nonce-9", "group:abc", kInviteRefusedGroupFull);
  ASSERT_TRUE(detail);
  ThreadMessage message;
  message.content_type = ChatContentType::System;
  message.payload_json = ControlPayload("group_invite_refused", *detail);
  auto decoded = GroupMembershipCodec::DecodeInviteResponseFromMessage(message);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->control_type, GroupMembershipControlType::GroupInviteRefused);
  EXPECT_EQ(decoded->invite_nonce, "nonce-9");
  EXPECT_EQ(decoded->reason, "group_full");
}

TEST(GroupMembershipCodecTest, OwnerTransferredLeavePreviousRoundTrip) {
  auto encoded = GroupMembershipCodec::EncodeOwnerTransferred("group:g", "account:bob", 4, true);
  ASSERT_TRUE(encoded);
  auto decoded = GroupMembershipCodec::DecodeOwnerTransferred(*encoded);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->group_id, "group:g");
  EXPECT_EQ(decoded->new_owner_identity, "account:bob");
  EXPECT_EQ(decoded->roster_epoch, 4u);
  EXPECT_TRUE(decoded->leave_previous);

  ThreadMessage message;
  message.content_type = ChatContentType::System;
  message.payload_json = ControlPayload("owner_transferred", *encoded);
  auto from_message = GroupMembershipCodec::DecodeOwnerTransferredFromMessage(message);
  ASSERT_TRUE(from_message);
  EXPECT_TRUE(from_message->leave_previous);
}

TEST(GroupMembershipCodecTest, DecodeMemberLeftAndRemoved) {
  auto left_detail = GroupMembershipCodec::EncodeMemberLeft("group:g", "account:bob", 3);
  ASSERT_TRUE(left_detail);
  ThreadMessage left_msg;
  left_msg.content_type = ChatContentType::System;
  left_msg.payload_json = ControlPayload("member_left", *left_detail);
  auto left = GroupMembershipCodec::DecodeMemberLeftFromMessage(left_msg);
  ASSERT_TRUE(left);
  EXPECT_EQ(left->member_identity, "account:bob");
  EXPECT_EQ(left->roster_epoch, 3u);

  auto removed_detail = GroupMembershipCodec::EncodeMemberRemoved("group:g", "account:carol", 5);
  ASSERT_TRUE(removed_detail);
  ThreadMessage removed_msg;
  removed_msg.content_type = ChatContentType::System;
  removed_msg.payload_json = ControlPayload("member_removed", *removed_detail);
  auto removed = GroupMembershipCodec::DecodeMemberRemovedFromMessage(removed_msg);
  ASSERT_TRUE(removed);
  EXPECT_EQ(removed->member_identity, "account:carol");
}

TEST(GroupMembershipCodecTest, OwnerUnreachableActionsAndResolution) {
  const auto actions = GroupMembershipCodec::BuildOwnerUnreachableChatActions("group:g", "account:alice");
  ASSERT_EQ(actions.size(), 3u);
  EXPECT_NE(actions[0].payload->find("fork_group"), std::string::npos);
  EXPECT_NE(actions[1].payload->find("message_group_owner"), std::string::npos);
  EXPECT_NE(actions[2].payload->find("dismiss_owner_advisory"), std::string::npos);

  ThreadMessage message;
  message.content_type = ChatContentType::System;
  Object detail;
  detail.set("group_id", "group:g");
  message.payload_json = ControlPayload("group_owner_unreachable", DumpJson(detail));
  message.chat_actions = actions;
  EXPECT_TRUE(GroupMembershipCodec::IsOwnerUnreachableAdvisory(message));
  EXPECT_FALSE(GroupMembershipCodec::IsOwnerUnreachableResolved(message));
  GroupMembershipCodec::ApplyOwnerUnreachableResolution(message);
  EXPECT_TRUE(message.chat_actions.empty());
  EXPECT_TRUE(GroupMembershipCodec::IsOwnerUnreachableResolved(message));
}

TEST(GroupMembershipCodecTest, ApplyInviteResolutionClearsActions) {
  GroupInvitePayload invite;
  invite.invite_nonce = "nonce-r";
  invite.inviter_identity = "account:alice";
  invite.group_title = "Hike";
  auto detail = GroupMembershipCodec::EncodeInvite(invite);
  ASSERT_TRUE(detail);
  ThreadMessage message;
  message.content_type = ChatContentType::System;
  message.text = "Group invitation: Hike";
  message.payload_json = ControlPayload("group_invite", *detail);
  message.chat_actions = GroupMembershipCodec::BuildInviteChatActions(invite);
  ASSERT_EQ(message.chat_actions.size(), 3u);

  GroupMembershipCodec::ApplyInviteResolution(message, InviteStatus::Accepted, "You joined Hike");
  EXPECT_TRUE(message.chat_actions.empty());
  EXPECT_EQ(message.text, "You joined Hike");
  auto resolution = GroupMembershipCodec::InviteResolutionFromMessage(message);
  ASSERT_TRUE(resolution);
  EXPECT_EQ(*resolution, InviteStatus::Accepted);
}

TEST(GroupE2ePayloadCodecTest, DetectsGroupEnvelope) {
  RelayEnvelope envelope;
  envelope.route.kind = "group";
  EXPECT_TRUE(GroupE2ePayloadCodec::IsGroupEnvelope(envelope));
  envelope.route.kind = "direct";
  EXPECT_FALSE(GroupE2ePayloadCodec::IsGroupEnvelope(envelope));
}

// G018 items 5 and 7: a group copy's plaintext names its group and the sender's roster state, then carries the
// ChatPayload; nothing else is read.
TEST(GroupE2ePayloadCodecTest, ACopysPlaintextNamesItsGroup) {
  const std::vector<uint8_t> payload{0x01, 0x00, 0, 0, 0, 0, 0, 0, 0, 0x02, 'h', 'i'};
  const GroupCopyState state{.statement_epoch = 7, .changes_hash = std::string(64, 'a')};
  auto encoded = GroupE2ePayloadCodec::EncodeCopyPlaintext("group:hike", payload, state);
  ASSERT_TRUE(encoded) << encoded.error().message;
  std::vector<uint8_t> expected{0x02, 0, 0, 0, 0, 0, 0, 0, 10};
  const std::string id = "group:hike";
  expected.insert(expected.end(), id.begin(), id.end());
  const std::vector<uint8_t> epoch{0, 0, 0, 0, 0, 0, 0, 7};
  expected.insert(expected.end(), epoch.begin(), epoch.end());
  const std::vector<uint8_t> hash_length{0, 0, 0, 0, 0, 0, 0, 64};
  expected.insert(expected.end(), hash_length.begin(), hash_length.end());
  expected.insert(expected.end(), state.changes_hash.begin(), state.changes_hash.end());
  const std::vector<uint8_t> length{0, 0, 0, 0, 0, 0, 0, static_cast<uint8_t>(payload.size())};
  expected.insert(expected.end(), length.begin(), length.end());
  expected.insert(expected.end(), payload.begin(), payload.end());
  EXPECT_EQ(*encoded, expected)
      << "version 2, the group id (LenUtf8), the statement epoch (u64), the changes hash (LenUtf8), the ChatPayload";

  auto decoded = GroupE2ePayloadCodec::DecodeCopyPlaintext(*encoded);
  ASSERT_TRUE(decoded) << decoded.error().message;
  EXPECT_EQ(decoded->group_id, "group:hike");
  EXPECT_EQ(decoded->state, state);
  EXPECT_EQ(decoded->chat_payload, payload);

  std::vector<uint8_t> trailing = *encoded;
  trailing.push_back(0);
  EXPECT_FALSE(GroupE2ePayloadCodec::DecodeCopyPlaintext(trailing)) << "bytes after the payload";
  std::vector<uint8_t> other_version = *encoded;
  other_version[0] = 1;
  EXPECT_FALSE(GroupE2ePayloadCodec::DecodeCopyPlaintext(other_version)) << "version 1 (no roster state)";
  EXPECT_FALSE(GroupE2ePayloadCodec::EncodeCopyPlaintext("group:hike", payload, {.changes_hash = "ABC"}))
      << "a hash that is not one";
  EXPECT_FALSE(GroupE2ePayloadCodec::DecodeCopyPlaintext(payload)) << "a bare ChatPayload (a direct message's)";
  EXPECT_FALSE(GroupE2ePayloadCodec::DecodeCopyPlaintext(std::vector<uint8_t>(encoded->begin(), encoded->end() - 1)))
      << "cut short";
  EXPECT_FALSE(GroupE2ePayloadCodec::EncodeCopyPlaintext("", payload)) << "no group";
  EXPECT_FALSE(GroupE2ePayloadCodec::EncodeCopyPlaintext("group:\n", payload)) << "a control character";
  auto bad_id = GroupE2ePayloadCodec::EncodeCopyPlaintext("group:x", payload, state);
  ASSERT_TRUE(bad_id);
  (*bad_id)[9 + 6] = 0x01; // "group:x" becomes "group:" and a control character
  EXPECT_FALSE(GroupE2ePayloadCodec::DecodeCopyPlaintext(*bad_id)) << "a group id that is not plain text";
}

TEST(GroupMembershipCodecTest, GroupDissolvedHasItsOwnWireNameAndIsNotRosterBookkeeping) {
  EXPECT_EQ(GroupMembershipControlTypeToWire(GroupMembershipControlType::GroupDissolved), "group_dissolved");
  EXPECT_EQ(GroupMembershipControlTypeFromWire("group_dissolved"), GroupMembershipControlType::GroupDissolved);
  EXPECT_FALSE(IsGroupRosterSyncControl(GroupMembershipControlType::GroupDissolved)) << "it rides the chat stream";

  auto detail = GroupMembershipCodec::EncodeGroupDissolved("group:hike", "account:alice");
  ASSERT_TRUE(detail);
  auto message = GroupMembershipCodec::BuildSystemMessage("t1", GroupMembershipControlType::GroupDissolved,
                                                          "Group dissolved", *detail, "account:alice");
  ASSERT_TRUE(message);
  EXPECT_EQ(GroupMembershipCodec::ControlTypeFromMessage(*message), GroupMembershipControlType::GroupDissolved);
  EXPECT_EQ(GroupMembershipControlTypeFromWire("group_dissolved_sibling"),
            GroupMembershipControlType::GroupDissolvedSibling);
}

// G022: an invite made during a call carries `context: call` and the call id; other invites carry neither.
TEST(GroupMembershipCodecTest, InviteMadeInACallRoundTrips) {
  GroupInvitePayload payload;
  payload.group_id = "group:call";
  payload.group_title = "Ann, Bo, Cy";
  payload.inviter_identity = "account:ann";
  payload.invitee_identity = "account:cy";
  payload.invite_nonce = "nonce-call";
  payload.roster_epoch = 1;
  payload.context = kGroupInviteContextLiveSession;
  payload.call_id = "call:abc";

  auto encoded = GroupMembershipCodec::EncodeInvite(payload);
  ASSERT_TRUE(encoded);
  auto json = TryParseObject(*encoded);
  ASSERT_TRUE(json);
  EXPECT_EQ(json->getString("context").value_or(""), "call");
  EXPECT_EQ(json->getString("call_id").value_or(""), "call:abc");
  auto decoded = GroupMembershipCodec::DecodeInvite(*encoded);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->context, kGroupInviteContextLiveSession);
  EXPECT_EQ(decoded->call_id, "call:abc");
  EXPECT_TRUE(decoded->MadeInLiveSession());

  GroupInvitePayload plain = payload;
  plain.context.clear();
  plain.call_id.clear();
  auto plain_encoded = GroupMembershipCodec::EncodeInvite(plain);
  ASSERT_TRUE(plain_encoded);
  auto plain_json = TryParseObject(*plain_encoded);
  ASSERT_TRUE(plain_json);
  EXPECT_FALSE(plain_json->getString("context")) << "additive: an ordinary invite is written as before";
  EXPECT_FALSE(plain_json->getString("call_id"));
  auto plain_decoded = GroupMembershipCodec::DecodeInvite(*plain_encoded);
  ASSERT_TRUE(plain_decoded);
  EXPECT_FALSE(plain_decoded->MadeInLiveSession());
}

// G022: the first line of a group made in a call says so (`context` on the local member_joined).
TEST(GroupMembershipCodecTest, MemberJoinedKeepsTheCallContext) {
  GroupMembershipCodec::MemberJoinedPayload joined;
  joined.group_id = "group:call";
  joined.member_identity = "account:ann";
  joined.role = MemberRole::Owner;
  joined.roster_epoch = 1;
  joined.context = kGroupInviteContextLiveSession;
  auto encoded = GroupMembershipCodec::EncodeMemberJoined(joined);
  ASSERT_TRUE(encoded);
  auto decoded = GroupMembershipCodec::DecodeMemberJoined(*encoded);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->context, kGroupInviteContextLiveSession);
  auto ordinary = GroupMembershipCodec::DecodeMemberJoined(
      *GroupMembershipCodec::EncodeMemberJoined("group:x", "account:ann", MemberRole::Owner, 1));
  ASSERT_TRUE(ordinary);
  EXPECT_TRUE(ordinary->context.empty());
}

// The invitation is the one membership event its reader hears of in the direct chat (preview, unread, notice): its send
// wakes the invitee, and our preview shows it. Accepts, declines, joins, renames, removals ride the same chat silently —
// the rule the receiver hides them by.
TEST(GroupMembershipCodecTest, OnlyTheInvitationWakesItsReader) {
  using Type = GroupMembershipControlType;
  for (const Type type : {Type::GroupInvite, Type::GroupInviteAccept, Type::GroupInviteDecline, Type::MemberJoined,
                          Type::MemberRemoved, Type::GroupRenamed, Type::GroupInviteRefused, Type::GroupDissolved}) {
    const std::string payload = ControlPayload(GroupMembershipControlTypeToWire(type), "{}");
    const SendRelayOptions options = GroupMembershipCodec::DirectSendOptions(type, payload, "account:ann");
    const bool invite = type == Type::GroupInvite;
    EXPECT_EQ(options.content_type, std::optional<ChatContentType>(ChatContentType::System));
    EXPECT_EQ(options.payload_json, std::optional<std::string>(payload));
    EXPECT_EQ(options.sender_contact_id, std::optional<std::string>("account:ann"));
    EXPECT_EQ(options.update_preview, invite) << GroupMembershipControlTypeToWire(type);

    ThreadMessage sent;
    sent.id = "m";
    sent.content_type = ChatContentType::System;
    sent.payload_json = payload;
    EXPECT_EQ(RaisesWakePush(sent, options), invite) << GroupMembershipControlTypeToWire(type);
    EXPECT_EQ(GroupMembershipCodec::IsHiddenInDirectThread(sent), !invite) << "the receiver's rule agrees";
  }
}

} // namespace
} // namespace pbr

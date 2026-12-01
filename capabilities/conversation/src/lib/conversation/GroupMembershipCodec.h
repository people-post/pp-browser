#pragma once

#include "lib/conversation/GroupTypes.h"
#include "common/thread/ThreadTypes.h"
#include "lib/delivery/SendRelayOptions.h"

#include "common/Error.h"
#include "common/Value.h"

#include <optional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/** Encode/decode group membership system payloads (detail JSON in ChatPayload). */
class GroupMembershipCodec {
public:
  static Roe<std::string> EncodeInvite(const GroupInvitePayload& payload);
  static Roe<GroupInvitePayload> DecodeInvite(const std::string& detail_json);

  static Roe<std::string> EncodeInviteResponse(const std::string& invite_nonce, const std::string& group_id);
  static Roe<std::pair<std::string, std::string>> DecodeInviteResponse(const std::string& detail_json);
  /** `group_invite_refused` (G014): `{ group_id, invite_nonce, reason }`. */
  static Roe<std::string> EncodeInviteRefused(const std::string& invite_nonce, const std::string& group_id,
                                              const std::string& reason);
  struct InviteResponsePayload {
    std::string invite_nonce;
    std::string group_id;
    GroupMembershipControlType control_type = GroupMembershipControlType::GroupInviteAccept;
    /** A refusal's reason (`group_full`); empty for an accept or decline. */
    std::string reason;
  };
  static Roe<InviteResponsePayload> DecodeInviteResponseFromMessage(const ThreadMessage& message);

  struct MemberJoinedEntry {
    std::string member_identity;
    MemberRole role = MemberRole::Member;
    /**
     * The member's card as the owner keeps it (CarriedCardJson), so members key each other with no
     * lookup. Unchecked here: the receiver keeps it only for `member_identity`, once it proves itself.
     */
    std::optional<Object> card;
  };
  struct MemberJoinedPayload {
    std::string group_id;
    std::string member_identity;
    MemberRole role = MemberRole::Member;
    uint64_t roster_epoch = 0;
    /** Optional full roster snapshot (G006 late-joiner backfill). Empty = primary member only. */
    std::vector<MemberJoinedEntry> members;
    /** G019 5: who brought them in (the inviter); the line reads "Alice added Carol". Empty: not said. */
    std::string added_by;
    /** G021: `added_by` let them in by their invite link (the line reads "Carol joined by Alice's link"). */
    bool by_link = false;
    /**
     * G019: the invite this join answers, on the copy the inviter sends the newcomer (the join bundle): the newcomer
     * takes it only for an invite of its own from that sender.
     */
    std::string invite_nonce;
    /**
     * G022: `call` on a group's first line (local, never sent) when the group was made during a call: the line reads
     * "Group made during a call". Empty otherwise.
     */
    std::string context;
  };

  static Roe<std::string> EncodeMemberJoined(const std::string& group_id, const std::string& member_identity,
                                             MemberRole role, uint64_t roster_epoch);
  /** Encode member_joined; optional `members` is a full active-roster snapshot for late joiners. */
  static Roe<std::string> EncodeMemberJoined(const MemberJoinedPayload& payload);
  /** The same member_joined with no cards: what is stored once they are kept. */
  static Roe<std::string> WithoutCards(MemberJoinedPayload payload);
  static Roe<std::string> EncodeMemberLeft(const std::string& group_id, const std::string& member_identity,
                                           uint64_t roster_epoch);
  /** `removed_by`: who removed them (G020: the owner or an admin), shown in the line; empty: not said. */
  static Roe<std::string> EncodeMemberRemoved(const std::string& group_id, const std::string& member_identity,
                                              uint64_t roster_epoch, const std::string& removed_by = {});
  static Roe<std::string> EncodeOwnerTransferred(const std::string& group_id, const std::string& new_owner_identity,
                                                 uint64_t roster_epoch, bool leave_previous = false);

  struct MemberLeftPayload {
    std::string group_id;
    std::string member_identity;
    uint64_t roster_epoch = 0;
  };
  struct MemberRemovedPayload {
    std::string group_id;
    std::string member_identity;
    uint64_t roster_epoch = 0;
    /** G020: who removed them (`by`); empty when the event does not say. */
    std::string removed_by;
  };
  struct OwnerTransferredPayload {
    std::string group_id;
    std::string new_owner_identity;
    uint64_t roster_epoch = 0;
    bool leave_previous = false;
  };

  static Roe<MemberJoinedPayload> DecodeMemberJoined(const std::string& detail_json);
  static Roe<MemberJoinedPayload> DecodeMemberJoinedFromMessage(const ThreadMessage& message);
  static Roe<MemberLeftPayload> DecodeMemberLeft(const std::string& detail_json);
  static Roe<MemberLeftPayload> DecodeMemberLeftFromMessage(const ThreadMessage& message);
  static Roe<MemberRemovedPayload> DecodeMemberRemoved(const std::string& detail_json);
  static Roe<MemberRemovedPayload> DecodeMemberRemovedFromMessage(const ThreadMessage& message);
  static Roe<OwnerTransferredPayload> DecodeOwnerTransferred(const std::string& detail_json);
  static Roe<OwnerTransferredPayload> DecodeOwnerTransferredFromMessage(const ThreadMessage& message);

  /** G017: the owner made `member_identity` an admin or a member again (the owner-signed roster rides it too). */
  struct MemberRoleChangedPayload {
    std::string group_id;
    std::string member_identity;
    MemberRole role = MemberRole::Member;
    uint64_t roster_epoch = 0;
  };
  static Roe<std::string> EncodeMemberRoleChanged(const MemberRoleChangedPayload& payload);
  static Roe<MemberRoleChangedPayload> DecodeMemberRoleChanged(const std::string& detail_json);
  static Roe<MemberRoleChangedPayload> DecodeMemberRoleChangedFromMessage(const ThreadMessage& message);
  /** G017: the owner set the group Open or Managed (the owner-signed roster rides it too). */
  struct GroupPresetChangedPayload {
    std::string group_id;
    GroupPreset preset = GroupPreset::Open;
    uint64_t roster_epoch = 0;
  };
  static Roe<std::string> EncodeGroupPresetChanged(const GroupPresetChangedPayload& payload);
  static Roe<GroupPresetChangedPayload> DecodeGroupPresetChanged(const std::string& detail_json);
  static Roe<GroupPresetChangedPayload> DecodeGroupPresetChangedFromMessage(const ThreadMessage& message);

  static Roe<std::string> EncodeGroupRenamed(const std::string& group_id, const std::string& title,
                                             uint64_t roster_epoch, uint64_t title_version);
  struct GroupRenamedPayload {
    std::string group_id;
    std::string title;
    uint64_t roster_epoch = 0;
    uint64_t title_version = 0;
  };
  static Roe<GroupRenamedPayload> DecodeGroupRenamed(const std::string& detail_json);
  static Roe<GroupRenamedPayload> DecodeGroupRenamedFromMessage(const ThreadMessage& message);
  static Roe<std::string> EncodeGroupForked(const GroupForkPayload& payload);
  /**
   * The group's own "dissolved" line (G016): `{ group_id, owner }`, no signature. The wire form is the owner-signed
   * roster (`group_roster_sync_codec::EncodeStatement`); this is what the group's chat keeps.
   */
  static Roe<std::string> EncodeGroupDissolved(const std::string& group_id, const std::string& owner_identity);

  static Roe<ThreadMessage> BuildSystemMessage(const std::string& thread_id, GroupMembershipControlType type,
                                               const std::string& display_text, const std::string& detail_json,
                                               const std::string& sender_contact_id);

  static std::vector<TranscriptChatAction> BuildInviteChatActions(const GroupInvitePayload& invite);
  static std::vector<TranscriptChatAction> BuildOwnerUnreachableChatActions(const std::string& group_id,
                                                                            const std::string& owner_identity);
  /** Mark an invite system message as accepted/declined/blocked; clears chat_actions. */
  static void ApplyInviteResolution(ThreadMessage& message, InviteStatus status, const std::string& status_text);
  static std::optional<InviteStatus> InviteResolutionFromMessage(const ThreadMessage& message);

  /** Local advisory card: owner unreachable (payload control_type=group_owner_unreachable). */
  static bool IsOwnerUnreachableAdvisory(const ThreadMessage& message);
  static void ApplyOwnerUnreachableResolution(ThreadMessage& message);
  static bool IsOwnerUnreachableResolved(const ThreadMessage& message);

  static std::optional<GroupMembershipControlType> ControlTypeFromMessage(const ThreadMessage& message);
  /**
   * A membership event stored in a direct thread: it travels there (the signed roster and the cards ride on it)
   * but it is not something to read in that chat — the group thread has its own line. Every control type
   * except the invitation itself, which is the one card the invitee answers in the direct chat.
   */
  static bool IsHiddenInDirectThread(const ThreadMessage& message);
  /**
   * Whether a membership event of `type` is news to its reader in the direct chat it travels in (preview, unread,
   * notice, and the push its send wakes them with): the invitation only — the rest is hidden there.
   */
  static bool IsNewsInDirectThread(GroupMembershipControlType type);
  /**
   * How a membership event of `type` is sent to the direct chat it travels in (`payload_json`: its system payload;
   * `sender`: our account): a system row, in our preview and waking its reader only when it is news there.
   */
  static SendRelayOptions DirectSendOptions(GroupMembershipControlType type, std::string payload_json,
                                            const std::string& sender);
  static Roe<GroupInvitePayload> DecodeInviteFromMessage(const ThreadMessage& message);

  static Roe<GroupPolicy> DecodeGroupPolicy(const std::string& policy_json);
  static std::string EncodeGroupPolicy(const GroupPolicy& policy);
};

} // namespace pbr

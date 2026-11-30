#pragma once

#include "lib/conversation/GroupMembershipCodec.h"
#include "lib/conversation/GroupRosterStatement.h"
#include "lib/conversation/IGroupRosterStore.h"
#include "common/thread/IThreadStore.h"

#include "common/Error.h"

#include <optional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/** What an accept of an invite this device sent asks of it (G019). */
enum class InviteAccepted : uint8_t {
  /** Accepted before: applied once (a member removed since, or one who left, needs a new invite). */
  Already,
  /** We own the group: the member is in now, added by us, roster epoch + 1 — publish member_joined. */
  Added,
  /**
   * We invited as a member or admin: nothing written yet — sign the `add` (G018) and send it
   * (GroupMembershipWorkflow::AdmitInvitee), which marks the invite accepted.
   */
  SignAdd,
};

/**
 * Inviter-side (G019): an invite this device issued (`outbound`) for `group_id`, accepted by its
 * invitee before it expired, in a group with room (G014: else `kGroupFullError`). As the owner the
 * member is added now (`Added`); as a member or admin who may still invite under the preset
 * (GroupAllows, else `kGroupInviteNotAllowedError`) the add is ours to sign (`SignAdd`).
 */
Roe<InviteAccepted> ApplyInviteAcceptToRoster(IGroupRosterStore& roster, const std::string& invite_nonce,
                                              const std::string& member_identity, const std::string& group_id,
                                              const std::string& local_identity, int64_t now_ms);
/** Owner-side: clear a pending invite this device issued (invitee was never an encrypt target). */
Roe<void> ApplyInviteDeclineToRoster(IGroupRosterStore& roster, const std::string& invite_nonce,
                                     const std::string& member_identity, const std::string& group_id);

/**
 * Apply owner-signed member_joined. Actor must be current owner; roster_epoch must be > local.
 * This is the peer-facing membership commit (G006).
 */
Roe<void> ApplyMemberJoinedToRoster(IGroupRosterStore& roster, const GroupMembershipCodec::MemberJoinedPayload& payload,
                                    const std::string& actor_identity);

/**
 * Apply owner_transferred (optionally leave_previous). Actor must be current owner;
 * roster_epoch must be strictly greater than local.
 */
Roe<void> ApplyOwnerTransferredToRoster(IGroupRosterStore& roster,
                                        const GroupMembershipCodec::OwnerTransferredPayload& payload,
                                        const std::string& actor_identity);

/**
 * Apply member_removed. Actor must be current owner; roster_epoch must be strictly greater than local.
 */
Roe<void> ApplyMemberRemovedToRoster(IGroupRosterStore& roster,
                                     const GroupMembershipCodec::MemberRemovedPayload& payload,
                                     const std::string& actor_identity);

/**
 * Apply an owner-signed group_renamed: the actor must be the owner, and the rename must be newer
 * than the title we hold (`title_version`) — a late or re-delivered rename does not bring an old
 * title back. True when the title changed.
 */
Roe<bool> ApplyGroupRenamedToRoster(IGroupRosterStore& roster, const GroupMembershipCodec::GroupRenamedPayload& payload,
                                    const std::string& actor_identity);

/** What ending a group did (G016). */
struct GroupDissolvedApplied {
  /** The group ended here now; false for a group we are not in or one already over (nothing changed). */
  bool applied = false;
  /** The pending invites to or from the group, now void. */
  std::vector<PendingGroupInvite> voided_invites;
};

/**
 * End a group in the roster in one transaction (G016): empty its roster, drop the send target, void its pending
 * invites, mark it dissolved at `roster_epoch` (at least ours) under `owner_identity`, hold `statement_json` (the
 * owner-signed dissolve) to answer member checks, and record `sends` still to make. For the owner's own device,
 * which needs no statement to believe itself. A group we do not hold, or one already dissolved, is left alone
 * (`applied` false).
 */
Roe<GroupDissolvedApplied> EndGroupInRoster(IGroupRosterStore& roster, const std::string& group_id,
                                            const std::string& owner_identity, uint64_t roster_epoch,
                                            const std::string& statement_json = {},
                                            const std::vector<PendingGroupSend>& sends = {});

/**
 * Apply a dissolve statement (G016) however it reached us — the owner's DM, a member's answer to our member check,
 * the owner's other device. The same authority as any owner statement: it verifies for the owner we know (or one the
 * chain hands the group to), is not older than our roster, and its owner has not handed the group on by then
 * (against the transfers we hold and the statement's own: a former owner and a stale chain lose, A to B to A wins).
 * A group we are not in, or one already dissolved, is left alone (`applied` false); a statement that does not hold is
 * an error. The statement is held to answer member checks.
 */
Roe<GroupDissolvedApplied> ApplyDissolvedStatement(IGroupRosterStore& roster, const GroupRosterStatement& statement,
                                                   const std::string& local_identity);

/** `ApplyDissolvedStatement` for the owner's DM: the sender, `actor_identity`, must also be the owner it names. */
Roe<GroupDissolvedApplied> ApplyGroupDissolvedToRoster(IGroupRosterStore& roster, const GroupRosterStatement& statement,
                                                       const std::string& actor_identity,
                                                       const std::string& local_identity);

/**
 * The group's chat gets its one "dissolved" line (G016) unless it has it; true thread id when added, nullopt when
 * the chat is gone or already says so. A redelivery after a crash between ending the group and the line adds it.
 */
Roe<std::optional<std::string>> EnsureDissolvedLine(IThreadStore& store, const std::string& group_id,
                                                    const std::string& owner_identity,
                                                    const std::string& sender_identity);

} // namespace pbr

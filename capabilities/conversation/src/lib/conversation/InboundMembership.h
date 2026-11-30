#pragma once

// The receive pipeline's membership step (G007, G012–G020): a received group membership control — an invite and its
// answers, a join bundle, a signed change, the owner's statement, a transfer, a removal, a rename, a role or preset,
// a dissolve — applied to the group's roster and lines here, and what it leaves the caller to send; a group copy's
// roster state, and which groups a copy's sender shares with us.

#include "common/chat/RelayEnvelope.h"
#include "common/thread/IThreadStore.h"
#include "common/thread/ThreadTypes.h"
#include "lib/conversation/GroupChange.h"
#include "lib/conversation/GroupCopyState.h"
#include "lib/conversation/GroupMembershipCodec.h"
#include "lib/conversation/GroupRosterStatement.h"
#include "lib/conversation/GroupRosterSync.h"
#include "lib/conversation/IGroupRosterStore.h"
#include "lib/delivery/DeliveryNotice.h"
#include "lib/delivery/InboundSender.h"
#include "lib/delivery/LocalKeys.h"
#include "common/Error.h"
#include "common/Module.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

class GroupInviteGate;

/** What an applied membership control (or a group copy's roster state) leaves the caller to show and to send. */
struct MembershipOutcome {
  /**
   * When true, MeshDelivery must not bump thread preview/unread or fire OS notices
   * (call MediaKey / SFU / mid-call roster, etc.).
   */
  bool suppress_inbox_chrome = false;
  /**
   * An event in a group that is about this account (it was removed; its accept met a full group): the GROUP thread
   * counts it unread and notifies, though the direct message that carried it stays quiet. Other people's joins,
   * leaves and renames are not.
   */
  enum class AboutUs { None, Removed, GroupFull };
  AboutUs about_us = AboutUs::None;
  std::string about_us_group_thread_id;
  /**
   * When set, the local user (owner) should publish owner-signed member_joined after ingest.
   * Filled on successful group_invite_accept apply.
   */
  std::optional<std::string> publish_member_joined_group_id;
  /** G014: an accept came when the group was full — the owner tells the invitee (`group_invite_refused`). */
  std::optional<std::string> refuse_invite_group_id;
  std::string refuse_invite_nonce;
  std::string refuse_invite_member;
  /** Why (`group_full`, or `group_dissolved` for an accept that came after the owner ended the group, G016). */
  std::string refuse_invite_reason;
  std::optional<std::string> publish_member_joined_member_identity;
  uint64_t publish_member_joined_epoch = 0;
  /** The invite the accept answered (the join bundle names it, G019). */
  std::string publish_member_joined_invite_nonce;
  /**
   * G019: an accept of the invite `admit_invite_nonce` we sent as a member or admin — sign the `add` of `admit_member`
   * and send it (GroupMembershipWorkflow::AdmitInvitee).
   */
  std::optional<std::string> admit_group_id;
  std::string admit_invite_nonce;
  std::string admit_member;
  /** G018 item 4: we own this group and hold changes on top of its statement — fold them (debounced). */
  std::optional<std::string> fold_group_id;
  /**
   * G018 item 5: a group copy's sender holds a newer roster than ours (a newer statement, or other changes) — ask it
   * (`catch_up_ask`) for what we lack. At most once per group per CatchUpLimiter::kCatchUpGapMs.
   */
  std::optional<std::string> catch_up_group_id;
  std::string catch_up_ask;
  /** G012: we are this group's new owner; sign its roster with the transfer we were handed. */
  std::optional<std::string> took_ownership_group_id;
  std::optional<GroupOwnerTransfer> took_ownership_transfer;
  /**
   * G016: a `group_dissolved` ended a group we are in just now. The group's chat (this thread) gets the one
   * notice — unread count, preview, an OS notice if away — and the DM that carried it none (`suppress_inbox_chrome`).
   */
  std::optional<std::string> dissolved_group_thread_id;
  /** G016: invites to the dissolved group, now void: (inviter, nonce) — the invite cards in the DMs to close. */
  std::vector<std::pair<std::string, std::string>> voided_invite_cards;
  /** A newer invite from the same inviter to the same group replaced these: (inviter, nonce), their cards to close. */
  std::vector<std::pair<std::string, std::string>> superseded_invite_cards;
  /** G013: a group message arrived while our check went unanswered — ask again (its sender is online). */
  std::optional<std::string> restart_roster_check_group_id;
};

/**
 * The membership step of the receive pipeline: over the thread store (the group's chat and its lines), the group
 * rosters, the sender check's kept cards and card hooks (a change's signer), this device's account and the invite
 * gate. The pipeline owns one; its hook may be set at any time (an unset one is not called).
 */
class InboundMembership : public Module {
public:
  InboundMembership(IThreadStore& store, IGroupRosterStore& group_roster, const InboundSender& sender,
                    const LocalKeys& local_keys, GroupInviteGate* invite_gate = nullptr);

  /**
   * Another member as the group owner's roster (member_joined) gives them: their card — keep it if it
   * proves itself (docs/contracts/ACCOUNT_CARD.md).
   */
  void SetOnRosterMember(std::function<void(const GroupMembershipCodec::MemberJoinedEntry&)> callback) {
    on_roster_member_ = std::move(callback);
  }

  /** A group membership control: it applies out of order — even when the 1:1 seq stream is SoftCompromised. */
  static bool Applies(const ThreadMessage& message);
  /** An invite refused for want of a contact is told to the user apart from other membership failures. */
  static ReceiveFailure FailureOf(const Error& error);

  /**
   * A membership control from `actor_identity` (its verified sender), applied: the roster, the group's lines, what
   * the caller is left to do (`outcome`, may be null). Events for groups we have left are ignored. A message that is
   * no membership control changes nothing. The message may change: what is stored keeps no cards, an invite gets
   * its actions.
   */
  Roe<void> Apply(ThreadMessage& message, const std::string& actor_identity, MembershipOutcome* outcome) const;
  /** G018 item 5: a copy whose sender holds a newer roster than ours asks for a catch-up (rate-limited). */
  void NoteCopyState(const std::string& group_id, const GroupCopyState& theirs, const std::string& sender,
                     MembershipOutcome& outcome);

  /** The groups `sender` and we are both on this device's roster of (a group copy names its group only inside). */
  std::vector<std::string> GroupsSharedWith(const std::string& sender, const std::string& local_account) const;
  /**
   * Which of `candidates` a group record's stream id is the pair's stream of (G018 item 7) — a hint only (the
   * stream id is not signed): which chat to tell of a copy we could not read, which group a missing copy was for.
   */
  static std::optional<std::string> GroupOfStream(const RelayEnvelope& envelope,
                                                  const std::vector<std::string>& candidates,
                                                  const std::string& local_account);

private:
  /** G014 invitee side: the owner refused our accept (the group was full) — drop the group we made on accept. */
  Roe<void> ApplyInviteRefused(const ThreadMessage& message, const std::string& actor_identity,
                               const std::string& local_account, MembershipOutcome* outcome) const;
  /**
   * G012: keep the owner-signed roster a roster event carries, when it verifies and is newer, and recompute the
   * roster over it (G018, group_roster_sync::ApplyView).
   */
  void KeepCarriedStatement(const ThreadMessage& message, const std::string& local_account,
                            MembershipOutcome* outcome) const;
  /**
   * After a recompute (G018): the lines for the changes that count now; when a change took us out, the group goes
   * read-only here (removed, G020 3); when we own the group and hold changes, the owner folds them.
   */
  void FinishView(const std::string& group_id, group_roster_sync::GroupViewApplied& applied,
                  const std::string& local_account, MembershipOutcome* outcome) const;
  /** G020 3: we were removed from the group — read-only here, no send target. */
  void MarkRemovedHere(const std::string& group_id) const;
  /**
   * G018: a member's or admin's signed change (`group_change`), from a member: kept when it proves itself (or no card
   * lists its device yet: kept, and the card asked for), the roster recomputed, its line written.
   */
  Roe<void> ApplyGroupChange(ThreadMessage& message, const std::string& actor_identity,
                             const std::string& local_account, MembershipOutcome* outcome) const;
  /**
   * G019: the newcomer an `add` brought in (its card and route ride the `group_change`): kept once the add counts
   * here; the stored copy keeps no card.
   */
  void KeepChangeNewcomer(ThreadMessage& message, const GroupChange& change, const std::string& local_account) const;
  /**
   * G019, the newcomer's side: the join bundle (`member_joined` naming us) from the inviter of an invite we accepted —
   * the owner's statement (verified for the owner the invite named), the changes it carries (each proving itself), the
   * roster computed from them, which must have us; then the members' cards and routes for those it lists. Nothing in
   * it is taken on the inviter's word.
   */
  Roe<void> ApplyJoinBundle(ThreadMessage& message, const GroupMembershipCodec::MemberJoinedPayload& joined,
                            const std::string& actor_identity, const std::string& local_account,
                            MembershipOutcome* outcome) const;
  /**
   * A member_joined's cards and routes, kept for the members `listed` says the roster has (never on the sender's word
   * alone); the stored copy keeps none.
   */
  void KeepBundleCards(ThreadMessage& message, const GroupMembershipCodec::MemberJoinedPayload& joined,
                       const std::string& local_account, const std::function<bool(const std::string&)>& listed) const;
  /** The accept of an invite this device sent (owner, member or admin, G019). */
  Roe<void> ApplyInviteAccepted(const GroupMembershipCodec::InviteResponsePayload& response,
                                const std::string& actor_identity, const std::string& local_account,
                                MembershipOutcome* outcome) const;
  /**
   * G017: the owner made a member admin (or member again), or set the preset. The owner-signed roster it carries is
   * what applies (KeepAndCatchUp); the event, refused unless it agrees with that roster, is the group chat's line. A
   * roster that no longer lists us removes us as a removal does (`outcome`'s about_us).
   */
  Roe<void> ApplyGroupSettingChanged(const ThreadMessage& message, GroupMembershipControlType kind,
                                     const std::string& actor_identity, const std::string& local_account,
                                     MembershipOutcome* outcome) const;
  /**
   * G012: a group_roster_statement from the owner. (The member check's request and reply ride the control
   * lane: MakeGroupRosterSyncFamily.)
   */
  Roe<void> ApplyRosterStatement(const ThreadMessage& message, const std::string& actor_identity,
                                 const std::string& local_account, MembershipOutcome* outcome) const;
  /** G016: the owner ended a group we are in — empty its roster, mark it dissolved, keep its chat with one line. */
  Roe<void> ApplyGroupDissolved(const ThreadMessage& message, const std::string& actor_identity,
                                const std::string& local_account, MembershipOutcome* outcome) const;

  IThreadStore& store_;
  IGroupRosterStore& group_roster_;
  /** The pipeline's sender check: the kept cards a change's signer is checked with, and its card hooks. */
  const InboundSender& sender_;
  const LocalKeys& local_keys_;
  GroupInviteGate* invite_gate_ = nullptr;
  std::function<void(const GroupMembershipCodec::MemberJoinedEntry&)> on_roster_member_;
  group_roster_sync::CatchUpLimiter catch_up_limiter_;
};

} // namespace pbr

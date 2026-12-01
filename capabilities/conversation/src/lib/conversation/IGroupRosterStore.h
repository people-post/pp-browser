#pragma once

#include "lib/conversation/GroupTypes.h"

#include "common/Error.h"

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * A control message still to go to one recipient when a group ended (G016): the dissolve to a member, a refusal to an
 * invitee. Written in the same transaction that ends the group, so a crash or an offline start loses neither; a row
 * goes once its copy has reached the outbox.
 */
struct PendingGroupSend {
  std::string group_id;
  std::string recipient;
  /** Wire `control_type`: `group_dissolved` or `group_invite_refused`. */
  std::string control_type;
  std::string detail_json;
  std::string display;
};

/** What ends a group in one transaction (G016). */
struct GroupEnding {
  std::string owner_identity;
  uint64_t roster_epoch = 0;
  /** The owner-signed dissolve, held to answer member checks; empty when the owner never signed one (solo). */
  std::string statement_json;
  std::vector<PendingGroupSend> sends;
};

/**
 * A roster change (G018) this device holds and the owner has not folded yet, as received: the change's JSON
 * (GroupChange.h), its signer's card when it carried one. Not in the account locker: a restored device gets the
 * changes from the member check (G013).
 */
struct StoredGroupChange {
  std::string group_id;
  /** group_change::Id. */
  std::string change_id;
  std::string change_json;
  int64_t received_at = 0;
  /** The group's chat has its line for it (written once, when it first counted). */
  bool line_shown = false;
};

/** A change to a group's metadata or roster, as the store saw it. */
struct GroupRosterChange {
  std::string group_id;
  /** A member taken off the roster (left, removed, or dropped by a roster check); empty: no one was. */
  std::string member_gone;
  /** The group ended (G016): its roster is empty, nobody is in it. */
  bool ended = false;
};

/**
 * Where a device keeps its groups (CR024): metadata, rosters, invites, the sends a dissolve still owes, and each
 * group's numbering (its send target, its members' pair numbering). The app's storage keeps them; tests use an
 * in-memory one.
 */
class IGroupRosterStore {
public:
  virtual ~IGroupRosterStore() = default;

  /**
   * Hold across a read-then-write of a group's roster or metadata (an epoch bump, an inbound
   * membership event): those run on several workers at once — two accepts in one inbox poll — and
   * each would bump the epoch from the same value. One lock for every profile: cheap and rare.
   * Recursive: an owner's change holds it across its read and the apply that takes it too.
   */
  [[nodiscard]] static std::unique_lock<std::recursive_mutex> LockForUpdate();

  /**
   * Called after any change to a group's metadata or roster (the account locker is republished on it; a group call
   * drops who is gone). On the writer's thread, maybe under LockForUpdate: post, do not block.
   */
  virtual void SetOnChanged(std::function<void(const GroupRosterChange& change)> on_changed) = 0;

  virtual Roe<void> UpsertMetadata(const GroupMetadata& metadata) const = 0;
  virtual Roe<std::optional<GroupMetadata>> LoadMetadata(const std::string& group_id) const = 0;
  /** Every group this profile holds (the account locker carries them). */
  virtual Roe<std::vector<std::string>> ListGroupIds() const = 0;

  virtual Roe<void> UpsertMember(const std::string& group_id, const GroupRosterMember& member) const = 0;
  virtual Roe<void> RemoveMember(const std::string& group_id, const std::string& member_identity) const = 0;
  virtual Roe<std::vector<GroupRosterMember>> ListMembers(const std::string& group_id) const = 0;
  virtual Roe<std::optional<GroupRosterMember>> FindMember(const std::string& group_id,
                                                           const std::string& member_identity) const = 0;
  virtual Roe<bool> IsMember(const std::string& group_id, const std::string& member_identity) const = 0;

  virtual Roe<void> UpsertPendingInvite(const PendingGroupInvite& invite) const = 0;
  virtual Roe<std::optional<PendingGroupInvite>> LoadPendingInvite(const std::string& invite_nonce) const = 0;
  virtual Roe<void> UpdateInviteStatus(const std::string& invite_nonce, InviteStatus status) const = 0;
  /** Inbound pending invites only: the ones we sent do not count against the received cap. */
  virtual Roe<size_t> CountPendingInvitesSince(int64_t since_ms) const = 0;
  /** Marks this group's live outbound invites to one identity expired (it was removed). */
  virtual Roe<void> ExpireOutboundInvitesTo(const std::string& group_id, const std::string& invitee_identity) const = 0;
  /** Marks this group's pending invites received from one inviter expired (a newer one came); returns them. */
  virtual Roe<std::vector<PendingGroupInvite>> ExpireInboundInvitesFrom(const std::string& group_id,
                                                                        const std::string& inviter_identity) const = 0;
  /** Voids every pending invite to or from this group (it was dissolved, G016); returns the ones voided. */
  virtual Roe<std::vector<PendingGroupInvite>> ExpirePendingInvitesOf(const std::string& group_id) const = 0;
  /**
   * G016: end the group in ONE transaction — roster emptied, send target dropped, pending invites voided, metadata
   * `dissolved` (owner, epoch raised to at least `ending.roster_epoch`, `statement_json` held) and `ending.sends`
   * recorded — so a crash leaves all of it or none. Nullopt (nothing changed) when the group is unknown or already
   * dissolved; else the invites voided.
   */
  virtual Roe<std::optional<std::vector<PendingGroupInvite>>> EndGroup(const std::string& group_id,
                                                                       const GroupEnding& ending) const = 0;
  /** The sends still to make, for one group or (empty `group_id`) all. */
  virtual Roe<std::vector<PendingGroupSend>> ListPendingSends(const std::string& group_id = {}) const = 0;
  /** One send done: its copy reached the outbox. */
  virtual Roe<void> DeletePendingSend(const PendingGroupSend& send) const = 0;
  /**
   * The group's invites this device sent that are still Pending and not expired at `now_ms`: the latest
   * one per invitee, newest first.
   */
  virtual Roe<std::vector<PendingGroupInvite>> ListOutboundPendingInvites(const std::string& group_id,
                                                                          int64_t now_ms) const = 0;

  /** Keep a change (or replace the copy held under its id: a copy carrying the signer's card proves more). */
  virtual Roe<void> UpsertGroupChange(const StoredGroupChange& change) const = 0;
  /** The changes the group holds, by change id. */
  virtual Roe<std::vector<StoredGroupChange>> ListGroupChanges(const std::string& group_id) const = 0;
  virtual Roe<void> DeleteGroupChanges(const std::string& group_id,
                                       const std::vector<std::string>& change_ids) const = 0;
  /** Every group that holds at least one change. */
  virtual Roe<std::vector<std::string>> ListGroupsWithChanges() const = 0;

  virtual Roe<void> UpsertGroupTarget(const std::string& group_id, const std::string& local_thread_id,
                                      uint32_t session_epoch, uint64_t next_outgoing_seq) const = 0;
  virtual Roe<void> ClearGroupTarget(const std::string& group_id) const = 0;
  virtual Roe<void> ClearGroupTargetByThreadId(const std::string& local_thread_id) const = 0;
  virtual Roe<std::optional<std::string>> FindThreadIdForGroup(const std::string& group_id) const = 0;
  virtual Roe<uint64_t> AllocateGroupSenderSeq(const std::string& group_id) const = 0;
  /**
   * Our next seq for `member_identity`'s copy of a group message, at the pair's session epoch (G010/G011) —
   * the pair with `member_device`, one of the member's devices (M021), or with none the member's account.
   */
  virtual Roe<uint64_t> AllocateMemberSeq(const std::string& group_id, const std::string& member_identity,
                                          uint32_t pair_epoch, const std::string& member_device = {}) const = 0;
  virtual Roe<uint32_t> GetGroupSessionEpoch(const std::string& group_id) const = 0;
  virtual Roe<void> BumpGroupSessionEpoch(const std::string& group_id, uint32_t new_epoch) const = 0;
};

} // namespace pbr

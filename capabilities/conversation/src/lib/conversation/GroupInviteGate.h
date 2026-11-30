#pragma once

#include "lib/conversation/IGroupRosterStore.h"
#include "lib/conversation/GroupTypes.h"

#include "common/Error.h"

#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * G007 — inbound group invite spam controls; G022 — the consent an invite made during a live session (a call) carries,
 * and the invites that came in a live session this device is in (its participant shows them: the call's banner).
 */
class GroupInviteGate {
public:
  static constexpr size_t kMaxPendingInvitesPerDay = 20;

  /** How this device stands with an inviter: a contact, blocked, or neither (people's to say). */
  enum class InviterStanding { Unknown, Contact, Blocked };
  using StandingFn = std::function<InviterStanding(const std::string& identity)>;
  /**
   * G022: this device is in the live session `session_id` right now, and `inviter_identity` is in it too. The
   * session's participant to say — filled in the product layer (messaging never names its participants). Any thread.
   */
  using InLiveSessionFn = std::function<bool(const std::string& session_id, const std::string& inviter_identity)>;

  /** An invite to a group made during a live session, still waiting here (G022). */
  struct InviteInSession {
    std::string invite_nonce;
    std::string group_id;
    std::string group_title;
    std::string inviter_identity;
    /** The live session it was made in (the invite's `call_id` on the wire). */
    std::string session_id;
    std::optional<int64_t> expires_at;
  };

  GroupInviteGate(StandingFn standing, IGroupRosterStore& roster);

  void SetInboundPolicy(GroupInvitePolicy policy);
  GroupInvitePolicy inbound_policy() const { return inbound_policy_; }
  /** G022: how the gate asks about live sessions (empty: no session makes a stranger's invite welcome). */
  void SetInLiveSession(InLiveSessionFn in_live_session);

  /**
   * Whether an inbound invite may be kept: never from a blocked inviter, nor under `nobody`; under `contacts_only` a
   * stranger's only when it was made during a live session this device is in with them right now (G022 amendment).
   */
  Roe<bool> AllowsInboundInvite(const GroupInvitePayload& invite) const;
  /** True when an invite from this inviter is refused only because they are not a contact (policy: contacts only). */
  bool RefusesUnknownInviter(const std::string& inviter_identity) const;
  Roe<void> RecordPendingInvite(const PendingGroupInvite& invite) const;

  /**
   * G022: an inbound invite made during a live session was kept; the session shows it until answered. No-op for other
   * invites.
   */
  void NoteInviteInSession(const GroupInvitePayload& invite);
  /** The invite was answered (accepted, declined): the session shows it no more. */
  void ForgetInviteInSession(const std::string& invite_nonce);
  /** The invites waiting in the live session `session_id`, oldest first, the expired ones left out. */
  std::vector<InviteInSession> InvitesInSession(const std::string& session_id, int64_t now_ms) const;
  /** The live session an invite came in (empty: none, or not since this device started). */
  std::string SessionOfInvite(const std::string& invite_nonce) const;

private:
  StandingFn standing_;
  IGroupRosterStore& roster_;
  GroupInvitePolicy inbound_policy_ = GroupInvitePolicy::Everyone;
  InLiveSessionFn in_live_session_;
  /** In memory: a live session does not outlive the app, and the invite card in the DM stays either way. */
  mutable std::mutex in_session_mutex_;
  std::map<std::string, InviteInSession> in_session_; // by nonce
  std::vector<std::string> in_session_order_;
};

} // namespace pbr

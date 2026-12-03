#include "lib/conversation/InboundMembership.h"

#include "common/chat/RelayStreamKey.h"
#include "lib/conversation/GroupChangeLines.h"
#include "lib/conversation/GroupInviteGate.h"
#include "lib/conversation/GroupMembershipApply.h"
#include "lib/conversation/GroupRosterSyncCodec.h"
#include "lib/conversation/GroupRosterVersion.h"
#include "lib/conversation/GroupTypes.h"
#include "core/people/AccountCard.h"
#include "common/Utilities.h"
#include "common/ValueJson.h"

#include <algorithm>

namespace pbr {

InboundMembership::InboundMembership(IThreadStore& store, IGroupRosterStore& group_roster, const InboundSender& sender,
                                     const LocalKeys& local_keys, GroupInviteGate* invite_gate)
    : store_(store), group_roster_(group_roster), sender_(sender), local_keys_(local_keys), invite_gate_(invite_gate) {
  redirectLogger("InboundMembership");
}

bool InboundMembership::Applies(const ThreadMessage& message) {
  return GroupMembershipCodec::ControlTypeFromMessage(message).has_value();
}

ReceiveFailure InboundMembership::FailureOf(const Error& error) {
  return error.message == kGroupInviteNeedsContactError ? ReceiveFailure::GroupInviteNeedsContact
                                                        : ReceiveFailure::MembershipUpdateFailed;
}

void InboundMembership::KeepCarriedStatement(const ThreadMessage& message, const std::string& local_account,
                                             MembershipOutcome* outcome) const {
  auto detail = group_roster_sync_codec::DetailOf(message);
  auto statement = detail ? group_roster_sync_codec::StatementIn(*detail) : std::nullopt;
  if (!statement) {
    return; // an event from an app before G012
  }
  group_roster_sync::GroupViewApplied applied;
  if (auto kept = group_roster_sync::KeepAndCatchUp(group_roster_, *statement, sender_.AccountCards(),
                                                    util::NowUnixMs(), &applied);
      !kept) {
    log().warning << "Roster statement not kept group_id=" << statement->group_id << ": " << kept.error().message;
    return;
  }
  FinishView(statement->group_id, applied, local_account, outcome);
}

void InboundMembership::MarkRemovedHere(const std::string& group_id) const {
  auto lock = IGroupRosterStore::LockForUpdate();
  (void)group_roster_.ClearGroupTarget(group_id);
  if (auto metadata = group_roster_.LoadMetadata(group_id);
      metadata && *metadata && (*metadata)->sync_state == GroupSyncState::Active) {
    GroupMetadata removed = **metadata;
    removed.sync_state = GroupSyncState::Removed;
    (void)group_roster_.UpsertMetadata(removed);
  }
}

void InboundMembership::FinishView(const std::string& group_id, group_roster_sync::GroupViewApplied& applied,
                                   const std::string& local_account, MembershipOutcome* outcome) const {
  auto metadata = group_roster_.LoadMetadata(group_id);
  if (!metadata || !*metadata) {
    return;
  }
  if (applied.new_title) {
    (void)group_change_lines::FollowTitle(store_, group_id, *applied.new_title); // a rename that counts (G017)
  }
  auto about_us =
      group_change_lines::Append(store_, group_id, applied.newly_applied, (*metadata)->roster_epoch, local_account);
  if (!about_us) {
    log().warning << "group change lines not written group_id=" << group_id << ": " << about_us.error().message;
  }
  const bool we_left = !local_account.empty() &&
                       std::find(applied.gone.begin(), applied.gone.end(), local_account) != applied.gone.end();
  if (we_left) {
    MarkRemovedHere(group_id);
    const bool line_about_us = std::any_of(
        applied.newly_applied.begin(), applied.newly_applied.end(), [&local_account](const GroupChange& change) {
          return (change.kind == GroupChangeKind::Remove && change.member == local_account) ||
                 (change.kind == GroupChangeKind::Leave && change.signer == local_account);
        });
    if (about_us && !line_about_us) {
      // A roster that simply leaves us out (our removal lost, or not here yet): the removal it is, naming no one
      // (G013); the removal coming later finds us no member and adds nothing.
      about_us = group_change_lines::AppendRemovedUs(store_, group_id, (*metadata)->roster_epoch, local_account,
                                                     (*metadata)->owner_identity);
      if (!about_us) {
        log().warning << "removed line not written group_id=" << group_id << ": " << about_us.error().message;
      }
    }
    if (outcome && about_us && *about_us) {
      outcome->about_us = MembershipOutcome::AboutUs::Removed;
      outcome->about_us_group_thread_id = **about_us;
    }
    return;
  }
  if (outcome && (*metadata)->owner_identity == local_account) {
    if (auto held = group_roster_.ListGroupChanges(group_id); held && !held->empty()) {
      outcome->fold_group_id = group_id;
    }
  }
}

void InboundMembership::KeepChangeNewcomer(ThreadMessage& message, const GroupChange& change,
                                           const std::string& local_account) const {
  auto detail = group_roster_sync_codec::DetailOf(message);
  auto newcomer = detail ? group_roster_sync_codec::NewcomerIn(*detail) : std::nullopt;
  if (!newcomer) {
    return;
  }
  auto in = group_roster_.IsMember(change.group_id, change.member);
  if (change.kind == GroupChangeKind::Add && newcomer->member_identity == change.member &&
      change.member != local_account && in && *in && on_roster_member_) {
    on_roster_member_({.member_identity = newcomer->member_identity, .card = newcomer->card});
  }
  // What is stored keeps the change, not the card (it is kept as a card).
  Object payload;
  payload.set("control_type", GroupMembershipControlTypeToWire(GroupMembershipControlType::GroupChange));
  payload.set("detail", group_roster_sync_codec::EncodeChange(change));
  message.payload_json = DumpJson(payload);
}

Roe<void> InboundMembership::ApplyGroupChange(ThreadMessage& message, const std::string& actor_identity,
                                              const std::string& local_account, MembershipOutcome* outcome) const {
  if (outcome) {
    outcome->suppress_inbox_chrome = true; // the DM carries it; the group's chat gets the line
  }
  auto detail = group_roster_sync_codec::DetailOf(message);
  if (!detail) {
    return Error("group_change: no detail");
  }
  auto change = group_roster_sync_codec::DecodeChange(*detail);
  if (!change) {
    return change.error();
  }
  auto member = group_roster_.IsMember(change->group_id, local_account);
  if (!member) {
    return member.error();
  }
  if (local_account.empty() || !*member) {
    return {}; // not our group (any more)
  }
  // From the signer's device, or a member handing it on: the change speaks for its signer only (checked below).
  if (actor_identity != change->signer) {
    if (auto sender = group_roster_.IsMember(change->group_id, actor_identity); !sender || !*sender) {
      return Error("group_change: handed on by someone outside the group");
    }
  }
  const int64_t now_ms = util::NowUnixMs();
  auto received = group_roster_sync::ReceiveChange(group_roster_, *change, sender_.AccountCards(), now_ms);
  if (!received) {
    return received.error();
  }
  if (received->held == group_roster_sync::ChangeHeld::Refused) {
    return Error("group_change: it does not prove itself (forged, damaged, or the group holds too many)");
  }
  if (received->held == group_roster_sync::ChangeHeld::NoCard) {
    sender_.AskForCard(change->signer, change->signer_device, now_ms); // verified once its card is here
  }
  if (received->held == group_roster_sync::ChangeHeld::Proved && change->signer_card &&
      change->signer_card->keys.account_id == change->signer && VerifyAccountCard(*change->signer_card, now_ms)) {
    sender_.KeepCard(*change->signer_card); // newer than ours, it is kept
  }
  log().info << "group change " << group_change::KindToString(change->kind) << " group_id=" << change->group_id
             << " by=" << change->signer
             << (received->held == group_roster_sync::ChangeHeld::NoCard ? " (no card yet)" : "");
  // Whether it counted here, and whether the account it is about is still listed after it (VerdictLine).
  log().info << "group change verdict " << group_roster_sync::VerdictLine(*change, received->applied.view);
  FinishView(change->group_id, received->applied, local_account, outcome);
  KeepChangeNewcomer(message, *change, local_account);
  return {};
}

Roe<void> InboundMembership::ApplyJoinBundle(ThreadMessage& message,
                                             const GroupMembershipCodec::MemberJoinedPayload& joined,
                                             const std::string& actor_identity, const std::string& local_account,
                                             MembershipOutcome* outcome) const {
  auto metadata = group_roster_.LoadMetadata(joined.group_id);
  if (!metadata || !*metadata) {
    return Error("join bundle: a group we do not hold");
  }
  // From the inviter of an invite of ours we accepted — or, from an owner that names none, the owner we know.
  bool from_inviter = false;
  if (!joined.invite_nonce.empty()) {
    auto pending = group_roster_.LoadPendingInvite(joined.invite_nonce);
    from_inviter = pending && *pending && !(*pending)->outbound && (*pending)->inviter_identity == actor_identity &&
                   (*pending)->group_id == joined.group_id && (*pending)->invitee_identity == local_account;
  }
  if (!from_inviter && (*metadata)->owner_identity != actor_identity) {
    return Error("join bundle: not from the one who invited us");
  }
  auto detail = group_roster_sync_codec::DetailOf(message);
  auto statement = detail ? group_roster_sync_codec::StatementIn(*detail) : std::nullopt;
  if (!statement) {
    if ((*metadata)->owner_identity != actor_identity) {
      return Error("join bundle: no owner statement");
    }
    // The owner's own word, as members take its member_joined (an owner that could not sign): the roster it states.
    if (auto applied = ApplyMemberJoinedToRoster(group_roster_, joined, actor_identity); !applied) {
      return applied.error();
    }
    KeepBundleCards(message, joined, local_account, [this, &joined](const std::string& identity) {
      auto in = group_roster_.IsMember(joined.group_id, identity);
      return in && *in;
    });
    return {};
  }
  const int64_t now_ms = util::NowUnixMs();
  const group_roster_sync_codec::CarriedChanges carried = group_roster_sync_codec::ChangesIn(*detail, joined.group_id);
  // The owner's statement, checked for the owner the invite named, and the changes, each proving itself, must give a
  // roster with us in it (G018 item 6) — before anything is kept: the inviter can make up neither.
  if (auto proves = group_roster_sync::CheckJoin(group_roster_, *statement, carried.changes, sender_.AccountCards(),
                                                 now_ms, local_account);
      !proves) {
    return Error("join bundle: " + proves.error().message);
  }
  if (auto kept = group_roster_sync::KeepStatement(group_roster_, *statement); !kept) {
    return Error("join bundle: " + kept.error().message);
  }
  // What happened before we joined gets no line here.
  if (auto held = group_roster_sync::HoldCarried(group_roster_, carried.changes, sender_.AccountCards(), now_ms, true);
      !held) {
    return held.error();
  }
  auto applied = group_roster_sync::ApplyView(group_roster_, joined.group_id, sender_.AccountCards(), now_ms);
  if (!applied) {
    return applied.error();
  }
  if (!applied->view || !applied->view->Lists(local_account)) {
    return Error("join bundle: the roster it proves does not have us");
  }
  KeepBundleCards(message, joined, local_account,
                  [&view = *applied->view](const std::string& identity) { return view.Lists(identity); });
  if (carried.more && outcome) {
    outcome->catch_up_group_id = joined.group_id; // the rest of the changes, from the inviter
    outcome->catch_up_ask = actor_identity;
  }
  FinishView(joined.group_id, *applied, local_account, outcome);
  log().info << "joined group_id=" << joined.group_id << " from=" << actor_identity
             << " members=" << applied->view->members.size() << " changes=" << carried.changes.size();
  return {};
}

void InboundMembership::KeepBundleCards(ThreadMessage& message, const GroupMembershipCodec::MemberJoinedPayload& joined,
                                        const std::string& local_account,
                                        const std::function<bool(const std::string&)>& listed) const {
  bool carried_cards = false;
  for (const GroupMembershipCodec::MemberJoinedEntry& entry : joined.members) {
    carried_cards = carried_cards || entry.card.has_value();
    // Only for those the roster we computed lists: the inviter's word adds no one.
    if (entry.member_identity != local_account && listed(entry.member_identity) && entry.card && on_roster_member_) {
      on_roster_member_(entry);
    }
  }
  if (!carried_cards) {
    return;
  }
  // What is stored keeps the roster, not the cards (kept as cards).
  if (auto stripped = GroupMembershipCodec::WithoutCards(joined); stripped) {
    Object payload;
    payload.set("control_type", GroupMembershipControlTypeToWire(GroupMembershipControlType::MemberJoined));
    payload.set("detail", *stripped);
    message.payload_json = DumpJson(payload);
  }
}

void InboundMembership::NoteCopyState(const std::string& group_id, const GroupCopyState& theirs,
                                      const std::string& sender, MembershipOutcome& outcome) {
  const GroupCopyState ours = group_roster_sync::CopyState(group_roster_, group_id);
  if (!group_roster_sync::NeedsCatchUp(ours, theirs) || !catch_up_limiter_.Allow(group_id, util::MonotonicNowMs())) {
    return;
  }
  log().info << "group copy from " << sender << " holds a newer roster (statement " << theirs.statement_epoch
             << ", ours " << ours.statement_epoch << ") group_id=" << group_id;
  outcome.catch_up_group_id = group_id;
  outcome.catch_up_ask = sender;
}

Roe<void> InboundMembership::ApplyGroupSettingChanged(const ThreadMessage& message,
                                                      const GroupMembershipControlType kind,
                                                      const std::string& actor_identity,
                                                      const std::string& local_account,
                                                      MembershipOutcome* outcome) const {
  std::string group_id;
  std::string detail_json;
  std::string display;
  std::function<bool(const GroupRosterStatement&)> agrees;
  if (kind == GroupMembershipControlType::MemberRoleChanged) {
    auto changed = GroupMembershipCodec::DecodeMemberRoleChangedFromMessage(message);
    if (!changed) {
      return changed.error();
    }
    group_id = changed->group_id;
    auto encoded = GroupMembershipCodec::EncodeMemberRoleChanged(*changed);
    if (!encoded) {
      return encoded.error();
    }
    detail_json = *encoded;
    display = changed->role == MemberRole::Admin ? "Member made admin" : "Member no longer admin";
    agrees = [changed = *changed](const GroupRosterStatement& statement) {
      return std::any_of(statement.members.begin(), statement.members.end(), [&](const GroupRosterStatementMember& m) {
        return m.identity == changed.member_identity && m.role == changed.role;
      });
    };
  } else {
    auto changed = GroupMembershipCodec::DecodeGroupPresetChangedFromMessage(message);
    if (!changed) {
      return changed.error();
    }
    group_id = changed->group_id;
    auto encoded = GroupMembershipCodec::EncodeGroupPresetChanged(*changed);
    if (!encoded) {
      return encoded.error();
    }
    detail_json = *encoded;
    display = changed->preset == GroupPreset::Managed ? "Group set to managed" : "Group set to open";
    agrees = [preset = changed->preset](const GroupRosterStatement& statement) { return statement.preset == preset; };
  }
  auto member = group_roster_.IsMember(group_id, local_account);
  if (!member || !*member) {
    return {}; // not our group (any more)
  }
  auto detail = group_roster_sync_codec::DetailOf(message);
  auto statement = detail ? group_roster_sync_codec::StatementIn(*detail) : std::nullopt;
  if (!statement || statement->group_id != group_id || statement->owner_identity != actor_identity) {
    return Error("group setting: not from the owner its roster names");
  }
  if (!agrees(*statement)) {
    return Error("group setting: the event does not match the roster it carries");
  }
  group_roster_sync::GroupViewApplied applied;
  auto kept =
      group_roster_sync::KeepAndCatchUp(group_roster_, *statement, sender_.AccountCards(), util::NowUnixMs(), &applied);
  if (!kept) {
    return kept.error();
  }
  if (!*kept) {
    return {}; // an older roster than ours: nothing changes, no line
  }
  FinishView(group_id, applied, local_account, outcome); // a roster without us: we were removed
  auto thread = store_.FindGroupThread(group_id);
  if (thread && *thread) {
    if (auto sys =
            GroupMembershipCodec::BuildSystemMessage((*thread)->id, kind, display, detail_json, actor_identity)) {
      (void)store_.AppendMessage(*sys);
    }
  }
  return {};
}

Roe<void> InboundMembership::ApplyRosterStatement(const ThreadMessage& message, const std::string& actor_identity,
                                                  const std::string& local_account, MembershipOutcome* outcome) const {
  if (outcome) {
    outcome->suppress_inbox_chrome = true; // bookkeeping between members, not something to read
  }
  auto detail = group_roster_sync_codec::DetailOf(message);
  if (!detail) {
    return Error("roster statement: no detail");
  }
  auto statement = group_roster_sync_codec::DecodeStatement(*detail);
  if (!statement) {
    return statement.error();
  }
  auto member = group_roster_.IsMember(statement->group_id, local_account);
  if (!member || !*member || statement->owner_identity != actor_identity) {
    return {}; // not our group, or not sent by the owner it names
  }
  group_roster_sync::GroupViewApplied applied;
  if (auto kept = group_roster_sync::KeepAndCatchUp(group_roster_, *statement, sender_.AccountCards(),
                                                    util::NowUnixMs(), &applied);
      !kept) {
    log().warning << "Roster statement not kept group_id=" << statement->group_id << ": " << kept.error().message;
    return {};
  }
  FinishView(statement->group_id, applied, local_account, outcome);
  return {};
}

Roe<void> InboundMembership::ApplyGroupDissolved(const ThreadMessage& message, const std::string& actor_identity,
                                                 const std::string& local_account, MembershipOutcome* outcome) const {
  if (outcome) {
    outcome->suppress_inbox_chrome = true; // the DM that carried it is bookkeeping; the group's chat gets the notice
  }
  auto detail = group_roster_sync_codec::DetailOf(message);
  if (!detail) {
    return Error("group_dissolved: no detail");
  }
  auto statement = group_roster_sync_codec::DecodeStatement(*detail);
  if (!statement) {
    return statement.error();
  }
  auto applied = ApplyGroupDissolvedToRoster(group_roster_, *statement, actor_identity, local_account);
  if (!applied) {
    return applied.error();
  }
  if (applied->applied) {
    log().info << "group dissolved group_id=" << statement->group_id;
  }
  // The line is written after the roster is: a copy redelivered after a crash in between finishes it. Only the
  // owner's own copy of a dissolve may do so, whatever else arrives for a group that is over.
  auto metadata = group_roster_.LoadMetadata(statement->group_id);
  if (metadata && *metadata && (*metadata)->sync_state == GroupSyncState::Dissolved &&
      (*metadata)->owner_identity == actor_identity) {
    if (auto added = EnsureDissolvedLine(store_, statement->group_id, actor_identity, actor_identity);
        added && *added && outcome) {
      outcome->dissolved_group_thread_id = *added;
    }
  }
  if (outcome) {
    for (const PendingGroupInvite& invite : applied->voided_invites) {
      if (!invite.outbound) {
        outcome->voided_invite_cards.emplace_back(invite.inviter_identity, invite.invite_nonce);
      }
    }
  }
  return {};
}

Roe<void> InboundMembership::ApplyInviteRefused(const ThreadMessage& message, const std::string& actor_identity,
                                                const std::string& local_account, MembershipOutcome* outcome) const {
  auto refused = GroupMembershipCodec::DecodeInviteResponseFromMessage(message);
  if (!refused) {
    return refused.error();
  }
  // Only for an invite we received from this owner, for this group: anyone else's word drops nothing.
  auto pending = group_roster_.LoadPendingInvite(refused->invite_nonce);
  if (!pending || !*pending || (*pending)->outbound || (*pending)->inviter_identity != actor_identity ||
      (*pending)->group_id != refused->group_id) {
    return Error("group_invite_refused for no invite of ours from its sender");
  }
  // A refusal answers our accept of that invite, so only while it is still waiting or accepted. One that comes again
  // later (a relay mailbox read again, any late copy) finds it refused already — or finds us stated into the group by
  // its owner at a newer epoch, through a later invite — and changes nothing: no roster change, no line. An invite's
  // epoch of 1 or less is not known (a link join stores none; an invite naming 0 is kept as 1): there the status alone
  // decides, as a statement from an earlier membership may still list us.
  bool stale = (*pending)->status != InviteStatus::Pending && (*pending)->status != InviteStatus::Accepted;
  if (auto metadata = group_roster_.LoadMetadata(refused->group_id);
      !stale && (*pending)->roster_epoch > 1 && metadata && *metadata) {
    if (const auto held = group_roster_sync::Held(**metadata); held && held->roster_epoch > (*pending)->roster_epoch) {
      stale =
          std::any_of(held->members.begin(), held->members.end(),
                      [&local_account](const GroupRosterStatementMember& m) { return m.identity == local_account; });
    }
  }
  if (stale) {
    log().info << "group invite refused again or superseded group_id=" << refused->group_id << ": nothing changes";
    return {};
  }
  // The invite is marked refused last, after the roster and the line: a crash in between leaves it accepted, so the
  // refusal coming again finishes the job (each step repeats harmlessly) instead of being taken for a late copy.
  if (refused->reason == kInviteRefusedGroupDissolved) {
    // G016: the owner ended the group before our accept reached it. If we had already made the group on accept, it
    // ends here too — the chat stays, saying so; the invite's card ends either way.
    auto ended = EndGroupInRoster(group_roster_, refused->group_id, actor_identity, 0);
    if (ended && ended->applied) {
      if (auto added = EnsureDissolvedLine(store_, refused->group_id, actor_identity, actor_identity);
          added && *added && outcome) {
        outcome->dissolved_group_thread_id = *added;
      }
    }
    if (outcome) {
      outcome->voided_invite_cards.emplace_back(actor_identity, refused->invite_nonce);
    }
    (void)group_roster_.UpdateInviteStatus(refused->invite_nonce, InviteStatus::Expired);
    return {};
  }
  // G014 (or G019: the inviter may no longer add us): we were never added — drop the group we made on accept; its
  // chat stays, read-only, saying why.
  if (!local_account.empty()) {
    (void)group_roster_.RemoveMember(refused->group_id, local_account);
  }
  (void)group_roster_.ClearGroupTarget(refused->group_id);
  if (auto metadata = group_roster_.LoadMetadata(refused->group_id); metadata && *metadata) {
    GroupMetadata removed = **metadata;
    removed.sync_state = GroupSyncState::Removed;
    (void)group_roster_.UpsertMetadata(removed);
  }
  if (auto thread = store_.FindGroupThread(refused->group_id); thread && *thread) {
    auto detail = GroupMembershipCodec::EncodeInviteRefused(refused->invite_nonce, refused->group_id, refused->reason);
    if (detail) {
      const char* line = refused->reason == kInviteRefusedNotAllowed ? "You were not added to the group"
                                                                     : "The group is full: you were not added";
      if (auto sys = GroupMembershipCodec::BuildSystemMessage(
              (*thread)->id, GroupMembershipControlType::GroupInviteRefused, line, *detail, actor_identity)) {
        (void)store_.AppendMessage(*sys);
        if (outcome) {
          outcome->about_us = MembershipOutcome::AboutUs::GroupFull;
          outcome->about_us_group_thread_id = (*thread)->id;
        }
      }
    }
  }
  (void)group_roster_.UpdateInviteStatus(refused->invite_nonce, InviteStatus::Expired);
  log().info << "group invite refused group_id=" << refused->group_id << " reason=" << refused->reason;
  return {};
}

Roe<void> InboundMembership::ApplyInviteAccepted(const GroupMembershipCodec::InviteResponsePayload& response,
                                                 const std::string& actor_identity, const std::string& local_account,
                                                 MembershipOutcome* outcome) const {
  // An invite this device issued is required: as the owner it adds them (then publishes member_joined); as a member
  // or admin it signs the add (G019).
  auto applied = ApplyInviteAcceptToRoster(group_roster_, response.invite_nonce, actor_identity, response.group_id,
                                           local_account, util::NowUnixMs());
  if (!applied) {
    const std::string& why = applied.error().message;
    const char* reason = why == kGroupFullError                           ? kInviteRefusedGroupFull
                         : why == group_roster_sync::kGroupDissolvedError ? kInviteRefusedGroupDissolved
                         : why == kGroupInviteNotAllowedError             ? kInviteRefusedNotAllowed
                                                                          : nullptr;
    if (!reason) {
      return applied.error();
    }
    if (outcome) {
      outcome->refuse_invite_group_id = response.group_id;
      outcome->refuse_invite_nonce = response.invite_nonce;
      outcome->refuse_invite_member = actor_identity;
      outcome->refuse_invite_reason = reason;
    }
    if (why == kGroupInviteNotAllowedError) {
      (void)group_roster_.UpdateInviteStatus(response.invite_nonce, InviteStatus::Expired);
    }
    return {};
  }
  if (!outcome || *applied == InviteAccepted::Already) {
    return {}; // already accepted: nothing new to apply or announce
  }
  if (*applied == InviteAccepted::SignAdd) {
    outcome->admit_group_id = response.group_id;
    outcome->admit_invite_nonce = response.invite_nonce;
    outcome->admit_member = actor_identity;
    return {};
  }
  if (auto metadata = group_roster_.LoadMetadata(response.group_id); metadata && *metadata) {
    outcome->publish_member_joined_group_id = response.group_id;
    outcome->publish_member_joined_member_identity = actor_identity;
    outcome->publish_member_joined_epoch = (*metadata)->roster_epoch;
    outcome->publish_member_joined_invite_nonce = response.invite_nonce;
  }
  return {};
}

Roe<void> InboundMembership::Apply(ThreadMessage& message, const std::string& actor_identity,
                                   MembershipOutcome* outcome) const {
  // Resolve group_id from any membership control we understand, then ignore events for groups
  // the local user has already left/dismissed (prevents transfer-to-leaver resurrection).
  auto local_id = local_keys_.account_id();
  const std::string local_account = local_id ? *local_id : std::string();

  // Each kind is decoded by its own branch; a decode error there is a real error.
  const std::optional<GroupMembershipControlType> kind = GroupMembershipCodec::ControlTypeFromMessage(message);
  // Whatever this event changes is applied when the function returns: the composer's `@` lines see a new version.
  struct BumpOnExit {
    bool active;
    ~BumpOnExit() {
      if (active) {
        GroupRosterVersion::Bump();
      }
    }
  } bump_on_exit{kind.has_value()};

  auto ignore_if_not_member = [this, &local_account](const std::string& group_id) -> Roe<bool> {
    if (local_account.empty() || group_id.empty()) {
      return false;
    }
    auto is_member = group_roster_.IsMember(group_id, local_account);
    if (!is_member) {
      return is_member.error();
    }
    return !*is_member; // true => ignore
  };

  if (kind == GroupMembershipControlType::GroupInviteRefused) {
    return ApplyInviteRefused(message, actor_identity, local_account, outcome);
  }
  if (kind == GroupMembershipControlType::GroupInviteAccept || kind == GroupMembershipControlType::GroupInviteDecline) {
    auto response = GroupMembershipCodec::DecodeInviteResponseFromMessage(message);
    if (!response) {
      return response.error();
    }
    if (response->control_type == GroupMembershipControlType::GroupInviteAccept) {
      return ApplyInviteAccepted(*response, actor_identity, local_account, outcome);
    }
    if (auto declined =
            ApplyInviteDeclineToRoster(group_roster_, response->invite_nonce, actor_identity, response->group_id);
        !declined) {
      return declined.error();
    }
    // The decline arrived in the direct chat, where it is not shown: the inviter's record of it is a line in the
    // group's thread.
    if (auto thread = store_.FindGroupThread(response->group_id); thread && *thread) {
      if (auto detail = GroupMembershipCodec::EncodeInviteResponse(response->invite_nonce, response->group_id)) {
        if (auto sys =
                GroupMembershipCodec::BuildSystemMessage((*thread)->id, GroupMembershipControlType::GroupInviteDecline,
                                                         "Invitation declined", *detail, actor_identity)) {
          (void)store_.AppendMessage(*sys);
        }
      }
    }
    return {};
  }

  if (kind == GroupMembershipControlType::MemberJoined) {
    auto joined = GroupMembershipCodec::DecodeMemberJoinedFromMessage(message);
    if (!joined) {
      return joined.error();
    }
    if (auto ignore = ignore_if_not_member(joined->group_id); ignore && *ignore) {
      return {};
    }
    if (!local_account.empty() && joined->member_identity == local_account) {
      return ApplyJoinBundle(message, *joined, actor_identity, local_account, outcome); // G019: we joined
    }
    if (auto applied = ApplyMemberJoinedToRoster(group_roster_, *joined, actor_identity); !applied) {
      return applied.error();
    }
    KeepCarriedStatement(message, local_account, outcome);
    // What the owner says of the other members: kept for those on the roster now.
    KeepBundleCards(message, *joined, local_account, [this, &joined](const std::string& identity) {
      auto in = group_roster_.IsMember(joined->group_id, identity);
      return in && *in;
    });
    auto thread = store_.FindGroupThread(joined->group_id);
    // The newcomer wrote "You joined the group" itself when it accepted: this is the same join, not a second line.
    if (thread && *thread && joined->member_identity != local_account) {
      GroupMembershipCodec::MemberJoinedPayload line = *joined;
      line.members.clear();
      line.invite_nonce.clear();
      auto detail = GroupMembershipCodec::EncodeMemberJoined(line); // with who added them (G019 5)
      if (detail) {
        auto sys = GroupMembershipCodec::BuildSystemMessage((*thread)->id, GroupMembershipControlType::MemberJoined,
                                                            "Member joined the group", *detail, actor_identity);
        if (sys) {
          (void)store_.AppendMessage(*sys);
        }
      }
    }
    return {};
  }

  if (kind == GroupMembershipControlType::OwnerTransferred) {
    auto transferred = GroupMembershipCodec::DecodeOwnerTransferredFromMessage(message);
    if (!transferred) {
      return transferred.error();
    }
    if (auto ignore = ignore_if_not_member(transferred->group_id); ignore && *ignore) {
      return {};
    }
    if (auto applied = ApplyOwnerTransferredToRoster(group_roster_, *transferred, actor_identity); !applied) {
      return applied.error();
    }
    if (outcome && transferred->new_owner_identity == local_account) {
      if (auto detail = group_roster_sync_codec::DetailOf(message)) {
        if (auto handed = group_roster_sync_codec::TransferIn(*detail)) {
          outcome->took_ownership_group_id = transferred->group_id;
          outcome->took_ownership_transfer = std::move(*handed);
        }
      }
    }
    auto thread = store_.FindGroupThread(transferred->group_id);
    if (thread && *thread) {
      auto detail =
          GroupMembershipCodec::EncodeOwnerTransferred(transferred->group_id, transferred->new_owner_identity,
                                                       transferred->roster_epoch, transferred->leave_previous);
      if (detail) {
        const std::string text =
            transferred->leave_previous ? "Ownership transferred; previous owner left" : "Group ownership transferred";
        auto sys = GroupMembershipCodec::BuildSystemMessage((*thread)->id, GroupMembershipControlType::OwnerTransferred,
                                                            text, *detail, actor_identity);
        if (sys) {
          (void)store_.AppendMessage(*sys);
        }
      }
    }
    return {};
  }

  if (kind == GroupMembershipControlType::GroupChange) {
    return ApplyGroupChange(message, actor_identity, local_account, outcome);
  }

  if (kind == GroupMembershipControlType::MemberRemoved) {
    auto removed = GroupMembershipCodec::DecodeMemberRemovedFromMessage(message);
    if (!removed) {
      return removed.error();
    }
    // If we are the removed member and already left, ignore; if still a member, drop self below.
    if (auto ignore = ignore_if_not_member(removed->group_id); ignore && *ignore) {
      return {};
    }
    if (auto applied = ApplyMemberRemovedToRoster(group_roster_, *removed, actor_identity); !applied) {
      return applied.error();
    }
    KeepCarriedStatement(message, local_account, outcome);
    if (!local_account.empty() && removed->member_identity == local_account) {
      MarkRemovedHere(removed->group_id); // G020 3: the chat stays, read-only
    }
    auto thread = store_.FindGroupThread(removed->group_id);
    if (thread && *thread) {
      auto detail = GroupMembershipCodec::EncodeMemberRemoved(removed->group_id, removed->member_identity,
                                                              removed->roster_epoch, actor_identity);
      if (detail) {
        auto sys = GroupMembershipCodec::BuildSystemMessage((*thread)->id, GroupMembershipControlType::MemberRemoved,
                                                            "Member removed", *detail, actor_identity);
        if (sys) {
          (void)store_.AppendMessage(*sys);
          if (outcome && !local_account.empty() && removed->member_identity == local_account) {
            outcome->about_us = MembershipOutcome::AboutUs::Removed;
            outcome->about_us_group_thread_id = (*thread)->id;
          }
        }
      }
    }
    return {};
  }

  if (kind == GroupMembershipControlType::GroupRenamed) {
    auto renamed = GroupMembershipCodec::DecodeGroupRenamedFromMessage(message);
    if (!renamed) {
      return renamed.error();
    }
    if (auto ignore = ignore_if_not_member(renamed->group_id); ignore && *ignore) {
      return {};
    }
    auto applied = ApplyGroupRenamedToRoster(group_roster_, *renamed, actor_identity);
    if (!applied) {
      return applied.error();
    }
    if (!*applied) {
      return {}; // not newer than the title we hold
    }
    auto thread = store_.FindGroupThread(renamed->group_id);
    if (thread && *thread) {
      Thread row = **thread;
      row.title = renamed->title;
      row.updated_at = util::NowUnixMs();
      (void)store_.UpsertThread(row);
      auto detail = GroupMembershipCodec::EncodeGroupRenamed(renamed->group_id, renamed->title, renamed->roster_epoch,
                                                             renamed->title_version);
      if (detail) {
        auto sys =
            GroupMembershipCodec::BuildSystemMessage(row.id, GroupMembershipControlType::GroupRenamed,
                                                     "Group renamed to " + renamed->title, *detail, actor_identity);
        if (sys) {
          (void)store_.AppendMessage(*sys);
        }
      }
    }
    return {};
  }

  if (kind == GroupMembershipControlType::GroupRosterStatement) {
    return ApplyRosterStatement(message, actor_identity, local_account, outcome);
  }

  if (kind == GroupMembershipControlType::MemberRoleChanged || kind == GroupMembershipControlType::GroupPresetChanged) {
    return ApplyGroupSettingChanged(message, *kind, actor_identity, local_account, outcome);
  }

  if (kind == GroupMembershipControlType::GroupDissolved) {
    return ApplyGroupDissolved(message, actor_identity, local_account, outcome);
  }

  if (!invite_gate_) {
    return {};
  }

  if (kind != GroupMembershipControlType::GroupInvite) {
    return {};
  }
  auto invite = GroupMembershipCodec::DecodeInviteFromMessage(message);
  if (!invite) {
    return invite.error();
  }
  // An invite speaks for its signed sender only, and only to us.
  if (invite->inviter_identity != actor_identity) {
    return Error("Invite rejected: inviter is not the sender");
  }
  if (local_account.empty() || invite->invitee_identity != local_account) {
    return Error("Invite rejected: not addressed to the local account");
  }
  // A group we already know: not one that ended, nor one we are in already. Members invite too (G019); the owner
  // the invite names is checked when the join bundle comes (its statement must verify for it).
  if (auto known = group_roster_.LoadMetadata(invite->group_id); !known) {
    return known.error();
  } else if (*known) {
    if ((*known)->sync_state == GroupSyncState::Dissolved) {
      return {}; // G016: the group is over; an invite to it is void
    }
    auto member = group_roster_.IsMember(invite->group_id, local_account);
    if (!member) {
      return member.error();
    }
    if (*member) {
      return Error("Invite rejected: already a member");
    }
  }
  auto allowed = invite_gate_->AllowsInboundInvite(*invite);
  if (!allowed) {
    return allowed.error();
  }
  if (!*allowed) {
    if (invite_gate_->RefusesUnknownInviter(invite->inviter_identity)) {
      return Error(kGroupInviteNeedsContactError);
    }
    return Error("Invite blocked by policy");
  }

  PendingGroupInvite pending;
  pending.invite_nonce = invite->invite_nonce;
  pending.group_id = invite->group_id;
  pending.group_title = invite->group_title;
  pending.inviter_identity = invite->inviter_identity;
  pending.invitee_identity = invite->invitee_identity;
  pending.roster_epoch = invite->roster_epoch == 0 ? 1 : invite->roster_epoch;
  pending.status = InviteStatus::Pending;
  pending.expires_at = invite->expires_at;
  pending.created_at = util::NowUnixMs();
  pending.outbound = false;
  pending.owner_identity = invite->Owner();
  // One live card per inviter and group: an earlier one still waiting is replaced (it stops counting against
  // the daily cap, and its card in the chat closes). A re-delivery of this very invite is not "an earlier one".
  // Only an invite we have not stored yet can replace one: a resent one (membership controls are applied even
  // when the classifier drops the seq) would otherwise expire the live card, and the store keeps a stored nonce.
  auto stored = group_roster_.LoadPendingInvite(pending.invite_nonce);
  if (!(stored && stored->has_value())) {
    if (auto replaced = group_roster_.ExpireInboundInvitesFrom(invite->group_id, invite->inviter_identity); replaced) {
      for (const PendingGroupInvite& old : *replaced) {
        if (outcome) {
          outcome->superseded_invite_cards.emplace_back(old.inviter_identity, old.invite_nonce);
        }
      }
    }
  }
  if (auto recorded = group_roster_.UpsertPendingInvite(pending); !recorded) {
    return recorded.error();
  }
  invite_gate_->NoteInviteInSession(*invite); // G022: made during a call: that call shows it too
  message.chat_actions = GroupMembershipCodec::BuildInviteChatActions(*invite);
  return {};
}

std::vector<std::string> InboundMembership::GroupsSharedWith(const std::string& sender,
                                                             const std::string& local_account) const {
  std::vector<std::string> shared;
  auto groups = group_roster_.ListGroupIds();
  if (!groups || sender.empty() || local_account.empty()) {
    return shared;
  }
  for (const std::string& group_id : *groups) {
    auto local_member = group_roster_.IsMember(group_id, local_account);
    auto sender_member = group_roster_.IsMember(group_id, sender);
    if (local_member && *local_member && sender_member && *sender_member) {
      shared.push_back(group_id);
    }
  }
  return shared;
}

std::optional<std::string> InboundMembership::GroupOfStream(const RelayEnvelope& envelope,
                                                            const std::vector<std::string>& candidates,
                                                            const std::string& local_account) {
  for (const std::string& group_id : candidates) {
    if (!envelope.stream_key.empty() && BuildGroupRelayStreamKey(group_id, envelope.sender_contact_id, local_account,
                                                                 envelope.sender_device) == envelope.stream_key) {
      return group_id;
    }
  }
  return std::nullopt;
}
} // namespace pbr

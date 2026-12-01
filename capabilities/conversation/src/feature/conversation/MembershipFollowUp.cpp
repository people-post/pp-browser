#include "feature/conversation/MembershipFollowUp.h"

#include "feature/conversation/GroupMembershipWorkflow.h"
#include "lib/conversation/GroupTypes.h"

namespace pbr {

void FollowUpMembershipAfterIngest(GroupMembershipWorkflow* groups, const MembershipOutcome& outcome) {
  if (!groups) {
    return;
  }
  if (outcome.publish_member_joined_group_id && outcome.publish_member_joined_member_identity) {
    (void)groups->PublishMemberJoined(*outcome.publish_member_joined_group_id,
                                      *outcome.publish_member_joined_member_identity,
                                      outcome.publish_member_joined_epoch, outcome.publish_member_joined_invite_nonce);
  }
  if (outcome.admit_group_id) {
    // G019: we invited as a member or admin — our device signs the add and sends it.
    (void)groups->AdmitInvitee(*outcome.admit_group_id, outcome.admit_invite_nonce, outcome.admit_member);
  }
  if (outcome.fold_group_id) {
    groups->ScheduleFold(*outcome.fold_group_id); // G018 item 4: debounced, a burst of changes folds once
  }
  if (outcome.catch_up_group_id) {
    (void)groups->StartCatchUp(*outcome.catch_up_group_id, outcome.catch_up_ask);
  }
  if (outcome.refuse_invite_group_id) {
    (void)groups->RefuseInvite(*outcome.refuse_invite_group_id, outcome.refuse_invite_nonce,
                               outcome.refuse_invite_member, outcome.refuse_invite_reason);
  }
  if (outcome.took_ownership_group_id) {
    (void)groups->SignAndSendRoster(*outcome.took_ownership_group_id, outcome.took_ownership_transfer);
  }
  if (outcome.restart_roster_check_group_id) {
    (void)groups->StartRosterCheck(*outcome.restart_roster_check_group_id);
  }
  // G016: an invite to a group that was dissolved is void; its card in the DM says so instead of offering Accept.
  for (const auto& [inviter, nonce] : outcome.voided_invite_cards) {
    (void)groups->ResolveInviteCard(inviter, nonce, InviteStatus::Expired, "This group was dissolved");
  }
  // A newer invite from the same person to the same group replaced these.
  for (const auto& [inviter, nonce] : outcome.superseded_invite_cards) {
    (void)groups->ResolveInviteCard(inviter, nonce, InviteStatus::Expired, "Replaced by a newer invitation");
  }
}

} // namespace pbr

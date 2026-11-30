#pragma once

#include "lib/conversation/InboundMembership.h"

#include "common/PbrCompat.h"

namespace pbr {

class GroupMembershipWorkflow;

/**
 * What an applied membership message leaves this device to do (the receive pipeline's membership step decides; the
 * workflow sends): a member_joined to publish, an invitee to admit, a fold, a catch-up, an accept to refuse, a roster
 * to sign as the new owner, a member check to restart, invite cards to close. Null `groups`: nothing.
 */
void FollowUpMembershipAfterIngest(GroupMembershipWorkflow* groups, const MembershipOutcome& outcome);

} // namespace pbr

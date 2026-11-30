#include "lib/calls/CallGuests.h"

namespace pbr {

std::optional<CallGroupStanding> CallStandingOf(const std::optional<SessionGroupStanding>& standing) {
  if (!standing) {
    return std::nullopt;
  }
  return CallGroupStanding{.member = standing->member,
                           .may_bring_guest = standing->may_bring_guest,
                           .may_remove_guest = standing->may_remove_guest,
                           .may_invite_to_group = standing->may_invite_to_group};
}

bool AddsPeopleToCall(const bool group_call, const std::optional<CallGroupStanding>& self,
                      const bool self_labelled_guest) {
  if (!group_call) {
    return true;
  }
  if (self) {
    return self->member; // out of the group: adds nobody
  }
  return !self_labelled_guest; // no roster here: a guest's device adds nobody; a member's without it yet does
}

CallAddVerdict DecideCallAdd(const bool group_call, const std::optional<CallGroupStanding>& self,
                             const bool self_labelled_guest, const std::optional<CallGroupStanding>& invitee) {
  if (!group_call) {
    return CallAddVerdict::Plain;
  }
  if (!AddsPeopleToCall(group_call, self, self_labelled_guest)) {
    return CallAddVerdict::Refused; // guests do not bring guests; nor does one out of the group
  }
  if (!self) {
    return CallAddVerdict::Plain; // a member's device without the roster yet: it cannot tell a member from a stranger
  }
  if (invitee && invitee->member) {
    return CallAddVerdict::Plain;
  }
  return self->may_bring_guest ? CallAddVerdict::Guest : CallAddVerdict::Refused;
}

bool TakesCallRosterEntry(const std::optional<CallGroupStanding>& entry, const std::string& brought_by,
                          const std::optional<CallGroupStanding>& bringer) {
  if (!entry || entry->member) {
    return true;
  }
  return !brought_by.empty() && bringer && bringer->member && bringer->may_bring_guest;
}

CallRemoveVerdict DecideCallRemove(const CallRemoveCheck& check) {
  if (!check.group_call) {
    return CallRemoveVerdict::Refused;
  }
  if (check.target && check.target->member) {
    return CallRemoveVerdict::Refused; // members are not removed from a call
  }
  if (!check.target) {
    // No roster here: nothing to check the sender by. About someone labelled a guest it follows the members — about
    // itself only when it came as a guest (it leaves); a member's device without the roster yet stays.
    if (!check.target_labelled_guest) {
      return CallRemoveVerdict::Refused;
    }
    return check.names_local ? CallRemoveVerdict::Leave : CallRemoveVerdict::Remove;
  }
  const bool sender_may = check.sender && check.sender->member && check.sender->may_remove_guest;
  if (!sender_may) {
    return CallRemoveVerdict::Refused;
  }
  return check.names_local ? CallRemoveVerdict::Leave : CallRemoveVerdict::Remove;
}

bool MayRemoveFromCall(const bool group_call, const std::optional<CallGroupStanding>& self,
                       const std::optional<CallGroupStanding>& target) {
  return group_call && self && self->member && self->may_remove_guest && target && !target->member;
}

bool ShowsAsGuest(const bool group_call, const std::string& brought_by,
                  const std::optional<CallGroupStanding>& standing) {
  return group_call && !brought_by.empty() && !(standing && standing->member);
}

bool OffersGroupInvite(const bool group_call, const std::optional<CallGroupStanding>& self,
                       const std::optional<CallGroupStanding>& guest) {
  return group_call && self && self->member && self->may_invite_to_group && guest && !guest->member;
}

} // namespace pbr

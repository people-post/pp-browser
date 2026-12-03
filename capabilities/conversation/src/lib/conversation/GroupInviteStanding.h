#pragma once

#include "lib/conversation/GroupInviteGate.h"
#include "core/people/ContactsStore.h"
#include "core/people/ContactTypes.h"

#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/** The invite gate's view of an inviter, from the contacts. */
inline GroupInviteGate::StandingFn InviterStandingFromContacts(ContactsStore& contacts) {
  return [&contacts](const std::string& identity) {
    auto contact = contacts.FindByIdentity(identity);
    if (!contact || !*contact) {
      return GroupInviteGate::InviterStanding::Unknown;
    }
    return (*contact)->trust == TrustLevel::Blocked ? GroupInviteGate::InviterStanding::Blocked
                                                    : GroupInviteGate::InviterStanding::Contact;
  };
}

} // namespace pbr

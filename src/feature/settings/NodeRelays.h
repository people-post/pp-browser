#pragma once

#include "feature/settings/SettingsPortsViews.h"
#include "core/net/OurRelaysStore.h"

#include <cstdint>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/** Someone we invited to a relay of ours, as the page shows them (the app maps RelayInvites' list into it). */
struct NodeRelayInviteeFacts {
  std::string account_id;
  /** Their name as this device shows it; empty: their Account ID is shown short. */
  std::string name;
  int64_t expires_at_ms = 0;
  /** They kept the invite (`relay_invite_ack`). */
  bool confirmed = false;
};

/** What the page knows of one node relay (the app maps the hub's NodeRelays() and invites into it). */
struct NodeRelayFacts {
  RelayId relay_id;
  /** Ours: its certificate names this account. Else whose it is (`owner_name`, empty: the owner's id short). */
  bool ours = false;
  std::string owner_name;
  RelayRegistrationRecord registration;
  enum class Reach { Unknown, Ok, Failed };
  Reach reach = Reach::Unknown;
  std::vector<NodeRelayInviteeFacts> invitees;
};

/** An invite waiting for the person (RelayInvites::Pending, mapped by the app). */
struct PendingRelayInviteFacts {
  RelayId relay_id;
  std::string from_account_id;
  /** Their name as this device shows it; empty: their Account ID short. */
  std::string from_name;
  int64_t expires_at_ms = 0;
};

/**
 * Me → My relays, its node relays (node-relay NR4): ours and the friends' we were invited to, after the https relays.
 * On the main device (`editable`) each may be removed, ours invited to (who is invited shows under it, each revocable),
 * another added while there are fewer than four, and the delivery chosen (`first` / `all`, NR009); elsewhere it shows.
 */
NodeRelaysView NodeRelaysViewFor(const std::vector<NodeRelayFacts>& relays, bool delivery_all, bool editable);

/** Invites to others' relays waiting for the person, newest last. */
std::vector<PendingRelayInviteView> PendingRelayInvitesViewFor(const std::vector<PendingRelayInviteFacts>& invites);

/** The text pasted is a node relay's link (`pp-relay-v1:`, pp-specs LINK.md): Add sends it to AddNodeRelay. */
bool IsNodeRelayLinkText(const std::string& text);

/** "2027-03-01" of a Unix ms time (UTC: the day an invite or registration ends). */
std::string NodeRelayDay(int64_t unix_ms);

} // namespace pbr

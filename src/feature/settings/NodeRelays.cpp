#include "feature/settings/NodeRelays.h"

#include "feature/settings/MyRelays.h"
#include "foundation/i18n/LocalizationService.h"
#include "core/base/Iso8601.h"
#include "core/net/RelayLink.h"

namespace pbr {

namespace {

/** The card's amp_relays bound (kMaxOurNodeRelays, pp-specs CARD_ENTRIES.md). */
constexpr size_t kMaxNodeRelays = 4;

/** An account as the page names it: its name, else its Account ID short. */
std::string Who(const std::string& name, const std::string& account_id) {
  return name.empty() ? account_id.substr(0, 8) : name;
}

NodeRelayInviteeView InviteeView(const NodeRelayInviteeFacts& facts, const bool editable) {
  const std::string who = Who(facts.name, facts.account_id);
  return NodeRelayInviteeView{.account_id = facts.account_id,
                              .text = facts.confirmed ? Tr("settings.node_relays.invitee.until",
                                                           {{"name", who}, {"date", NodeRelayDay(facts.expires_at_ms)}})
                                                      : Tr("settings.node_relays.invitee.waiting", {{"name", who}}),
                              .can_revoke = editable};
}

} // namespace

std::string NodeRelayDay(const int64_t unix_ms) {
  return FormatIso8601UnixMs(unix_ms).substr(0, 10);
}

NodeRelaysView NodeRelaysViewFor(const std::vector<NodeRelayFacts>& relays, const bool delivery_all,
                                 const bool editable) {
  NodeRelaysView view;
  view.editable = editable;
  view.can_add = editable && relays.size() < kMaxNodeRelays;
  view.delivery_all = delivery_all;
  view.can_change_delivery = editable;
  for (const NodeRelayFacts& facts : relays) {
    const std::string short_id = facts.relay_id.ToString().substr(6, 8); // past "relay:"
    NodeRelayRowView row{.relay_id = facts.relay_id.ToString(),
                         .label = facts.ours ? Tr("settings.node_relays.label.ours", {{"id", short_id}})
                                             : Tr("settings.node_relays.label.friends",
                                                  {{"name", facts.owner_name.empty() ? short_id : facts.owner_name}}),
                         .ours = facts.ours,
                         .can_remove = editable,
                         .can_invite = editable && facts.ours};
    RelayStateText state = MyRelayStateFor(facts.registration, false);
    if (facts.registration.state == RelayRegistrationRecord::State::NotRegistered) {
      state = {Tr("settings.relays.state.registering"), "pending"}; // no preferred relay to wait for here
    }
    row.state = std::move(state.text);
    row.state_kind = std::move(state.kind);
    if (facts.reach == NodeRelayFacts::Reach::Ok) {
      row.reach = Tr("settings.relays.reach.ok");
    } else if (facts.reach == NodeRelayFacts::Reach::Failed) {
      row.reach = Tr("settings.relays.reach.failed");
      row.reach_failed = true;
    }
    if (facts.ours) {
      for (const NodeRelayInviteeFacts& invitee : facts.invitees) {
        row.invitees.push_back(InviteeView(invitee, editable));
      }
    }
    view.relays.push_back(std::move(row));
  }
  return view;
}

std::vector<PendingRelayInviteView> PendingRelayInvitesViewFor(const std::vector<PendingRelayInviteFacts>& invites) {
  std::vector<PendingRelayInviteView> views;
  views.reserve(invites.size());
  for (const PendingRelayInviteFacts& invite : invites) {
    views.push_back(PendingRelayInviteView{
        .relay_id = invite.relay_id.ToString(),
        .from_account_id = invite.from_account_id,
        .text = Tr("settings.node_relays.pending.text", {{"name", Who(invite.from_name, invite.from_account_id)}}),
        .until = Tr("settings.node_relays.pending.until", {{"date", NodeRelayDay(invite.expires_at_ms)}})});
  }
  return views;
}

bool IsNodeRelayLinkText(const std::string& text) {
  return text.find(kRelayLinkPrefix) != std::string::npos;
}

} // namespace pbr

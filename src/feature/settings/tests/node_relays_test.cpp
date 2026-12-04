// Me → My relays, its node relays (node-relay NR4): ours and the friends' we were invited to, each with its
// registration and its last poll; ours list who is invited; the delivery choice; invites waiting for the person.
#include "feature/settings/NodeRelays.h"

#include "feature/settings/MyRelays.h"
#include "foundation/i18n/LocalizationService.h"

#include <gtest/gtest.h>

namespace {

using pbr::NodeRelayFacts;
using pbr::RelayId;
using pbr::RelayRegistrationRecord;

constexpr int64_t kMarch1st2027 = 1803859200000; // 2027-03-01T00:00:00Z

void LoadLocales() {
#ifdef PP_BROWSER_ASSETS_DIR
  ASSERT_TRUE(pbr::LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
#endif
  pbr::LocalizationService::Instance().SetPreferredLanguage("en");
}

RelayId IdOf(const uint8_t fill) {
  return RelayId::FromRaw(std::vector<uint8_t>(pp::core::kRelayIdBytes, fill)).value();
}

} // namespace

TEST(NodeRelaysTest, OursListsWhoIsInvitedAFriendsSaysWhose) {
  LoadLocales();
  NodeRelayFacts ours{
      .relay_id = IdOf(0x21),
      .ours = true,
      .registration = {.state = RelayRegistrationRecord::State::Registered, .expires_at = "2027-03-01T00:00:00.000Z"},
      .reach = NodeRelayFacts::Reach::Ok,
      .invitees = {{.account_id = "bobaccountid", .name = "Bob", .expires_at_ms = kMarch1st2027, .confirmed = true},
                   {.account_id = "carolaccountid", .expires_at_ms = kMarch1st2027}}};
  NodeRelayFacts friends{.relay_id = IdOf(0x22), .owner_name = "Ann", .reach = NodeRelayFacts::Reach::Failed};
  const pbr::NodeRelaysView view = pbr::NodeRelaysViewFor({ours, friends}, false, true);

  ASSERT_EQ(view.relays.size(), 2u);
  const pbr::NodeRelayRowView& mine = view.relays[0];
  EXPECT_EQ(mine.relay_id, IdOf(0x21).ToString());
  EXPECT_EQ(mine.label, "Your relay (" + IdOf(0x21).ToString().substr(6, 8) + ")");
  EXPECT_EQ(mine.state, "Registered until 2027-03-01");
  EXPECT_EQ(mine.state_kind, "ok");
  EXPECT_EQ(mine.reach, "Reachable");
  EXPECT_TRUE(mine.can_invite);
  EXPECT_TRUE(mine.can_remove);
  ASSERT_EQ(mine.invitees.size(), 2u);
  EXPECT_EQ(mine.invitees[0].text, "Bob · invited until 2027-03-01");
  EXPECT_EQ(mine.invitees[1].text, "carolacc · waiting for their app to accept") << "no name: the id short";
  EXPECT_TRUE(mine.invitees[1].can_revoke);

  const pbr::NodeRelayRowView& anns = view.relays[1];
  EXPECT_EQ(anns.label, "Ann's relay");
  EXPECT_EQ(anns.state, "Registering…");
  EXPECT_TRUE(anns.reach_failed);
  EXPECT_FALSE(anns.can_invite) << "only the owner invites";
  EXPECT_TRUE(anns.can_remove);
}

TEST(NodeRelaysTest, OnlyTheMainDeviceChangesThemAndAddsUpToFour) {
  LoadLocales();
  const NodeRelayFacts ours{.relay_id = IdOf(0x21), .ours = true, .invitees = {{.account_id = "bobaccountid"}}};
  const pbr::NodeRelaysView shown = pbr::NodeRelaysViewFor({ours}, true, false);
  EXPECT_FALSE(shown.can_add);
  EXPECT_FALSE(shown.can_change_delivery);
  EXPECT_TRUE(shown.delivery_all) << "the choice shows on every device";
  EXPECT_FALSE(shown.relays[0].can_remove);
  EXPECT_FALSE(shown.relays[0].can_invite);
  EXPECT_FALSE(shown.relays[0].invitees[0].can_revoke);

  EXPECT_TRUE(pbr::NodeRelaysViewFor({ours, ours, ours}, false, true).can_add);
  EXPECT_FALSE(pbr::NodeRelaysViewFor({ours, ours, ours, ours}, false, true).can_add) << "the card's bound";
}

TEST(NodeRelaysTest, AnInviteWaitingSaysWhoAndUntilWhen) {
  LoadLocales();
  const auto views = pbr::PendingRelayInvitesViewFor({{.relay_id = IdOf(0x22),
                                                       .from_account_id = "annaccountid",
                                                       .from_name = "Ann",
                                                       .expires_at_ms = kMarch1st2027}});
  ASSERT_EQ(views.size(), 1u);
  EXPECT_EQ(views[0].relay_id, IdOf(0x22).ToString());
  EXPECT_EQ(views[0].from_account_id, "annaccountid");
  EXPECT_EQ(views[0].text, "Ann invited you to their relay");
  EXPECT_EQ(views[0].until, "Valid until 2027-03-01");
}

TEST(NodeRelaysTest, TheAddFieldTellsANodeRelaysLinkFromAnHttpsOne) {
  EXPECT_TRUE(pbr::IsNodeRelayLinkText("pp-relay-v1:{\"p\":\"Qm…\"}"));
  EXPECT_TRUE(pbr::IsNodeRelayLinkText("Use my relay: pp-relay-v1:{\"p\":\"Qm…\"}")) << "found in pasted text";
  EXPECT_FALSE(pbr::IsNodeRelayLinkText("https://relay.example.org#relay:abc"));
}

TEST(NodeRelaysTest, NodeRelayRefusalsAreInWords) {
  LoadLocales();
  for (const char* code : {"relay_link_unreadable", "relay_needs_app_upgrade", "relay_not_ours", "relay_invite_none",
                           "relay_invitee_not_a_contact"}) {
    const std::string text = pbr::MyRelaysFailureText(pp::Error(code));
    EXPECT_NE(text, code);
    EXPECT_EQ(text.find("settings."), std::string::npos) << code;
  }
}

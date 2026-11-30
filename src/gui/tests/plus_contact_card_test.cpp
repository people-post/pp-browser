// The chat "+" menu's Contact card and the page a tapped card opens (DEV/PLAN-plus-share-contact-card.md): the menu's
// entries run what they say, the strings exist in both languages, and the member page that comes from a card adds
// from the card, never from the directory.
#include "foundation/i18n/LocalizationService.h"
#include "gui/chat/AttachCardMenu.h"
#include "gui/contacts/ContactsController.h"
#include "lib/ui/PeoplePickerLogic.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace pbr {
namespace {

std::string ReadAsset(const std::string& relative) {
  std::ifstream in(std::filesystem::path(PP_BROWSER_ASSETS_DIR) / relative);
  std::stringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

class PlusContactCardTest : public ::testing::Test {
protected:
  static void SetUpTestSuite() { ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR)); }
  void SetUp() override { LocalizationService::Instance().SetPreferredLanguage("en"); }
};

// A computer's "+" is a small menu: File first (the system dialog opens only when it is chosen), then Contact card.
TEST_F(PlusContactCardTest, TheComputerMenuIsFileThenCardAndEachRunsOnlyItself) {
  int files = 0;
  int cards = 0;
  const std::vector<ContextMenuAction> actions = ComputerAttachActions([&]() { ++files; }, [&]() { ++cards; });
  ASSERT_EQ(actions.size(), 2u);
  EXPECT_EQ(actions[0].label, "File");
  EXPECT_EQ(actions[1].label, "Contact card");
  EXPECT_EQ(files + cards, 0) << "building the menu opens nothing";
  actions[0].run();
  EXPECT_EQ(files, 1);
  EXPECT_EQ(cards, 0);
  actions[1].run();
  EXPECT_EQ(files, 1);
  EXPECT_EQ(cards, 1) << "the picker is asked for once";
}

TEST_F(PlusContactCardTest, TheCardEntryHasAnIconThatExists) {
  const ContextMenuAction action = ContactCardAttachAction([]() {});
  EXPECT_EQ(action.id, "chat_attach_contact_card");
  ASSERT_FALSE(action.icon.empty());
  EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(PP_BROWSER_ASSETS_DIR) / "views" / action.icon))
      << action.icon;
}

TEST_F(PlusContactCardTest, EveryNewStringIsInBothLanguages) {
  for (const char* key :
       {"chat.attach.contact_card", "chat.attach.contact_card.title", "chat.attach.contact_card.send",
        "chat.attach.contact_card.limit", "chat.attach.contact_card.none", "chat.attach.contact_card.sent_n",
        "chat.attach.contact_card.failed_n", "chat.card.is_me", "chat.card.invalid", "chat.card.contact_card",
        "contacts.member.from_card", "contacts.member.same_name"}) {
    for (const char* language : {"en", "zh-Hans"}) {
      LocalizationService::Instance().SetPreferredLanguage(language);
      EXPECT_NE(Tr(key), key) << key << " in " << language;
    }
  }
  LocalizationService::Instance().SetPreferredLanguage("en");
  EXPECT_EQ(Tr("contacts.member.same_name", {{"name", "Amy"}}),
            "You already have a contact named Amy. Make sure this is the same person.");
  EXPECT_EQ(Tr("chat.attach.contact_card.sent_n", {{"count", "3"}}), "Sent 3 contact cards");
}

TEST(PlusContactCardPageTest, BothContactPagesCarryTheTwoReminderLines) {
  for (const char* view : {"views/contact_detail.rml", "views/contact_detail_wide.rml"}) {
    const std::string rml = ReadAsset(view);
    EXPECT_NE(rml.find("data-if=\"selected.member_from_card\">{{i18n:contacts.member.from_card}}"), std::string::npos)
        << view;
    EXPECT_NE(rml.find("data-if=\"selected.member_same_name != ''\">{{selected.member_same_name}}"), std::string::npos)
        << view;
    EXPECT_NE(
        rml.find(
            "data-if=\"!selected.member_from_dm && !selected.member_from_card\">{{i18n:contacts.member_not_contact}}"),
        std::string::npos)
        << view << ": a card's page does not say the person is in this group";
  }
}

// ChatController cannot be built in a unit test, so the phone card and the iPad / small menus (which need a tap's
// element) are pinned in its source: each ends with the same Contact card entry, before the Cancel row where there is one.
TEST(PlusContactCardMenusTest, ThePhoneAndTabletMenusEndWithTheContactCardEntry) {
  std::ifstream in(std::string(PP_SOURCE_DIR) + "/src/gui/chat/ChatController.cpp");
  std::stringstream buffer;
  buffer << in.rdbuf();
  const std::string source = buffer.str();
  const size_t begin = source.find("void ChatController::OnAttachFile(");
  ASSERT_NE(begin, std::string::npos);
  const std::string attach = source.substr(begin, source.find("void ChatController::ShowPictureSendChoice(") - begin);
  EXPECT_NE(attach.find("phone_actions.push_back(ContactCardAttachAction(open_card));"), std::string::npos)
      << "the compact phone card";
  EXPECT_NE(attach.find("wide_actions.push_back(ContactCardAttachAction(open_card));"), std::string::npos)
      << "the iPad / expanded menu";
  EXPECT_NE(
      attach.find("actions.push_back(ContactCardAttachAction(open_card));\n  actions.push_back(AttachCancelAction());"),
      std::string::npos)
      << "the small menu, before Cancel";
  EXPECT_NE(attach.find("ComputerAttachActions(pick_file(), open_card)"), std::string::npos) << "the computer's menu";
}

// "Send" of a choose-and-return picker looks off until something is ticked (a bound class: this engine's <button> never
// takes the :disabled look); the tap is ignored by PeoplePickerController::OnConfirm, whose cta_enabled_ is false then.
TEST(PlusContactCardPickerTest, SendLooksOffUntilSomeoneIsTicked) {
  for (const char* view : {"views/people_picker.rml", "views/people_picker_wide.rml"}) {
    EXPECT_NE(ReadAsset(view).find("data-class-people-picker-cta--off=\"choose_mode && !cta_enabled\""),
              std::string::npos)
        << view;
  }
  EXPECT_NE(ReadAsset("themes/components.rcss").find(".people-picker-cta--off {\n  opacity: 0.4;"), std::string::npos);
  EXPECT_EQ(ComputePeoplePickerCta(PeoplePickerMode::ChooseTargets, 0), PeoplePickerCta::Disabled);
  EXPECT_EQ(ComputePeoplePickerCta(PeoplePickerMode::ChooseTargets, 1), PeoplePickerCta::Send);
}

TEST_F(PlusContactCardTest, TheCardLinesOfTheMemberPageEndWithAFullStop) {
  EXPECT_EQ(Tr("contacts.member.from_card").back(), '.');
  LocalizationService::Instance().SetPreferredLanguage("zh-Hans");
  EXPECT_NE(Tr("contacts.member.from_card").find("。"), std::string::npos);
  EXPECT_EQ(Tr("contacts.member.from_card").substr(Tr("contacts.member.from_card").size() - 3), "。");
}

class CardPageTest : public PlusContactCardTest {
protected:
  void SetUp() override {
    PlusContactCardTest::SetUp();
    MessagingContactsPorts ports;
    ports.snapshot = []() {
      MessagingView view;
      view.initialized = true;
      return view;
    };
    ports.list_contacts = [this]() -> Roe<std::vector<Contact>> {
      std::vector<Contact> all;
      for (const auto& entry : contacts_) {
        all.push_back(entry.second);
      }
      return all;
    };
    ports.get_contact = [this](const std::string& id) -> Roe<std::optional<Contact>> {
      const auto it = contacts_.find(id);
      return it == contacts_.end() ? std::optional<Contact>{} : std::optional<Contact>{it->second};
    };
    ports.search_people = [this](const std::string& query) -> Roe<std::vector<mesh::DirectoryHit>> {
      lookups_.push_back(query);
      return Error("the directory is not reachable");
    };
    ports.add_contact_from_card = [this](const ChatContactCardFields& card) -> Roe<Contact> {
      added_with_.push_back(card.card_json);
      Contact contact;
      contact.id = "c-new";
      contact.local.display_name = card.display_name;
      contact.remote.ids = {{mesh::ContactIdKind::Account, "acct-newt", true}};
      SyncContactMirrors(contact);
      contacts_[contact.id] = contact;
      return contact;
    };
    controller_.BindContactsPorts(ports);
    ShellFeedbackPorts feedback;
    feedback.show_toast = [this](const std::string& message, ToastDuration) { toasts_.push_back(message); };
    controller_.BindShellFeedback(feedback);
  }

  ChatContactCardFields Card() { return {.display_name = "Newt", .card_json = R"({"account_id":"acct-newt"})"}; }

  std::map<std::string, Contact> contacts_;
  ContactsController controller_;
  std::vector<std::string> lookups_;
  std::vector<std::string> added_with_;
  std::vector<std::string> toasts_;
};

TEST_F(CardPageTest, ACardOpensTheMemberPageWithTheNameFromTheCard) {
  controller_.OnShowCardSheet("acct-newt", Card(), /*same_name_contact=*/"");
  const ContactsController::ContactDetail& page = controller_.Selected();
  EXPECT_TRUE(page.member_preview);
  EXPECT_TRUE(page.member_from_card);
  EXPECT_EQ(std::string(page.title.c_str()), "Newt");
  EXPECT_EQ(std::string(page.member_account.c_str()), "acct-newt");
  EXPECT_TRUE(page.id.empty()) << "not a contact yet";
  EXPECT_TRUE(std::string(page.member_same_name.c_str()).empty());
  EXPECT_TRUE(lookups_.empty()) << "showing the page asks the directory nothing";
}

TEST_F(CardPageTest, ASameNamedContactTurnsOnTheReminderWithTheirName) {
  controller_.OnShowCardSheet("acct-newt", Card(), "Newt (work)");
  EXPECT_EQ(std::string(controller_.Selected().member_same_name.c_str()),
            "You already have a contact named Newt (work). Make sure this is the same person.");
}

TEST_F(CardPageTest, AddingFromTheCardUsesTheCardAndNeverAsksTheDirectory) {
  controller_.OnShowCardSheet("acct-newt", Card(), "");
  controller_.OnAddMemberFromCard();
  EXPECT_EQ(added_with_, (std::vector<std::string>{R"({"account_id":"acct-newt"})"}));
  EXPECT_TRUE(lookups_.empty()) << "no directory query: it would fail here, and the add still works";
  EXPECT_EQ(std::string(controller_.Selected().id.c_str()), "c-new") << "the page turned into their own";
  EXPECT_FALSE(controller_.Selected().member_preview);
  ASSERT_FALSE(toasts_.empty());
  EXPECT_EQ(toasts_.back(), "Added Newt");
}

TEST_F(CardPageTest, AGroupMemberPageIsNotACardPage) {
  controller_.OnShowMember("acct-zed", "Zed", "", /*from_dm=*/false);
  EXPECT_TRUE(controller_.Selected().member_preview);
  EXPECT_FALSE(controller_.Selected().member_from_card);
  EXPECT_TRUE(std::string(controller_.Selected().member_same_name.c_str()).empty());
  controller_.OnAddMemberFromCard();
  EXPECT_TRUE(added_with_.empty()) << "only a card's page adds from a card";
}

} // namespace
} // namespace pbr

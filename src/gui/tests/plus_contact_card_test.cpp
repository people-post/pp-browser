// The chat "+" menu's Contact card and the page a tapped card opens (DEV/PLAN-plus-share-contact-card.md): the menu's
// entries run what they say, the strings exist in both languages, and the member page that comes from a card adds
// from the card, never from the directory.
#include "common/runtime/AppRuntime.h"
#include "foundation/i18n/LocalizationService.h"
#include "gui/chat/AttachCardMenu.h"
#include "gui/contacts/ContactsController.h"
#include "lib/ui/PeoplePickerLogic.h"

#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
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

// The contact page's Share > a chat (ContactsController::ShareContactTo): a failure to GET the card asks for it once and
// tries again, as it always did; a failure to SEND into the chat never asks.
// Everywhere a lock, a sign-out or a teardown stops a forward it stops the contact-card picker and send too (the picker
// would list the old profile's contacts).
TEST(PlusContactCardWiringTest, EveryStopOfTheForwardFlowAlsoStopsTheCardFlow) {
  std::ifstream in(std::string(PP_SOURCE_DIR) + "/src/gui/chat/ChatController.cpp");
  std::stringstream buffer;
  buffer << in.rdbuf();
  const std::string source = buffer.str();
  size_t sites = 0;
  for (size_t at = source.find("forward_flow_->Stop();"); at != std::string::npos;
       at = source.find("forward_flow_->Stop();", at + 1)) {
    ++sites;
    const size_t next_line = source.find('\n', at);
    ASSERT_NE(next_line, std::string::npos);
    EXPECT_EQ(source.compare(source.find_first_not_of(' ', next_line + 1), 22, "card_flow_->Stop();   "), 0)
        << "the line after the forward flow's Stop (site " << sites << ")";
  }
  EXPECT_EQ(sites, 3u) << "the messaging teardown, the profile reset and the vault lock";
}

class ContactPageShareTest : public PlusContactCardTest {
protected:
  void SetUp() override {
    PlusContactCardTest::SetUp();
    ContactsController::InstallInstance(controller_);
    AppRuntime::Initialize(AppRuntimeConfig{});
    Contact amy;
    amy.id = "c-amy";
    amy.local.display_name = "Amy";
    amy.remote.ids = {{mesh::ContactIdKind::Account, "acct-amy", true}};
    SyncContactMirrors(amy);
    MessagingContactsPorts ports;
    ports.snapshot = []() {
      MessagingView view;
      view.initialized = true;
      return view;
    };
    ports.get_contact = [amy](const std::string&) -> Roe<std::optional<Contact>> {
      return std::optional<Contact>(amy);
    };
    ports.send_held = [](const std::string&) { return false; };
    ports.share_contact = [this](const std::string&, const std::string&) {
      ++shares_;
      ContactShareResult result;
      if (shares_ <= failures_) {
        result.message = Error("could not share");
        result.failed_at = stage_;
      } else {
        result.message = ThreadMessage{};
      }
      return result;
    };
    ports.refresh_contact_card = [this](const Contact&, std::function<void(bool)> done) {
      ++refreshes_;
      done(true);
    };
    controller_.BindContactsPorts(ports);
    ShellFeedbackPorts feedback;
    feedback.show_toast = [this](const std::string& message, ToastDuration) { toasts_.push_back(message); };
    controller_.BindShellFeedback(feedback);
  }

  ContactsController controller_;
  ContactShareStage stage_ = ContactShareStage::Card;
  int failures_ = 0;
  std::atomic<int> shares_{0};
  std::atomic<int> refreshes_{0};
  std::vector<std::string> toasts_;

  /** The share runs on a worker and answers on the UI queue: pump the queue until `done` or a second has passed. */
  template <typename Done>
  void PumpUntil(Done done, const int max_ms = 1000) {
    for (int i = 0; i < max_ms / 5 && !done(); ++i) {
      AppRuntime::RunUITasks();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    AppRuntime::RunUITasks();
  }
};

TEST_F(ContactPageShareTest, ACardThatCouldNotBeHadIsAskedForOnceAndTheShareGoesThrough) {
  failures_ = 1;
  stage_ = ContactShareStage::Card;
  controller_.ShareContactTo("chat-bob", "c-amy", "Bob");
  PumpUntil([this]() { return !toasts_.empty(); }); // the share is on a worker, the refresh answers on the UI queue
  EXPECT_EQ(refreshes_, 1);
  EXPECT_EQ(shares_, 2);
  ASSERT_FALSE(toasts_.empty());
  EXPECT_EQ(toasts_.back(), "Contact shared with Bob");
}

TEST_F(ContactPageShareTest, AFailureToSendIntoTheChatNeverAsksForTheCard) {
  failures_ = 1;
  stage_ = ContactShareStage::Send;
  controller_.ShareContactTo("chat-bob", "c-amy", "Bob");
  PumpUntil([]() { return false; }, 200); // long enough for a worker share and any retry that would follow it
  EXPECT_EQ(refreshes_, 0);
  EXPECT_EQ(shares_, 1);
  for (const std::string& toast : toasts_) {
    EXPECT_NE(toast, "Contact shared with Bob");
  }
}

class CardPageTest : public PlusContactCardTest {
protected:
  void SetUp() override {
    PlusContactCardTest::SetUp();
    ContactsController::InstallInstance(controller_);
    AppRuntime::Initialize(AppRuntimeConfig{});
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
      std::lock_guard<std::mutex> lock(lookups_mutex_); // the directory is asked on a worker
      lookups_.push_back(query);
      return Error("the directory is not reachable");
    };
    ports.check_contact_card = [this](const ChatContactCardFields&) -> Roe<std::string> {
      if (!card_checks_out_) {
        return Error("bad signature");
      }
      return std::string("acct-newt");
    };
    ports.add_contact_from_card = [this](const ChatContactCardFields& card) -> Roe<Contact> {
      added_with_.push_back(card.card_json);
      if (store_refuses_) {
        return Error("older than the card already kept");
      }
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

  /** The directory lookups so far, waiting up to three seconds for `count` of them (a worker makes them). */
  std::vector<std::string> LookupsWaitingFor(const size_t count, const int max_ms = 3000) {
    for (int i = 0; i < max_ms / 10; ++i) {
      {
        std::lock_guard<std::mutex> lock(lookups_mutex_);
        if (lookups_.size() >= count) {
          break;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::lock_guard<std::mutex> lock(lookups_mutex_);
    return lookups_;
  }

  std::map<std::string, Contact> contacts_;
  ContactsController controller_;
  std::mutex lookups_mutex_;
  bool card_checks_out_ = true;
  bool store_refuses_ = false;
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

// The store can refuse a card that checks out (this device already holds a newer one of theirs): the usual add by
// Account ID takes over.
TEST_F(CardPageTest, ARefusedCardThatStillChecksOutFallsBackToAddingByAccount) {
  store_refuses_ = true;
  controller_.OnShowCardSheet("acct-newt", Card(), "");
  controller_.OnAddMemberFromCard();
  EXPECT_EQ(LookupsWaitingFor(1), (std::vector<std::string>{"acct-newt"}))
      << "the page's own account, by the directory";
  EXPECT_TRUE(toasts_.empty() || toasts_.back() != "This contact card isn't valid.");
}

// A card that does not check out is not an excuse to add anyone by another way.
TEST_F(CardPageTest, ACardThatNoLongerChecksOutSaysSoAndAddsNothing) {
  store_refuses_ = true;
  card_checks_out_ = false;
  controller_.OnShowCardSheet("acct-newt", Card(), "");
  controller_.OnAddMemberFromCard();
  EXPECT_TRUE(LookupsWaitingFor(1, 300).empty()) << "no fallback lookup";
  ASSERT_FALSE(toasts_.empty());
  EXPECT_EQ(toasts_.back(), "This contact card isn't valid");
  EXPECT_TRUE(controller_.Selected().member_preview) << "the page stays as it was";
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

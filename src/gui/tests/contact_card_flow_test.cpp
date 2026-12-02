// The chat "+ > Contact card" flow and a tap on a card (DEV/PLAN-plus-share-contact-card.md), driven the way
// ChatController drives it: a presenter over a fake of the messaging calls, a fake picker and a log of the pills.
#include "common/ValueJson.h"
#include "foundation/i18n/LocalizationService.h"
#include "gui/chat/ContactCardFlow.h"
#include "lib/delivery/ChatPayloadCodec.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace pbr {
namespace {

Contact MakeContact(const std::string& id, const std::string& name, const std::string& account) {
  Contact contact;
  contact.id = id;
  contact.local.display_name = name;
  contact.remote.ids = {{mesh::ContactIdKind::Account, account, true}};
  SyncContactMirrors(contact);
  return contact;
}

ThreadMessage CardMessage(const std::string& id, const std::string& name, const std::string& account) {
  ChatContactCardFields card;
  card.display_name = name;
  card.card_json = "{\"account_id\":\"" + account + "\"}";
  ThreadMessage row;
  row.id = id;
  row.thread_id = "chat";
  row.content_type = ChatContentType::ContactCard;
  row.payload_json = ChatPayloadCodec::ContactCardFieldsToJson(card);
  return row;
}

class ContactCardFlowTest : public ::testing::Test {
protected:
  static void SetUpTestSuite() { ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR)); }

  ContactCardFlowTest() {
    LocalizationService::Instance().SetPreferredLanguage("en");
    contacts_ = {MakeContact("c-amy", "Amy", "acct-amy"), MakeContact("c-zed", "Zed", "acct-zed"),
                 MakeContact("c-eli", "Eli", "acct-eli"), MakeContact("c-bob", "Bob", "acct-bob")};
    Thread bob;
    bob.id = "chat";
    bob.kind = ThreadKind::Direct;
    bob.participant_contact_ids = {"c-bob"};
    bob.peer_identity_value = "acct-bob";
    threads_["chat"] = bob;

    ContactCardPorts ports;
    ports.active_thread = []() { return std::string("chat"); };
    ports.contacts = [this]() { return contacts_; };
    ports.thread = [this](const std::string& id) -> std::optional<Thread> {
      const auto it = threads_.find(id);
      return it == threads_.end() ? std::nullopt : std::optional<Thread>(it->second);
    };
    ports.my_account = []() { return std::string("acct-me"); };
    ports.support_account = []() { return std::string(); };
    ports.send_held = [this](const std::string&) { return held_; };
    ports.share = [this](const std::string& thread, const std::string& contact) {
      ContactShareResult result;
      if (failing_.count(contact) > 0) {
        result.message = Error("Thread not found");
        result.failed_at = ContactShareStage::Send;
        return result;
      }
      shared_.push_back(thread + ":" + contact);
      result.message = ThreadMessage{};
      return result;
    };
    ports.get_message = [this](const std::string&, const std::string& id) -> std::optional<ThreadMessage> {
      const auto it = messages_.find(id);
      return it == messages_.end() ? std::nullopt : std::optional<ThreadMessage>(it->second);
    };
    ports.check_card = [](const ChatContactCardFields& card) -> Roe<std::string> {
      auto json = TryParseObject(card.card_json);
      const std::string account = json ? json->getString("account_id").value_or("") : std::string();
      if (account.empty() || account == "forged") {
        return Error("bad card");
      }
      return account;
    };
    presenter_.SetContactCardPortsForTest(std::move(ports));
    presenter_.SetContactCardPostForTest([this](std::function<void()> task) { posted_.push_back(std::move(task)); });
    presenter_.SetContactCardWorkerPostForTest([](std::function<void()> task) { task(); }); // the share's own thread

    ContactCardFlowPorts flow_ports;
    flow_ports.open_picker = [this](PeoplePickerChooseOptions options, PeoplePickerChooseDone done,
                                    std::function<void()>) {
      ++pickers_;
      picker_options_ = std::move(options);
      picker_done_ = std::move(done);
    };
    flow_ports.close_picker = [this]() { ++closes_; };
    flow_ports.pill = [this](const std::string& message) { pills_.push_back(message); };
    flow_ports.problem = [this](const std::string& message) { problems_.push_back(message); };
    flow_ports.chat_title = []() { return std::string("Bob"); };
    flow_ports.show_contact = [this](const std::string& id) { opened_contact_ = id; };
    flow_ports.show_card_page = [this](const std::string& account, const ChatContactCardFields& card,
                                       const std::string& same_name) {
      card_page_ = account + "|" + card.display_name + "|" + same_name;
    };
    flow_ = std::make_unique<ContactCardFlow>(presenter_, std::move(flow_ports));
  }

  /** Ticks the contacts `ids` in the open picker and presses Send, then lets every posted turn run. */
  void PickAndSend(const std::vector<std::string>& ids) {
    ASSERT_TRUE(picker_done_);
    std::vector<ForwardTarget> chosen;
    for (const ForwardTarget& person : picker_options_.list()) {
      if (std::find(ids.begin(), ids.end(), person.contact_id) != ids.end()) {
        chosen.push_back(person);
      }
    }
    picker_done_(std::move(chosen));
    while (!posted_.empty()) {
      auto task = std::move(posted_.front());
      posted_.pop_front();
      task();
    }
  }

  std::vector<Contact> contacts_;
  std::map<std::string, Thread> threads_;
  std::map<std::string, ThreadMessage> messages_;
  bool held_ = false;
  std::set<std::string> failing_;
  std::vector<std::string> shared_;
  ChatPresenter presenter_;
  std::deque<std::function<void()>> posted_;
  std::unique_ptr<ContactCardFlow> flow_;
  int pickers_ = 0;
  int closes_ = 0;
  PeoplePickerChooseOptions picker_options_;
  PeoplePickerChooseDone picker_done_;
  std::vector<std::string> pills_;
  std::vector<std::string> problems_;
  std::string opened_contact_;
  std::string card_page_;
};

TEST_F(ContactCardFlowTest, NobodyToShareIsAPillAndNoPicker) {
  contacts_ = {MakeContact("c-bob", "Bob", "acct-bob")}; // only the chat's own person
  flow_->OpenPicker("chat");
  EXPECT_EQ(pickers_, 0);
  EXPECT_EQ(pills_, (std::vector<std::string>{"No contacts to share yet"}));
}

TEST_F(ContactCardFlowTest, AHeldChatIsAPillAndNoPicker) {
  held_ = true;
  flow_->OpenPicker("chat");
  EXPECT_EQ(pickers_, 0);
  EXPECT_EQ(pills_, (std::vector<std::string>{"They haven't added you yet, so this can't be sent right now."}));
}

TEST_F(ContactCardFlowTest, ThePickerNamesTheChatLimitsToTenAndListsInContactOrder) {
  flow_->OpenPicker("chat");
  ASSERT_EQ(pickers_, 1);
  EXPECT_EQ(picker_options_.title, "Share contacts with Bob");
  EXPECT_EQ(picker_options_.send_label, "Send");
  EXPECT_EQ(picker_options_.max_targets, 10u);
  std::vector<std::string> ids;
  for (const ForwardTarget& person : picker_options_.list()) {
    ids.push_back(person.contact_id);
  }
  EXPECT_EQ(ids, (std::vector<std::string>{"c-amy", "c-eli", "c-zed"})) << "not Bob: it is his own chat";
}

TEST_F(ContactCardFlowTest, TheListIsInTheContactsPagesNameOrderLatinAndChineseTogether) {
  contacts_.push_back(MakeContact("c-zhang", "张伟", "acct-zhang"));
  contacts_.push_back(MakeContact("c-aming", "阿明", "acct-aming"));
  contacts_.push_back(MakeContact("c-num", "123 Studio", "acct-num"));
  flow_->OpenPicker("chat");
  std::vector<std::string> ids;
  for (const ForwardTarget& person : picker_options_.list()) {
    ids.push_back(person.contact_id);
  }
  // A-Z by Latin name or the pinyin initial of a Chinese one, names that start with anything else last; Bob is the
  // chat's own person and is not offered.
  EXPECT_EQ(ids, (std::vector<std::string>{"c-amy", "c-aming", "c-eli", "c-zed", "c-zhang", "c-num"}));
}

TEST_F(ContactCardFlowTest, OnePickedSendsOneCardAndTheSinglePillNamesTheSharedContact) {
  flow_->OpenPicker("chat");
  PickAndSend({"c-amy"});
  EXPECT_EQ(shared_, (std::vector<std::string>{"chat:c-amy"}));
  EXPECT_EQ(pills_, (std::vector<std::string>{"Sent Amy's contact card"})) << "Amy's card, not 'shared with Amy'";
  EXPECT_TRUE(problems_.empty());
}

TEST_F(ContactCardFlowTest, ThreePickedSendThreeCardsAndOnePill) {
  flow_->OpenPicker("chat");
  PickAndSend({"c-amy", "c-eli", "c-zed"});
  EXPECT_EQ(shared_.size(), 3u);
  EXPECT_EQ(pills_, (std::vector<std::string>{"Sent 3 contact cards"}));
  EXPECT_TRUE(problems_.empty());
}

TEST_F(ContactCardFlowTest, SomeFailingIsOneProblemPillWithTheRightCount) {
  failing_ = {"c-amy", "c-eli"};
  flow_->OpenPicker("chat");
  PickAndSend({"c-amy", "c-eli", "c-zed"});
  EXPECT_EQ(shared_, (std::vector<std::string>{"chat:c-zed"}));
  EXPECT_TRUE(pills_.empty());
  EXPECT_EQ(problems_, (std::vector<std::string>{"2 contact cards couldn't be sent. Try again later."}));
}

TEST_F(ContactCardFlowTest, OneFailingUsesTheSingularWords) {
  failing_ = {"c-amy"};
  flow_->OpenPicker("chat");
  PickAndSend({"c-amy", "c-zed"});
  EXPECT_EQ(problems_, (std::vector<std::string>{"1 contact card couldn't be sent. Try again later."}));
  problems_.clear();
  flow_->OpenPicker("chat");
  PickAndSend({"c-amy"}); // the only one picked
  EXPECT_EQ(problems_, (std::vector<std::string>{"1 contact card couldn't be sent. Try again later."}));
}

TEST_F(ContactCardFlowTest, StoppingMidSendSendsNoMoreAndSaysNothing) {
  flow_->OpenPicker("chat");
  picker_done_({picker_options_.list()[0], picker_options_.list()[1]});
  ASSERT_EQ(shared_.size(), 1u);
  flow_->Stop(); // a lock or sign-out
  while (!posted_.empty()) {
    auto task = std::move(posted_.front());
    posted_.pop_front();
    task();
  }
  EXPECT_EQ(shared_.size(), 1u);
  EXPECT_TRUE(pills_.empty());
  EXPECT_TRUE(problems_.empty());
}

TEST_F(ContactCardFlowTest, StoppingWithThePickerOpenClosesItAndALaterSendDoesNothing) {
  flow_->OpenPicker("chat");
  ASSERT_EQ(pickers_, 1);
  flow_->Stop(); // a lock or a profile reset
  EXPECT_EQ(closes_, 1);
  PickAndSend({"c-amy"}); // the old picker's Send arrives late
  EXPECT_TRUE(shared_.empty());
  EXPECT_TRUE(pills_.empty());
  flow_->Stop();
  EXPECT_EQ(closes_, 1) << "nothing is open to close the second time";
}

TEST_F(ContactCardFlowTest, APickerOpenedAfterAStopWorksAgain) {
  flow_->OpenPicker("chat");
  flow_->Stop();
  flow_->OpenPicker("chat");
  PickAndSend({"c-amy"});
  EXPECT_EQ(shared_, (std::vector<std::string>{"chat:c-amy"}));
}

TEST_F(ContactCardFlowTest, AFlowWithNoPillPortsStillRuns) {
  ContactCardFlowPorts bare;
  bare.open_picker = [this](PeoplePickerChooseOptions options, PeoplePickerChooseDone done, std::function<void()>) {
    picker_options_ = std::move(options);
    picker_done_ = std::move(done);
  };
  ContactCardFlow flow(presenter_, std::move(bare));
  held_ = true;
  flow.OpenPicker("chat"); // would say "held"
  held_ = false;
  messages_["bad"] = CardMessage("bad", "Mallory", "forged");
  flow.OpenCard("bad"); // would say "not valid"
  flow.OpenPicker("chat");
  failing_ = {"c-amy"};
  PickAndSend({"c-amy"}); // would say "couldn't be sent"
  SUCCEED();
}

TEST_F(ContactCardFlowTest, ATappedCardOfASavedContactOpensTheirPage) {
  messages_["m"] = CardMessage("m", "Amy!", "acct-amy");
  flow_->OpenCard("m");
  EXPECT_EQ(opened_contact_, "c-amy");
  EXPECT_TRUE(card_page_.empty());
}

TEST_F(ContactCardFlowTest, ATappedCardOfAStrangerOpensTheCardPageWithTheSameNameNote) {
  messages_["m"] = CardMessage("m", "amy", "acct-other");
  flow_->OpenCard("m");
  EXPECT_TRUE(opened_contact_.empty());
  EXPECT_EQ(card_page_, "acct-other|amy|Amy") << "the card's name and the saved contact who shares it";
}

TEST_F(ContactCardFlowTest, AnOwnCardAndABadCardOnlySaySoAndOpenNothing) {
  messages_["mine"] = CardMessage("mine", "Me", "acct-me");
  messages_["bad"] = CardMessage("bad", "Mallory", "forged");
  flow_->OpenCard("mine");
  flow_->OpenCard("bad");
  EXPECT_EQ(pills_, (std::vector<std::string>{"This is your own contact card", "This contact card isn't valid"}));
  EXPECT_TRUE(opened_contact_.empty());
  EXPECT_TRUE(card_page_.empty());
}

} // namespace
} // namespace pbr

// Sharing contact cards from a chat's "+" and opening a received one (DEV/PLAN-plus-share-contact-card.md): who the
// picker offers, how several cards are sent, and what a tap on a card opens. The messaging calls are a fake.
#include "feature/presenters/ChatPresenter.h"
#include "feature/presenters/ContactCardShare.h"

#include "common/ValueJson.h"
#include "lib/delivery/ChatPayloadCodec.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace pbr {
namespace {

Contact MakeContact(const std::string& id, const std::string& name, const std::string& account,
                    const TrustLevel trust = TrustLevel::Friendly) {
  Contact contact;
  contact.id = id;
  contact.local.display_name = name;
  contact.local.trust = trust;
  contact.remote.ids = {{mesh::ContactIdKind::Account, account, true}};
  SyncContactMirrors(contact);
  return contact;
}

std::string CardJson(const std::string& name, const std::string& account) {
  ChatContactCardFields card;
  card.display_name = name;
  card.card_json = "{\"account_id\":\"" + account + "\"}";
  return ChatPayloadCodec::ContactCardFieldsToJson(card);
}

ThreadMessage CardMessage(const std::string& id, const std::string& name, const std::string& account) {
  ThreadMessage row;
  row.id = id;
  row.thread_id = "chat";
  row.content_type = ChatContentType::ContactCard;
  row.payload_json = CardJson(name, account);
  return row;
}

ContactShareResult Sent() {
  ContactShareResult sent;
  sent.message = ThreadMessage{};
  return sent;
}

/** The card could not be had (the stage a refresh can mend), whatever the words say. */
ContactShareResult CardMissing(const std::string& words) {
  ContactShareResult result;
  result.message = Error(words);
  result.failed_at = ContactShareStage::Card;
  return result;
}

/** The send into the chat failed (the stage a refresh cannot mend), whatever the words say. */
ContactShareResult SendFailed(const std::string& words) {
  ContactShareResult result;
  result.message = Error(words);
  result.failed_at = ContactShareStage::Send;
  return result;
}

struct Shared {
  std::string thread;
  std::string contact;
};

/** The messaging calls the card flows make, as a fake. */
struct FakeCards {
  std::string active = "chat";
  std::string me = "acct-me";
  std::string support = "acct-support";
  std::vector<Contact> contacts;
  std::map<std::string, Thread> threads;
  std::map<std::string, ThreadMessage> messages;
  std::set<std::string> held;
  /** Contacts whose card cannot be sent until `refresh_gives` is true for them. */
  std::set<std::string> no_card;
  std::set<std::string> never;
  std::set<std::string> gone;
  bool refresh_gives = true;
  std::vector<Shared> shared;
  std::vector<std::string> refreshed;
  /** Runs inside each share, with the number of tries so far. */
  std::function<void(size_t)> during_share;
  size_t tries = 0;

  ContactCardPorts Ports() {
    ContactCardPorts ports;
    ports.active_thread = [this]() { return active; };
    ports.contacts = [this]() { return contacts; };
    ports.thread = [this](const std::string& id) -> std::optional<Thread> {
      const auto it = threads.find(id);
      return it == threads.end() ? std::nullopt : std::optional<Thread>(it->second);
    };
    ports.my_account = [this]() { return me; };
    ports.support_account = [this]() { return support; };
    ports.send_held = [this](const std::string& id) { return held.count(id) > 0; };
    ports.share = [this](const std::string& thread, const std::string& contact) -> ContactShareResult {
      ++tries;
      if (during_share) {
        during_share(tries);
      }
      if (gone.count(contact) > 0) {
        return SendFailed("Thread not found"); // a failure no new card mends
      }
      if (never.count(contact) > 0 || no_card.count(contact) > 0) {
        return CardMissing("No card for this contact yet");
      }
      shared.push_back({thread, contact});
      return Sent();
    };
    ports.refresh_card = [this](const std::string& contact, std::function<void(bool)> done) {
      refreshed.push_back(contact);
      if (refresh_gives) {
        no_card.erase(contact);
      }
      done(refresh_gives);
    };
    ports.get_message = [this](const std::string&, const std::string& id) -> std::optional<ThreadMessage> {
      const auto it = messages.find(id);
      return it == messages.end() ? std::nullopt : std::optional<ThreadMessage>(it->second);
    };
    ports.check_card = [](const ChatContactCardFields& card) -> Roe<std::string> {
      auto json = TryParseObject(card.card_json);
      const std::string account = json ? json->getString("account_id").value_or("") : std::string();
      if (account.empty() || account == "forged") {
        return Error("contact card: bad signature");
      }
      return account;
    };
    return ports;
  }
};

class ContactCardShareTest : public ::testing::Test {
protected:
  ContactCardShareTest() {
    cards.contacts = {MakeContact("c-zed", "Zed", "acct-zed"),
                      MakeContact("c-amy", "amy", "acct-amy"),
                      MakeContact("c-bob", "Bob", "acct-bob"),
                      MakeContact("c-bad", "Blocked Bo", "acct-bo", TrustLevel::Blocked),
                      MakeContact("c-help", "PP Support", "acct-support"),
                      MakeContact("c-me", "Me", "acct-me")};
    Thread bob;
    bob.id = "chat";
    bob.kind = ThreadKind::Direct;
    bob.participant_contact_ids = {"c-bob"};
    bob.peer_identity_value = "acct-bob";
    cards.threads["chat"] = bob;
    Thread club;
    club.id = "club";
    club.kind = ThreadKind::Group;
    club.participant_contact_ids = {"c-bob", "c-amy"};
    cards.threads["club"] = club;
    presenter.SetContactCardPortsForTest(cards.Ports());
    presenter.SetContactCardPostForTest([this](std::function<void()> task) { posted.push_back(std::move(task)); });
  }

  /** Runs the posted steps until none is left; returns how many ran. */
  size_t Drain() {
    size_t ran = 0;
    while (!posted.empty()) {
      auto task = std::move(posted.front());
      posted.pop_front();
      task();
      ++ran;
    }
    return ran;
  }

  /** Sends `ids` into `thread` through the presenter, one step per posted turn; the result once it has answered. */
  std::optional<ContactCardSendResult> Send(const std::string& thread, std::vector<std::string> ids) {
    presenter.SetContactCardPortsForTest(cards.Ports());
    last_result.reset();
    presenter.SendContactCards(thread, std::move(ids), [this](const ContactCardSendResult& r) { last_result = r; });
    last_posts = Drain();
    return last_result;
  }

  static std::vector<std::string> Sorted(std::vector<std::string> ids) {
    std::sort(ids.begin(), ids.end()); // the host orders the list, not the presenter
    return ids;
  }

  static std::vector<std::string> Ids(const std::vector<ForwardTarget>& targets) {
    std::vector<std::string> ids;
    for (const ForwardTarget& target : targets) {
      ids.push_back(target.contact_id);
    }
    return ids;
  }

  ChatPresenter presenter;
  FakeCards cards;
  std::deque<std::function<void()>> posted;
  std::optional<ContactCardSendResult> last_result;
  size_t last_posts = 0;
};

TEST_F(ContactCardShareTest, AOneToOneChatOffersEveryoneButBlockedSupportSelfAndTheOtherPerson) {
  EXPECT_EQ(Sorted(Ids(presenter.ContactCardCandidates("chat"))), (std::vector<std::string>{"c-amy", "c-zed"}));
  for (const ForwardTarget& target : presenter.ContactCardCandidates("chat")) {
    EXPECT_TRUE(target.thread_id.empty()) << "a person, not a chat";
  }
}

TEST_F(ContactCardShareTest, AGroupLeavesNobodyOutForBeingAMember) {
  EXPECT_EQ(Sorted(Ids(presenter.ContactCardCandidates("club"))),
            (std::vector<std::string>{"c-amy", "c-bob", "c-zed"}));
}

TEST_F(ContactCardShareTest, NobodyToShareMeansAnEmptyList) {
  cards.contacts = {MakeContact("c-bob", "Bob", "acct-bob")};
  presenter.SetContactCardPortsForTest(cards.Ports());
  EXPECT_TRUE(presenter.ContactCardCandidates("chat").empty());
}

TEST_F(ContactCardShareTest, ThreeCardsAreThreeSendsToThatChat) {
  const auto result = Send("chat", {"c-amy", "c-zed", "c-bob"});
  ASSERT_TRUE(result);
  EXPECT_EQ(result->sent, 3u);
  EXPECT_EQ(result->failed, 0u);
  ASSERT_EQ(cards.shared.size(), 3u);
  EXPECT_EQ(cards.shared[0].contact, "c-amy");
  EXPECT_EQ(cards.shared[2].contact, "c-bob");
  EXPECT_TRUE(cards.refreshed.empty());
}

TEST_F(ContactCardShareTest, ACardThatFailsTwiceIsOneFailureAndTheOthersAreSent) {
  cards.never = {"c-zed"};
  const auto result = Send("chat", {"c-amy", "c-zed", "c-bob"});
  ASSERT_TRUE(result);
  EXPECT_EQ(result->sent, 2u);
  EXPECT_EQ(result->failed, 1u);
  EXPECT_EQ(cards.refreshed, (std::vector<std::string>{"c-zed"})) << "asked for its card once";
  EXPECT_EQ(cards.shared.size(), 2u);
  EXPECT_EQ(cards.tries, 4u) << "c-zed was tried twice, the others once: nothing is queued again";
}

TEST_F(ContactCardShareTest, ACardMissingAtFirstIsSentAfterItsCardArrives) {
  cards.no_card = {"c-amy"};
  const auto result = Send("chat", {"c-amy"});
  ASSERT_TRUE(result);
  EXPECT_EQ(result->sent, 1u);
  EXPECT_EQ(cards.refreshed, (std::vector<std::string>{"c-amy"}));
}

TEST_F(ContactCardShareTest, AHeldChatSendsNothing) {
  cards.held = {"chat"};
  const auto result = Send("chat", {"c-amy", "c-zed"});
  ASSERT_TRUE(result);
  EXPECT_TRUE(result->held);
  EXPECT_EQ(result->sent, 0u);
  EXPECT_EQ(cards.tries, 0u);
}

TEST_F(ContactCardShareTest, SwitchingChatsMidwayStillSendsEveryCardToTheFirstChat) {
  cards.during_share = [this](const size_t tries) {
    if (tries == 1) {
      cards.active = "club"; // the user opens another chat after the first card
    }
  };
  const auto result = Send("chat", {"c-amy", "c-zed", "c-bob"});
  ASSERT_TRUE(result);
  EXPECT_EQ(result->sent, 3u);
  ASSERT_EQ(cards.shared.size(), 3u);
  for (const Shared& one : cards.shared) {
    EXPECT_EQ(one.thread, "chat");
  }
}

TEST_F(ContactCardShareTest, AGonePresenterEndsTheSendWithoutAWord) {
  std::optional<ContactCardSendResult> result;
  bool alive = true;
  cards.during_share = [&alive](const size_t) { alive = false; };
  SendContactCards(
      cards.Ports(), "chat", {"c-amy", "c-zed"}, [](std::function<void()> task) { task(); },
      [&alive]() { return alive; }, [&result](const ContactCardSendResult& r) { result = r; });
  EXPECT_FALSE(result.has_value());
  EXPECT_EQ(cards.shared.size(), 1u) << "the card under way went; no more were started";
}

TEST_F(ContactCardShareTest, EachCardTakesItsOwnTurnAndTheRunEndsWithOneResult) {
  int results = 0;
  presenter.SendContactCards("chat", {"c-amy", "c-zed", "c-bob"}, [&](const ContactCardSendResult&) { ++results; });
  EXPECT_EQ(cards.shared.size(), 1u) << "only the first card went in the turn that started it";
  EXPECT_EQ(results, 0);
  EXPECT_EQ(Drain(), 3u) << "one post after each card, the last one reports";
  EXPECT_EQ(cards.shared.size(), 3u);
  EXPECT_EQ(results, 1) << "exactly one result, so one pill";
}

TEST_F(ContactCardShareTest, AResetMidRunSendsNothingFurtherAndSaysNothing) {
  int results = 0;
  presenter.SendContactCards("chat", {"c-amy", "c-zed", "c-bob"}, [&](const ContactCardSendResult&) { ++results; });
  ASSERT_EQ(cards.shared.size(), 1u);
  presenter.ResetForNewProfile(); // a lock, a sign-out, messaging gone
  Drain();
  EXPECT_EQ(cards.shared.size(), 1u);
  EXPECT_EQ(results, 0);
}

TEST_F(ContactCardShareTest, ADestroyedPresenterLeavesTheQueuedStepHarmless) {
  int results = 0;
  {
    ChatPresenter gone;
    gone.SetContactCardPortsForTest(cards.Ports());
    gone.SetContactCardPostForTest([this](std::function<void()> task) { posted.push_back(std::move(task)); });
    gone.SendContactCards("chat", {"c-amy", "c-zed"}, [&](const ContactCardSendResult&) { ++results; });
  }
  Drain(); // the step posted before the presenter went away runs: it touches nothing
  EXPECT_EQ(cards.shared.size(), 1u);
  EXPECT_EQ(results, 0);
}

TEST_F(ContactCardShareTest, OnlyAFailureToGetTheCardAsksForItAgain) {
  cards.gone = {"c-zed"}; // fails with "Thread not found", not "no card yet"
  const auto result = Send("chat", {"c-zed"});
  ASSERT_TRUE(result);
  EXPECT_EQ(result->failed, 1u);
  EXPECT_TRUE(cards.refreshed.empty()) << "a gone chat is not mended by asking for the card";
  EXPECT_EQ(cards.tries, 1u);
}

TEST_F(ContactCardShareTest, AContactWithNoAccountIsNotOffered) {
  Contact nameless = MakeContact("c-none", "Aaa", "x");
  nameless.remote.ids.clear();
  SyncContactMirrors(nameless);
  cards.contacts.push_back(nameless);
  presenter.SetContactCardPortsForTest(cards.Ports());
  const auto ids = Ids(presenter.ContactCardCandidates("club"));
  EXPECT_EQ(std::count(ids.begin(), ids.end(), "c-none"), 0);
  EXPECT_EQ(ids.size(), 3u);
}

// check_card, share and the rest must all be wired from the facade: a missing one makes a tap say "not valid" (or a
// send fail) for every card, which no fake would show.
TEST(ContactCardPortsWiringTest, TheFacadePortsAreAllSet) {
  const ContactCardPorts ports = FacadeContactCardPorts(nullptr); // only built, never called
  EXPECT_TRUE(ports.active_thread);
  EXPECT_TRUE(ports.contacts);
  EXPECT_TRUE(ports.thread);
  EXPECT_TRUE(ports.my_account);
  EXPECT_TRUE(ports.support_account);
  EXPECT_TRUE(ports.send_held);
  EXPECT_TRUE(ports.share);
  EXPECT_TRUE(ports.refresh_card);
  EXPECT_TRUE(ports.get_message);
  EXPECT_TRUE(ports.check_card) << "an unwired check would turn every tapped card into \"not valid\"";
}

TEST(ContactCardRetryTest, ShareRetriesOnceAfterTheCardArrives) {
  int shares = 0;
  int refreshes = 0;
  std::vector<bool> results;
  ShareContactCardWithRetry(
      [&]() {
        ++shares;
        return shares == 1 ? CardMissing("No card for this contact yet") : Sent();
      },
      [&](std::function<void(bool)> kept) {
        ++refreshes;
        kept(true);
      },
      [&](bool shared) { results.push_back(shared); });
  EXPECT_EQ(shares, 2);
  EXPECT_EQ(refreshes, 1);
  EXPECT_EQ(results, (std::vector<bool>{true}));
}

TEST(ContactCardRetryTest, AnyFailureToGetTheCardAsksOnceWhateverItsWords) {
  int refreshes = 0;
  std::vector<bool> results;
  ShareContactCardWithRetry([]() { return CardMissing("lookup timed out"); },
                            [&](std::function<void(bool)> kept) {
                              ++refreshes;
                              kept(false);
                            },
                            [&](bool shared) { results.push_back(shared); });
  EXPECT_EQ(refreshes, 1) << "getting the card failed: asked once, as the contact page always did";
  EXPECT_EQ(results, (std::vector<bool>{false}));
}

TEST(ContactCardRetryTest, AFailureToSendNeverAsksEvenIfItsWordsSayNoCard) {
  int shares = 0;
  int refreshes = 0;
  std::vector<bool> results;
  ShareContactCardWithRetry(
      [&]() {
        ++shares;
        return SendFailed("No card for this contact yet"); // same words, other stage
      },
      [&](std::function<void(bool)> kept) {
        ++refreshes;
        kept(true);
      },
      [&](bool shared) { results.push_back(shared); });
  EXPECT_EQ(shares, 1);
  EXPECT_EQ(refreshes, 0) << "decided by where it failed, not by what the error says";
  EXPECT_EQ(results, (std::vector<bool>{false}));
}

TEST(ContactCardRetryTest, ShareGivesUpWhenNoCardComes) {
  int shares = 0;
  std::vector<bool> results;
  ShareContactCardWithRetry(
      [&]() {
        ++shares;
        return CardMissing("No card for this contact yet");
      },
      [&](std::function<void(bool)> kept) { kept(false); }, [&](bool shared) { results.push_back(shared); });
  EXPECT_EQ(shares, 1);
  EXPECT_EQ(results, (std::vector<bool>{false}));
}

TEST(ContactCardRetryTest, ShareThatWorksAsksForNothing) {
  int refreshes = 0;
  std::vector<bool> results;
  ShareContactCardWithRetry([]() { return Sent(); },
                            [&](std::function<void(bool)> kept) {
                              ++refreshes;
                              kept(true);
                            },
                            [&](bool shared) { results.push_back(shared); });
  EXPECT_EQ(refreshes, 0);
  EXPECT_EQ(results, (std::vector<bool>{true}));
}

TEST(ContactCardRetryTest, ShareWithoutARefreshPathFailsOnce) {
  std::vector<bool> results;
  ShareContactCardWithRetry([]() { return CardMissing("Messaging not ready"); }, nullptr,
                            [&](bool shared) { results.push_back(shared); });
  EXPECT_EQ(results, (std::vector<bool>{false}));
}

TEST_F(ContactCardShareTest, ACardOfASavedFriendOpensTheirPage) {
  cards.messages["m"] = CardMessage("m", "Bobby", "acct-bob");
  presenter.SetContactCardPortsForTest(cards.Ports());
  const ContactCardOpen open = presenter.OpenContactCard("m");
  EXPECT_EQ(open.kind, ContactCardOpen::Kind::Contact);
  EXPECT_EQ(open.contact_id, "c-bob");
}

TEST_F(ContactCardShareTest, ACardOfABlockedFriendStillOpensTheirPageAndChangesNothing) {
  cards.messages["m"] = CardMessage("m", "Bo", "acct-bo");
  presenter.SetContactCardPortsForTest(cards.Ports());
  const ContactCardOpen open = presenter.OpenContactCard("m");
  EXPECT_EQ(open.kind, ContactCardOpen::Kind::Contact);
  EXPECT_EQ(open.contact_id, "c-bad");
  EXPECT_EQ(cards.tries, 0u);
}

TEST_F(ContactCardShareTest, ACardOfSomeoneNewOpensThePreviewAndCarriesTheCard) {
  cards.messages["m"] = CardMessage("m", "Newt", "acct-newt");
  presenter.SetContactCardPortsForTest(cards.Ports());
  const ContactCardOpen open = presenter.OpenContactCard("m");
  EXPECT_EQ(open.kind, ContactCardOpen::Kind::Stranger);
  EXPECT_EQ(open.account_id, "acct-newt");
  EXPECT_EQ(open.name, "Newt");
  EXPECT_EQ(open.card.card_json, "{\"account_id\":\"acct-newt\"}") << "the card itself, not a message id";
  EXPECT_TRUE(open.same_name_contact.empty());
}

TEST_F(ContactCardShareTest, OurOwnCardOpensNothing) {
  cards.messages["m"] = CardMessage("m", "Me", "acct-me");
  presenter.SetContactCardPortsForTest(cards.Ports());
  EXPECT_EQ(presenter.OpenContactCard("m").kind, ContactCardOpen::Kind::Mine);
}

TEST_F(ContactCardShareTest, ACardThatDoesNotCheckOutOpensNothing) {
  cards.messages["forged"] = CardMessage("forged", "Mallory", "forged");
  ThreadMessage text = CardMessage("text", "x", "acct-x");
  text.content_type = ChatContentType::Text;
  cards.messages["text"] = text;
  ThreadMessage broken = CardMessage("broken", "x", "acct-x");
  broken.payload_json = "not json";
  cards.messages["broken"] = broken;
  presenter.SetContactCardPortsForTest(cards.Ports());
  EXPECT_EQ(presenter.OpenContactCard("forged").kind, ContactCardOpen::Kind::Invalid);
  EXPECT_EQ(presenter.OpenContactCard("text").kind, ContactCardOpen::Kind::Invalid);
  EXPECT_EQ(presenter.OpenContactCard("broken").kind, ContactCardOpen::Kind::Invalid);
  EXPECT_EQ(presenter.OpenContactCard("gone").kind, ContactCardOpen::Kind::Invalid);
}

TEST_F(ContactCardShareTest, ASameNamedContactOfAnotherAccountIsNamedInTheReminder) {
  cards.messages["m"] = CardMessage("m", "  AMY ", "acct-amy-2");
  presenter.SetContactCardPortsForTest(cards.Ports());
  const ContactCardOpen open = presenter.OpenContactCard("m");
  EXPECT_EQ(open.kind, ContactCardOpen::Kind::Stranger);
  EXPECT_EQ(open.same_name_contact, "amy") << "spaces and case do not matter; the saved contact's own name is shown";
}

TEST_F(ContactCardShareTest, TheSamePersonIsNeverTheirOwnSameName) {
  cards.messages["m"] = CardMessage("m", "amy", "acct-amy");
  presenter.SetContactCardPortsForTest(cards.Ports());
  const ContactCardOpen open = presenter.OpenContactCard("m");
  EXPECT_EQ(open.kind, ContactCardOpen::Kind::Contact);
  EXPECT_TRUE(open.same_name_contact.empty());
}

} // namespace
} // namespace pbr

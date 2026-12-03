#pragma once

#include "common/Error.h"
#include "common/chat/ChatPayloadTypes.h"
#include "common/thread/ThreadRecordTypes.h"
#include "feature/conversations/ContactShareResult.h"
#include "feature/presenters/MessageForward.h"
#include "core/people/ContactTypes.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace pbr {

/**
 * Sharing contact cards from a chat's "+" and opening one that was received (DEV/PLAN-plus-share-contact-card.md).
 * Nothing here changes a wire or disk format: a card is the existing ContactCard message, sent by the existing
 * ShareContact. The decisions are pure functions over `ContactCardPorts`, so a test fakes the messaging calls.
 */

/** At most this many cards go in one send from the picker. */
inline constexpr size_t kMaxContactCardsAtOnce = 10;

/** The messaging calls the card flows make; ChatPresenter fills them from the facade, a test with fakes. */
struct ContactCardPorts {
  /** The open chat's id (empty: none). */
  std::function<std::string()> active_thread;
  /** Every saved contact. */
  std::function<std::vector<Contact>()> contacts;
  std::function<std::optional<Thread>(const std::string& thread_id)> thread;
  /** This account's id, and the PP support account's (empty when none). */
  std::function<std::string()> my_account;
  std::function<std::string()> support_account;
  /** The chat sends nothing for now (the other side has not added us). */
  std::function<bool(const std::string& thread_id)> send_held;
  /** Sends contact `contact_id` as a card into `thread_id`. */
  std::function<ContactShareResult(const std::string& thread_id, const std::string& contact_id)> share;
  /** Asks for the contact's account card again; `kept` once, on the UI thread. Unset: no second try. */
  std::function<void(const std::string& contact_id, std::function<void(bool kept)> done)> refresh_card;
  std::function<std::optional<ThreadMessage>(const std::string& thread_id, const std::string& message_id)> get_message;
  /** Whose card this is (the Account ID), checked like adding checks it, kept nowhere. */
  std::function<Roe<std::string>(const ChatContactCardFields& card)> check_card;
};

/** The Account ID a contact is known by (its primary account id, else any); empty when it has none. */
std::string AccountOfContact(const Contact& contact);

/**
 * Whom the "+" Contact card picker offers in chat `thread_id`: the saved contacts, without the blocked ones, the PP
 * support account, ourselves and (in a one-to-one chat) the person on the other side; in a group nobody is left out
 * for being a member. Contacts with no Account ID are left out (they can never be shared). `contact_id` and `title` are
 * filled, `thread_id` left empty. NOT ordered: the host orders them once, as the contacts page does (NameIndexLess, in
 * lib/ui, which this layer does not link).
 */
std::vector<ForwardTarget> ContactCardCandidates(const ContactCardPorts& ports, const std::string& thread_id);

/** Runs a task somewhere else than the calling turn (a worker, or the UI queue). */
using ContactCardPost = std::function<void(std::function<void()>)>;

/**
 * Sends a contact's card once, off the calling turn: `share` runs on `post_worker` (getting the card can be a blocking
 * directory request), and everything after it continues on `post_ui` with its result. A failure while GETTING the card
 * (ContactShareStage::Card: none kept yet, the lookup failed) with `refresh_card` set asks for the card again (`kept`
 * comes on the UI thread) and, if one arrives, sends once more, again on the worker. A failure while SENDING into the
 * chat (the chat is gone, we were removed from the group, messaging is not ready) fails at once, with no asking: another
 * card would change nothing. The stage is the share's own report, never read from the error's words. `done(shared)`
 * exactly once, on the UI thread. An unset post runs the task at once. (The contact page's share and the "+" picker use
 * the same one.)
 */
void ShareContactCardWithRetry(std::function<ContactShareResult()> share,
                               std::function<void(std::function<void(bool kept)>)> refresh_card,
                               ContactCardPost post_worker, ContactCardPost post_ui,
                               std::function<void(bool shared)> done);

/** How a send of several cards came out. */
struct ContactCardSendResult {
  size_t sent = 0;
  size_t failed = 0;
  /** The chat sends nothing for now: nothing was tried. */
  bool held = false;
};

/**
 * Sends the cards of `contact_ids` into `thread_id`, one card at a time: each share runs on `post_worker` (the
 * directory lookup and the encryption never hold up a frame), its result and the next step continue on `post_ui`. A
 * card that fails is not queued again. The
 * cards go to `thread_id` whatever chat is open meanwhile. `done` once with the count, after the last. `alive` false
 * (the presenter went away, a lock or sign-out) ends the run with no more sends and no word.
 */
void SendContactCards(const ContactCardPorts& ports, const std::string& thread_id, std::vector<std::string> contact_ids,
                      ContactCardPost post_worker, ContactCardPost post_ui, std::function<bool()> alive,
                      std::function<void(const ContactCardSendResult&)> done);

/** What a tap on a card in a chat opens. */
struct ContactCardOpen {
  enum class Kind {
    /** It cannot be read or does not check out: nothing opens, the user is told. */
    Invalid,
    /** The card is our own account's. */
    Mine,
    /** Already a saved contact: their own page. */
    Contact,
    /** Not saved: the preview page, with the card carried to it. */
    Stranger,
  };
  Kind kind = Kind::Invalid;
  std::string account_id;
  /** Kind::Contact: the saved contact (blocked or not). */
  std::string contact_id;
  /** Kind::Stranger: the name on the card, the card itself, and the title of a saved contact who has the same name. */
  std::string name;
  ChatContactCardFields card;
  std::string same_name_contact;
};

/** Reads and checks the card of message `message_id` in `thread_id` and says what to open. Changes nothing. */
ContactCardOpen InspectContactCard(const ContactCardPorts& ports, const std::string& thread_id,
                                   const std::string& message_id);

} // namespace pbr

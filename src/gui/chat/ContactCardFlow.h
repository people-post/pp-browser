#pragma once

#include "feature/presenters/ChatPresenter.h"
#include "gui/contacts/PeoplePickerChoose.h"

#include <cstdint>
#include <functional>
#include <string>

namespace pbr {

/** What the contact-card flow reaches the screen through. ChatController fills it; a test fills it with fakes. */
struct ContactCardFlowPorts {
  /** Opens the contact picker (the people picker's choose mode): `done` gets the ticked ones, `cancel` a plain close. */
  std::function<void(PeoplePickerChooseOptions options, PeoplePickerChooseDone done, std::function<void()> cancel)>
      open_picker;
  /** Closes the picker if it is open, without running either callback. */
  std::function<void()> close_picker;
  /** The bottom white pill: a plain notice, and one for something that did not work. */
  std::function<void(const std::string& message)> pill;
  std::function<void(const std::string& message)> problem;
  /** The open chat's name, for the picker's title. */
  std::function<std::string()> chat_title;
  /** A saved contact's page (over the chat on a phone). */
  std::function<void(const std::string& contact_id)> show_contact;
  /** The not-yet-a-contact page carrying the card; `same_name_contact` is a saved contact's name or empty. */
  std::function<void(const std::string& account_id, const ChatContactCardFields& card,
                     const std::string& same_name_contact)>
      show_card_page;
};

/**
 * The chat's "+ > Contact card" and a tap on a card in the transcript (DEV/PLAN-plus-share-contact-card.md). The
 * decisions are the presenter's; this turns them into the picker, the pills and the page that opens.
 */
class ContactCardFlow {
public:
  ContactCardFlow(ChatPresenter& presenter, ContactCardFlowPorts ports);

  /**
   * The picker of saved contacts for chat `thread_id` (several can be ticked). Send sends each card at once, with no
   * second question; one pill says how it went. A held chat or nobody to share: a pill and no picker.
   */
  void OpenPicker(const std::string& thread_id);
  /** A tap on the card `message_id` of the open chat: the person's page, or why there is none. */
  void OpenCard(const std::string& message_id);
  /** A lock, a sign-out, messaging gone: the picker closes and a send under way sends no more. */
  void Stop();

private:
  void Pill(const std::string& message) const;
  void Problem(const std::string& message) const;

  ChatPresenter& presenter_;
  ContactCardFlowPorts ports_;
  bool picker_open_ = false;
  /** Counts pickers opened and stopped: the choice of a picker that was stopped (a lock) is dropped. */
  uint64_t picker_turn_ = 0;
};

} // namespace pbr

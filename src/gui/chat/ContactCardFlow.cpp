#include "gui/chat/ContactCardFlow.h"

#include "foundation/i18n/LocalizationService.h"
#include "lib/ui/NameIndex.h"

#include <algorithm>
#include <utility>

namespace pbr {

void ContactCardFlow::Pill(const std::string& message) const {
  if (ports_.pill) {
    ports_.pill(message);
  }
}

void ContactCardFlow::Problem(const std::string& message) const {
  if (ports_.problem) {
    ports_.problem(message);
  }
}

ContactCardFlow::ContactCardFlow(ChatPresenter& presenter, ContactCardFlowPorts ports)
    : presenter_(presenter), ports_(std::move(ports)) {}

void ContactCardFlow::OpenPicker(const std::string& thread_id) {
  if (thread_id.empty() || !ports_.open_picker) {
    return;
  }
  if (presenter_.ContactCardSendHeld(thread_id)) {
    Pill(Tr("chat.send.held")); // B236: the chat sends nothing until they add us
    return;
  }
  if (presenter_.ContactCardCandidates(thread_id).empty()) {
    Pill(Tr("chat.attach.contact_card.none")); // no empty picker
    return;
  }
  PeoplePickerChooseOptions options;
  options.title = Tr("chat.attach.contact_card.title", {{"name", ports_.chat_title ? ports_.chat_title() : ""}});
  options.send_label = Tr("chat.attach.contact_card.send");
  options.limit_message = Tr("chat.attach.contact_card.limit");
  options.max_targets = kMaxContactCardsAtOnce;
  options.list = [this, thread_id]() {
    // The contacts page's own order (Latin names A-Z, Chinese names by pinyin, the rest last).
    std::vector<ForwardTarget> people = presenter_.ContactCardCandidates(thread_id);
    std::stable_sort(people.begin(), people.end(),
                     [](const ForwardTarget& a, const ForwardTarget& b) { return NameIndexLess(a.title, b.title); });
    return people;
  };
  picker_open_ = true;
  const uint64_t turn = ++picker_turn_;
  // Picking and pressing Send is the confirmation: the cards go at once, and a wrong one can be deleted for everyone.
  ports_.open_picker(
      std::move(options),
      [this, thread_id, turn](std::vector<ForwardTarget> chosen) {
        if (turn != picker_turn_) {
          return; // stopped meanwhile (a lock, a sign-out): that picker's choice sends nothing
        }
        picker_open_ = false;
        std::vector<std::string> ids;
        for (const ForwardTarget& person : chosen) {
          ids.push_back(person.contact_id);
        }
        if (ids.empty()) {
          return;
        }
        const std::string only_name = chosen.size() == 1 ? chosen.front().title : std::string();
        // The run belongs to the presenter: it stops with a lock or a sign-out and never calls back after that, so
        // `this` is only touched while the flow (a member of the controller, like the presenter) is alive.
        presenter_.SendContactCards(thread_id, std::move(ids), [this, only_name](const ContactCardSendResult& result) {
          if (result.held) {
            Pill(Tr("chat.send.held"));
          } else if (result.failed == 0) {
            Pill(only_name.empty() ? Tr("chat.attach.contact_card.sent_n", {{"count", std::to_string(result.sent)}})
                                   : Tr("chat.attach.contact_card.sent_one", {{"name", only_name}}));
          } else if (result.failed == 1) {
            Problem(Tr("chat.attach.contact_card.failed_one"));
          } else {
            Problem(Tr("chat.attach.contact_card.failed_n", {{"count", std::to_string(result.failed)}}));
          }
        });
      },
      [this]() { picker_open_ = false; });
}

void ContactCardFlow::OpenCard(const std::string& message_id) {
  if (message_id.empty()) {
    return;
  }
  const ContactCardOpen card = presenter_.OpenContactCard(message_id);
  switch (card.kind) {
    case ContactCardOpen::Kind::Invalid:
      Pill(Tr("chat.card.invalid"));
      break;
    case ContactCardOpen::Kind::Mine:
      Pill(Tr("chat.card.is_me"));
      break;
    case ContactCardOpen::Kind::Contact:
      // Saved (blocked or not): their own page, over the chat on a phone (as a tap on a group member).
      if (ports_.show_contact) {
        ports_.show_contact(card.contact_id);
      }
      break;
    case ContactCardOpen::Kind::Stranger:
      // Not saved: the member page with the card; they are added there, if the user decides to.
      if (ports_.show_card_page) {
        ports_.show_card_page(card.account_id, card.card, card.same_name_contact);
      }
      break;
  }
}

void ContactCardFlow::Stop() {
  ++picker_turn_;
  presenter_.AbortContactCardSend();
  if (picker_open_ && ports_.close_picker) {
    ports_.close_picker();
  }
  picker_open_ = false;
}

} // namespace pbr

#include "feature/presenters/ContactCardShare.h"

#include "lib/delivery/ChatPayloadCodec.h"
#include "core/people/PeerDisplayLabel.h"

#include <algorithm>
#include <cctype>
#include <memory>
#include <utility>

namespace pbr {

namespace {

/** A name as two cards of one person would agree on it: no spaces at the ends, no case. */
std::string NameKey(const std::string& name) {
  size_t first = 0;
  size_t last = name.size();
  while (first < last && std::isspace(static_cast<unsigned char>(name[first]))) {
    ++first;
  }
  while (last > first && std::isspace(static_cast<unsigned char>(name[last - 1]))) {
    --last;
  }
  std::string key = name.substr(first, last - first);
  std::transform(key.begin(), key.end(), key.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return key;
}

std::optional<Contact> ContactOfAccount(const ContactCardPorts& ports, const std::string& account_id) {
  if (!ports.contacts) {
    return std::nullopt;
  }
  for (Contact& contact : ports.contacts()) {
    if (AccountOfContact(contact) == account_id) {
      return std::move(contact);
    }
  }
  return std::nullopt;
}

} // namespace

std::string AccountOfContact(const Contact& contact) {
  for (const mesh::ContactId& id : contact.remote.ids) {
    if (id.kind == mesh::ContactIdKind::Account && id.primary && !id.value.empty()) {
      return id.value;
    }
  }
  for (const mesh::ContactId& id : contact.remote.ids) {
    if (id.kind == mesh::ContactIdKind::Account && !id.value.empty()) {
      return id.value;
    }
  }
  return {};
}

std::vector<ForwardTarget> ContactCardCandidates(const ContactCardPorts& ports, const std::string& thread_id) {
  std::vector<ForwardTarget> targets;
  if (!ports.contacts) {
    return targets;
  }
  const std::string me = ports.my_account ? ports.my_account() : std::string();
  const std::string support = ports.support_account ? ports.support_account() : std::string();
  const std::optional<Thread> chat = ports.thread ? ports.thread(thread_id) : std::nullopt;
  const bool direct = chat && chat->kind == ThreadKind::Direct;
  for (const Contact& contact : ports.contacts()) {
    if (contact.trust == TrustLevel::Blocked || contact.id == kAiAssistantContactId ||
        contact.id == kLocalSelfContactId) {
      continue;
    }
    const std::string account = AccountOfContact(contact);
    if (account.empty() || account == me || account == support) {
      continue; // no account to share, ourselves, or the PP support account
    }
    if (direct) {
      const auto& members = chat->participant_contact_ids;
      const bool their_chat = std::find(members.begin(), members.end(), contact.id) != members.end() ||
                              account == chat->peer_identity_value;
      if (their_chat) {
        continue; // their own card is not sent to them
      }
    }
    ForwardTarget target;
    target.contact_id = contact.id;
    target.title = FormatContactTitle(contact);
    targets.push_back(std::move(target));
  }
  return targets; // unordered: the host orders them (the contacts page's name index lives in lib/ui)
}

void ShareContactCardWithRetry(std::function<ContactShareResult()> share,
                               std::function<void(std::function<void(bool kept)>)> refresh_card,
                               ContactCardPost post_worker, ContactCardPost post_ui,
                               std::function<void(bool shared)> done) {
  const ContactCardPost inline_run = [](std::function<void()> task) { task(); };
  if (!post_worker) {
    post_worker = inline_run;
  }
  if (!post_ui) {
    post_ui = inline_run;
  }
  // One share on a worker, its result continued on the UI queue. The worker task holds only values.
  const auto run_share = [share, post_worker, post_ui](std::function<void(ContactShareResult)> then) {
    post_worker([share, post_ui, then = std::move(then)]() {
      ContactShareResult result = share();
      post_ui([then, result = std::move(result)]() { then(result); });
    });
  };
  run_share(
      [run_share, refresh_card = std::move(refresh_card), done = std::move(done)](const ContactShareResult& first) {
        if (first) {
          done(true);
          return;
        }
        if (!refresh_card || first.failed_at != ContactShareStage::Card) {
          done(false);
          return;
        }
        refresh_card([run_share, done](const bool kept) {
          if (!kept) {
            done(false);
            return;
          }
          run_share([done](const ContactShareResult& second) { done(static_cast<bool>(second)); });
        });
      });
}

namespace {

/** One send of cards under way: the cards left and the count so far. */
struct CardRun : std::enable_shared_from_this<CardRun> {
  ContactCardPorts ports;
  std::string thread_id;
  std::vector<std::string> ids;
  size_t next = 0;
  ContactCardSendResult result;
  ContactCardPost post_worker;
  ContactCardPost post_ui;
  std::function<bool()> alive;
  std::function<void(const ContactCardSendResult&)> done;

  bool Live() const { return !alive || alive(); }

  void Step() {
    if (!Live()) {
      return;
    }
    if (next >= ids.size()) {
      done(result);
      return;
    }
    const std::string contact_id = ids[next++];
    // Stopped meanwhile (a lock, a sign-out): even the second try after a refresh sends nothing. The worker task holds
    // only values (the port, the ids, the alive check), never the run or the presenter.
    const auto share = [share_port = ports.share, thread_id = thread_id, contact_id,
                        alive = alive]() -> ContactShareResult {
      if (alive && !alive()) {
        ContactShareResult stopped;
        stopped.message = Error("stopped");
        return stopped;
      }
      return share_port(thread_id, contact_id);
    };
    std::function<void(std::function<void(bool)>)> refresh;
    if (ports.refresh_card) {
      refresh = [refresh_card = ports.refresh_card, contact_id](std::function<void(bool)> kept) {
        refresh_card(contact_id, std::move(kept));
      };
    }
    // Every continuation on the UI queue checks the run is still wanted first: a stopped run says and sends nothing.
    const ContactCardPost ui = [self = shared_from_this()](std::function<void()> task) {
      self->post_ui([self, task = std::move(task)]() {
        if (self->Live()) {
          task();
        }
      });
    };
    ShareContactCardWithRetry(share, refresh, post_worker, ui, [self = shared_from_this()](const bool shared) {
      ++(shared ? self->result.sent : self->result.failed);
      // The next card on a later turn of the UI queue.
      self->post_ui([self]() { self->Step(); });
    });
  }
};

} // namespace

void SendContactCards(const ContactCardPorts& ports, const std::string& thread_id, std::vector<std::string> contact_ids,
                      ContactCardPost post_worker, ContactCardPost post_ui, std::function<bool()> alive,
                      std::function<void(const ContactCardSendResult&)> done) {
  ContactCardSendResult none;
  if (!ports.share || thread_id.empty() || contact_ids.empty()) {
    none.failed = contact_ids.size();
    done(none);
    return;
  }
  if (ports.send_held && ports.send_held(thread_id)) {
    none.held = true;
    done(none);
    return;
  }
  auto run = std::make_shared<CardRun>();
  run->ports = ports;
  run->thread_id = thread_id;
  run->ids = std::move(contact_ids);
  run->post_worker = post_worker ? std::move(post_worker) : [](std::function<void()> task) { task(); };
  run->post_ui = post_ui ? std::move(post_ui) : [](std::function<void()> task) { task(); };
  run->alive = std::move(alive);
  run->done = std::move(done);
  run->Step();
}

ContactCardOpen InspectContactCard(const ContactCardPorts& ports, const std::string& thread_id,
                                   const std::string& message_id) {
  ContactCardOpen open;
  if (!ports.get_message || !ports.check_card) {
    return open;
  }
  const std::optional<ThreadMessage> message = ports.get_message(thread_id, message_id);
  if (!message || message->content_type != ChatContentType::ContactCard) {
    return open;
  }
  auto fields = ChatPayloadCodec::DecodeContactCardJson(message->payload_json);
  if (!fields) {
    return open;
  }
  auto account = ports.check_card(*fields);
  if (!account || account->empty()) {
    return open;
  }
  open.account_id = *account;
  if (ports.my_account && !ports.my_account().empty() && ports.my_account() == *account) {
    open.kind = ContactCardOpen::Kind::Mine;
    return open;
  }
  if (const std::optional<Contact> saved = ContactOfAccount(ports, *account)) {
    open.kind = ContactCardOpen::Kind::Contact;
    open.contact_id = saved->id;
    return open;
  }
  open.kind = ContactCardOpen::Kind::Stranger;
  open.name = fields->display_name;
  open.card = std::move(*fields);
  const std::string wanted = NameKey(open.name);
  if (!wanted.empty() && ports.contacts) {
    for (const Contact& contact : ports.contacts()) {
      if (NameKey(contact.local.display_name) == wanted || NameKey(contact.remote.nickname) == wanted) {
        open.same_name_contact = FormatContactTitle(contact);
        break;
      }
    }
  }
  return open;
}

} // namespace pbr

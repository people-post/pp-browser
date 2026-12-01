#include "feature/conversations/MessagingContactsPorts.h"

#include "feature/conversations/ConversationsHub.h"
#include "feature/account/ContactCardExchange.h"
#include "lib/account/ContactLocator.h"
#include "lib/conversation/LiveGroups.h"
#include "feature/account/PeopleSearch.h"
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"
#include "common/Utilities.h"

#include <algorithm>
#include <memory>

namespace pbr {

MessagingContactsPorts MakeMessagingContactsPorts(ConversationsHub& hub) {
  MessagingContactsPorts ports;
  ports.snapshot = [&hub]() { return ProjectMessagingView(hub); };
  ports.list_contacts = [&hub]() { return hub.Contacts().List(); };
  ports.search_contacts = [&hub](const std::string& query) { return hub.Contacts().SearchLocal(query); };
  ports.get_contact = [&hub](const std::string& contact_id) { return hub.Contacts().Get(contact_id); };
  ports.upsert_contact = [&hub](const Contact& contact) { return hub.Contacts().Upsert(contact); };
  ports.search_people = [&hub](const std::string& query) { return SearchDirectoryPeople(hub.PeopleSearch(), query); };
  ports.add_contact_from_directory_hit = [&hub](const mesh::DirectoryHit& hit) {
    return hub.Contacts().AddFromDirectoryHit(hit);
  };
  ports.remove_contact = [&hub](const std::string& contact_id) { return hub.Contacts().Remove(contact_id); };
  ports.list_threads = [&hub]() { return hub.Inbox().ListThreads(); };
  ports.list_groups = [&hub]() -> Roe<std::vector<GroupListEntry>> {
    std::vector<GroupListEntry> rows;
    IGroupRosterStore* roster = hub.GroupRosterOrNull();
    if (!hub.IsMessagingReady() || roster == nullptr) {
      return rows;
    }
    auto identity = hub.Identity().Get();
    if (!identity) {
      return identity.error();
    }
    auto live = ListLiveGroups(*roster, identity->account_id);
    if (!live) {
      return live.error();
    }
    auto threads = hub.Inbox().ListThreads();
    if (!threads) {
      return threads.error();
    }
    for (const LiveGroup& group : *live) {
      const auto thread =
          std::find_if(threads->begin(), threads->end(), [&group](const Thread& t) { return t.id == group.thread_id; });
      if (thread == threads->end() || thread->kind != ThreadKind::Group) {
        continue; // its chat is gone from this device
      }
      const PeerDisplayLabel label = hub.Inbox().ResolveThreadLabel(*thread);
      rows.push_back({thread->id, label.title, label.stable_id, group.member_count});
    }
    return rows;
  };
  ports.sum_unread_for_contact = [&hub](const std::string& contact_id) {
    return hub.Inbox().SumUnreadForContact(contact_id);
  };
  ports.find_or_create_direct_thread = [&hub](const std::string& contact_id, const ThreadChannel channel) {
    return hub.Inbox().FindOrCreateDirectThread(contact_id, channel);
  };
  ports.find_direct_thread_quietly = [&hub](const std::string& contact_id, const ThreadChannel channel) {
    return hub.Inbox().FindOrCreateDirectThreadQuietly(contact_id, channel);
  };
  ports.notify_thread_changed = [&hub]() { hub.Inbox().NotifyThreadChanged(); };
  ports.get_signing_key = [&hub](const std::string& peer_identity_kind, const std::string& peer_identity_value) {
    return hub.SigningKeys().Get(peer_identity_kind, peer_identity_value);
  };
  ports.contact_icon_local_path = [&hub](const Contact& contact) { return hub.ContactIconLocalPath(contact); };
  ports.ensure_contact_icon_cached = [&hub](const Contact& contact) { hub.EnsureContactIconCached(contact); };
  ports.ensure_directory_hit_icon_cached = [&hub](const mesh::DirectoryHit& hit) {
    hub.EnsureDirectoryHitIconCached(hit);
  };
  ports.register_contact_direct_endpoints = [&hub](const Contact& contact) {
    hub.MeshMessaging().RegisterContactDirectEndpoints(contact);
  };
  ports.warm_peer_for_thread = [&hub](const std::string& thread_id) {
    hub.MeshMessaging().WarmPeerForThread(thread_id);
  };
  ports.ensure_psk_generated = [&hub](const std::string& thread_id) {
    auto result = hub.MeshMessaging().EnsurePskGenerated(thread_id);
    if (!result) {
      return Roe<void>(result.error());
    }
    return Roe<void>();
  };
  ports.add_from_locator = [&hub](const std::string& text, std::function<void(Roe<std::string>)> added,
                                  std::function<void(bool)> card) {
    auto locator = FindContactLocator(text);
    if (!locator) {
      added(locator.error());
      return;
    }
    auto stored = std::make_shared<bool>(false);
    hub.ContactCards().AddFromLocator(
        *locator,
        [&hub, added, card, stored](Roe<ContactCardExchange::LocatorAdded> result) {
          if (!*stored) {
            // Only a failure comes before the contact is stored.
            added(result ? Roe<std::string>(result.value().contact.id) : Roe<std::string>(result.error()));
            return;
          }
          if (result) {
            // The invite carries no relay id: ask the directory for it now (on a worker, never on this thread).
            hub.RefreshContactProfileIfStale(result.value().contact.id, /*force=*/true);
          }
          card(result && result.value().keys_known);
        },
        [added, stored](const Contact& contact) {
          *stored = true;
          added(contact.id); // the page shows the person now; the card may take seconds
        });
  };
  ports.add_contact_from_card = [&hub](const ChatContactCardFields& card) -> Roe<Contact> {
    if (!hub.IsInitialized()) {
      return Error("Messaging not ready"); // after a lock or shutdown nothing is there to add to
    }
    return hub.ContactCards().Add(card, util::NowUnixMs());
  };
  ports.check_contact_card = [](const ChatContactCardFields& card) {
    return ContactCardExchange::Check(card, util::NowUnixMs());
  };
  ports.share_contact = [&hub](const std::string& thread_id, const std::string& contact_id) {
    return hub.ShareContactStaged(thread_id, contact_id);
  };
  ports.send_held = [&hub](const std::string& thread_id) {
    return hub.IsMessagingReady() && hub.MeshMessaging().ChatSendHeld(thread_id);
  };
  ports.register_peer_keys_from_directory = [&hub](const mesh::DirectoryHit& hit) {
    hub.MeshMessaging().RegisterPeerKeysFromDirectory(hit);
  };
  ports.is_contact_reachable = [&hub](const Contact& contact) { return hub.IsContactReachable(contact); };
  ports.refresh_contact_card = [&hub](const Contact& contact, std::function<void(bool)> done) {
    hub.ContactCards().RefreshIfMissing(contact, std::move(done));
  };
  ports.refresh_contact_profile = [&hub](const std::string& contact_id) {
    hub.RefreshContactProfileIfStale(contact_id);
  };
  ports.refresh_contact = [&hub](const std::string& contact_id, std::function<void(const ContactRefreshResult&)> done) {
    return hub.RefreshContact(contact_id, std::move(done));
  };
  ports.contact_relay = [&hub](const Contact& contact) { return hub.ContactRelay(contact); };
  return ports;
}

} // namespace pbr

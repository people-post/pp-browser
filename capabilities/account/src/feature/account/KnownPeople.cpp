#include "feature/account/KnownPeople.h"

#include "core/people/AccountKeyResolver.h"
#include "feature/account/ContactProfileRefresh.h"
#include "feature/delivery/RelayAccess.h"
#include "lib/delivery/BackendClientSet.h"
#include "core/net/ProfileIconFetch.h"
#include "core/net/RelayPins.h"
#include "core/net/certificate/RelayOrigins.h"
#include "core/people/ContactIdentity.h"
#include "core/people/ProfileIconCache.h"
#include "common/runtime/AppRuntime.h"
#include "common/Utilities.h"

#include <algorithm>
#include <utility>

#include "common/PbrCompat.h"

namespace pbr {

KnownPeople::KnownPeople(RelayAccess& relays) : relays_(relays) {
  redirectLogger("KnownPeople");
  SetRunner({});
}

KnownPeople::~KnownPeople() = default;

void KnownPeople::SetRunner(Runner runner) {
  if (!runner.running) {
    runner.running = []() { return AppRuntime::IsRunning(); };
  }
  if (!runner.post_background) {
    runner.post_background = [](std::function<void()> task) { AppRuntime::PostWorkerBackground(std::move(task)); };
  }
  if (!runner.post_ui) {
    runner.post_ui = [](std::function<void()> task) { AppRuntime::PostUI(std::move(task)); };
  }
  if (!runner.run_after) {
    runner.run_after = [](std::chrono::milliseconds delay, std::function<void()> task) {
      AppRuntime::ScheduleCoordinatorOneShot(delay, std::move(task));
    };
  }
  if (!runner.now) {
    runner.now = []() { return std::chrono::steady_clock::now(); };
  }
  if (!runner.fetch_icon) {
    runner.fetch_icon = [](const std::string& profile_dir, const std::string& key, const mesh::ProfileIconRef& icon) {
      return FetchProfileIcon(profile_dir, key, icon);
    };
  }
  runner_ = std::move(runner);
}

// --- The profile's lifetime -------------------------------------------------------------

void KnownPeople::Open(ContactsStore& contacts, AccountKeyResolver& keys, const std::string& profile_data_dir,
                       const bool local_relays_allowed) {
  data_dir_ = profile_data_dir;
  contact_cards_ = std::make_unique<ContactCardExchange>(contacts, keys);
  contact_cards_->SetLocalRelaysAllowed(local_relays_allowed); // a QR code's relay not on a public host: the lab's
  contact_profile_refresh_ = std::make_unique<ContactProfileRefresh>(contacts, relays_.Directory());
  contact_refresh_ = std::make_unique<ContactRefreshWorkflow>(contacts, keys, *contact_cards_);
  contact_refresh_->SetOurRelays(CardDirectories());
  // The page's *identity doesn't match* (MR007, MR008): our pins disagree with the card's relay id, or a send found
  // the audience refused.
  contact_refresh_->SetIdentityMismatch(
      [this](const std::string& account_id, const std::string& origin, const RelayId& relay_id) {
        const auto pins = relays_.Pins();
        return (pins && pins->CheckCardRelay(origin, relay_id) == CardRelayCheck::Mismatch) ||
               relays_.Clients().Sender().AudienceMismatch(account_id, origin);
      });
  // The orchestrator's, on the owner's thread (Ports::fetch_card); none set: the exchange asks no one.
  if (ports_.fetch_card) {
    contact_cards_->SetCardFetcher(ports_.fetch_card);
  }
}

void KnownPeople::Close() {
  contact_refresh_.reset();
  contact_cards_.reset();
  contact_profile_refresh_.reset();
}

void KnownPeople::WireCardReaders() {
  // A directory lookup's card is the account's word on its relays and price (multi-relay R2): kept once it verifies.
  // Not ours: our own card is OwnCards'.
  relays_.Clients().DirectoryCards().Set([this](const std::string& account_id, const Object& card) {
    IdentityStore* const store = ports_.identity ? ports_.identity() : nullptr;
    auto identity = store != nullptr ? store->Get() : Roe<LocalIdentity>(Error("no identity"));
    AccountKeyResolver* const keys = AccountKeys();
    if (keys == nullptr || (identity && identity->account_id == account_id)) {
      return;
    }
    if (auto kept = keys->AddCarriedCard(card, util::NowUnixMs(), "directory", account_id); !kept) {
      log().debug << "a directory's card for " << account_id << " not kept: " << kept.error().message;
    }
  });
}

void KnownPeople::UnwireCardReaders() {
  relays_.Clients().DirectoryCards().Set(nullptr);
}

void KnownPeople::UseOurRelays() {
  if (contact_refresh_) {
    contact_refresh_->SetOurRelays(CardDirectories()); // the Refresh asks them after the contact's own relays
  }
}

// --- Other people's cards ---------------------------------------------------------------

std::string KnownPeople::KeptCardNickname(const std::string& account_id) {
  AccountKeyResolver* const keys = AccountKeys();
  if (keys == nullptr) {
    return {};
  }
  auto kept = keys->Kept(account_id);
  return kept && *kept ? (*kept)->nickname : std::string();
}

std::vector<std::string> KnownPeople::CardDirectories() const {
  // Our relays' directories, then the other directories we search (http ones: the mesh's are its own).
  std::vector<std::string> directories = relays_.OurRelayOrigins();
  const DirectoryConfig configured = ports_.directories ? ports_.directories() : DirectoryConfig{};
  for (const ServiceEndpointConfig& provider : EffectiveDirectoryProviders(configured)) {
    const bool http = provider.transport.empty() || provider.transport == "http";
    const bool listed = std::any_of(directories.begin(), directories.end(), [&provider](const std::string& known) {
      return SameRelay(known, provider.base_url);
    });
    if (http && !provider.base_url.empty() && !listed) {
      directories.push_back(provider.base_url);
    }
  }
  return directories;
}

PeopleSearchSources KnownPeople::PeopleSearch() {
  return {relays_.HasDirectory() ? &relays_.Directory() : nullptr, ports_.identity ? ports_.identity() : nullptr};
}

// --- Contacts kept fresh ----------------------------------------------------------------

bool KnownPeople::RefreshContactProfileNow(const std::string& contact_id, const bool force) {
  if (!contact_profile_refresh_ || !runner_.running() || Stopping()) {
    return false;
  }
  auto refreshed =
      contact_profile_refresh_->RefreshIfStale(contact_id, util::NowUnixMs(), util::MonotonicNowMs(), force);
  if (refreshed.updated) {
    EnsureContactIconCached(*refreshed.updated); // fetches the new photo and tells the screens when it is there
    // A changed name or relay id shows on an open page even when no photo is fetched.
    runner_.post_ui([this]() { PeerIconsChanged(); });
  }
  return refreshed.looked_up;
}

void KnownPeople::RefreshContactProfileIfStale(const std::string& contact_id, const bool force) {
  if (!contact_profile_refresh_ || !relays_.HasDirectory() || !runner_.running() ||
      !contact_profile_refresh_->NeedsRefresh(contact_id, util::NowUnixMs(), util::MonotonicNowMs(), force)) {
    return;
  }
  runner_.post_background([this, contact_id, force]() { RefreshContactProfileNow(contact_id, force); });
}

ContactRelayView KnownPeople::ContactRelay(const Contact& contact) {
  return contact_refresh_ ? contact_refresh_->PreferredRelay(contact) : ContactRelayView{};
}

bool KnownPeople::RefreshContact(const std::string& contact_id, std::function<void(const ContactRefreshResult&)> done) {
  if (!contact_refresh_ || !runner_.running() || Stopping()) {
    return false;
  }
  return contact_refresh_->Start(contact_id, [this, done = std::move(done)](ContactRefreshResult result) {
    if (Stopping()) {
      return;
    }
    if (result.contact && result.Changed()) {
      if (ports_.contact_routes_changed) {
        ports_.contact_routes_changed(*result.contact);
      }
      EnsureContactIconCached(*result.contact);
    }
    done(result);
  });
}

void KnownPeople::RefreshStaleContactProfiles() {
  ContactsStore* const contacts = Contacts();
  if (contacts == nullptr || !contact_profile_refresh_ || !relays_.HasDirectory() || !runner_.running()) {
    return;
  }
  auto listed = contacts->List();
  if (!listed || listed->empty()) {
    return;
  }
  auto ids = std::make_shared<std::vector<std::string>>();
  for (const Contact& contact : *listed) {
    ids->push_back(contact.id);
  }
  runner_.post_background([this, ids]() { ContinueContactProfileSweep(ids, 0); });
}

void KnownPeople::ContinueContactProfileSweep(std::shared_ptr<const std::vector<std::string>> contact_ids,
                                              size_t index) {
  bool looked_up = false;
  while (index < contact_ids->size() && !looked_up) {
    looked_up = RefreshContactProfileNow((*contact_ids)[index++]); // a fresh contact costs no lookup: next at once
  }
  // Quitting stops the sweep: no new lookup is queued behind the teardown.
  if (index >= contact_ids->size() || !runner_.running() || Stopping()) {
    return;
  }
  runner_.run_after(kSweepGap, [this, contact_ids, index]() {
    runner_.post_background([this, contact_ids, index]() { ContinueContactProfileSweep(contact_ids, index); });
  });
}

void KnownPeople::OnDirectoryHitCached(const mesh::DirectoryHit& hit) {
  EnsureDirectoryHitIconCached(hit);
  // A contact added from a bare id (a stranger who wrote first) gets the directory's nickname as soon as
  // it is known, so the list shows a name instead of the id. The user's own remark is never touched.
  ContactsStore* const contacts = Contacts();
  if (contacts != nullptr && !hit.nickname.empty()) {
    if (auto account = PrimaryAccountIdFromHit(hit)) {
      if (auto contact = contacts->FindByIdentity(*account, mesh::ContactIdKind::Account);
          contact && *contact && (*contact)->remote.nickname.empty()) {
        (void)contacts->ApplyRemoteSnapshot((*contact)->id, hit, 0);
      }
    }
  }
}

// --- Photos -------------------------------------------------------------------------------

std::string KnownPeople::ContactIconLocalPath(const Contact& contact) {
  const std::string key = ProfileIconCacheKeyForContact(contact);
  if (key.empty()) {
    return {};
  }
  return ProfileIconLocalPath(data_dir_, key);
}

std::string KnownPeople::IdentityIconLocalPath(const std::string& identity) {
  ContactsStore* const contacts = Contacts();
  if (identity.empty() || contacts == nullptr) {
    return {};
  }
  return ProfileIconLocalPathForIdentity(data_dir_, *contacts, identity);
}

void KnownPeople::EnsureDirectoryHitIconCached(const mesh::DirectoryHit& hit) {
  ScheduleDirectoryHitIconFetch(hit);
}

void KnownPeople::EnsureContactIconCached(const Contact& contact) {
  ScheduleContactIconFetch(contact);
}

void KnownPeople::ScheduleDirectoryHitIconFetch(const mesh::DirectoryHit& hit) {
  if (!hit.icon || hit.icon->url.empty()) {
    return;
  }
  const std::string key = ProfileIconCacheKeyForHit(hit);
  if (key.empty()) {
    return;
  }
  const mesh::ProfileIconRef icon = *hit.icon;
  runner_.post_background([this, icon, key]() {
    if (!ProfileIconNeedsFetch(data_dir_, key, icon)) {
      return;
    }
    if (runner_.fetch_icon(data_dir_, key, icon)) {
      runner_.post_ui([this]() { PeerIconsChanged(); });
    }
  });
}

void KnownPeople::ScheduleContactIconFetch(const Contact& contact) {
  if (!contact.remote.icon || contact.remote.icon->url.empty()) {
    return;
  }
  const std::string key = ProfileIconCacheKeyForContact(contact);
  if (key.empty()) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(icon_fetch_mu_);
    if (icon_fetch_inflight_.count(key) > 0) {
      return;
    }
    const auto failed = icon_fetch_failed_at_.find(key);
    if (failed != icon_fetch_failed_at_.end() && runner_.now() - failed->second < kIconFetchRetryAfter) {
      return;
    }
    icon_fetch_inflight_.insert(key);
  }
  const mesh::ProfileIconRef icon = *contact.remote.icon;
  runner_.post_background([this, icon, key]() {
    bool fetched = false;
    bool failed = false;
    if (ProfileIconNeedsFetch(data_dir_, key, icon)) {
      fetched = static_cast<bool>(runner_.fetch_icon(data_dir_, key, icon));
      failed = !fetched;
    }
    {
      std::lock_guard<std::mutex> lock(icon_fetch_mu_);
      icon_fetch_inflight_.erase(key);
      if (failed) {
        icon_fetch_failed_at_[key] = runner_.now();
      } else {
        icon_fetch_failed_at_.erase(key);
      }
    }
    if (fetched) {
      runner_.post_ui([this]() { PeerIconsChanged(); });
    }
  });
}

} // namespace pbr

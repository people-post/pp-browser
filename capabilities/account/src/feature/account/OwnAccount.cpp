#include "feature/account/OwnAccount.h"

#include "core/people/AccountKeyResolver.h"
#include "feature/account/OwnProfileIconSync.h"
#include "feature/account/ProviderRegistrations.h"
#include "feature/delivery/MyRelaysWorkflow.h"
#include "feature/delivery/RelayAccess.h"
#include "core/crypto/LinkHandshake.h"
#include "core/crypto/ProfileSecretsEngine.h"
#include "core/crypto/RecoveryPhrase.h"
#include "core/error/AppError.h"
#include "lib/account/ContactLocator.h"
#include "lib/delivery/BackendClientSet.h"
#include "core/net/OrgBackendClientsImpl.h"
#include "core/net/OurRelaysStore.h"
#include "core/net/ProfileIconFetch.h"
#include "core/net/RelayPins.h"
#include "core/net/certificate/RelayOrigins.h"
#include "core/people/ContactIdentity.h"
#include "core/people/DevicePeerId.h"
#include "core/people/LinkDeviceCoordinator.h"
#include "core/people/PeerCards.h"
#include "core/people/ProfileIconCache.h"
#include "core/people/RegistrationStatus.h"
#include "common/runtime/AppRuntime.h"
#include "common/Utilities.h"

#include <algorithm>
#include <chrono>
#include <utility>

#include "common/PbrCompat.h"

namespace pbr {

namespace {

/**
 * The registered slot's token as Me shows it: its first characters, then dots. Never the prefix of a key format
 * (the relay's tokens are `ppl1.<kid>.<payload>.<signature>`, RC018 item 2): only what the slot holds.
 */
std::string MaskBriefLlmApiKey(const std::string& key) {
  constexpr size_t kShown = 8;
  if (key.empty()) {
    return "";
  }
  return (key.size() <= kShown * 2 ? std::string() : key.substr(0, kShown)) + "••••";
}

std::string FormatExpiresDisplay(const std::string& iso) {
  if (iso.size() >= 10) {
    return iso.substr(0, 10);
  }
  return iso;
}

void FillRegistrationFields(ProfileIdentityView& view, const LocalIdentity& identity, const std::string& backend_url) {
  const RegistrationStatus status = ClassifyRegistration(identity, 0, backend_url);
  view.registered = identity.registered ? "yes" : "no";
  view.registration_status = RegistrationStatusLabel(status);
  view.registration_expires =
      identity.registration_expires_at.empty() ? "" : FormatExpiresDisplay(identity.registration_expires_at);
  view.register_label = RegistrationActionLabel(status);
  view.show_register = true;
  view.show_rotate = (status == RegistrationStatus::Active || status == RegistrationStatus::ExpiringSoon) &&
                     !identity.brief_llm_api_key.empty();
  view.brief_llm_key_masked = MaskBriefLlmApiKey(identity.brief_llm_api_key.Reveal());
}

} // namespace

OwnAccount::OwnAccount(RelayAccess& relays, ProviderRegistrations& registrations)
    : relays_(relays), registrations_(registrations) {
  redirectLogger("OwnAccount");
}

OwnAccount::~OwnAccount() = default;

// --- The profile's lifetime -------------------------------------------------------------

void OwnAccount::Open(const std::string& profile_data_dir) {
  data_dir_ = profile_data_dir;
  own_icon_sync_ = std::make_unique<OwnProfileIconSync>(
      data_dir_, relays_.Directory(),
      [this]() -> std::string {
        auto identity = Identity().Get();
        return identity && identity->registered ? identity->account_id : std::string();
      },
      [this]() -> size_t {
        // As NudgeSiblings counts them: the devices our own account card lists (none known: 0).
        OwnCards* const own = Own();
        if (own == nullptr) {
          return 0;
        }
        auto card = own->Card(util::NowUnixMs());
        return card ? card->devices.size() : 0;
      },
      [](const std::string& profile_dir, const std::string& key, const mesh::ProfileIconRef& icon) {
        return FetchProfileIcon(profile_dir, key, icon);
      },
      []() { return util::MonotonicNowMs(); });
}

void OwnAccount::Close() {
  own_icon_sync_.reset();
}

std::string OwnAccount::OwnAccountId() const {
  IdentityStore* const identity = ports_.identity ? ports_.identity() : nullptr;
  auto local = identity != nullptr ? identity->Get() : Roe<LocalIdentity>(Error("no identity"));
  return local ? local->account_id : std::string();
}

// --- Our card ---------------------------------------------------------------------------

bool OwnAccount::SetCardRelays() {
  // Our card lists the relays we register on (multi-relay MR002), preferred first, each with the relay id its address
  // names (MR008, SIGNED_FORMATS § 3.3: a relay not pinned yet, or not proving its address, is left off); OwnCards
  // keeps the https ones.
  const auto pins = relays_.Pins();
  OwnCards* const own = Own();
  if (own == nullptr || !pins) {
    return false;
  }
  const bool https_changed = own->SetRelays(pins->PinnedRelays(relays_.OurRelayOrigins()));
  // Our node relays (NR004, NR011): amp_relays, and the ones whose certificate names us as owner; and how contacts
  // deliver to us, the person's choice (NR009).
  const std::string account_id = OwnAccountId();
  const auto node_changed = own->SetRelayEntries({.amp_relays = relays_.NodeRelays().CardEntries(),
                                                  .delivery = relays_.NodeRelays().Delivery(),
                                                  .owned_relays = relays_.NodeRelays().OwnedBy(account_id)});
  if (!node_changed) {
    log().warning << "node relays not on the card: " << node_changed.error().message;
  }
  return https_changed || (node_changed && *node_changed);
}

void OwnAccount::OnRelayPinsSettled() {
  if (SetCardRelays() && IsMainDevice()) {
    // A relay pinned now (an Add) or one that does not match its address: our card lists it, or leaves it off.
    AppRuntime::PostWorkerNormal([this]() { ReissueAndAnnounceCard(); });
  }
}

void OwnAccount::ReissueAndAnnounceCard() {
  OwnCards* const own = Own();
  if (Stopping() || own == nullptr || !MessagingReady()) {
    return; // the next start issues the card (and the registrations carry it)
  }
  // Issued now: siblings hear (OwnCards::SetOnChanged), then our contacts get it, and our relays take it.
  if (auto card = own->Card(util::NowUnixMs()); !card) {
    log().warning << "account card not re-issued: " << card.error().message;
    return;
  }
  AnnounceOwnDevicesToContacts();
  registrations_.RegisterOnOtherRelaysSoon();
  if (auto published = MaybeAutoRenewRegistration(*relays_.Registration(), Identity(), false, RegistrationCard(),
                                                  registrations_.PreferredRegistrationHome());
      !published) {
    log().info << "the re-issued card did not reach the preferred relay yet: " << published.error().message;
  }
}

RegistrationPublishOpts OwnAccount::RegistrationCard() {
  OwnCards* const own = Own();
  if (own == nullptr) {
    return {};
  }
  return WithAccountCard({}, own->Card(util::NowUnixMs()));
}

bool OwnAccount::IsMainDevice() {
  OwnCards* const own = Own();
  if (own == nullptr) {
    return true;
  }
  auto devices = own->Devices();
  return !devices || devices->devices.empty() || devices->devices.front().peer_id == devices->self_peer_id;
}

void OwnAccount::WireDeviceJoined() {
  OwnCards* const own = Own();
  if (own == nullptr) {
    return;
  }
  // A device just joined our list (we are the master): our contacts hear of it, so their next message reaches it;
  // the locker is read now, so the new device's name is here without waiting for the 10-minute round.
  own->SetOnDeviceJoined([this](const AccountCard&) {
    AppRuntime::PostWorkerNormal([this]() { AnnounceOwnDevicesToContacts(); });
    PublishAccountLockerSoon();
  });
}

void OwnAccount::WireOwnCardRecovery() {
  OwnCards* const own = Own();
  if (own == nullptr) {
    return;
  }
  own->SetOwnCardLookup([this](const std::string& account_id, std::function<void(OwnCardAnswers)> done) {
    AppRuntime::PostWorkerNormal([this, account_id, done = std::move(done)]() {
      done(Stopping() ? OwnCardAnswers{} : AskOurRelaysForOwnCard(account_id));
    });
  });
  own->SetOnRecoveryChanged([this]() { NotifyOwnDevicesChanged(); });
}

OwnCardAnswers OwnAccount::AskOurRelaysForOwnCard(const std::string& account_id) const {
  // The card each relay keeps is the newest we registered there; it is ours only if our account key signed it
  // (OwnCards checks). Our relays first (preferred first), then the org's directory (Ports::card_directories).
  OwnCardAnswers answers;
  const auto pins = relays_.Pins();
  const std::vector<std::string> directories =
      ports_.card_directories ? ports_.card_directories() : std::vector<std::string>{};
  for (const std::string& origin : directories) {
    if (pins && pins->IdentityMismatch(origin)) {
      continue; // doesn't match its link: not used (MR008)
    }
    auto stored = FetchStoredAccountCard(origin, account_id);
    if (!stored) {
      log().info << "our card not asked of " << RelayOriginKey(origin) << ": " << stored.error().message;
      ++answers.unreached;
      continue;
    }
    ++answers.answered;
    if (*stored) {
      answers.cards.push_back(**stored);
    }
  }
  return answers;
}

void OwnAccount::RetryOwnCardRecoverySoon() {
  AppRuntime::PostWorkerNormal([this]() {
    if (Stopping() || !MessagingReady()) {
      return;
    }
    if (OwnCards* const own = Own()) {
      own->RetryRecovery(util::NowUnixMs());
    }
  });
}

void OwnAccount::OnOwnCardChanged(const AccountCard& card) {
  NotifyOwnDevicesChanged();
  AppRuntime::PostWorkerNormal([this, relays = card.relays]() {
    if (Stopping() || IsMainDevice()) {
      return; // the main device's list and pins are its own
    }
    // A linked device takes our own card's word on each relay's identity (MR007, MR008: its relay id), then follows
    // its list.
    if (const auto relay_pins = relays_.Pins()) {
      relay_pins->TakeOwnCard(relays);
    }
    if (const auto workflow = relays_.MyRelays()) {
      workflow->FollowCard(relays);
    }
  });
}

// --- Our devices ----------------------------------------------------------------------

Roe<OwnDeviceList> OwnAccount::OwnDevices() {
  OwnCards* const own = Own();
  if (!MessagingReady() || own == nullptr) {
    return Error("Messaging is not ready");
  }
  return own->Devices();
}

std::vector<DeviceNameEntry> OwnAccount::OwnDeviceNames() {
  return locker_ ? locker_->DeviceNames() : std::vector<DeviceNameEntry>{};
}

Roe<void> OwnAccount::RenameOwnDevice(const std::string& peer_id, const std::string& name) {
  OwnCards* const own = Own();
  AccountLockerWorkflow* const locker = Locker();
  if (!MessagingReady() || own == nullptr || locker == nullptr) {
    return Error("Messaging is not ready");
  }
  auto list = own->Devices();
  if (!list) {
    return list.error();
  }
  if (auto allowed = CanRenameDevice(*list, peer_id); !allowed) {
    return allowed.error();
  }
  // An empty name (after NormalizeDeviceName) is a cancel: nothing is written, nothing is said.
  if (locker->SetDeviceName(peer_id, name, util::NowUnixMs())) {
    PublishAccountLockerSoon();
  }
  return {};
}

Roe<void> OwnAccount::RemoveOwnDevice(const std::string& peer_id) {
  OwnCards* const own = Own();
  if (!MessagingReady() || own == nullptr) {
    return Error("Messaging is not ready");
  }
  auto card = own->RemoveDevice(peer_id, util::NowUnixMs());
  if (!card) {
    return card.error();
  }
  // Siblings hear through our own mailbox (OwnCards::SetOnChanged) — the removed device too, which then stops;
  // contacts stop sending to it once they hold this card (M021 limit 4: eventual).
  if (AccountLockerWorkflow* const locker = Locker()) {
    locker->ForgetDeviceName(peer_id, util::NowUnixMs());
  }
  log().info << "Device " << peer_id << " taken off the account; " << card->devices.size() << " left";
  AppRuntime::PostWorkerNormal([this]() { SyncLockerThenAnnounceOwnDevices(); });
  return {};
}

Roe<void> OwnAccount::MakeMainDevice(const std::string& peer_id) {
  OwnCards* const own = Own();
  if (!MessagingReady() || own == nullptr) {
    return Error("Messaging is not ready");
  }
  auto card = own->MakeMaster(peer_id, util::NowUnixMs());
  if (!card) {
    return card.error();
  }
  log().info << "Main device handed to " << peer_id;
  AppRuntime::PostWorkerNormal([this]() { SyncLockerThenAnnounceOwnDevices(); });
  return {};
}

bool OwnAccount::OnlyDeviceOnAccount() {
  OwnCards* const own = Own();
  return own != nullptr && own->OnlyDevice();
}

Roe<void> OwnAccount::StartNewDeviceList() {
  OwnCards* const own = Own();
  if (!MessagingReady() || own == nullptr) {
    return Error("Messaging is not ready");
  }
  auto card = own->StartFreshList(util::NowUnixMs());
  if (!card) {
    return card.error();
  }
  log().info << "A new device list started on this device, its main device";
  // Siblings heard already (OwnCards::SetOnChanged); our contacts and every relay of ours take the new card too.
  AppRuntime::PostWorkerNormal([this]() { ReissueAndAnnounceCard(); });
  return {};
}

void OwnAccount::SetOnOwnDevicesChanged(std::function<void()> callback) {
  std::lock_guard lock(own_devices_changed_mu_);
  on_own_devices_changed_ = std::move(callback);
}

void OwnAccount::SetDeviceRemovedWatch(std::function<void()> callback) {
  std::lock_guard lock(own_devices_changed_mu_);
  device_removed_watch_ = std::move(callback);
}

void OwnAccount::NotifyOwnDevicesChanged() {
  std::function<void()> callback;
  std::function<void()> removed_watch;
  {
    std::lock_guard lock(own_devices_changed_mu_);
    callback = on_own_devices_changed_;
    removed_watch = device_removed_watch_;
  }
  if (callback) {
    callback();
  }
  if (removed_watch) {
    removed_watch();
  }
}

void OwnAccount::AnnounceOwnDevicesToContacts() {
  if (!MessagingReady() || Own() == nullptr || Stopping()) {
    return;
  }
  auto contacts = Contacts().List();
  if (!contacts) {
    log().warning << "Own devices not announced: " << contacts.error().message;
    return;
  }
  std::vector<std::string> accounts;
  for (const Contact& contact : *contacts) {
    if (auto account = ContactAccountId(contact)) {
      accounts.push_back(*account);
    }
  }
  if (ports_.notify_contacts_of_devices) {
    ports_.notify_contacts_of_devices(accounts);
  }
}

void OwnAccount::SyncLockerThenAnnounceOwnDevices() {
  // The address book first: a device that just became the master may not have synced its contacts yet (its
  // first sync runs a few seconds after start), and the announce goes to them.
  if (AccountLockerWorkflow* const locker = Locker()) {
    if (auto seed = Identity().RecoverySeed(); seed && *seed) {
      if (auto published = locker->Publish(); !published) {
        log().info << "Account locker not synced before the device announce: " << published.error().message;
      }
    }
  }
  AnnounceOwnDevicesToContacts();
}

// --- The account locker and a restore ------------------------------------------------------

void OwnAccount::OpenLocker(IdentityStore& identity, ContactsStore& contacts, const std::string& backend_data_dir) {
  // What the locker keeps of other layers is the owner's (groups, card floors, grants); our devices, this device's name
  // and our relays are ours.
  AccountLockerWorkflow::Sources sources =
      ports_.locker_sources ? ports_.locker_sources() : AccountLockerWorkflow::Sources{};
  sources.own_devices = [this]() -> Roe<OwnDeviceList> {
    OwnCards* const own = Own();
    if (own == nullptr) {
      return Error("Messaging is not ready");
    }
    return own->Devices();
  };
  sources.own_system_name = [this]() {
    return ports_.system_device_name ? ports_.system_device_name() : std::string();
  };
  sources.relays = [this]() { return LockerRelays(); };
  locker_ = std::make_unique<AccountLockerWorkflow>(identity, contacts, std::move(sources));
  locker_->SetClient(relays_.Clients().Locker());
  locker_->SetDataDir(backend_data_dir);
  // The account's devices keep one address book: a write here nudges the others; a nudge from one syncs here.
  locker_->SetOnWritten([this]() { NudgeSiblings(); });
}

void OwnAccount::CloseLocker() {
  locker_.reset();
}

void OwnAccount::UseLockerClient() {
  if (locker_) {
    locker_->SetClient(relays_.Clients().Locker());
  }
}

void OwnAccount::SetOnAccountSyncResult(std::function<void(AccountSyncResult)> callback) {
  std::lock_guard lock(account_sync_result_mu_);
  on_account_sync_result_ = std::move(callback);
}

void OwnAccount::PublishAccountLockerSoon() {
  if (!locker_ || !MessagingReady() || Stopping()) {
    return;
  }
  if (locker_publish_queued_.exchange(true, std::memory_order_acq_rel)) {
    return; // the queued publish reads everything when it runs
  }
  // Batched: a burst of changes (a group's roster, its cards) becomes one snapshot.
  AppRuntime::ScheduleCoordinatorOneShot(std::chrono::milliseconds(kLockerPublishDelayMs), [this]() {
    AppRuntime::PostWorkerNormal([this]() {
      locker_publish_queued_.store(false, std::memory_order_release);
      if (!locker_ || !MessagingReady() || Stopping()) {
        return;
      }
      const auto report = [this](const AccountSyncResult result) {
        std::function<void(AccountSyncResult)> on_result;
        {
          std::lock_guard lock(account_sync_result_mu_);
          on_result = on_account_sync_result_;
        }
        if (on_result) {
          on_result(result);
        }
      };
      auto seed = Identity().RecoverySeed();
      auto identity = Identity().Get();
      if (!seed || !identity) {
        return; // could not be read now: the next attempt tries again
      }
      // An account from before M023 (no seed), not registered, or (M021 d4) a signed-out device that no longer speaks
      // for the account: nothing to publish, now or later — the indicator must not wait for it.
      OwnCards* const own = Own();
      const bool signed_out = own != nullptr && own->SignedOut();
      if (LockerSyncImpossible(seed->has_value(), identity->registered, signed_out)) {
        report(AccountSyncResult::CannotSync);
        return;
      }
      auto published = locker_->Publish();
      if (!published) {
        log().info << "Account locker not published: " << published.error().message;
      }
      report(published ? AccountSyncResult::Synced : AccountSyncResult::Failed);
      if (published) {
        RefreshOwnProfileIconSoon(); // a photo set on another device of the account: ours has none yet
      }
    });
  });
}

AccountStateRelays OwnAccount::LockerRelays() const {
  AccountStateRelays relays = relays_.LockerRelays(); // by their relay ids; the card that lists them is ours
  const std::string own = OwnAccountId();
  AccountKeyResolver* const account_keys = AccountKeys();
  if (account_keys != nullptr && !own.empty()) {
    if (auto kept = account_keys->Kept(own); kept && *kept) {
      relays.card_issued_at = (*kept)->issued_at; // the card that lists them: the newer card's list wins a merge
    }
  }
  return relays;
}

Roe<void> OwnAccount::RestoreFromRecoveryPhrase(const SecretText& phrase, const SecretText& pin,
                                                const std::vector<std::string>& saved_copies) {
  if (!Initialized() || Secrets() == nullptr || Secrets()->Vault() == nullptr || !locker_) {
    return Error("Messaging is not ready");
  }
  auto seed = DecodeRecoveryPhrase(phrase);
  if (!seed) {
    return seed.error();
  }
  // The locker holds the relay binding (and the rest): without it there is no account to come back to here.
  auto fetched = locker_->Fetch(*seed, saved_copies);
  if (!fetched) {
    return Error("Account restore failed: " + fetched.error().message);
  }
  if (!*fetched) {
    return Error("No account was found for this recovery phrase");
  }
  AccountLockerState& state = (*fetched)->state;
  // The account from its seed, as a link brings it, on a fresh list of this device's (M021 §8, M023 §8).
  if (auto imported = LinkDeviceCoordinator::ImportAccount(Identity(), *Secrets()->Vault(), Secrets(), *seed,
                                                           kCardIntentFresh, state.nickname, pin);
      !imported) {
    return Error("Account restore failed: " + imported.error().message);
  }
  for (const Contact& contact : state.contacts) {
    if (auto upserted = Contacts().Upsert(contact); !upserted) {
      return Error("Account restore failed: " + upserted.error().message);
    }
  }
  relays_.Restore(state.extras.relays); // before the first card: it lists them, not the deployment's default
  log().info << "Account restored from its recovery phrase: locker version " << (*fetched)->version << ", "
             << state.contacts.size() << " contact(s); " << state.extras.groups.size() << " group(s) and "
             << state.extras.card_floors.size() << " card floor(s) once messaging is up";
  QueueRestoredState(std::move(state.extras));
  return {};
}

void OwnAccount::QueueRestoredState(AccountStateExtras extras) {
  {
    std::lock_guard lock(restored_mutex_);
    for (AccountStateGroup& group : extras.groups) {
      restored_.groups.push_back(std::move(group));
    }
    for (AccountCardFloor& floor : extras.card_floors) {
      restored_.card_floors.push_back(std::move(floor));
    }
    for (AccountStateGrant& grant : extras.grants) {
      restored_.grants.push_back(std::move(grant));
    }
    restored_.announce = true;
  }
  if (MessagingReady()) {
    ApplyRestoredCardFloors();
    AppRuntime::PostWorkerNormal([this]() {
      if (ports_.resume_group_checks) {
        ports_.resume_group_checks();
      }
      ApplyRestoredGrantsThenAnnounce();
    });
  }
}

void OwnAccount::ApplyRestoredGrantsThenAnnounce() {
  // Both taken in one step: a second run (the restore's and messaging's, racing) finds neither, so the announce never
  // goes before the grants another run is still checking.
  std::vector<AccountStateGrant> restored;
  bool announce = false;
  {
    std::lock_guard lock(restored_mutex_);
    restored.swap(restored_.grants);
    announce = std::exchange(restored_.announce, false);
  }
  if (ports_.take_grants) {
    ports_.take_grants(restored, true); // a restore keeps no key yet: each grantor's is looked up
  }
  if (announce) {
    AnnounceOwnDevicesToContacts();
  }
}

void OwnAccount::ApplyRestoredCardFloors() {
  std::vector<AccountCardFloor> restored;
  {
    std::lock_guard lock(restored_mutex_);
    restored.swap(restored_.card_floors);
  }
  PeerCards* const peer_cards = ports_.peer_cards ? ports_.peer_cards() : nullptr;
  if (restored.empty() || peer_cards == nullptr) {
    return;
  }
  std::vector<PeerCardFloor> floors;
  floors.reserve(restored.size());
  for (const AccountCardFloor& floor : restored) {
    floors.push_back({floor.account_id, floor.issued_at});
  }
  if (auto raised = peer_cards->RaiseFloors(floors); !raised) {
    log().warning << "Card floors not restored: " << raised.error().message;
  }
}

std::vector<AccountStateGroup> OwnAccount::TakeRestoredGroups() {
  std::vector<AccountStateGroup> restored;
  {
    std::lock_guard lock(restored_mutex_);
    restored.swap(restored_.groups);
  }
  return restored;
}

// --- Our profile ------------------------------------------------------------------------

ProfileIdentityView OwnAccount::LoadProfileIdentityView() {
  ProfileIdentityView view;
  if (!Initialized() || !MessagingReady()) {
    return view;
  }
  auto identity = Identity().Get();
  if (!identity) {
    return view;
  }
  view.ready = true;
  view.nickname = identity->nickname;
  view.peer_id = identity->peer_id;
  view.account_id = identity->account_id;
  view.contact_locator = OwnContactLocator().valueOr("");
  view.public_key_b64 = identity->account_signing_public_key_b64;
  FillRegistrationFields(view, *identity, relays_.Registration()->BaseUrl()); // the preferred relay's (MR006)
  view.profile_icon_path = ProfileIconLocalPath(data_dir_);
  view.profile_has_icon = !view.profile_icon_path.empty();
  return view;
}

Roe<void> OwnAccount::SaveProfileNickname(const std::string& nickname) {
  if (!Initialized()) {
    return {};
  }
  auto identity = Identity().Get();
  if (!identity) {
    if (!MessagingReady()) {
      return {};
    }
    return identity.error();
  }
  if (nickname == identity->nickname) {
    return {};
  }
  if (!MessagingReady()) {
    return AppError::Pin(Err::Pin::Required, "Unlock profile PIN to save identity");
  }

  LocalIdentity updated = *identity;
  updated.nickname = nickname;
  if (auto saved = Identity().Update(updated); !saved) {
    return saved.error();
  }

  if (identity->registered) {
    auto result = UpdateRegisteredNickname(*relays_.Registration(), Identity(), nickname);
    if (!result) {
      return result.error();
    }
  }
  PublishAccountLockerSoon(); // the locker keeps the nickname
  return {};
}

Roe<void> OwnAccount::UploadProfileIcon(const PreparedProfileIcon& prepared) {
  if (!Initialized()) {
    return Error("Messaging hub not initialized");
  }
  if (!MessagingReady()) {
    return AppError::Pin(Err::Pin::Required, "Unlock profile PIN to change profile icon");
  }
  const std::shared_ptr<IBlobClient> blob = relays_.BlobClient();
  if (!blob) {
    return Error("Blob client not configured");
  }
  auto uploaded = UploadPreparedProfileIcon(*blob, Identity(), data_dir_, prepared);
  if (!uploaded) {
    return uploaded.error();
  }
  NudgeSiblings(); // our other devices look our photo up again (only with more than one device)
  return {};
}

Roe<void> OwnAccount::ClearProfileIcon() {
  if (!Initialized()) {
    return Error("Messaging hub not initialized");
  }
  if (!MessagingReady()) {
    return AppError::Pin(Err::Pin::Required, "Unlock profile PIN to change profile icon");
  }
  const std::shared_ptr<IBlobClient> blob = relays_.BlobClient();
  if (!blob) {
    return Error("Blob client not configured");
  }
  auto cleared = ClearHostedProfileIcon(*blob, Identity(), data_dir_);
  if (cleared) {
    NudgeSiblings();
  }
  return cleared;
}

std::string OwnAccount::OwnIconLocalPath(const std::string& identity) {
  if (identity.empty() || !MessagingReady()) {
    return {};
  }
  if (auto local = Identity().Get()) {
    if (!local->account_id.empty() && local->account_id == identity) {
      return ProfileIconLocalPath(data_dir_, "self");
    }
  }
  return {};
}

void OwnAccount::RefreshOwnProfileIconSoon() {
  if (!own_icon_sync_ || !relays_.HasDirectory() || Stopping()) {
    return;
  }
  AppRuntime::PostWorkerBackground([this]() {
    if (!own_icon_sync_ || Stopping()) {
      return;
    }
    const auto outcome = own_icon_sync_->Refresh();
    if (outcome == OwnProfileIconSync::Outcome::Fetched || outcome == OwnProfileIconSync::Outcome::Cleared) {
      AppRuntime::PostUI([this]() { // the Me page, Contacts and chats redraw our avatar
        if (ports_.peer_icons_changed) {
          ports_.peer_icons_changed();
        }
      });
    }
  });
}

Roe<std::string> OwnAccount::OwnContactLocator() {
  auto identity = Identity().Get();
  if (!identity || identity->account_id.empty()) {
    return Error("Account not set up");
  }
  ContactLocator locator{.account_id = identity->account_id, .nickname = identity->nickname};
  // Our preferred relay (the one we register on) and the relay id it proves (MR008, SIGNED_FORMATS § 3.3), so a
  // contact adding us can write before it has our card (R4); an `http://` lab relay, or one not pinned, is left out,
  // as our card leaves it.
  const std::string preferred = NormalizeRegistrationBackend(relays_.Registration()->BaseUrl());
  if (const auto pins = relays_.Pins()) {
    locator.relay = RelayAddress{.origin = preferred, .relay_id = pins->PinnedRelayId(preferred).value_or(RelayId{})};
  }
  if (auto self = DevicePeerIdFromKey(identity->public_key_b64)) {
    locator.devices.push_back(*self);
  }
  if (AccountKeyResolver* const account_keys = AccountKeys()) {
    if (auto kept = account_keys->Kept(identity->account_id); kept && *kept) {
      for (const std::string& peer_id : (*kept)->devices) {
        if (std::find(locator.devices.begin(), locator.devices.end(), peer_id) == locator.devices.end()) {
          locator.devices.push_back(peer_id);
        }
      }
    }
  }
  return EncodeContactLocator(locator);
}

// --- Linking a device -------------------------------------------------------------------

Roe<LinkOffer::Shown> OwnAccount::BeginLinkOffer() {
  return link_offer_.Begin(util::NowUnixMs());
}

void OwnAccount::ForgetLinkOffer() {
  link_offer_.Forget();
}

Roe<void> OwnAccount::CheckCanLinkDevice() {
  OwnCards* const own = Own();
  if (!MessagingReady() || own == nullptr) {
    return Error("Messaging is not ready");
  }
  // M021 d4: only the main device adds a device to the list; the new device appends itself to its card.
  auto devices = OwnDevices();
  if (!devices) {
    return devices.error();
  }
  if (devices->signed_out) {
    return Error(kSignedOutMessage);
  }
  if (!devices->devices.empty() && devices->devices.front().peer_id != devices->self_peer_id) {
    return Error("Only your main device can add a device");
  }
  // The new device fetches the card from our relays (M027): this device must have one, registered with them.
  if (auto card = own->Card(util::NowUnixMs()); !card) {
    return Error("This device has no account card yet: " + card.error().message);
  }
  auto identity = Identity().Get();
  if (!identity) {
    return identity.error();
  }
  if (!identity->registered) {
    return Error("Local account not registered on the relay");
  }
  return {};
}

Roe<std::string> OwnAccount::LinkOfferCode(const std::string& scanned_or_pasted) {
  if (auto can = CheckCanLinkDevice(); !can) {
    return can.error();
  }
  std::optional<ByteVector> offer = FindLinkPayload(kLinkOfferTextPrefix, scanned_or_pasted);
  if (!offer) {
    return MakeLinkError(LinkError::Unreadable, "link: no new device's code in what was given");
  }
  if (auto read = ReadLinkOffer(*offer); !read) {
    return read.error();
  }
  return LinkConfirmationCode(*offer);
}

Roe<ByteVector> OwnAccount::SealLinkReply(const std::string& scanned_or_pasted) {
  if (auto can = CheckCanLinkDevice(); !can) {
    return can.error();
  }
  std::optional<ByteVector> offer = FindLinkPayload(kLinkOfferTextPrefix, scanned_or_pasted);
  if (!offer) {
    return MakeLinkError(LinkError::Unreadable, "link: no new device's code in what was given");
  }
  const int64_t now = util::NowUnixMs();
  auto reply = LinkDeviceCoordinator::SealReply(Identity(), *offer, LinkRelayHint(), now);
  if (!reply) {
    return reply.error();
  }
  ExpectDeviceJoin(kLinkWindowMs);
  log().info << "Link: sealed a reply for a new device (code " << LinkConfirmationCode(*offer) << ")";
  return reply;
}

std::optional<RelayAddress> OwnAccount::LinkRelayHint() const {
  const OurRelaysStore* our_relays = relays_.Store();
  if (our_relays == nullptr) {
    return std::nullopt;
  }
  const OurRelaysList list = our_relays->List();
  if (list.relays.empty()) {
    return std::nullopt;
  }
  const OurRelayEntry& preferred = list.relays.front();
  if (preferred.relay_id.empty() || SameRelay(preferred.origin, relays_.Clients().OrgRelay()) ||
      !IsCardRelayOrigin(preferred.origin)) {
    return std::nullopt; // the deployment's relay (the new device has it), or one a card could not carry either
  }
  return RelayAddress{.origin = preferred.origin, .relay_id = preferred.relay_id};
}

Roe<void> OwnAccount::ImportLinkReply(const std::string& scanned_or_pasted, const SecretText& pin) {
  if (!Initialized() || Secrets() == nullptr || Secrets()->Vault() == nullptr) {
    return Error("Messaging is not ready");
  }
  std::optional<ByteVector> reply = FindLinkPayload(kLinkReplyTextPrefix, scanned_or_pasted);
  if (!reply) {
    return MakeLinkError(LinkError::Unreadable, "link: no main device's reply in what was given");
  }
  auto bundle = link_offer_.Open(*reply, util::NowUnixMs());
  if (!bundle) {
    return bundle.error();
  }
  auto imported = LinkDeviceCoordinator::ImportAccount(Identity(), *Secrets()->Vault(), Secrets(), bundle->seed,
                                                       kCardIntentJoin, "", pin);
  if (!imported) {
    return imported.error();
  }
  link_offer_.Forget(); // the account is here: the one-time key has done its job
  if (bundle->relay && IsCardRelayOrigin(bundle->relay->origin)) {
    if (const auto workflow = relays_.MyRelays()) {
      workflow->Restore({*bundle->relay}); // the account's preferred relay: asked first for our card, registered on
    }
  }
  // Our card, as our relays keep it: it lists the main device, and this device appends itself on its first card. Not
  // reached now, OwnCards asks again once messaging is up (a device without its card waits for it).
  const int64_t now = util::NowUnixMs();
  if (std::optional<AccountCard> card = OwnCardAmong(*imported, AskOurRelaysForOwnCard(imported->account_id), now,
                                                     [this](const std::string& why) { log().warning << why; })) {
    if (auto kept = KeepLinkedAccountCard(*card); !kept) {
      log().warning << "link: our card not kept now (asked again later): " << kept.error().message;
    }
  } else {
    log().info << "link: our card not got from our relays yet: asked again once messaging is up";
  }
  log().info << "Link: this device joined its account from the main device's reply";
  return {};
}

Roe<void> OwnAccount::KeepLinkedAccountCard(const AccountCard& card) {
  // The account's nickname and floor are the card's (the link carries neither): this device's from now on.
  if (auto named = Identity().Modify([&card](LocalIdentity& identity) {
        const bool changed = identity.nickname != card.nickname || identity.initiation_floor != card.initiation_floor;
        identity.nickname = card.nickname;
        identity.initiation_floor = card.initiation_floor;
        return changed;
      });
      !named) {
    return named.error();
  }
  const int64_t now = util::NowUnixMs();
  if (OwnCards* const own = Own()) {
    auto learned = own->Learn(card, now);
    if (!learned) {
      return learned.error();
    }
    return {};
  }
  AccountKeyResolver* const account_keys = AccountKeys();
  if (account_keys == nullptr) {
    return Error("Messaging is not ready");
  }
  // Kept now (as OwnCards takes a card our relays keep); this device signs itself into it on its first card.
  auto kept = account_keys->AddAccountCard(card, std::max(now, card.issued_at), kOwnCardRecoveredSource);
  if (!kept) {
    return kept.error();
  }
  return {};
}

void OwnAccount::ExpectDeviceJoin(const int64_t window_ms) {
  if (OwnCards* const own = Own()) {
    own->ExpectJoinFor(window_ms);
  }
}

} // namespace pbr

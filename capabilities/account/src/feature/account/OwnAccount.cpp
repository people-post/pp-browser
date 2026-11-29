#include "feature/account/OwnAccount.h"

#include "domain/peers/AccountKeyResolver.h"
#include "feature/account/AccountLockerWorkflow.h"
#include "feature/account/ProviderRegistrations.h"
#include "feature/delivery/MyRelaysWorkflow.h"
#include "feature/delivery/RelayAccess.h"
#include "foundation/crypto/LinkHandshake.h"
#include "foundation/crypto/ProfileSecretsEngine.h"
#include "lib/delivery/BackendClientSet.h"
#include "lib/net/OrgBackendClientsImpl.h"
#include "lib/net/OurRelaysStore.h"
#include "lib/net/RelayPins.h"
#include "lib/net/certificate/RelayOrigins.h"
#include "lib/people/ContactIdentity.h"
#include "lib/people/LinkDeviceCoordinator.h"
#include "common/runtime/AppRuntime.h"
#include "common/Utilities.h"

#include <algorithm>
#include <utility>

#include "common/PbrCompat.h"

namespace pbr {

OwnAccount::OwnAccount(RelayAccess& relays, ProviderRegistrations& registrations)
    : relays_(relays), registrations_(registrations) {
  redirectLogger("OwnAccount");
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
  return own->SetRelays(pins->PinnedRelays(relays_.OurRelayOrigins()));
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
    PublishLockerSoon();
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
  AccountLockerWorkflow* const locker = Locker();
  return locker != nullptr ? locker->DeviceNames() : std::vector<DeviceNameEntry>{};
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
    PublishLockerSoon();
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
  ExpectDeviceJoin(now + kLinkWindowMs);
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

void OwnAccount::ExpectDeviceJoin(const int64_t until_ms) {
  if (OwnCards* const own = Own()) {
    own->ExpectJoin(until_ms);
  }
}

} // namespace pbr

#pragma once

#include "domain/peers/OwnCards.h"
#include "domain/registration/RegistrationClient.h"
#include "lib/people/AccountCard.h"
#include "lib/people/AccountLocker.h"
#include "lib/people/ContactsStore.h"
#include "lib/people/IdentityStore.h"
#include "lib/people/LinkOffer.h"
#include "common/Module.h"
#include "common/Secret.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

class AccountKeyResolver;
class AccountLockerWorkflow;
class ProfileSecretsEngine;
class ProviderRegistrations;
class RelayAccess;

/**
 * Our own account (capability-repos CR029 2c, as agreed: one of account's two feature objects, which do not reach each
 * other; other people are the second): our card, our devices and linking a device.
 *
 * Our card's data and rules are people's `OwnCards` (the orchestrator holds it; this asks it through Ports::own_cards):
 * this is what the account does with it — its relay list (multi-relay MR002: our relays, preferred first, each pinned
 * and in force, MR007 / MR008), re-issuing it and announcing it (to our contacts and siblings, our relays), getting it
 * back from our relays' directories when this device has none, and the card our registrations carry. Our devices
 * (multi-device M021: the main device keeps the list; M025 / M026: keeping the card signed is every listed device's):
 * the list, renaming, taking one off, handing the main role over, a new list, and who hears. Linking (M027, the sealed
 * QR handshake): the new device's one-time key, the main device's checks and seal, the new device's import.
 *
 * What is not the account's reaches it through Ports its owner sets (the conversations hub, which owns one for its
 * lifetime, after our relays and the registrations, and forwards its calls to it): the profile's stores, the
 * orchestrator's own card and its sends to our contacts, the kept cards, where cards are asked, the locker, and the
 * owner's lifecycle (open, messaging up, shutting down). It reads our relays (delivery's RelayAccess) and asks the
 * account's registrations (ProviderRegistrations) directly.
 *
 * Threads as the hub's: a method that blocks says so (a worker); the device list's listeners and the recovery's changes
 * run on any thread; what is posted goes to a worker (AppRuntime) and checks Ports::stopping when it runs.
 */
class OwnAccount : public Module {
public:
  /** What the owner answers for it. Set once (SetPorts), before the profile opens; a port not set answers no / none. */
  struct Ports {
    /** The owner shuts down (any thread): what is queued does nothing. */
    std::function<bool()> stopping;
    /** The profile is open (the hub initialized; its thread). */
    std::function<bool()> initialized;
    /** Messaging is up (any thread). */
    std::function<bool()> messaging_ready;
    /** The profile's identity (null: none open). Any thread. */
    std::function<IdentityStore*()> identity;
    /** The profile's address book (null: none open). Any thread. */
    std::function<ContactsStore*()> contacts;
    /** The profile's vault and DEK service (null: not bound). */
    std::function<ProfileSecretsEngine*()> secrets;
    /** Our own card (people's OwnCards, the orchestrator's; null before messaging is built and after it goes). */
    std::function<OwnCards*()> own_cards;
    /** The kept account cards (null outside the profile's lifetime). */
    std::function<AccountKeyResolver*()> account_keys;
    /** Where an account's stored card is asked: our relays, preferred first, then our other http directories. */
    std::function<std::vector<std::string>()> card_directories;
    /** Our newest card to these accounts (the control lane's device_list notice). A worker. */
    std::function<void(const std::vector<std::string>& accounts)> notify_contacts_of_devices;
    /** The account locker (M023; null until messaging is built). */
    std::function<AccountLockerWorkflow*()> locker;
    /** Publish the account locker once a burst of changes settles. Any thread. */
    std::function<void()> publish_locker_soon;
  };

  /** `relays`: our relays; `registrations`: the account's registrations. Both outlive this. */
  OwnAccount(RelayAccess& relays, ProviderRegistrations& registrations);

  void SetPorts(Ports ports) { ports_ = std::move(ports); }

  // --- Our card ---------------------------------------------------------------------
  /**
   * Our card's relay list: our relays, preferred first, each pinned and in force (MR007; OwnCards::SetRelays). True
   * when it changed. The owner's thread.
   */
  bool SetCardRelays();
  /** Our relays' pins settled (an Add, one not matching its address): the main device re-issues a card that changed. */
  void OnRelayPinsSettled();
  /** Our card re-issued with what changed, sent to our contacts and siblings, and to our relays. Blocks (a worker). */
  void ReissueAndAnnounceCard();
  /** register/finish's extras for this account: its current card (MR002 / MR005), when it has one to give. */
  RegistrationPublishOpts RegistrationCard();
  /** This device is the account's main one (or the account has no card yet). */
  bool IsMainDevice();
  /**
   * Messaging built: a device just joined our list (we are the master) is announced to our contacts and the locker is
   * read. The owner's thread.
   */
  void WireDeviceJoined();
  /**
   * Messaging built: a device without a card of its own gets it back from our relays' directories (our relays,
   * preferred first, then the org's; a relay not answering to its address is not asked, MR008). The owner's thread.
   */
  void WireOwnCardRecovery();
  /** Asks our relays' directories for `account_id`'s stored card (blocks: a worker). */
  OwnCardAnswers AskOurRelaysForOwnCard(const std::string& account_id) const;
  /** The network back, the app in front (any thread): a card of ours still to get back is asked for now. */
  void RetryOwnCardRecoverySoon();
  /** Our own card changed (the orchestrator's hook): our devices' listeners hear; a linked device follows its relays. */
  void OnOwnCardChanged(const AccountCard& card);

  // --- Our devices (M021) -------------------------------------------------------------
  /** The account's devices as this device knows them (M021 d4); the first is the master. */
  Roe<OwnDeviceList> OwnDevices();
  /** The account's device names as this device has them (locker `device_names`); filter by OwnDevices() to show. */
  std::vector<DeviceNameEntry> OwnDeviceNames();
  /**
   * Name a device of the account: this one, or — on the main device — another on the list; any other asker is
   * refused. An empty name (after NormalizeDeviceName) is a cancel: Ok, nothing written. Publishes to the locker.
   */
  Roe<void> RenameOwnDevice(const std::string& peer_id, const std::string& name);
  /** On the master: take another device off the account (revoke) and tell siblings and contacts. */
  Roe<void> RemoveOwnDevice(const std::string& peer_id);
  /** On the master: hand the role to another device of the account and tell siblings and contacts. */
  Roe<void> MakeMainDevice(const std::string& peer_id);
  /** This device is the account's only one (OwnCards::OnlyDevice); false before messaging is up. */
  bool OnlyDeviceOnAccount();
  /**
   * The person chose a new device list (no card of ours was found on our relays, OwnCards::StartFreshList): this
   * device's card holds only itself, as the master, and goes to our contacts and relays — the account's other devices
   * are signed out.
   */
  Roe<void> StartNewDeviceList();
  /** Our device list, or where getting it back stands, changed: read OwnDevices again. Runs on any thread. */
  void SetOnOwnDevicesChanged(std::function<void()> callback);
  /** A second listener to the same change (the Chats page's notice that this device was taken off). Null clears it. */
  void SetDeviceRemovedWatch(std::function<void()> callback);
  void NotifyOwnDevicesChanged();
  /** Our newest card to every contact (the control lane's device_list notice): after a restore, a revoke. A worker. */
  void AnnounceOwnDevicesToContacts();
  /** After the list changed here: sync the account locker (it brings the contacts), then announce to them. A worker. */
  void SyncLockerThenAnnounceOwnDevices();

  // --- Linking a device (M027; docs/contracts/LINK_DEVICE.md) ---------------------------
  /** New device: a fresh one-time key and the offer it shows (LinkOffer::Begin; the one before is wiped). */
  Roe<LinkOffer::Shown> BeginLinkOffer();
  /** New device: the person left the link page — the one-time key is wiped. */
  void ForgetLinkOffer();
  /**
   * Main device: whether it may link a device now (M021 d4: the main device, not signed out, with a card our relays
   * keep for the new device to fetch). Messaging up.
   */
  Roe<void> CheckCanLinkDevice();
  /** Main device: the 4 digits of the offer scanned or pasted (FindLinkPayload, ReadLinkOffer), once it may link. */
  Roe<std::string> LinkOfferCode(const std::string& scanned_or_pasted);
  /**
   * Main device, once the person saw the same digits on both: the reply sealing the account's seed to the offer, with
   * our preferred relay when it is not the deployment's. A device joining is expected for the link's window (OwnCards).
   */
  Roe<ByteVector> SealLinkReply(const std::string& scanned_or_pasted);
  /**
   * New device, before unlocking: the reply opened with the kept key; the account comes here from its seed with a DEK
   * of this device's (intent join), the bundle's relay becomes ours, and our card is asked of our relays. A relay that
   * does not answer now leaves the card to OwnCards' own asking. The key is wiped once the account is here.
   */
  Roe<void> ImportLinkReply(const std::string& scanned_or_pasted, const SecretText& pin);
  /** The master gave out a transfer code valid until `until_ms`: a device joining with it is kept (OwnCards). */
  void ExpectDeviceJoin(int64_t until_ms);

private:
  bool Stopping() const { return ports_.stopping && ports_.stopping(); }
  bool Initialized() const { return ports_.initialized && ports_.initialized(); }
  bool MessagingReady() const { return ports_.messaging_ready && ports_.messaging_ready(); }
  /** The identity, which the owner's callers assume open (as the hub's Identity() did). */
  IdentityStore& Identity() const { return *ports_.identity(); }
  ContactsStore& Contacts() const { return *ports_.contacts(); }
  ProfileSecretsEngine* Secrets() const { return ports_.secrets ? ports_.secrets() : nullptr; }
  OwnCards* Own() const { return ports_.own_cards ? ports_.own_cards() : nullptr; }
  AccountKeyResolver* AccountKeys() const { return ports_.account_keys ? ports_.account_keys() : nullptr; }
  AccountLockerWorkflow* Locker() const { return ports_.locker ? ports_.locker() : nullptr; }
  void PublishLockerSoon() const {
    if (ports_.publish_locker_soon) {
      ports_.publish_locker_soon();
    }
  }

  /** Our card as our relays keep it, for a device just linked: kept, its nickname and floor this device's (M027). */
  Roe<void> KeepLinkedAccountCard(const AccountCard& card);
  /** Our preferred relay, for a link reply: none when it is the deployment's (the new device knows that one). */
  std::optional<RelayAddress> LinkRelayHint() const;

  RelayAccess& relays_;
  ProviderRegistrations& registrations_;
  Ports ports_;
  std::mutex own_devices_changed_mu_;
  std::function<void()> on_own_devices_changed_;
  std::function<void()> device_removed_watch_;
  /** The new device's one-time link key while it waits for the reply (M027). */
  LinkOffer link_offer_;
};

} // namespace pbr

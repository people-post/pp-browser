#pragma once

#include "common/chat/ChatPayloadTypes.h"
#include "lib/account/ContactLocator.h"
#include "domain/peers/AccountKeyResolver.h"
#include "lib/people/ContactsStore.h"

#include "common/Error.h"
#include "common/Module.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * Contacts passed hand to hand (docs/contracts/ACCOUNT_CARD.md, contact_card sub_version 2): the card a
 * contact is shared with — its account's newest signed card, else its key card — and what a received
 * one adds once it checks out: the account's keys and a contact. No directory involved.
 */
class ContactCardExchange : public Module {
public:
  ContactCardExchange(ContactsStore& contacts, AccountKeyResolver& keys);

  /** The contact card for `contact_id` (its name and its account's card). */
  Roe<ChatContactCardFields> CardFor(const std::string& contact_id);
  /**
   * Checks a received card and keeps it: the account's keys and devices, and a contact — added, or the
   * existing one for that account. The relay hint is the sharer's, unsigned: it is taken for a new contact
   * only, never to reroute one already known.
   */
  Roe<Contact> Add(const ChatContactCardFields& card, int64_t now_ms);
  /**
   * Whose card a received one is, read the way Add reads it (the typed keys and the account's signature, the key
   * binding, the devices) but kept nowhere: the Account ID, or why the card is not good. A tap on a card in a chat
   * checks it with this before it opens anyone's page; adding still goes through Add, which checks again.
   */
  static Roe<std::string> Check(const ChatContactCardFields& card, int64_t now_ms);
  /**
   * The Account ID the card's own keys name, the way Check derives it (the parsed account card's, else the key card's)
   * but with no signature or binding check: for drawing a card (their photo, their colour), never for trusting one. None
   * when the card does not parse. A top-level `account_id` the card JSON happens to carry is never read.
   */
  static std::optional<std::string> AccountIdOf(const ChatContactCardFields& card);

  /** Asks device `peer_id` for `account_id`'s card over Amp (AccountCardService::Fetch); `done` once, any thread. */
  using CardFetcher = std::function<void(const std::string& peer_id, const std::string& account_id,
                                         std::function<void(Roe<PeerCardRecord>)> done)>;
  void SetCardFetcher(CardFetcher fetcher) { fetch_card_ = std::move(fetcher); }
  /** Where a blocking step (a directory lookup) runs; the background worker unless a test says otherwise. */
  void SetBlockingPost(std::function<void(std::function<void()>)> post) { post_blocking_ = std::move(post); }
  /**
   * The card a relay keeps for an account (FetchStoredAccountCard); none: none kept there. Blocking. `public_only`: the
   * locator's relay outside developer builds (SetLocalRelaysAllowed off).
   */
  using StoredCardFetch = std::function<Roe<std::optional<Object>>(const std::string& relay_origin,
                                                                   const std::string& account_id, bool public_only)>;
  /** Tests: how a relay's stored card is fetched (default: over HTTP). */
  void SetStoredCardFetch(StoredCardFetch fetch) { fetch_stored_ = std::move(fetch); }
  /**
   * A locator may name a relay that is not a public host (IsPublicRelayOrigin): developer builds only (the lab's). Off (the
   * default, release builds): such a relay is left out of the locator, which still holds.
   */
  void SetLocalRelaysAllowed(bool allowed) { local_relays_allowed_.store(allowed, std::memory_order_relaxed); }

  /** What adding from a locator came to: the contact, and whether its keys are known yet. */
  struct LocatorAdded {
    Contact contact;
    bool keys_known = false;
  };
  /**
   * Adds the person a locator names (QR code, invite line): the contact (its listed devices as endpoint
   * rows, the locator's relay origin as its relay list until a card is kept — one not on a public host only where
   * SetLocalRelaysAllowed allows it), then the account's card — from a
   * listed device over Amp, else the card the locator's relay keeps for it (multi-relay R4), else the directory
   * when one is configured. Without keys yet the contact still stands; the person's first message brings them.
   * `done` once, on a worker or I/O thread. `stored`, when given, once on the calling thread as soon as the contact is
   * in the address book, before its card is asked for (the card can take many seconds; the person is there already).
   */
  void AddFromLocator(const ContactLocator& locator, std::function<void(Roe<LocatorAdded>)> done,
                      std::function<void(const Contact&)> stored = {});
  /**
   * A contact whose account's card is still unknown (an add whose devices were out of reach, #409): asks
   * for it again the same way — its devices, its locator's relay, then the directory — at most once per
   * kRefetchAfterMs per account. `done(true)` once a card is kept; nothing is asked (and `done(false)`) when one already is.
   */
  void RefreshIfMissing(const Contact& contact, std::function<void(bool kept)> done);
  static constexpr int64_t kRefetchAfterMs = 30 * 1000;

  /** How asking a contact's devices for its account's card came out. */
  enum class DeviceAsk {
    NoDevice,   // no Account ID, or no device known to ask
    Kept,       // a device answered with a card that checked out (kept)
    NotReached, // no device answered with a card that held
  };
  /**
   * The user asked for the contact to be refreshed (its page's Refresh): asks its devices — the newest kept
   * card's, then the contact's own device rows — for its account's card even when one is kept, so a new
   * device list, nickname or key comes in. Devices are asked at most once per kAskDevicesAgainAfterMs per
   * account; within that, the last ask's outcome is the answer. `done` once, on any thread.
   */
  void AskDevices(const Contact& contact, std::function<void(DeviceAsk)> done);
  static constexpr int64_t kAskDevicesAgainAfterMs = 15 * 1000;

private:
  void FetchFromDevices(std::vector<std::string> devices, const std::string& account_id,
                        std::function<void(bool kept)> done);
  /**
   * The account's card from `devices`, else the card `relay` keeps for it (a locator's origin; none: skipped), else the
   * directory: `done(kept)` once, off the I/O thread.
   */
  void FetchCard(const std::string& account_id, std::vector<std::string> devices, const std::string& relay,
                 std::function<void(bool kept)> done);
  /** The card `relay` keeps for `account_id`, kept when it verifies (blocking); true once kept. */
  bool FetchFromRelay(const std::string& relay, const std::string& account_id);
  /** The locator's relay address onto the contact (stored; `contact` becomes the stored one). */
  void KeepLocatorRelay(Contact& contact, const RelayAddress& relay);
  /** The locator's relay as it may be used here: none when it is not on a public host and that is not allowed. */
  RelayAddress UsableLocatorRelay(const RelayAddress& relay);
  std::mutex refetch_mutex_;
  std::unordered_map<std::string, int64_t> last_refetch_ms_;
  struct LastAsk {
    int64_t at_ms = 0;
    DeviceAsk outcome = DeviceAsk::NotReached;
  };
  std::unordered_map<std::string, LastAsk> last_device_ask_;
  CardFetcher fetch_card_;
  StoredCardFetch fetch_stored_;
  std::function<void(std::function<void()>)> post_blocking_;
  std::atomic<bool> local_relays_allowed_{false};
  ContactsStore& contacts_;
  AccountKeyResolver& keys_;
};

} // namespace pbr

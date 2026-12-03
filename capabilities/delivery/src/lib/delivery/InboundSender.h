#pragma once

// A received envelope's sender, checked (M021): its signature with the sending device's key from the sender's
// account card — the card the envelope carries when it proves itself, else the kept one — and the card asks and
// keeps that check leads to. What the control lane and the chat steps of the receive pipeline share.

#include "common/chat/MessageRecordTypes.h"
#include "common/chat/RelayEnvelope.h"
#include "core/people/AccountCard.h"
#include "common/Error.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include "common/PbrCompat.h"

namespace pbr {

/** How a sender's signature check went (InboundSender::Check). */
struct SenderSignatureCheck {
  enum class Result {
    Verified,
    /** No card kept for the sender, and none riding that speaks for it: nothing to check with yet. */
    NoCard,
    /** The card checked with does not list the sending device (a device linked since). */
    DeviceNotOnCard,
    /**
     * Checked with the sending device's key from the card, and the signature does not verify: a forgery or a changed
     * record.
     */
    Mismatch,
    /**
     * A newer app's (SIGNED_FORMATS § 1.1): the key or signature names an algorithm this build does not know, or the
     * signature verified and the extension area holds a critical entry it does not understand. Not acted on.
     */
    NeedsUpdate,
    /** Not checkable at all: no sending device of an account, a malformed signature or key (`error` says). */
    Invalid,
  };
  Result result = Result::Invalid;
  /** The card checked with (or the one held, when it lacks the device): its issued_at; none with no card. */
  std::optional<int64_t> card_at;
  /** That card rode the envelope (newer than any kept); else it is the kept one. */
  bool card_carried = false;
  /** A card rode the envelope but did not speak for the sender (not its, not signed, not newer than kept / floor). */
  bool carried_refused = false;
  std::string error;
};

/** An account's newest kept account card — its device list (docs/contracts/ACCOUNT_CARD.md); none when not known. */
using AccountCardLookup = std::function<std::optional<AccountCard>(const std::string& account_id)>;

/**
 * The sender check of received envelopes: the kept cards it checks with, and the caller's hooks for the cards it
 * finds (one to keep, one to fetch, one to ask for, one this app cannot read). Hooks may be set at any time; an unset
 * one is not called.
 */
class InboundSender {
public:
  explicit InboundSender(AccountCardLookup account_cards);

  /**
   * A sender's account card that verified the envelope it came with, newer than any kept
   * (docs/contracts/ACCOUNT_CARD.md): keep it.
   */
  void SetOnSenderCard(std::function<void(const AccountCard&)> callback) { on_sender_card_ = std::move(callback); }
  /**
   * A verified envelope whose sender says its account card is newer (`sender_card_at`) than the one it was
   * checked with (M021 d6): `(account, sending device, issued_at)` — the caller fetches the newer card.
   */
  void SetOnSenderCardVersion(
      std::function<void(const std::string& account, const std::string& device, int64_t issued_at)> callback) {
    on_sender_card_version_ = std::move(callback);
  }
  /**
   * An envelope that could not be checked: no card kept for its sender, or the sending device not on it, and no
   * card riding it (lane messages carry ours only when the peer may lack it). `(account, sending device,
   * issued_at)` from its `sender_card_at` — the caller asks that device for the card. Unverified: rate-limit it.
   */
  void SetOnUnknownSenderDevice(
      std::function<void(const std::string& account, const std::string& device, int64_t issued_at)> callback) {
    on_unknown_sender_device_ = std::move(callback);
  }
  /**
   * An envelope carried an account card for its sender in a newer `card_version` than this app reads (INVENTORY U2):
   * `(account)` — the sender needs a newer app here, and asking for its card again only brings the same card back.
   * Called before the unknown-device ask, so the caller can stop that ask (CardAskGate::NoteUnreadable). Unverified
   * (the card cannot be read): it only marks and backs off.
   */
  void SetOnUnreadableSenderCard(std::function<void(const std::string& account)> callback) {
    on_unreadable_sender_card_ = std::move(callback);
  }
  /**
   * The issue time a carried card of an account must reach to speak for it (PeerCards::Floor): a restored
   * device keeps no cards, only how new the ones it had were. None: 0.
   */
  void SetAccountCardFloor(std::function<int64_t(const std::string& account_id)> floor) {
    account_card_floor_ = std::move(floor);
  }

  /**
   * Checked with the sending device's key from the sender's account card (M021): the card the envelope
   * carries when it proves itself and is newer than the one kept, else the kept one. A device the card does
   * not list is refused. With why it failed (the card it checked with; a missing card or device apart from a
   * mismatch).
   */
  SenderSignatureCheck Check(const RelayEnvelope& envelope, const DirectChatTarget& target) const;
  /** Check, as true (verified), false (a mismatch) or the error why it could not be checked. */
  Roe<bool> Verify(const RelayEnvelope& envelope, const DirectChatTarget& target) const;

  /** The kept cards checked with (other signed records of a sender check with them too: a group's changes). */
  const AccountCardLookup& AccountCards() const { return account_cards_; }
  /** Another record's signer's card proved itself and is newer than ours: handed to the keep hook (SetOnSenderCard). */
  void KeepCard(const AccountCard& card) const;
  /** Another record's signer's device is on no card kept: handed to the ask hook (SetOnUnknownSenderDevice). */
  void AskForCard(const std::string& account, const std::string& device, int64_t issued_at) const;

private:
  AccountCardLookup account_cards_;
  std::function<void(const AccountCard&)> on_sender_card_;
  std::function<void(const std::string&, const std::string&, int64_t)> on_sender_card_version_;
  std::function<void(const std::string&, const std::string&, int64_t)> on_unknown_sender_device_;
  std::function<void(const std::string&)> on_unreadable_sender_card_;
  std::function<int64_t(const std::string&)> account_card_floor_;
};

} // namespace pbr

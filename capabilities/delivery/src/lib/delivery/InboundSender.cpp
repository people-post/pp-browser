#include "lib/delivery/InboundSender.h"

#include "lib/delivery/EnvelopeSigner.h"
#include "foundation/error/AppError.h"
#include "common/directory/DirectoryJson.h"
#include "common/MeshAlias.h"
#include "common/Utilities.h"

namespace pbr {

InboundSender::InboundSender(AccountCardLookup account_cards) : account_cards_(std::move(account_cards)) {}

Roe<bool> InboundSender::Verify(const RelayEnvelope& envelope, const DirectChatTarget& target) const {
  const SenderSignatureCheck check = Check(envelope, target);
  switch (check.result) {
    case SenderSignatureCheck::Result::Verified:
      return true;
    case SenderSignatureCheck::Result::Mismatch:
      return false;
    case SenderSignatureCheck::Result::NoCard:
      return Error("No account card for the sender");
    case SenderSignatureCheck::Result::DeviceNotOnCard:
      return Error("The sending device is not on the sender's account card");
    case SenderSignatureCheck::Result::NeedsUpdate:
      return AppError::NewerFormat(check.error);
    case SenderSignatureCheck::Result::Invalid:
      break;
  }
  return Error(check.error);
}

SenderSignatureCheck InboundSender::Check(const RelayEnvelope& envelope, const DirectChatTarget& target) const {
  SenderSignatureCheck check;
  if (target.peer_identity_kind != ContactIdKindToString(mesh::ContactIdKind::Account) ||
      envelope.sender_device.empty()) {
    check.error = "Envelope names no sending device of an account";
    return check;
  }
  std::optional<AccountCard> kept = account_cards_ ? account_cards_(target.peer_identity_value) : std::nullopt;
  // The opening message of a session carries the sender's card: one that proves itself for this sender and
  // is newer than the kept one (a new device, a newer list) speaks for the sender, and is kept once the
  // envelope it came with has verified. An older one does not undo a newer list (a device taken out) — nor
  // one older than the newest this device knew before a restore (its floor).
  std::optional<AccountCard> carried;
  if (const auto& card_json = envelope.body.e2e.sender_card) {
    const int64_t floor = account_card_floor_ ? account_card_floor_(target.peer_identity_value) : 0;
    if (auto card = AccountCardFromJson(*card_json);
        card && card->keys.account_id == target.peer_identity_value && VerifyAccountCard(*card, util::NowUnixMs()) &&
        card->issued_at >= floor && (!kept || card->issued_at > kept->issued_at)) {
      carried = std::move(card.value());
    }
    check.carried_refused = !carried;
    // A newer app's card (U2): it cannot be read, so asking the device for its card only brings this one back.
    if (!carried && on_unreadable_sender_card_ && IsNewerAccountCard(*card_json) &&
        card_json->getString("account_id").value_or(target.peer_identity_value) == target.peer_identity_value) {
      on_unreadable_sender_card_(target.peer_identity_value);
    }
  }
  const AccountCard* card = carried ? &*carried : (kept ? &*kept : nullptr);
  if (card) {
    check.card_at = card->issued_at;
    check.card_carried = carried.has_value();
  }
  const AccountCardDevice* device = card ? FindCardDevice(*card, envelope.sender_device) : nullptr;
  if (!device) {
    // Nothing to check it with: ask the sending device for its card, which a later envelope then verifies with.
    if (on_unknown_sender_device_ && envelope.body.e2e.sender_card_at &&
        (!card || *envelope.body.e2e.sender_card_at > card->issued_at)) {
      on_unknown_sender_device_(target.peer_identity_value, envelope.sender_device, *envelope.body.e2e.sender_card_at);
    }
    check.result = card ? SenderSignatureCheck::Result::DeviceNotOnCard : SenderSignatureCheck::Result::NoCard;
    return check;
  }
  const SignedReceipt receipt = EnvelopeSigner::Receive(envelope, device->signing_public_key_b64);
  if (!receipt.accepted()) {
    check.error = receipt.detail;
    check.result = receipt.verdict == SignedVerdict::Forged        ? SenderSignatureCheck::Result::Mismatch
                   : receipt.verdict == SignedVerdict::NeedsUpdate ? SenderSignatureCheck::Result::NeedsUpdate
                                                                   : SenderSignatureCheck::Result::Invalid;
    return check; // nothing in it is acted on: not even a card that rode it
  }
  check.result = SenderSignatureCheck::Result::Verified;
  if (carried && on_sender_card_) {
    on_sender_card_(*carried);
  }
  // M021 d6: the sender says its list is newer than the one we checked with — fetch it from the sending device.
  if (on_sender_card_version_ && envelope.body.e2e.sender_card_at &&
      *envelope.body.e2e.sender_card_at > card->issued_at) {
    on_sender_card_version_(target.peer_identity_value, envelope.sender_device, *envelope.body.e2e.sender_card_at);
  }
  return check;
}

void InboundSender::KeepCard(const AccountCard& card) const {
  if (on_sender_card_) {
    on_sender_card_(card);
  }
}

void InboundSender::AskForCard(const std::string& account, const std::string& device, const int64_t issued_at) const {
  if (on_unknown_sender_device_) {
    on_unknown_sender_device_(account, device, issued_at);
  }
}

} // namespace pbr

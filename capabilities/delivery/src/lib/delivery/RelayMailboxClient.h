#pragma once

#include "common/directory/RelayGrant.h"
#include "lib/delivery/RelayClients.h"
#include "lib/delivery/RelayTransport.h"
#include "lib/net/OrgBackendClients.h"
#include "lib/net/RelayAudience.h"

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * The error for a relay poll answered with a non-2xx `status_code`: a 4xx (but 408 / 429) is HttpRejected, the rest
 * HttpError; a 403 whose JSON `code` is "not_registered" (the relay has no active registration for our account) is
 * Auth NotRegistered instead (IsRelayUserNotRegistered).
 */
Error RelayPollHttpError(long status_code, const std::string& body);

/** What a relay send adds for the relay's sender and contact checks (multi-relay MR003 / MR005). Any thread. */
struct RelaySendHooks {
  /** The recipient's grant to us, attached to the send; none: a stranger's send. Never asked for a self-send. */
  std::function<std::optional<RelayGrant>(const std::string& recipient_account_id)> grant_for;
  /**
   * The relay refused the grant we attached (`grant_expired` / `invalid_grant`): drop it and ask the recipient for a
   * new one. The send goes once more without it, as a stranger's.
   */
  std::function<void(const std::string& recipient_account_id)> grant_refused;
  /**
   * Our account's ML-DSA public key as the identity holds it (raw, base64), sent typed (`sender_public_key_b64`, SIGNED_FORMATS
   * § 2.8) when the relay asks for it (`sender_key_required`).
   */
  std::function<std::string()> sender_public_key;
};

/**
 * The relay's mailbox calls over a transport (HTTPS or Amp, RelayTransport.h): send, inbox poll / ack / clear, stream history (signed per call by our
 * account for the relay its audience names, MR007; every party an Account ID, MR001). A send carries the recipient's
 * grant when we hold one, and goes again once with our key when the relay asks for it, or without the grant when the
 * relay refuses it. Its refusals come back by code: `recipient_not_registered` (Err::Network::RecipientNotRegistered),
 * `payment_required` (PaymentRequired, with the floor), `stranger_quota_exceeded` (Err::Auth::StrangerQuota), a rate
 * limit, `wrong_audience` (Err::Auth::WrongAudience; the audience hears it, as `not_registered`).
 */
class RelayMailboxClient : public IRelayClient {
public:
  explicit RelayMailboxClient(std::shared_ptr<IRelayTransport> transport);
  void SetAuthSigner(RelayAuthSigner signer) { auth_signer_ = std::move(signer); }
  /** Who every call is signed for (the relay's pin; a contact's relay: the PeerId its card names). */
  void SetAudience(std::shared_ptr<IRelayAudience> audience) { audience_ = std::move(audience); }
  /** Any thread: a send under way keeps the hooks it started with. */
  void SetSendHooks(RelaySendHooks hooks);
  Roe<void> Send(const RelayEnvelope& envelope) override;
  Roe<RelayPollResult> PollInbox(const std::string& requester_account_id, const std::string& cursor) override;
  Roe<RelayDeleteResult> AckInbox(const std::string& requester_account_id, const std::string& cursor) override;
  Roe<RelayDeleteResult> ClearInbox(const std::string& requester_account_id,
                                    const std::string& before_created_at) override;
  Roe<ChatHistoryResponse> FetchChatHistory(const ChatHistoryRequest& request) override;
  /**
   * A signed `poll_inbox` body for `requester_account_id` from `cursor`: what PollInbox sends, and a held `watch`'s
   * body over Amp (pp-specs contracts/relay/AMP.md § watch). Signed now: a watch opened again signs again.
   */
  Roe<Object> SignedPollInboxBody(const std::string& requester_account_id, const std::string& cursor) const;

private:
  /** Why the relay refused a send, by its `code`; what to change before sending it again, if anything. */
  enum class SendRetry { None, WithKey, WithoutGrant };

  /** Signs a call for our audience at `timestamp`; `build` makes its bytes for the PeerId. */
  Roe<SignedRelayCommand> Sign(int64_t timestamp, const RelayCommandBytes& build) const;
  /** One send of `record` (signed here). `retry` says how a refusal may be met by sending again. */
  Roe<void> PostSend(RelayWireSendRecord& record, const RelayEnvelope& envelope, SendRetry& retry);

  RelaySendHooks SendHooks() const;

  std::shared_ptr<IRelayTransport> transport_;
  RelayAuthSigner auth_signer_;
  std::shared_ptr<IRelayAudience> audience_;
  mutable std::mutex hooks_mutex_;
  RelaySendHooks send_hooks_;
};

} // namespace pbr

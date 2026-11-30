#pragma once

#include "lib/delivery/SendRelayOptions.h"

#include "common/Error.h"
#include "common/chat/RelayEnvelope.h"
#include "common/chat/IChatTargets.h"
#include "common/chat/IMessageRows.h"
#include "common/chat/MessageRecordTypes.h"
#include "foundation/crypto/CryptoTypes.h"
#include "lib/delivery/IPeerSessionStore.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "common/PbrCompat.h"

namespace pbr {

/**
 * What a send of ours writes and puts on the wire: the outbound message row, its sealed payload and
 * its envelope (unsigned — signing is the identity's). MeshDeliveryOrchestrator picks the
 * transports and runs the send; these hold the rules both the direct and the group send share.
 */

// --- The message row --------------------------------------------------------------------------------

/**
 * A pending, relay-visible message from us (rich payload options applied). `options.message_id` / `timestamp_ms`, when
 * set, win over `id` / `now_ms`.
 */
ThreadMessage NewOutboundMessage(const std::string& thread_id, const std::string& text, const SendRelayOptions& options,
                                 std::string id, int64_t now_ms);

/** The per-target reaction cap; never stops a delete. */
Roe<void> CheckAnnotationCap(const IMessageRows& store, const std::string& thread_id, const ThreadMessage& message);

/**
 * Whether `target_id` already carries kMaxAnnotationsPerTarget annotations the cap counts: reactions (and types this
 * build does not know), never deletes or edits. CountAnnotationsForTarget, which counts every annotation row, stays as
 * it is (the "anything aimed at it?" check on ingest).
 */
Roe<bool> AnnotationCapReached(const IMessageRows& store, const std::string& thread_id, const std::string& target_id);

/**
 * Number `message` on its thread's chat target (sender seq, session epoch), check the reaction cap and append it to
 * `store` (the app's thread store is both).
 */
Roe<ThreadMessage> AppendOutboundMessage(IChatTargets& targets, IMessageRows& store, ThreadMessage message);

// --- A direct send ------------------------------------------------------------------------------------

struct DirectSendGate {
  bool direct_thread = false;
  ThreadChannel channel = ThreadChannel::E2ePublic;
  bool peer_known = false;
  /** E2E: the thread's integrity is broken (messaging paused). */
  bool compromised = false;
  /** E2E: the key is verified with the contact. */
  bool psk_ready = true;
  /** Public: this chat continues on another device. */
  bool locked_out = false;
};

/** Whether this device may send on the thread now (and why not). */
Roe<void> CheckDirectSendAllowed(const DirectSendGate& gate);

/** The peer's account KEM public key (the directory's, M015). */
using PeerKemPublicFn = std::function<Roe<ByteVector>(const PeerSessionKey&)>;

struct SealedPayload {
  std::string payload_b64;
  std::optional<std::string> key_init_b64;
};

/**
 * The direct send's payload: E2E channels encrypt under the epoch's master PSK — on a public chat
 * with none yet, under a session opened to the peer's account key, announced by a key_init on every
 * send until the peer is heard under it; plaintext channels encode. `options.key_init_b64` (a key
 * rotation) requires the current key and is carried as given.
 */
Roe<SealedPayload> SealDirectPayload(const ThreadMessage& message, const DirectChatTarget& thread_target,
                                     const std::string& sender_account_id, const SendRelayOptions& options,
                                     IPeerSessionStore& psk_store, const PeerKemPublicFn& peer_kem);

/** A copy of a message for one of the peer's devices (M021): numbered in that device pair, sealed under its session. */
struct PairCopy {
  ThreadMessage numbered;
  SealedPayload sealed;
};

/**
 * `message`'s copy in the device-pair session `pair` (its `peer_device` set): at the session's epoch
 * (opened to `peer_device_kem` if there is none yet, announced by a key_init on every send until the
 * device is heard under it), numbered by the pair. E2E public only.
 */
Roe<PairCopy> SealPairCopy(const ThreadMessage& message, const std::string& sender_account_id,
                           const SendRelayOptions& options, IPeerSessionStore& psk_store, const PeerSessionKey& pair,
                           const ByteVector& peer_device_kem);

/** Who sends, as an envelope names us. */
struct EnvelopeSender {
  /** Our Account ID: the envelope's sender and, on the relay, the sending account (multi-relay MR001). */
  std::string account_id;
  /** This device's PeerId (M021): it signs the envelope. */
  std::string device;
  /** Our account card (JSON), carried with every key_init so the peer can verify and answer every device. */
  std::optional<Object> card;
};

/** The account copy of a numbered message (M021: every device of the account reads it). */
RelayCopy AccountCopy(const ThreadMessage& numbered, SealedPayload sealed);
/** A device's copy (M021), as SealPairCopy numbered and sealed it. */
RelayCopy DeviceCopy(const std::string& device, PairCopy copy);

/**
 * Whether a chat-route send wakes the recipient: what the sender decided (`options.wake`: a system-control row its
 * owner counts as news for the recipient wakes, a copy re-sent to a device that asked for it does not), else by the
 * content — true for what the transcript shows as a new message, false for annotations (reactions, retracts, edits),
 * system-control rows (a payload naming a `control_type`: call summary, group membership, ...) and anything else.
 * Only such a send carries a `wake_hint`, which is what the relay pushes on.
 */
bool RaisesWakePush(const ThreadMessage& message, const SendRelayOptions& options);

/**
 * A direct send's envelope to the account `recipient` (its relay inbox, MR001): one relay record with `copies` for
 * the account's devices, or the account copy (M022). `order_key`: its relay index. `options`: the send's, for
 * whether it wakes the recipient (RaisesWakePush).
 */
RelayEnvelope BuildDirectEnvelope(const ThreadMessage& message, const SendRelayOptions& options,
                                  const EnvelopeSender& sender, ThreadChannel channel, const std::string& recipient,
                                  std::vector<RelayCopy> copies, uint64_t order_key);

/**
 * Control-lane signaling (call control) prefers the relay when a route is known (Amp's open + ack per message races the
 * media setup); everything else tries Amp first when the peer is reachable there.
 */
bool DirectSendTriesAmpFirst(bool amp_reachable, bool has_relay_route, bool critical_lane);

/**
 * #431 (a): control-lane signaling to a peer with a live link goes over it as well as by the relay — at once,
 * not after a relay failure. The relay is kept (it reaches every device and survives a link that is
 * about to drop); the receiver's control lane takes the first copy and drops the other.
 */
bool ControlAlsoGoesDirect(bool peer_connected, bool has_relay_route, bool critical_lane);

// --- A group send -------------------------------------------------------------------------------------

/**
 * One member's envelope of a group send: `copies` for the member's devices (each a pairwise payload numbered
 * in its device pair, with a key_init while that session is ours and not yet confirmed), or the member's
 * account copy (M022), addressed to the member's account (its relay inbox, MR001). The route names no group
 * (G018 item 7: the copies carry it inside); `group_id` only makes the pair's stream id. `options`: the send's, for
 * whether it wakes the member (RaisesWakePush).
 */
RelayEnvelope BuildGroupMemberEnvelope(const ThreadMessage& message, const SendRelayOptions& options,
                                       const EnvelopeSender& sender, const std::string& group_id,
                                       const std::string& recipient, std::vector<RelayCopy> copies, uint64_t order_key);

// --- The outbox: sends queued after a failed relay attempt ----------------------------------------

/** Control-lane signaling (call control and the like) is not worth sending once this old. */
inline constexpr int64_t kControlRetryWindowMs = 2 * 60 * 1000;

/**
 * Whether a queued send is still worth trying: control-lane signaling only within its window, and
 * nothing on a chat whose messaging is paused (integrity broken).
 */
bool OutboxSendStillWanted(bool control_lane, int64_t age_ms, bool thread_paused);

/**
 * After another failed relay attempt (`attempts` so far, the last ending in `failure`): queue it again, or
 * give up (failed) — at once when the relay refused the request itself (#391: a rejected notice was sent
 * again on every poll).
 */
bool OutboxRetryAgain(int attempts, const Error& failure);

/** The relay answered a send `recipient_not_registered`: the recipient is not on this relay (MR003). Final. */
bool RelayRecipientNotRegistered(const Error& failure);
/** The relay answered a send `payment_required` (MR005): the recipient charges strangers. Final until paid. */
bool RelayPaymentRequired(const Error& failure);
/** The recipient's initiation floor (pp_credit minor units) a `payment_required` named; 0 when it named none. */
int64_t RelayPaymentRequiredFloor(const Error& failure);
/** The relay answered a send `stranger_quota_exceeded` (MR005): sent again later, after a backoff. */
bool RelayStrangerQuota(const Error& failure);
/** How long a send refused for the stranger quota waits before its next try (`attempts` so far): 1 min, doubling to 16. */
std::chrono::milliseconds StrangerQuotaRetryAfter(int attempts);
/** A send refused for the stranger quota is tried at most this many times (about two hours of backoff). */
inline constexpr int kMaxStrangerQuotaAttempts = 8;

/** The control lane's prompt retries back off to this and stay there for the rest of the window. */
inline constexpr std::chrono::milliseconds kControlRetryMaxDelay{16000};

/**
 * When to send a control-lane envelope again after its relay send failed (`attempts` sends so far, the
 * last ending in `failure`; the envelope `age_ms` old): 1 s, then doubling to kControlRetryMaxDelay.
 * Signaling is live, so it does not wait for an inbox wake. None when the relay refused the request
 * itself, or when the retry would land past kControlRetryWindowMs.
 */
std::optional<std::chrono::milliseconds> ControlRetryAfter(int attempts, int64_t age_ms, const Error& failure);

} // namespace pbr

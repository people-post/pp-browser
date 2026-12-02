#pragma once

#include "lib/delivery/RelayClients.h"
#include "common/Lifetime.h"
#include "common/Module.h"
#include "common/chat/IDirectMessageClient.h"
#include "common/chat/RelayEnvelope.h"
#include "common/chat/MessageRecordTypes.h"
#include "lib/delivery/DeliveryNotice.h"

#include <cstdint>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

class BackgroundActivity;
class IRelayClient;

/** One envelope to get to a peer. */
struct DeliveryRequest {
  RelayEnvelope envelope;
  /** The transcript row it carries; empty for the control lane (nothing to mark). */
  std::string thread_id;
  std::string message_id;
  /** Amp dial key of the peer (its account); empty: relay only. */
  std::string amp_peer_key;
  /** The peer's Account ID when the relay may carry it (its inbox, multi-relay MR001); none: Amp only. */
  std::optional<std::string> relay_recipient;
  /**
   * The account to dial over Amp when the relay says it does not know the recipient (`recipient_not_registered`: a
   * peer reachable without our relay); empty: none. A record the relay should carry to every device names it here,
   * not in `amp_peer_key`.
   */
  std::string amp_fallback_key;
  /** Time-critical signaling (a call's): the critical worker lane, and the relay first when it may carry it. */
  bool critical_lane = false;
  /** One member's copy of a group message (their account): its outcome is that member's, not the row's. */
  std::string group_member;
  /**
   * One of a message's several records (M022: a device's copy over its link, the relay record for the rest):
   * the row is delivered once any is, and failed only while none is. Names the device, or "relay".
   */
  std::string copy_device;
};

/** How a request (or its retry) ended. Reported on a worker thread, in send order per request. */
struct DeliveryOutcome {
  std::string thread_id;
  std::string message_id;
  bool ok = false;
  MessageTransport transport = MessageTransport::Relay;
  SendFailure failure = SendFailure::NoAddress;
  std::string detail;
  /** As the request's. */
  std::string group_member;
  std::string copy_device;
  /** The relay recipient (an Account ID) the outcome is for; empty when the relay was not tried. */
  std::string relay_recipient;
  /** `failure` PaymentRequired: the recipient's initiation floor the relay named (pp_credit minor units). */
  int64_t initiation_floor = 0;
  /**
   * A failure after which the outbox tries again (queued for a retry, or a control-lane retry scheduled): not the
   * request's end, so its row stays queued (B236). False on every outcome that ends the request.
   */
  bool retrying = false;
  /** The relay refused it for its stranger quota (the recipient has not added us): the chat is held (B236). */
  bool stranger_quota = false;
};

/**
 * Gets envelopes to peers: Amp first when the peer is reachable that way (DirectSendTriesAmpFirst:
 * the critical lane prefers the relay, and also sends over a live link at once — ControlAlsoGoesDirect),
 * else — or after a direct failure — the Brief relay, to the peer's Account ID. A failed relay send is
 * queued and retried when the inbox syncs (OutboxRetryAgain; one refused for the recipient's stranger quota
 * not before its backoff, StrangerQuotaRetryAfter), except on the control lane: signaling is live, so it is
 * sent again on a short backoff while it is fresh (ControlRetryAfter). Sends run on the worker pool, never
 * on the caller's thread.
 *
 * Thread-safe. The outcome handler runs on a worker: the owner updates its rows there, before it
 * tells the UI, so a retract or cancel cannot race the mark.
 */
class DeliveryOutbox : public Module {
public:
  /** `direct_chat`: the attached direct-chat transport now (null: none — relay only). */
  explicit DeliveryOutbox(std::function<IDirectMessageClient*()> direct_chat);
  /** Cancels the control lane's pending retries and waits out one that is running. */
  ~DeliveryOutbox();

  /** Any thread: the sends on workers read it (the relay set's sender, stable once given). */
  void SetRelayClient(IRelayClient* relay) { relay_.store(relay, std::memory_order_release); }
  void SetOnOutcome(std::function<void(const DeliveryOutcome&)> handler) { on_outcome_ = std::move(handler); }
  /** A thread whose sends are paused (e.g. its E2E session is compromised): its retries are dropped. */
  void SetThreadPaused(std::function<bool(const std::string& thread_id)> paused) { paused_ = std::move(paused); }

  void Send(DeliveryRequest request);
  /**
   * Send what is queued again (when the inbox is synced: the relay is likely reachable) — only `only_thread`'s when
   * named. In the order the messages were first sent, one after another per 1:1 chat (or group member): an item not
   * due, or failing and queued again, holds back the later ones of its chat (B236: they arrive in the order sent).
   */
  void Retry(const std::string& only_thread = {});
  /**
   * `recipient`'s grant to us just arrived: what its stranger quota held back is due now (a contact's send) — the
   * control-lane retries first, in the order they were refused (a call invite before its later `call_ended`), then
   * the queue is sent again. Blocking (relay sends), so off the UI thread.
   */
  void ReleaseHeldFor(const std::string& recipient);
  /**
   * Drop a message's queued sends and its control-lane retries. A transcript row's requests sent until now start no
   * new attempt either (a first send on its way, an item a Retry holds): one that fails is not queued again, and
   * nothing more is reported for it. Only the attempt already handed to a transport can still go out. A later Send of
   * the same id is a new request and goes as usual.
   */
  void Cancel(const std::string& message_id);
  /** Drop a thread's queued sends (synchronously: before its next send). */
  void PurgeThread(const std::string& thread_id);
  /**
   * When the send of transcript row `message_id` that is still under way started: from its first request's Send
   * until its last request ends (delivered, failed and not queued again, dropped, cancelled), counting each of a
   * group's members and each copy. None when nothing of it is in flight or queued. In memory only (none after a
   * restart); the control lane is not tracked. It changes nothing that is reported or retried. Any thread. On the
   * monotonic clock (util::MonotonicNowMs): never compared with a message's stored time.
   */
  std::optional<int64_t> SendStartedMs(const std::string& message_id) const;
  /** How long a direct (Amp) send may go unanswered before it counts as a retryable failure (tests: shorter). */
  void SetDirectSendTimeoutForTest(const std::chrono::milliseconds timeout) { direct_send_timeout_ = timeout; }
  /** How many messages are remembered as cancelled (tests: the record stays bounded). */
  size_t CancelledCountForTest() const {
    std::lock_guard lock(mutex_);
    return cancelled_.size();
  }

private:
  struct Pending {
    RelayEnvelope envelope;
    std::string message_id;
    std::string thread_id;
    int attempt_count = 0;
    /** The request's Amp dial key (empty: the envelope's recipient) and group member. */
    std::string amp_peer_key;
    std::string group_member;
    std::string copy_device;
    /** The relay inbox it goes to (the request's relay_recipient). */
    std::string relay_recipient;
    /** Not tried again before this (util::MonotonicNowMs): a send refused for the recipient's stranger quota waits it out. */
    int64_t not_before_ms = 0;
    /** Its request's (BeginActive): a Cancel after the Send stops it. */
    uint64_t serial = 0;
    /** Why its last attempt failed: what is reported if it is dropped without another try (a paused thread). */
    Error last_failure;
  };

  /** A control-lane retry waiting on its timer: the item it sends (taken by the timer, or by ReleaseHeldFor). */
  struct ControlRetry {
    uint64_t timer_id = 0;
    std::string message_id;
    Pending item;
    /** Refused for the recipient's stranger quota: its grant arriving sends it at once. */
    bool quota_held = false;
  };

  /** An outcome after which the request goes on (failed, queued for a retry). */
  void Report(DeliveryOutcome outcome);
  /** A request's last outcome: it leaves `active_` first, then is reported as Report does. */
  void Finish(DeliveryOutcome outcome);
  /** A request starts (Send): its serial. The control lane (no thread) is not tracked. */
  uint64_t BeginActive(const std::string& thread_id, const std::string& message_id, bool group = false);
  /** A 1:1 message of `thread_id` sent earlier than `message_id` is still on its way or queued. Holds `mutex_`. */
  bool WaitsBehindEarlierLocked(const std::string& thread_id, const std::string& message_id) const;
  /** The lane an item keeps its order in: its 1:1 chat, or its group member in a group. */
  static std::string OrderLane(const Pending& item);
  /** A retry batch ended: its lanes free, what it queued again back in the queue, waiting followers sent. */
  void EndBatch(const std::vector<std::string>& lanes, std::vector<Pending> still_pending);
  /** One request of `message_id` ended (with its last, the record of a cancel). Holds `mutex_`. */
  void EndActiveLocked(const std::string& message_id);
  /** A transcript row's request cancelled after it was sent (Cancel). Holds `mutex_`. */
  bool CancelledLocked(const std::string& thread_id, const std::string& message_id, uint64_t serial) const;
  /** Before an attempt: true (and the request ended, nothing reported) when it was cancelled. */
  bool EndIfCancelled(const std::string& thread_id, const std::string& message_id, uint64_t serial);
  /**
   * `thread_id`'s 1:1 messages that wait, untried, behind an earlier one, and nothing of the chat still on its way
   * outside the queue (whose end wakes them, Finish): they may go now. Holds `mutex_`.
   */
  bool FollowersFreeLocked(const std::string& thread_id) const;
  /** A request of `thread_id` ended without an outcome (cancelled): its waiting followers go now (FollowersFreeLocked). */
  void WakeFollowers(const std::vector<std::string>& thread_ids);
  /** Queued for a retry; false (and the request ended, nothing reported) when it was cancelled. */
  bool Enqueue(Pending pending);
  bool EnqueueLocked(Pending pending);
  /** The outcome of a failed relay send to `recipient`: its notice, and the floor a `payment_required` named. */
  static DeliveryOutcome RelayFailureOutcome(DeliveryOutcome outcome, const std::string& recipient,
                                             const Error& failure);
  /** A queued item dropped without another try (its thread paused): its last failure, final. */
  static DeliveryOutcome DroppedOutcome(const Pending& item);
  /**
   * The relay does not know `request`'s recipient (`relay_failure`): its `amp_fallback_key` over a link, when one can
   * be had — then true, and the outcome is reported when that send ends.
   */
  bool TryAmpFallback(const DeliveryRequest& request, uint64_t serial, const Error& relay_failure,
                      std::shared_ptr<BackgroundActivity> background);
  /** `chat`'s SendEnvelopeAsync, ended by `direct_send_timeout_` when the transport never answers (B236 R4). */
  void SendDirect(IDirectMessageClient* chat, const std::string& peer_key, const RelayEnvelope& envelope,
                  std::function<void(DirectSendRoe)> on_done);
  /** Schedule the control-lane send again after `failure` (ControlRetryAfter); false: given up. */
  bool RetryControlLater(Pending item, const Error& failure);
  /** A control-lane retry's turn: over the relay, again later when that fails. */
  void RetryControlNow(Pending item);
  bool Paused(const std::string& thread_id) const { return !thread_id.empty() && paused_ && paused_(thread_id); }

  std::function<IDirectMessageClient*()> direct_chat_;
  /** A direct send's answer is waited for this long (the transport's own deadline is a few seconds). */
  std::chrono::milliseconds direct_send_timeout_{30000};
  std::atomic<IRelayClient*> relay_{nullptr};
  std::function<void(const DeliveryOutcome&)> on_outcome_;
  std::function<bool(const std::string&)> paused_;
  /** A row's sends under way: when the first started (util::MonotonicNowMs), and how many requests have not ended. */
  struct ActiveSend {
    int64_t started_ms = 0;
    int requests = 0;
    /** Its chat, and its first request's serial (its place in the chat's order); a group's message keeps none. */
    std::string thread_id;
    uint64_t first_serial = 0;
    bool group = false;
  };

  mutable std::mutex mutex_;
  std::vector<Pending> queue_;
  /** By message id (SendStartedMs). */
  std::unordered_map<std::string, ActiveSend> active_;
  /** Order lanes a retry batch is sending now: another batch leaves them alone (B236). */
  std::unordered_set<std::string> batch_lanes_;
  /**
   * A cancelled message's requests up to this serial: none of them starts another attempt. Only while the message is
   * in `active_` (it goes with its last request), so it holds no more ids than `active_` does.
   */
  std::unordered_map<std::string, uint64_t> cancelled_;
  /** The last request's serial (BeginActive). */
  uint64_t next_serial_ = 0;
  /** By a sequence number of ours: the timer's id is not known until it is scheduled. */
  std::unordered_map<uint64_t, ControlRetry> control_retries_;
  uint64_t next_control_retry_ = 0;
  /** What the retry timers run binds to it: nothing reaches a destroyed outbox. */
  pp::Lifetime lifetime_;
};

} // namespace pbr

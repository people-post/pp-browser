#pragma once

#include "common/Error.h"
#include "common/Module.h"
#include "domain/registration/RegistrationClient.h"
#include "lib/people/IdentityStore.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include "common/PbrCompat.h"

namespace pbr {

class RelayAccess;

/**
 * The Brief LLM token's renewal: the app's AI credential (capability-repos CR007: AI is the app's; CR029 move 2d), kept
 * by the profile session. The assistant reads the token from the profile's identity and takes a renewed one (the
 * app's SetOnRenewed); Me's "Regenerate AI access credential" asks for one (Renew). The token comes from the account's
 * registration with the org's relay (profile-model PM014's transition, option C: the relay is the registrar), so the
 * registry is read from the session's runtimes: the preferred relay's registration, else another relay of ours whose
 * registration takes the token (RelayAccess, MR006).
 *
 * The session owns one for its whole life; what it reads of the profile and of messaging (whether the profile is open,
 * whether messaging is up and not stopping, the profile's identity) comes through Ports the session sets once. The
 * timer runs while messaging does (Start / Stop, where messaging starts and stops its own timers): it lasts 7 days and
 * is renewed before it expires (RC018 item 2), at once when its expiry is not known.
 *
 * Threads: Renew blocks (HTTP), on its caller's (a worker, or Me's); Start and Stop on messaging's (EnsureMessagingReady:
 * UI or the PIN unlock's worker; Shutdown: UI); the timer's check on the coordinator, its renewal on a worker. Posted
 * work holds `this`, which the app frees after its teardown quiesce (THREADING.md § Teardown quiesce).
 */
class BriefLlmTokenRenewal : public Module {
public:
  /** What the session answers for it. Set once (SetPorts), before Start; a port not set answers no / nothing. */
  struct Ports {
    /** The session is stopping (any thread): nothing more is renewed. */
    std::function<bool()> stopping;
    /** The profile is open (messaging initialized on it). */
    std::function<bool()> initialized;
    /** Messaging is up: the profile is unlocked (any thread). */
    std::function<bool()> messaging_ready;
    /** The profile's identity, which holds the token (null: none open). Any thread. */
    std::function<IdentityStore*()> identity;
  };

  /** `relays`: the session's (the registrations' clients); outlives this. */
  explicit BriefLlmTokenRenewal(RelayAccess& relays);
  ~BriefLlmTokenRenewal() override;
  BriefLlmTokenRenewal(const BriefLlmTokenRenewal&) = delete;
  BriefLlmTokenRenewal& operator=(const BriefLlmTokenRenewal&) = delete;

  void SetPorts(Ports ports) { ports_ = std::move(ports); }

  /**
   * Renews the account's Brief LLM token at the org's relay (`token/renew`, RC018 item 2:
   * RenewBriefLlmTokenWithIdentity) and tells SetOnRenewed. Blocks (HTTP).
   */
  Roe<void> Renew();
  /** The registered Brief LLM token was renewed: the assistant takes the new one. Any thread; nullptr: none. */
  void SetOnRenewed(std::function<void()> callback);

  /** Messaging is up: the check every 10 minutes starts, and runs once now. Idempotent. */
  void Start();
  /** Messaging stops: no check from now on (a renewal on a worker finishes). Idempotent. */
  void Stop();

  /** The registry that issued the account's Brief LLM token (the org's relay, MR006); none: not one of ours. */
  std::shared_ptr<IRegistrationClient> Registry() const;

private:
  bool Stopping() const { return ports_.stopping && ports_.stopping(); }
  bool Initialized() const { return ports_.initialized && ports_.initialized(); }
  bool MessagingReady() const { return ports_.messaging_ready && ports_.messaging_ready(); }
  IdentityStore* Identity() const { return ports_.identity ? ports_.identity() : nullptr; }
  /** Renews the token off the caller's thread when it is due (BriefLlmTokenRenewDue); one at a time. */
  void RenewSoon();

  RelayAccess& relays_;
  Ports ports_;
  /** Checks whether the token is due a renewal while messaging runs (it lasts 7 days). */
  uint64_t timer_id_ = 0;
  static constexpr int64_t kCheckIntervalMs = 10 * 60 * 1000;
  /** After a failed renewal the next is not asked before this long (the token still holds until it expires). */
  static constexpr int64_t kRetryMs = 30 * 60 * 1000;
  std::atomic<bool> renewing_{false};
  std::atomic<int64_t> next_try_ms_{0}; // util::MonotonicNowMs (0: now)
  std::mutex renewed_mu_;
  std::function<void()> on_renewed_;
};

} // namespace pbr

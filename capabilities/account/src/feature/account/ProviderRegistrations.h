#pragma once

#include "domain/registration/RegistrationClient.h"
#include "domain/registration/RelayRegistrationsWorkflow.h"
#include "feature/delivery/AccountRegistrations.h"
#include "lib/net/OurRelaysStore.h"
#include "lib/people/IdentityStore.h"
#include "common/Module.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

class RelayAccess;

/**
 * The account's registrations with providers (profile-model PM014: a provider runs services; an account registers once
 * per provider, shared by its services, and the registration is the account's, covering its devices through its card;
 * capability-repos CR029 2c). Not built yet: the provider's signed receipt. Today the relay is the registrar (PM014's
 * transition, option C): the registration is made at each relay of ours, and the Brief LLM token comes from it.
 *
 * It holds the preferred relay's registration (the identity's: register, renew, the self-heal of one lost, MR007,
 * with its backoff; a preferred change renews it, MR006) and our account on our other relays (RelayRegistrationsWorkflow,
 * multi-relay R2: every list change registers on the new ones). Our relays (delivery's RelayAccess, relays only) ask it
 * through AccountRegistrations; it reads their clients and list from them.
 *
 * What is not registration reaches it through Ports its owner sets (the conversations hub, which owns one for its
 * lifetime, as long as RelayAccess, and forwards to it): our card to carry (issuing it is the account's own), whether
 * the profile is open and messaging up, the identity, the addresses the directory may publish, the locker keeping the
 * binding, and the owner's shutdown.
 *
 * Threads as the hub's: the preferred relay's register and finish on the hub's thread (UI), their run on a worker; the
 * heal on a worker; the other relays' registrations run on workers (RegisterOnOtherRelaysSoon), follow our relays on the
 * owner's thread (WireOtherRelays), and are read from any thread (copies under a lock).
 */
class ProviderRegistrations : public Module, public AccountRegistrations {
public:
  /** What the owner answers for it. Set once (SetPorts), before Open; a port not set answers no / nothing. */
  struct Ports {
    /** The owner shuts down (any thread): what is queued does nothing. */
    std::function<bool()> stopping;
    /** The profile is open (the hub initialized; its thread). */
    std::function<bool()> initialized;
    /** Messaging is up (any thread): the registrations wait for it. */
    std::function<bool()> messaging_ready;
    /** The profile's identity, which holds the preferred relay's registration (null: none open). Any thread. */
    std::function<IdentityStore*()> identity;
    /** The addresses the directory may publish for us (privacy Y2: none for a narrower audience). The hub's thread. */
    std::function<std::vector<std::string>()> listen_addrs;
    /** Our account card to carry on register/finish (MR002 / MR005), when there is one to give. Any thread. */
    std::function<RegistrationPublishOpts()> card;
    /** The preferred relay's registration was stored: the account locker keeps the relay binding (a restore needs it). */
    std::function<void()> binding_stored;
  };

  /** `relays`: our relays (their clients, the list, the push bindings); outlives this. */
  explicit ProviderRegistrations(RelayAccess& relays);

  void SetPorts(Ports ports) { ports_ = std::move(ports); }

  // --- The profile's lifetime (the owner's thread) ------------------------------
  /** The profile opens: our other relays' registrations, with the identity they sign with (after our relays open). */
  void Open(IdentityStore& identity);
  /**
   * Shutdown's: our other relays' registrations (a queued run, a revoke) close, after My relays and before the identity
   * they sign with goes. Waits for a run or a revoke in progress.
   */
  void Close();

  // --- The preferred relay's registration (the identity's) --------------------------
  /**
   * Register (or renew) this account: BeginRegistration, RunRegistration, FinishRegistration in a row. Asynchronous
   * callers split them: Begin and Finish on the UI thread, Run on a worker.
   */
  Roe<void> RegisterIdentity(const std::string& nickname);
  /**
   * UI thread: saves a non-empty `nickname`, reads the addresses to advertise and the account card, and returns what
   * RunRegistration needs. Refused when not ready (PIN).
   */
  Roe<RegistrationJob> BeginRegistration(const std::string& nickname);
  /** Worker: the registration's two requests; touches neither the hub nor the stored identity. */
  static Roe<RegistrationResult> RunRegistration(const RegistrationJob& job);
  /**
   * UI thread: stores what RunRegistration brought (the registration fields only, refused when the stored account is
   * not `account_id`), then the locker keeps the binding (Ports::binding_stored) and the other relays follow.
   */
  Roe<void> FinishRegistration(const RegistrationResult& result, const std::string& account_id);
  /**
   * The preferred relay's lost registration (MR007 self-heal; a worker): made again whatever the auto-renew preference,
   * when we believe it current, at once or after its backoff (PreferredHealDue); push binds again. `now_ms` (wall)
   * judges the stored registration's expiry, `mono_ms` (util::MonotonicNowMs) the backoff.
   */
  void HealPreferredRegistration(int64_t now_ms, int64_t mono_ms);
  /**
   * The preferred relay's lost registration may be made again at `mono_ms` (util::MonotonicNowMs): at once, or after a
   * backoff when it was lost again soon after the last heal (RegistrationLossBackoff). Any thread.
   */
  bool PreferredHealDue(int64_t mono_ms);
  /**
   * A preferred change (My relays' `register_preferred`, MR006; a worker): the registration is renewed at the new
   * preferred relay, whatever the auto-renew preference (the card lists the new order), then push binds there.
   */
  Roe<void> RenewAtPreferred();
  /** The identity's registration on the preferred relay, as a My relays record (none: not registered there). */
  std::optional<RelayRegistrationRecord> PreferredRegistrationRecord();
  /** Where the identity's registration belongs when a result is stored: the preferred relay now (PersistRenewal). */
  RegistrationHome PreferredRegistrationHome() const;
  /** register/finish's extras for this account: its current card (Ports::card), when it has one to give. */
  RegistrationPublishOpts RegistrationCard();

  // --- Our other relays (multi-relay R2) -------------------------------------------
  /** Our other relays to their registrations, each with what it answered before this start. The owner's thread. */
  void WireOtherRelays();
  /** Our account on our other relays; none before Open and after Close. Any thread. */
  std::shared_ptr<RelayRegistrationsWorkflow> OtherRelayRegistrations() const;

  // --- AccountRegistrations: what our relays ask -------------------------------------
  /** The Account ID our relays know us by, once registered (empty: not registered). Any thread. */
  std::string RegisteredAccountId() override;
  bool RegisteredAt(const std::string& origin) override;
  /** The preferred relay: HealPreferredRegistration; another of ours: lost there, registered on again (its backoff). */
  void NotRegisteredAt(const std::string& origin) override;
  /** Registers on our other relays that are due, off the caller's thread (after the preferred one, on a timer). */
  void RegisterOnOtherRelaysSoon() override;
  Roe<void> Leave(const std::string& origin) override;
  void Rejoin(const std::string& origin) override;

private:
  bool Stopping() const { return ports_.stopping && ports_.stopping(); }
  bool Initialized() const { return ports_.initialized && ports_.initialized(); }
  bool MessagingReady() const { return ports_.messaging_ready && ports_.messaging_ready(); }
  IdentityStore* Identity() const { return ports_.identity ? ports_.identity() : nullptr; }

  RelayAccess& relays_;
  Ports ports_;
  /**
   * Our account on our other relays (multi-relay R2); with the identity it signs with. Read with
   * OtherRelayRegistrations (a queued run, a worker); Close closes it before the identity goes.
   */
  std::shared_ptr<RelayRegistrationsWorkflow> relay_registrations_;
  mutable std::mutex relay_registrations_mu_;
  /** The preferred relay's lost registration (MR007 self-heal): when it is made again. */
  std::mutex preferred_loss_mu_;
  RegistrationLossBackoff preferred_loss_;
  int64_t preferred_heal_due_ms_ = 0; // util::MonotonicNowMs, as preferred_loss_'s times (0: none)
};

} // namespace pbr

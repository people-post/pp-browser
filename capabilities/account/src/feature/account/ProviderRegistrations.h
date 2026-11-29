#pragma once

#include "domain/registration/RegistrationClient.h"
#include "lib/net/OurRelaysStore.h"
#include "lib/people/IdentityStore.h"
#include "common/Module.h"

#include <cstdint>
#include <functional>
#include <memory>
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
 * It holds the preferred relay's registration (the identity's: register, renew, the self-heal of one lost, MR007;
 * a preferred change renews it, MR006). Our account on our other relays is still delivery's RelayAccess's
 * (RelayRegistrationsWorkflow, multi-relay R2), as is the heal's backoff; it reads the relays' clients from it.
 *
 * What is not registration reaches it through Ports its owner sets (the conversations hub, which owns one for its
 * lifetime, as long as RelayAccess, and forwards to it): our card to carry (issuing it is the account's own), whether
 * the profile is open and messaging up, the identity, the addresses the directory may publish, the locker keeping the
 * binding, and the owner's shutdown.
 *
 * Threads as the hub's: the preferred relay's register and finish on the hub's thread (UI), their run on a worker; the
 * heal on a worker.
 */
class ProviderRegistrations : public Module {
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
   * when we believe it current, at once or after its backoff (RelayAccess::PreferredHealDue); push binds again.
   */
  void HealPreferredRegistration(int64_t now_ms);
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

  /** The Account ID our relays know us by, once registered (empty: not registered). Any thread. */
  std::string RegisteredAccountId();

private:
  bool Initialized() const { return ports_.initialized && ports_.initialized(); }
  bool MessagingReady() const { return ports_.messaging_ready && ports_.messaging_ready(); }
  IdentityStore* Identity() const { return ports_.identity ? ports_.identity() : nullptr; }

  RelayAccess& relays_;
  Ports ports_;
};

} // namespace pbr

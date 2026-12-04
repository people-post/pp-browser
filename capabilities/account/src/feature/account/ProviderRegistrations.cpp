#include "feature/account/ProviderRegistrations.h"

#include "feature/delivery/PushDeviceCoordinator.h"
#include "feature/delivery/RelayAccess.h"
#include "lib/delivery/BackendClientSet.h"
#include "core/net/certificate/RelayOrigins.h"
#include "core/people/RegistrationStatus.h"
#include "core/error/AppError.h"
#include "common/runtime/AppRuntime.h"
#include "common/Utilities.h"

#include <utility>

#include "common/PbrCompat.h"

namespace pbr {

ProviderRegistrations::ProviderRegistrations(RelayAccess& relays) : relays_(relays) {
  redirectLogger("ProviderRegistrations");
}

void ProviderRegistrations::Open(IdentityStore& identity) {
  Close(); // a reset: closed at Shutdown already
  auto registrations = std::make_shared<RelayRegistrationsWorkflow>(identity);
  registrations->SetCard([this]() { return RegistrationCard(); });
  registrations->SetOnResult([this](const std::string& origin, const RelayRegistrationRecord& record) {
    relays_.RecordRegistration(origin, record); // My relays' row keeps what the relay answered
  });
  // A relay that took our registration takes our push token too (any relay holding mail can wake the phone).
  // Not a node relay: it holds no push token (it serves no push; NR4 step 5).
  registrations->SetOnRegistered([this](const std::string& origin) {
    if (!IsNodeRelayKey(origin)) {
      (void)PushDeviceCoordinator::RegisterOn(relays_, origin);
    }
  });
  {
    std::lock_guard lock(relay_registrations_mu_);
    relay_registrations_ = std::move(registrations);
  }
}

void ProviderRegistrations::Close() {
  std::shared_ptr<RelayRegistrationsWorkflow> closing;
  {
    std::lock_guard lock(relay_registrations_mu_);
    closing = std::move(relay_registrations_);
  }
  if (closing) {
    closing->Close();
  }
}

Roe<RegistrationJob> ProviderRegistrations::BeginRegistration(const std::string& nickname) {
  IdentityStore* const store = Identity();
  if (!Initialized() || store == nullptr) {
    return AppError::Pin(Err::Pin::Required, "Messaging hub not initialized");
  }
  if (!MessagingReady()) {
    return AppError::Pin(Err::Pin::Required, "Unlock profile PIN to register");
  }

  auto identity = store->Get();
  if (!identity) {
    return identity.error();
  }

  if (!nickname.empty()) {
    LocalIdentity updated = *identity;
    updated.nickname = nickname;
    if (auto saved = store->Update(updated); !saved) {
      return saved.error();
    }
    identity = store->Get();
    if (!identity) {
      return identity.error();
    }
  }

  std::vector<std::string> listen_addrs = ports_.listen_addrs ? ports_.listen_addrs() : std::vector<std::string>{};
  return MakeRegistrationJob(relays_.Registration(), *store, *identity, std::move(listen_addrs), RegistrationCard());
}

Roe<RegistrationResult> ProviderRegistrations::RunRegistration(const RegistrationJob& job) {
  return RunRegistrationJob(job);
}

Roe<void> ProviderRegistrations::FinishRegistration(const RegistrationResult& result, const std::string& account_id) {
  IdentityStore* const store = Identity();
  if (!Initialized() || store == nullptr) {
    return AppError::Pin(Err::Pin::Required, "Messaging hub not initialized");
  }
  if (!MessagingReady()) {
    return AppError::Pin(Err::Pin::Required, "Unlock profile PIN to register");
  }
  if (auto applied = PersistRenewal(*store, result, account_id, PreferredRegistrationHome()); !applied) {
    return applied.error();
  }
  if (ports_.binding_stored) {
    ports_.binding_stored(); // the locker keeps the relay binding: a phrase restore needs it
  }
  RegisterOnOtherRelaysSoon(); // and our other relays follow the preferred one
  return {};
}

Roe<void> ProviderRegistrations::RegisterIdentity(const std::string& nickname) {
  auto job = BeginRegistration(nickname);
  if (!job) {
    return job.error();
  }
  auto result = RunRegistration(*job);
  if (!result) {
    return result.error();
  }
  return FinishRegistration(*result, job->account_id);
}

void ProviderRegistrations::HealPreferredRegistration(const int64_t now_ms, const int64_t mono_ms) {
  IdentityStore* const store = Identity();
  if (store == nullptr) {
    return; // no profile open: nothing of ours to make again
  }
  auto identity = store->Get();
  const std::shared_ptr<IRegistrationClient> registration = relays_.Registration();
  // Only a registration we believe current: registered there and not expired (an expired one renews as it does).
  const RegistrationStatus status =
      identity ? ClassifyRegistration(*identity, now_ms, registration->BaseUrl()) : RegistrationStatus::Unregistered;
  if (status != RegistrationStatus::Active && status != RegistrationStatus::ExpiringSoon) {
    return;
  }
  if (!PreferredHealDue(mono_ms)) {
    return; // lost again soon after the last heal: after its backoff
  }
  log().warning << "the preferred relay no longer holds our registration; registering again";
  // Whatever the auto-renew preference: the person registered there already (MR007 self-heal).
  auto renewed = FinishAndPersistRegistration(*registration, *store, identity->nickname, {}, RegistrationCard(),
                                              PreferredRegistrationHome());
  if (!renewed) {
    log().warning << "registering again on the preferred relay failed: " << renewed.error().message;
    return;
  }
  (void)PushDeviceCoordinator::Register(relays_); // push binds again; polling resumes on its own
}

bool ProviderRegistrations::PreferredHealDue(const int64_t mono_ms) {
  std::lock_guard lock(preferred_loss_mu_);
  if (preferred_heal_due_ms_ == 0) {
    preferred_heal_due_ms_ = preferred_loss_.Lost(mono_ms);
  }
  if (mono_ms < preferred_heal_due_ms_) {
    return false; // lost again soon after the last heal: after its backoff
  }
  preferred_heal_due_ms_ = 0;
  return true;
}

Roe<void> ProviderRegistrations::RenewAtPreferred() {
  IdentityStore* const store = Identity();
  if (store == nullptr) {
    return Error("no identity");
  }
  // The card now lists the new order, so it goes whatever the auto-renew preference (ShouldPublishAccountCard),
  // and the registration records the relay it was made at (#602's backend-switch path).
  auto renewed = MaybeAutoRenewRegistration(*relays_.Registration(), *store, true, RegistrationCard(),
                                            PreferredRegistrationHome());
  if (!renewed) {
    return renewed.error();
  }
  (void)PushDeviceCoordinator::Register(relays_); // the new preferred relay wakes the phone too
  return {};
}

std::optional<RelayRegistrationRecord> ProviderRegistrations::PreferredRegistrationRecord() {
  IdentityStore* const store = Identity();
  auto identity = store ? store->Get() : Roe<LocalIdentity>(Error("no identity"));
  if (!identity) {
    return std::nullopt;
  }
  RelayRegistrationRecord record{.expires_at = identity->registration_expires_at,
                                 .card_issued_at = identity->registered_card_issued_at};
  switch (ClassifyRegistration(*identity, util::NowUnixMs(), relays_.Registration()->BaseUrl())) {
    case RegistrationStatus::Active:
    case RegistrationStatus::ExpiringSoon:
      record.state = RelayRegistrationRecord::State::Registered;
      break;
    case RegistrationStatus::Expired:
      record.state = RelayRegistrationRecord::State::Expired;
      break;
    case RegistrationStatus::Unregistered:
    case RegistrationStatus::WrongBackend:
      // Never registered, or registered at the relay preferred before (a Make preferred whose renewal failed).
      record = RelayRegistrationRecord{.state = RelayRegistrationRecord::State::NotRegistered};
      break;
  }
  return record;
}

RegistrationHome ProviderRegistrations::PreferredRegistrationHome() const {
  return [this]() { return relays_.Registration()->BaseUrl(); };
}

RegistrationPublishOpts ProviderRegistrations::RegistrationCard() {
  return ports_.card ? ports_.card() : RegistrationPublishOpts{};
}

void ProviderRegistrations::WireOtherRelays() {
  std::vector<RelayRegistrationsWorkflow::Relay> others;
  OurRelaysStore* const store = relays_.Store();
  const OurRelaysList kept = store ? store->List() : OurRelaysList{};
  for (const BackendClientSet::OurRelay& relay : relays_.Clients().OurRelays()) {
    if (relay.registration) {
      RelayRegistrationRecord last;
      for (const OurRelayEntry& entry : kept.relays) {
        if (SameRelay(entry.origin, relay.origin)) {
          last = entry.registration; // what it answered before this start
        }
      }
      others.push_back({.origin = relay.origin, .client = relay.registration, .last = std::move(last)});
    }
  }
  // Our node relays (NR4 step 5), registered on over Amp, keyed by NodeRelayKey.
  for (RelayRegistrationsWorkflow::Relay& node : relays_.NodeRelays().Registrations()) {
    others.push_back(std::move(node));
  }
  if (const auto registrations = OtherRelayRegistrations()) {
    registrations->SetRelays(std::move(others));
  }
}

std::shared_ptr<RelayRegistrationsWorkflow> ProviderRegistrations::OtherRelayRegistrations() const {
  std::lock_guard lock(relay_registrations_mu_);
  return relay_registrations_;
}

std::string ProviderRegistrations::RegisteredAccountId() {
  IdentityStore* const store = Identity();
  auto identity = store ? store->Get() : Roe<LocalIdentity>(Error("no identity"));
  return identity && identity->registered ? identity->account_id : std::string();
}

bool ProviderRegistrations::RegisteredAt(const std::string& origin) {
  const auto registrations = OtherRelayRegistrations();
  return registrations && registrations->Registered(origin);
}

void ProviderRegistrations::NotRegisteredAt(const std::string& origin) {
  const std::vector<std::string> ours = relays_.OurRelayOrigins();
  if (!ours.empty() && SameRelay(origin, ours.front())) {
    HealPreferredRegistration(util::NowUnixMs(), util::MonotonicNowMs());
    return;
  }
  // Another relay of ours (a relay not ours, the org's origin alone, is not healed: nothing of ours is there).
  if (const auto registrations = OtherRelayRegistrations();
      registrations && registrations->Lost(origin, util::NowUnixMs())) {
    RegisterOnOtherRelaysSoon();
  }
}

void ProviderRegistrations::RegisterOnOtherRelaysSoon() {
  AppRuntime::PostWorkerNormal([this]() {
    // A copy: Shutdown may take the workflow meanwhile; once it is closed this run does nothing.
    const auto registrations = OtherRelayRegistrations();
    if (!registrations || !MessagingReady() || Stopping()) {
      return;
    }
    registrations->RunDue(util::NowUnixMs());
  });
}

Roe<void> ProviderRegistrations::Leave(const std::string& origin) {
  const auto registrations = OtherRelayRegistrations();
  if (!registrations) {
    return {};
  }
  return registrations->Revoke(origin); // with the account's push devices there
}

void ProviderRegistrations::Rejoin(const std::string& origin) {
  if (const auto registrations = OtherRelayRegistrations()) {
    registrations->Rejoin(origin);
  }
  RegisterOnOtherRelaysSoon();
}

} // namespace pbr

#include "feature/account/ProviderRegistrations.h"

#include "feature/delivery/PushDeviceCoordinator.h"
#include "feature/delivery/RelayAccess.h"
#include "lib/people/RegistrationStatus.h"
#include "foundation/error/AppError.h"
#include "common/Utilities.h"

#include <utility>

#include "common/PbrCompat.h"

namespace pbr {

ProviderRegistrations::ProviderRegistrations(RelayAccess& relays) : relays_(relays) {
  redirectLogger("ProviderRegistrations");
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
  relays_.RegisterOnOtherRelaysSoon(); // and our other relays follow the preferred one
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

void ProviderRegistrations::HealPreferredRegistration(const int64_t now_ms) {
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
  if (!relays_.PreferredHealDue(now_ms)) {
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

std::string ProviderRegistrations::RegisteredAccountId() {
  IdentityStore* const store = Identity();
  auto identity = store ? store->Get() : Roe<LocalIdentity>(Error("no identity"));
  return identity && identity->registered ? identity->account_id : std::string();
}

} // namespace pbr

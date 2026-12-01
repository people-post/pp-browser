#include "feature/product/BriefLlmTokenRenewal.h"

#include "common/Localized.h"
#include "common/Utilities.h"
#include "common/runtime/AppRuntime.h"
#include "feature/delivery/RelayAccess.h"
#include "foundation/error/AppError.h"
#include "lib/people/RegistrationStatus.h"

#include <chrono>
#include <utility>
#include "common/PbrCompat.h"

namespace pbr {

BriefLlmTokenRenewal::BriefLlmTokenRenewal(RelayAccess& relays) : relays_(relays) {
  redirectLogger("BriefLlmTokenRenewal");
}

BriefLlmTokenRenewal::~BriefLlmTokenRenewal() {
  Stop();
}

Roe<void> BriefLlmTokenRenewal::Renew() {
  if (!Initialized()) {
    return AppError::Pin(Err::Pin::Required, "Messaging hub not initialized");
  }
  if (!MessagingReady()) {
    return AppError::Pin(Err::Pin::Required, "Unlock profile PIN to renew the AI access credential");
  }
  IdentityStore* const store = Identity();
  if (store == nullptr) {
    return AppError::Pin(Err::Pin::Required, "Messaging hub not initialized");
  }
  auto identity = store->Get();
  if (!identity) {
    return identity.error();
  }
  if (identity->brief_llm_api_key.empty()) {
    return AppError::Auth(Err::Auth::NotRegistered, "No Brief LLM token yet")
        .WithUser(Localized("chat.hint.brief_register"));
  }
  const std::shared_ptr<IRegistrationClient> registry = Registry();
  if (!registry) {
    return AppError::Config(Err::Config::Invalid, "The org's relay is not one of ours: no Brief LLM token to renew");
  }
  auto renewed = RenewBriefLlmTokenWithIdentity(*registry, *store);
  if (!renewed) {
    return renewed.error();
  }
  std::function<void()> callback;
  {
    std::lock_guard lock(renewed_mu_);
    callback = on_renewed_;
  }
  if (callback) {
    callback();
  }
  return {};
}

void BriefLlmTokenRenewal::SetOnRenewed(std::function<void()> callback) {
  std::lock_guard lock(renewed_mu_);
  on_renewed_ = std::move(callback);
}

std::shared_ptr<IRegistrationClient> BriefLlmTokenRenewal::Registry() const {
  if (std::shared_ptr<IRegistrationClient> preferred = relays_.Registration(); preferred->TakesBriefLlmKey()) {
    return preferred;
  }
  for (const BackendClientSet::OurRelay& relay : relays_.Clients().OurRelays()) {
    if (relay.registration && relay.registration->TakesBriefLlmKey()) {
      return relay.registration;
    }
  }
  return nullptr;
}

void BriefLlmTokenRenewal::Start() {
  if (timer_id_ == 0) {
    // The Brief LLM token lasts 7 days: renewed before it expires (RC018 item 2), at once when its expiry is not known.
    timer_id_ = AppRuntime::ScheduleCoordinatorRepeating(std::chrono::milliseconds(kCheckIntervalMs),
                                                         [this]() { RenewSoon(); });
    RenewSoon();
  }
}

void BriefLlmTokenRenewal::Stop() {
  if (timer_id_ != 0) {
    AppRuntime::CancelCoordinatorTimer(timer_id_);
    timer_id_ = 0;
  }
}

void BriefLlmTokenRenewal::RenewSoon() {
  if (!MessagingReady() || Stopping()) {
    return;
  }
  const int64_t now_ms = util::NowUnixMs();       // wall: the stored token's expiry
  const int64_t mono_ms = util::MonotonicNowMs(); // monotonic: the retry backoff
  if (mono_ms < next_try_ms_.load(std::memory_order_relaxed)) {
    return;
  }
  IdentityStore* const store = Identity();
  if (store == nullptr) {
    return;
  }
  auto identity = store->Get();
  if (!identity || !BriefLlmTokenRenewDue(*identity, now_ms)) {
    return;
  }
  if (renewing_.exchange(true)) {
    return; // one renewal at a time
  }
  AppRuntime::PostWorkerNormal([this]() {
    if (MessagingReady() && !Stopping()) {
      if (auto renewed = Renew(); renewed) {
        log().info << "Brief LLM token renewed";
        next_try_ms_.store(0, std::memory_order_relaxed);
      } else {
        log().warning << "Brief LLM token not renewed: " << renewed.error().message;
        next_try_ms_.store(util::MonotonicNowMs() + kRetryMs, std::memory_order_relaxed);
      }
    }
    renewing_.store(false);
  });
}

} // namespace pbr

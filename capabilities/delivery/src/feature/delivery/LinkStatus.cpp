#include "feature/delivery/LinkStatus.h"

#include "common/runtime/AppRuntime.h"

#include <utility>

namespace pbr {

void LinkStatus::SetPorts(Ports ports) {
  std::lock_guard lock(mu_);
  ports_ = std::move(ports);
}

bool LinkStatus::RelayHealthBound() const {
  std::lock_guard lock(mu_);
  return static_cast<bool>(ports_.reset_relay_health);
}

void LinkStatus::SetOnChanged(std::function<void(State)> callback) {
  std::lock_guard lock(mu_);
  on_changed_ = std::move(callback);
}

LinkStatus::State LinkStatus::Current() const {
  std::lock_guard lock(mu_);
  return state_;
}

void LinkStatus::SetGraceScheduler(Scheduler scheduler) {
  std::lock_guard lock(mu_);
  grace_scheduler_ = std::move(scheduler);
}

void LinkStatus::ResetHealthLocked() {
  health_ = RelayHealth::Unknown;
  if (ports_.reset_relay_health) {
    // Its atomic still holds the old Ok: without this the next Ok poll is "no change", fires nothing, and the
    // line sticks on Connecting (iPhone, 2026-11-09).
    ports_.reset_relay_health();
  }
}

bool LinkStatus::OnNetwork(const bool linked) {
  const int online = linked ? 1 : 0;
  if (network_online_.exchange(online) == online) {
    return false;
  }
  std::unique_lock lock(mu_);
  net_ = linked ? 1 : 0;
  if (!linked) {
    // An outage makes the last relay result stale: when the network returns, Connecting shows until a new one.
    ResetHealthLocked();
  }
  ++grace_gen_; // cancels a pending timer either way
  grace_over_ = false;
  if (linked && state_ == State::Offline) {
    // Red says "no network", which is false now: replace it at once, no grace (the line has nothing to keep).
    grace_over_ = true;
  } else if (linked) {
    ArmGraceLocked();
  }
  Reevaluate(std::move(lock));
  return true;
}

void LinkStatus::OnRelayHealth(const RelayHealth health) {
  std::unique_lock lock(mu_);
  health_ = health;
  if (health != RelayHealth::Unknown) {
    ++grace_gen_; // a result is in: the Unknown timer is moot
    grace_over_ = false;
  }
  Reevaluate(std::move(lock));
}

void LinkStatus::NewSession() {
  std::unique_lock lock(mu_);
  ResetHealthLocked();
  ArmGraceLocked(); // messaging is up: the 5 s clock for the first poll result starts now
}

void LinkStatus::Stop() {
  {
    std::lock_guard lock(mu_);
    ++grace_gen_;
    grace_over_ = false;
  }
  grace_lifetime_.InvalidateAndWait(); // the Unknown timer of this run
}

void LinkStatus::ArmGraceLocked() {
  if (net_ != 1 || health_ != RelayHealth::Unknown) {
    return;
  }
  const uint64_t gen = ++grace_gen_;
  grace_over_ = false;
  auto fire = grace_lifetime_.Bind([this, gen]() { OnGraceElapsed(gen); });
  if (grace_scheduler_) {
    grace_scheduler_(kUnknownGrace, std::move(fire));
  } else {
    AppRuntime::ScheduleCoordinatorOneShot(kUnknownGrace, std::move(fire));
  }
}

void LinkStatus::OnGraceElapsed(const uint64_t gen) {
  std::unique_lock lock(mu_);
  if (gen != grace_gen_) {
    return;
  }
  grace_over_ = true;
  Reevaluate(std::move(lock));
}

void LinkStatus::Reevaluate(std::unique_lock<std::mutex> lock) {
  State next = state_;
  if (net_ == 0) {
    next = State::Offline;
  } else if (net_ == 1) {
    if (health_ == RelayHealth::Ok) {
      next = State::Online;
    } else if (health_ == RelayHealth::Failed || grace_over_) {
      next = State::Connecting;
    } // else: no result yet, inside the grace period — keep what the line shows
  }
  if (next == state_) {
    return;
  }
  state_ = next;
  const auto callback = on_changed_;
  lock.unlock();
  if (callback) {
    callback(next);
  }
}

} // namespace pbr

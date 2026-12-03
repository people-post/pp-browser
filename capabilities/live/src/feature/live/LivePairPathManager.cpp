#include "feature/live/LivePairPathManager.h"

#include <utility>
#include "common/PbrCompat.h"

namespace pbr {

LivePairPathManager::LivePairPathManager(LiveSessionId session, const ILivePolicy& policy)
    : session_(std::move(session)), policy_(&policy) {}

std::optional<std::chrono::milliseconds> LivePairPathManager::NextWait(const LiveRecovery& recovery,
                                                                       const int attempt) {
  if (attempt <= 0) {
    return recovery.first_wait;
  }
  if (attempt < recovery.quick_attempts) {
    return recovery.BackoffAfter(attempt);
  }
  if (recovery.steady_retry.count() > 0) {
    return recovery.steady_retry;
  }
  return std::nullopt;
}

PathKeepingInput LivePairPathManager::Keeping(const Facts& facts, const bool armed) const {
  PathKeepingInput in;
  in.offerer = facts.offerer;
  in.has_call = facts.has_session;
  in.on_relay = facts.on_relay;
  in.already_for_call = armed && facts.same_session;
  in.has_circuit_reach = facts.has_circuit_reach;
  return in;
}

// --- The upgrade ------------------------------------------------------------------------------------------------------

bool LivePairPathManager::MayArmUpgrade(const Facts& facts) const {
  PathKeepingInput in = Keeping(facts, upgrade_armed_);
  in.policy_upgrade_to_direct = in.has_call && PathPolicy().upgrade_to_direct;
  return ShouldArmDirectUpgrade(in);
}

void LivePairPathManager::StartUpgrade() {
  upgrade_armed_ = true;
  upgrade_attempt_ = 0;
  (void)ScheduleUpgrade();
}

bool LivePairPathManager::ScheduleUpgrade() {
  const std::optional<std::chrono::milliseconds> wait =
      NextWait(policy_->Recovery(session_, LiveLoss::PairDirect), upgrade_attempt_);
  if (!wait) {
    return false;
  }
  upgrade_timer_ = outbox_.After(upgrade_wait_for_test_.count() > 0 ? upgrade_wait_for_test_ : *wait,
                                 live_pair_path_event::UpgradeDue{});
  return true;
}

bool LivePairPathManager::OnUpgradeDue() {
  if (upgrade_timer_ == 0) {
    return false; // cancelled since
  }
  upgrade_timer_ = 0;
  return true;
}

// --- The relayed standby ----------------------------------------------------------------------------------------------

bool LivePairPathManager::MayArmStandby(const Facts& facts) const {
  PathKeepingInput in = Keeping(facts, standby_armed_);
  in.policy_relay_standby = in.has_call && PathPolicy().want_relay_standby;
  return ShouldArmRelayStandby(in);
}

void LivePairPathManager::StartStandby() {
  standby_armed_ = true;
  standby_attempt_ = 0;
  (void)ScheduleStandby();
}

bool LivePairPathManager::ScheduleStandby() {
  const std::optional<std::chrono::milliseconds> wait =
      NextWait(policy_->Recovery(session_, LiveLoss::PairStandby), standby_attempt_);
  if (!wait) {
    return false;
  }
  standby_timer_ = outbox_.After(standby_wait_for_test_.count() > 0 ? standby_wait_for_test_ : *wait,
                                 live_pair_path_event::StandbyDue{});
  return true;
}

bool LivePairPathManager::OnStandbyDue() {
  if (standby_timer_ == 0) {
    return false;
  }
  standby_timer_ = 0;
  return true;
}

// --- The re-anchor ----------------------------------------------------------------------------------------------------

void LivePairPathManager::ScheduleReanchor(const ReanchorWhen when) {
  std::chrono::milliseconds wait{0};
  if (when != ReanchorWhen::Now) {
    const LiveRecovery recovery = policy_->Recovery(session_, LiveLoss::PairPath);
    if (when == ReanchorWhen::AfterNetworkMove) {
      wait = network_settle_for_test_.count() > 0 ? network_settle_for_test_ : recovery.after_network_move;
    } else {
      wait = reanchor_retry_for_test_.count() > 0 ? reanchor_retry_for_test_ : recovery.steady_retry;
    }
  }
  reanchor_armed_ = true;
  reanchor_timer_ = outbox_.After(wait, live_pair_path_event::ReanchorDue{});
}

bool LivePairPathManager::OnReanchorDue() {
  if (reanchor_timer_ == 0 || !reanchor_armed_) {
    return false;
  }
  reanchor_timer_ = 0;
  return true;
}

} // namespace pbr

#pragma once

#include "feature/live/ILivePolicy.h"
#include "common/runtime/OwnerOutbox.h"
#include "lib/live/CallDirectPathLogic.h"

#include <chrono>
#include <optional>
#include <string>
#include <variant>
#include "common/PbrCompat.h"

namespace pbr {

/** What a pair path manager reports to itself (its timers, through its owner's outbox; the owner hands each back). */
namespace live_pair_path_event {
/** The next punch for a direct link came due (k3). */
struct UpgradeDue {};
/** The next ask for a relayed standby came due (K003). */
struct StandbyDue {};
/** The next re-anchor came due (k4, K014). */
struct ReanchorDue {};
} // namespace live_pair_path_event
using LivePairPathEvent =
    std::variant<live_pair_path_event::UpgradeDue, live_pair_path_event::StandbyDue, live_pair_path_event::ReanchorDue>;

/**
 * A session's path manager, pair side (live-sessions S4c, DESIGN § Components: `LivePathManager`): the mechanism that
 * keeps a pair leg on its best path, asking the product's `ILivePolicy` at each choice —
 *
 * - **the upgrade (k3):** a relayed pair punches for a direct link — whether is the pair's `PathPolicy`
 *   (`upgrade_to_direct`: never for a Mobile pair, K013), how often its `Recovery(LiveLoss::PairDirect)`;
 * - **the standby (K003):** a direct pair asks a relayed standby — whether is `PathPolicy` (`want_relay_standby`), how
 *   often `Recovery(LiveLoss::PairStandby)`;
 * - **the re-anchor (k4, K012, K014):** a pair that lost its last path reaches its peer again, at once, a while after
 *   a network change, and again after each miss — `Recovery(LiveLoss::PairPath)`;
 * - **the TX-only escalation (k3-4):** once per session.
 *
 * What each attempt does (the reach, the migration, the standby's add) and what the pair's facts are (the leg's path,
 * the offerer, the planner's phase) are its owner's: today calls' 1:1 path, which drives the manager and acts on what
 * it reports. The leg's own failover and quiet rebind are the leg coordinator's (domain/call_media), unchanged.
 * Passive (LS006): its timers are delayed events through its owner's outbox, which the owner hands back
 * (`OnUpgradeDue`, `OnStandbyDue`, `OnReanchorDue`). Owner only (`kMediaSessionsOwner`).
 */
class LivePairPathManager {
public:
  /** `policy` outlives the manager (the session's product; `SetPolicy` replaces it). */
  LivePairPathManager(LiveSessionId session, const ILivePolicy& policy);
  LivePairPathManager(const LivePairPathManager&) = delete;
  LivePairPathManager& operator=(const LivePairPathManager&) = delete;

  void SetPolicy(const ILivePolicy& policy) { policy_ = &policy; }
  /** Where its timers go (the owner hands each back). */
  void SetOutbox(OwnerOutbox<LivePairPathEvent> outbox) { outbox_ = std::move(outbox); }
  /** The pair's path policy for the session (`ILivePolicy::PathPolicy`). */
  LivePathPolicy PathPolicy() const { return policy_->PathPolicy(session_); }

  /**
   * The pair's facts an upgrade or standby is armed on (its owner's: the leg and the planner). `has_session`: the ask
   * names a session; `same_session`: this one (what is armed counts only for it).
   */
  struct Facts {
    bool offerer = false;
    bool has_session = false;
    bool same_session = false;
    bool on_relay = false;
    bool has_circuit_reach = false;
  };

  // --- The upgrade (k3) ---------------------------------------------------------------------------------------------
  /** The pair should start punching for a direct link now (k3; the policy's `upgrade_to_direct`, none running). */
  bool MayArmUpgrade(const Facts& facts) const;
  /** Start the punches: armed, no attempt yet, the first one after the policy's first wait. */
  void StartUpgrade();
  /** Schedule the next punch; false: the attempts ran out (the pair stays on the relay). */
  bool ScheduleUpgrade();
  /** The schedule's timer goes; it stays armed (an armed schedule's next step is its owner's). */
  void CancelUpgradeTimer() { outbox_.Cancel(upgrade_timer_); }
  void DisarmUpgrade() { upgrade_armed_ = false; }
  bool UpgradeArmed() const { return upgrade_armed_; }
  /** The punch's time came: true when its timer was current (the owner punches, or disarms). */
  bool OnUpgradeDue();
  /** A punch starts; its number. */
  int BeginUpgradeAttempt() { return ++upgrade_attempt_; }

  // --- The relayed standby (K003) ----------------------------------------------------------------------------------
  /** The pair should start asking for a relayed standby now (K003; the policy's `want_relay_standby`, none running). */
  bool MayArmStandby(const Facts& facts) const;
  /** Start the asks: armed, no attempt yet, the first one after the policy's first wait. */
  void StartStandby();
  /** Schedule the next ask; false: the attempts ran out (a lost path re-anchors). */
  bool ScheduleStandby();
  void CancelStandbyTimer() { outbox_.Cancel(standby_timer_); }
  void DisarmStandby() { standby_armed_ = false; }
  bool StandbyArmed() const { return standby_armed_; }
  bool OnStandbyDue();
  int BeginStandbyAttempt() { return ++standby_attempt_; }

  // --- The re-anchor (k4) ------------------------------------------------------------------------------------------
  enum class ReanchorWhen : uint8_t {
    /** The path was lost: reach the peer at once. */
    Now,
    /** The device's network changed: once the links settle (`LiveRecovery::after_network_move`). */
    AfterNetworkMove,
    /** A re-anchor missed: again at the steady pace (`LiveRecovery::steady_retry`). */
    AfterMiss,
  };
  /** Arm a re-anchor `when` (the owner cancels the earlier one, its timer and its reach in flight, first). */
  void ScheduleReanchor(ReanchorWhen when);
  void CancelReanchorTimer() { outbox_.Cancel(reanchor_timer_); }
  void DisarmReanchor() { reanchor_armed_ = false; }
  bool ReanchorArmed() const { return reanchor_armed_; }
  /** The re-anchor's time came: true when its timer is current and it is still armed. */
  bool OnReanchorDue();

  // --- The TX-only escalation (k3-4) --------------------------------------------------------------------------------
  /** Escalated once already this session (a pair escalates once). */
  bool TxOnlyEscalated() const { return tx_only_escalated_; }
  void NoteTxOnlyEscalated() { tx_only_escalated_ = true; }
  void ResetTxOnly() { tx_only_escalated_ = false; }

  // --- Tests: every wait of a schedule this long (0: the policy's) ------------------------------------------------
  void SetUpgradeWaitForTest(std::chrono::milliseconds wait) { upgrade_wait_for_test_ = wait; }
  void SetStandbyWaitForTest(std::chrono::milliseconds wait) { standby_wait_for_test_ = wait; }
  void SetReanchorRetryForTest(std::chrono::milliseconds wait) { reanchor_retry_for_test_ = wait; }
  void SetNetworkSettleForTest(std::chrono::milliseconds wait) { network_settle_for_test_ = wait; }

  /**
   * The wait before attempt `attempt` (from 0) of a schedule that gives up: the first wait, then the backoff each
   * miss earned, then the steady pace; none once the quick attempts are spent and it has no steady pace.
   */
  static std::optional<std::chrono::milliseconds> NextWait(const LiveRecovery& recovery, int attempt);

private:
  PathKeepingInput Keeping(const Facts& facts, bool armed) const;

  const LiveSessionId session_;
  const ILivePolicy* policy_;
  OwnerOutbox<LivePairPathEvent> outbox_;

  bool upgrade_armed_ = false;
  int upgrade_attempt_ = 0;
  pp::OwnerExecutor::TimerId upgrade_timer_ = 0;
  std::chrono::milliseconds upgrade_wait_for_test_{0};

  bool standby_armed_ = false;
  int standby_attempt_ = 0;
  pp::OwnerExecutor::TimerId standby_timer_ = 0;
  std::chrono::milliseconds standby_wait_for_test_{0};

  bool reanchor_armed_ = false;
  pp::OwnerExecutor::TimerId reanchor_timer_ = 0;
  std::chrono::milliseconds reanchor_retry_for_test_{0};
  std::chrono::milliseconds network_settle_for_test_{0};

  bool tx_only_escalated_ = false;
};

} // namespace pbr

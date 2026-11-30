#pragma once

#include "feature/delivery/DeliveryHost.h"
#include "common/Lifetime.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * The status line's state (#175), on the records plane below the products (capability-repos CR029 move 2b, with
 * PeerAccess its third cut out of messaging's hub): the OS network and our preferred relay's last poll
 * (DeliveryHost's health), combined.
 *   Offline    the OS network is down (or only a tunnel is up);
 *   Online     the OS network is up and the last relay poll was Ok;
 *   Connecting the OS network is up and the last poll Failed, or no poll result for kUnknownGrace after the network
 *              came up / a messaging session started.
 * Unknown is only the state before the first network report; inside the grace period the last state stays.
 *
 * It lasts as long as its owner (the conversations hub, which tells it the network and the relay's polls), across
 * messaging sessions: a network report holds until the next one. The relay health's source is the owner's (each
 * session's DeliveryHost): it reaches it through Ports.
 *
 * Threads: any (the OS monitor, the poll worker, the coordinator timer), under one lock; the callback runs after it is
 * dropped, on the thread that changed the state.
 */
class LinkStatus {
public:
  enum class State { Unknown, Offline, Connecting, Online };
  using RelayHealth = DeliveryHost::BriefRelayHealthState;
  using Scheduler = std::function<void(std::chrono::milliseconds, std::function<void()>)>;
  static constexpr std::chrono::milliseconds kUnknownGrace{5000};

  /**
   * What the owner answers for it (SetPorts: before anything is reported, again when its source changes); a port not set
   * does nothing. SetPorts takes the lock a report holds while it calls a port: once it returns, the old ports never run.
   */
  struct Ports {
    /**
     * The relay health's source forgets its last result too (DeliveryHost::ResetBriefRelayHealth: no callback), so the
     * next result, Ok included, counts as a change. Called under this object's lock.
     */
    std::function<void()> reset_relay_health;
  };

  LinkStatus() = default;
  LinkStatus(const LinkStatus&) = delete;
  LinkStatus& operator=(const LinkStatus&) = delete;

  void SetPorts(Ports ports);
  /** Whether a relay health source is bound now (Ports::reset_relay_health set: the owner's messaging is up). Any thread. */
  bool RelayHealthBound() const;
  /** Fires on a change only (any thread); nullptr clears it. Set before the network is watched. */
  void SetOnChanged(std::function<void(State)> callback);
  State Current() const;
  /** How the "no poll result yet" timer is scheduled (default: the AppRuntime coordinator's one-shot). A test's seam. */
  void SetGraceScheduler(Scheduler scheduler);
  /** -1 = no report yet, 0 = offline, 1 = online. Any thread. */
  int NetworkOnline() const { return network_online_.load(); }

  /** The OS network is linked or not (a tunnel alone is not). True when that changed from the last report. */
  bool OnNetwork(bool linked);
  /** Our preferred relay's poll result changed (the poll worker). */
  void OnRelayHealth(RelayHealth health);
  /** A messaging session starts: no poll result yet, and the grace for the first one starts now. */
  void NewSession();
  /** The owner shuts down: the grace timer of this run never fires (a run in progress is waited for). */
  void Stop();

private:
  /** Our copy of the relay health and the source's go back to Unknown together (no callback). mu_ held. */
  void ResetHealthLocked();
  /** (Re)start the Unknown→Connecting timer when the network is up and no poll result is known. mu_ held. */
  void ArmGraceLocked();
  void OnGraceElapsed(uint64_t gen);
  /** Recompute the state; fires the callback after dropping mu_ when it changed. Takes mu_. */
  void Reevaluate(std::unique_lock<std::mutex> lock);

  /** All under mu_. */
  mutable std::mutex mu_;
  Ports ports_;
  std::function<void(State)> on_changed_;
  Scheduler grace_scheduler_;
  State state_ = State::Unknown;
  int net_ = -1; // -1 no report yet, 0 offline, 1 linked
  RelayHealth health_ = RelayHealth::Unknown;
  bool grace_over_ = false;
  uint64_t grace_gen_ = 0; // a timer carries the generation it was armed with; a stale one does nothing
  pp::Lifetime grace_lifetime_;
  /** The last network report (NetworkOnline), outside mu_. */
  std::atomic<int> network_online_{-1};
};

} // namespace pbr

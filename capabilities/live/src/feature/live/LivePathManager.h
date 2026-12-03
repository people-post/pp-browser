#pragma once

#include "feature/live/ILivePolicy.h"
#include "feature/live/ILiveSignals.h"
#include "amp/L1/Clock.h"
#include "common/runtime/OwnerOutbox.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <variant>
#include "common/PbrCompat.h"

namespace pbr {

/** What a session's path manager reports to itself (its timers, through its owner's outbox; the owner hands each back). */
namespace live_path_event {
/** The attach wait's deadline, armed as `armed` (a clear or a re-arm since makes it stale). */
struct AttachWaitDue {
  uint64_t armed = 0;
};
/** The seat's recovery: the next attempt came due (`steady`: the steady pace past the quick attempts). */
struct RetryDue {
  bool steady = false;
};
/** The seat's announce, once more (`kLiveSeatAnnounceRepeat` after it went out): `notice` as it was sent. */
struct AnnounceDue {
  LiveSeatNotice notice;
};
} // namespace live_path_event
using LivePathEvent =
    std::variant<live_path_event::AttachWaitDue, live_path_event::RetryDue, live_path_event::AnnounceDue>;

/** A seat's announce goes out again this long after it went (calls: `call_sfu_attach`'s 2 s repeat, pinned by traces). */
inline constexpr std::chrono::milliseconds kLiveSeatAnnounceRepeat{2'000};

/** What a failed recovery attempt leads to. */
enum class LiveRetryAfterFailure {
  /** A quick attempt failed: the backoff it earned runs, then `RetryDue{steady = false}`. */
  Backoff,
  /** The quick attempts are spent: the owner goes on at the steady pace (`ScheduleSteadyRetry`) from now. */
  SteadyPace,
};

/**
 * A session's path manager, relay-seat side (live-sessions S4b, DESIGN § Components: `LivePathManager`): the mechanism
 * of moving a session onto a relay and keeping it there, asking the product's `ILivePolicy` at each choice —
 *
 * - **the migrate flight:** one move onto (or between) relays at a time; a generation fences every continuation of an
 *   older one (an attach answering late, a pick's next step), and the relays being attached and attached;
 * - **relay move:** a move asked while a flight runs waits for it (`PendingMove`); leaving a relay for another is
 *   asked of the policy (`MayMigrate`);
 * - **the attach wait:** how long a session waits to be told its relay (`ILivePolicy::AttachWait`), its deadline on
 *   the owner's clock, its timer;
 * - **the seat's recovery loop:** the attempts after a lost seat, the backoff each failure earns, then the steady
 *   pace (`ILivePolicy::Recovery`), started over on success and on a network move.
 *
 * - **the seat's announce:** telling every other participant the seat the session publishes on (a `LiveSeatNotice`
 *   through the product's `ILiveSignals`), and once more `kLiveSeatAnnounceRepeat` later while the seat is still the
 *   one announced — someone the first fan-out missed (a roster still filling) hears it then (live-sessions S5).
 *
 * Which relay, who picks it, when to attach, when to announce, what else to tell the others and when to give up a wait
 * are the owner's (today calls' group path: V050, V054, V029): it drives the manager and acts on what it reports.
 * Passive (LS006): its timers are delayed events through its owner's outbox, which the owner hands back
 * (`OnAttachWaitDue`, `OnRetryDue`, `OnAnnounceDue`). Owner only (`kMediaSessionsOwner`), except `Generation` /
 * `IsGenerationCurrent`, which any thread may read (an attach's still-wanted check runs on the relay's I/O).
 */
class LivePathManager {
public:
  /** `policy`, `signals` and `clock` outlive the manager (the session's product's, and its owner's). */
  LivePathManager(LiveSessionId session, const ILivePolicy& policy, ILiveSignals& signals, const pp::adp::Clock& clock);
  LivePathManager(const LivePathManager&) = delete;
  LivePathManager& operator=(const LivePathManager&) = delete;

  /** Where its timers go (the owner hands each back). */
  void SetOutbox(OwnerOutbox<LivePathEvent> outbox) { outbox_ = std::move(outbox); }

  // --- The migrate flight -------------------------------------------------------------------------------------------
  /** The flight generation now (any thread). */
  uint64_t Generation() const { return generation_.load(std::memory_order_acquire); }
  /** A continuation begun at `gen` is still wanted (0: unfenced; any thread). */
  bool IsGenerationCurrent(uint64_t gen) const { return gen == 0 || gen == Generation(); }
  /** Every continuation begun before now is stale (a stop, a decision to stay on the pair). */
  void CancelFlights() { generation_.fetch_add(1, std::memory_order_acq_rel); }
  /** A new flight: earlier ones are fenced off and this one owns the flight; its generation. */
  uint64_t ClaimFlight();
  /** Own the flight at the current generation, fencing nothing (a move queued behind the last one). */
  void ClaimFlightAt(uint64_t gen);
  void ReleaseFlight() { in_flight_ = false; }
  bool InFlight() const { return in_flight_; }
  /** The flight was claimed at `gen` (and none since). */
  bool OwnsFlight(uint64_t gen) const { return flight_gen_ == gen; }
  uint64_t FlightGeneration() const { return flight_gen_; }

  /** The relay an attach is dialing (empty: none). */
  const std::string& AttachingRelay() const { return attaching_relay_; }
  void SetAttachingRelay(std::string relay) { attaching_relay_ = std::move(relay); }
  /** The relay the session's seat is on (empty: none). */
  const std::string& AttachedRelay() const { return attached_relay_; }
  void SetAttachedRelay(std::string relay) { attached_relay_ = std::move(relay); }
  /** The session leaves its relay (the seat goes): neither attached nor attaching. */
  void LeaveRelay();

  // --- Relay move ---------------------------------------------------------------------------------------------------
  /** The policy's word on a move (`ILivePolicy::MayMigrate`). */
  bool MayMigrate(LiveMigration move) const { return policy_.MayMigrate(session_, move); }
  /** A move to `relay` asked while a flight runs: it waits for the flight. */
  const std::string& PendingMove() const { return pending_move_; }
  void SetPendingMove(std::string relay) { pending_move_ = std::move(relay); }
  /** The waiting move, now taken (empty: none). */
  std::string TakePendingMove();
  void ClearPendingMove() { pending_move_.clear(); }

  // --- The attach wait ----------------------------------------------------------------------------------------------
  /** Wait to be told the relay: the deadline is now plus the policy's wait (`ILivePolicy::AttachWait`); re-arms. */
  void BeginAttachWait();
  void ClearAttachWait();
  /** The deadline's timer goes; the wait itself stays (a stop: no expiry may run after it). */
  void CancelAttachWaitTimer();
  bool AttachWaiting() const { return attach_waiting_; }
  int64_t AttachWaitDeadlineMs() const { return attach_deadline_ms_; }
  /** The deadline came: true when it is the current arm's (the owner then decides: give up, or keep waiting). */
  bool OnAttachWaitDue(const live_path_event::AttachWaitDue& due);

  // --- The seat's recovery ------------------------------------------------------------------------------------------
  /** The quick attempts are spent (the steady pace from here). */
  bool QuickAttemptsSpent() const;
  /** An attempt starts; its number (from 1 since the last success or network move). */
  int BeginAttempt();
  /** The attempt in flight ended (whatever its outcome, or stale). */
  void AttemptEnded() { attempt_in_flight_ = false; }
  /** The seat is back: the attempts start over. */
  void AttemptSucceeded() { attempts_ = 0; }
  /**
   * Attempt `attempt` failed: a quick one's backoff runs (`RetryDue{false}` after it); past the quick attempts there
   * is none — the steady pace takes over from the failure.
   */
  LiveRetryAfterFailure AttemptFailed(int attempt);
  /** A steady-pace attempt is scheduled. */
  bool SteadyRetryPending() const { return steady_pending_; }
  std::chrono::milliseconds SteadyRetry() const;
  /** Schedule the next attempt at the steady pace (`RetryDue{true}`). */
  void ScheduleSteadyRetry();
  /** A retry came due; its `steady` (a steady one is no longer pending). */
  bool OnRetryDue(const live_path_event::RetryDue& due);
  /**
   * The device's network moved: the attempts spent say nothing about the network now — they start over. True when
   * the loop had stopped at the end of its quick attempts with none in flight (the owner tries again at once).
   */
  bool OnNetworkMoved();
  /** A fresh seat: no attempts counted. */
  void ResetAttempts() { attempts_ = 0; }
  /** The session's media stopped: no attempts, none in flight. */
  void ResetRecovery();
  int Attempts() const { return attempts_; }
  bool AttemptInFlight() const { return attempt_in_flight_; }

  // --- The seat's announce ------------------------------------------------------------------------------------------
  /** Tell every other participant the seat `notice` names, now and again after `kLiveSeatAnnounceRepeat`. */
  void Announce(const LiveSeatNotice& notice);
  /**
   * The repeat came due: it goes out again when the seat is still the one announced — `seated` (the owner's word: the
   * seat carries the session's media now) on the notice's relay, publishing the notice's stream (`local_stream`).
   */
  void OnAnnounceDue(const live_path_event::AnnounceDue& due, bool seated, uint32_t local_stream);

private:
  LiveRecovery SeatRecovery() const { return policy_.Recovery(session_, LiveLoss::RelaySeat); }
  void ArmAttachWaitTimer();

  const LiveSessionId session_;
  const ILivePolicy& policy_;
  ILiveSignals& signals_;
  const pp::adp::Clock& clock_;
  OwnerOutbox<LivePathEvent> outbox_;

  // The migrate flight.
  std::atomic<uint64_t> generation_{0};
  bool in_flight_ = false;
  uint64_t flight_gen_ = 0;
  std::string attaching_relay_;
  std::string attached_relay_;
  std::string pending_move_;

  // The attach wait.
  bool attach_waiting_ = false;
  int64_t attach_deadline_ms_ = 0;
  pp::OwnerExecutor::TimerId attach_timer_ = 0;
  /** Bumped at each arm and cancel: a deadline for an earlier arm is stale. */
  uint64_t attach_armed_ = 0;

  // The seat's recovery.
  int attempts_ = 0;
  bool attempt_in_flight_ = false;
  bool steady_pending_ = false;
};

} // namespace pbr

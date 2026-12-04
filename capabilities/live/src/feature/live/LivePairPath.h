#pragma once

#include "amp/L1/Clock.h"
#include "domain/transport/ILiveTransport.h"
#include "feature/live/LiveConnectDiag.h"
#include "feature/live/LiveEngineHandle.h"
#include "feature/live/LiveEvents.h"
#include "feature/live/ILivePolicy.h"
#include "feature/live/LivePairEvents.h"
#include "lib/live/LiveIds.h"
#include "lib/live/LivePairPathLogic.h"
#include "mesh/reach/PeerReachCoordinator.h"
#include "common/runtime/OwnerOutbox.h"

#include "common/Module.h"

#include <atomic>
#include <cstdint>
#include <chrono>
#include <vector>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

/** What a pair path reports to itself (its timers, through its owner's outbox; the owner hands each back). */
namespace live_pair_path_event {
/** The next punch for a direct link came due (k3). */
struct UpgradeDue {};
/** The next ask for a relayed standby came due (K003). */
struct StandbyDue {};
/** The next re-anchor came due (k4, K014). */
struct ReanchorDue {};
/** A key wait's next look is due: round `round` of wait `wait` (a newer wait, or none, makes it stale). */
struct KeyPollDue {
  uint64_t wait = 0;
  int round = 0;
};
} // namespace live_pair_path_event

using LivePairPathEvent = std::variant<live_pair_path_event::UpgradeDue, live_pair_path_event::StandbyDue,
                                       live_pair_path_event::ReanchorDue, live_pair_path_event::KeyPollDue>;

/** One connect sequence: the link to reach and the pair bundle to open on it. */
struct LivePairConnectRequest {
  /** Bundle params (session id / epoch / key / seal context / glare role) — passed to the transport as-is. */
  LivePairConnectParams params;
  LivePairCallbacks callbacks;
  /** Link for the first attempt; later attempts drop exclude_direct and set fresh_link as needed. */
  mesh::PeerReachRequest reach;
};

struct LivePairConnectHooks {
  /**
   * This device offers and is about to open the bundle (each attempt, once its link is ready): the other end may lack
   * the session's key (`live_event::KeyNeeded`, its `who` the peer's key); the product sends it again.
   */
  std::function<void(const live_event::KeyNeeded&)> key_needed;
  /** Link settled for an attempt. */
  std::function<void(mesh::PeerLinkKind kind)> on_link_ready;
  /**
   * Sequence ended on its own: ok = bundle MediaReady, error = the last attempt's code (attempts
   * exhausted), or the peer reach's wrapped (`WrapReachFailure`). Runs as its own event; skipped
   * when Abort / Start ran after the sequence ended. Never runs for Abort.
   */
  std::function<void(LiveTransportRoe result)> on_finished;
};

/**
 * A session's pair path (live-sessions LS003 3, DESIGN § Components: Path): its way to one participant over a pair
 * link (direct, punched or circuit-relayed), owning its link's connect sequence, its streams' receive side and its
 * recovery (the pair leg, the pair path manager and the key wait, folded in S5b), asking the product's `ILivePolicy`
 * at each choice —
 *
 * - **the connect sequence:** per attempt, reach a link (PeerReachCoordinator) then open the bundle on it
 *   (ILiveTransport::ConnectAsync), with a per-attempt watchdog (B42) and up to kConnectAttempts retries; a failed
 *   attempt that ran on a reused or dead link asks the next reach for a fresh link (B39); the Diag channel's connect
 *   lines (LiveConnectDiag). Its timers, reach and bundle results come back through its connect outbox as
 *   `ConnectEvent`s, handled by `Handle`;
 * - **the receive side** on the transport's I/O (`Receive`, through a `ReceiveGate` the owner sets);
 * - **the key wait:** before it starts, the answerer waits for the session's key (V015: it comes from the offerer; the
 *   product mints and sends keys): one wait at a time for one participant, a look every `key_round` for at most
 *   `key_rounds` looks, then the wait gives up. What a look reads (the product's key store) and what each outcome means
 *   (start, ask the inbox again, fail the session) are the owner's;
 * - **the upgrade (k3):** a relayed pair punches for a direct link — whether is the pair's `PathPolicy`
 *   (`upgrade_to_direct`: never for a Mobile pair, K013), how often its `Recovery(LiveLoss::PairDirect)`;
 * - **the standby (K003):** a direct pair asks a relayed standby — whether is `PathPolicy` (`want_relay_standby`), how
 *   often `Recovery(LiveLoss::PairStandby)`;
 * - **the re-anchor (k4, K012, K014):** a pair that lost its last path reaches its peer again, at once, a while after
 *   a network change, and again after each miss — `Recovery(LiveLoss::PairPath)`;
 * - **the TX-only escalation (k3-4):** once per session.
 *
 * Knows the bundle protocol, not the product: what each attempt does (the reach, the migration, the standby's add)
 * and the pair's facts (the offerer, the planner's phase) are its owner's — today calls' 1:1 path, which drives it and
 * acts on what it reports. The bundle itself runs on the mesh's io lane under the link coordinator's lock
 * (domain/transport), and the link's own failover and quiet rebind are the coordinator's, unchanged. Outbound only:
 * inbound hellos are the device's doorway's (LiveDoorway, V056).
 *
 * Threading: passive, on the owner (`kMediaSessionsOwner`, THREADING.md § Owner runners, LS006): its timers are
 * delayed events through its owner's outboxes, which the owner hands back (`Handle`, `OnUpgradeDue`, `OnStandbyDue`,
 * `OnReanchorDue`, `OnKeyPollDue`). `InFlight()` is safe from any thread.
 */
class LivePairPath : public Module {
public:
  /**
   * `policy` outlives the path (the session's product; `SetPolicy` replaces it); the transport and the reach outlive it
   * too. The key wait makes `key_rounds` looks, one every `key_round`.
   */
  LivePairPath(LiveSessionId session, const ILivePolicy& policy, ILiveTransport& transport,
               mesh::PeerReachCoordinator& reach, int key_rounds, std::chrono::milliseconds key_round);

  /** A peer reach that found no link, as this layer's code (CODED_FAILURE.md: wrap the child). */
  static LiveTransportFailure WrapReachFailure(const mesh::PeerReachCoordinator::Failure& child);
  ~LivePairPath() override;

  LivePairPath(const LivePairPath&) = delete;
  LivePairPath& operator=(const LivePairPath&) = delete;

  /** Aborts any sequence in flight, then starts a new one. After Shutdown: fails the callbacks. */
  void Start(LivePairConnectRequest request, LivePairConnectHooks hooks);
  /**
   * Invalidates the sequence, cancels timers and the pending reach, clears InFlight. Completes
   * nothing (the caller initiated it — THREADING.md Cancel / Abort contract).
   */
  void Abort();
  /** Abort and refuse later Starts. */
  void Shutdown();

  /** Where its connect sequence's events go (the bridge wraps them). */
  void SetConnectOutbox(OwnerOutbox<ConnectEvent> outbox);
  /** Where its timers go (the owner hands each back). */
  void SetOutbox(OwnerOutbox<LivePairPathEvent> outbox) { outbox_ = std::move(outbox); }
  /** One of its own events, back on the owner. */
  void Handle(ConnectEvent& event);

  bool InFlight() const { return inflight_.load(std::memory_order_acquire); }

  /** Per-attempt ConnectAsync timeout (<= 0 = production default). */
  void SetAttemptTimeoutMsForTest(int timeout_ms);

  /**
   * What the connect lines of the Diag channel read of this device and the mesh (owner; empty =
   * lines without it). Cleared when the mesh ports are detached.
   */
  void SetDiagProbe(LiveConnectEnvProbe probe);

  // --- The receive side (the transport's I/O) --------------------------------------------------
  /**
   * What the pair's frames on the transport's I/O read of the owner: atomics the owner sets, never owner state
   * (DESIGN § Threads rules 1–2). Shared by the bundle's media callback and the owner.
   */
  struct ReceiveGate {
    /** Cleared when the owner's path goes: frames still in flight on I/O drop. */
    std::atomic<bool> open{true};
    /** The peer's stream for the engine; 0 = not bound yet (the peer's identity is not known yet). */
    std::atomic<uint32_t> remote_stream{0};
    /** `wait_clock` ms before which I/O does not ask for another bind (one in flight / just failed). */
    std::atomic<int64_t> rebind_not_before_ms{0};
    /** The session's media rides its relay seat now (its relay path writes it); null: none. Set before traffic. */
    std::shared_ptr<const std::atomic<bool>> relay_carries_media;
  };
  /**
   * Transport I/O: hand one of the pair's frames to the session's engine (thread-safe), as `fixed_stream` when the
   * bundle knows its peer (outbound) or the gate's bound stream; dropped while the gate is shut, the engine runs
   * another session, or the relay seat carries the media. An unbound stream asks the owner to bind it
   * (`unbound`, at most every 250 ms).
   */
  static void Receive(ReceiveGate& gate, LiveEngineHandle& engine, const OwnerOutbox<LivePairStreamUnbound>& unbound,
                      const pp::adp::Clock& wait_clock, const std::string& session_id, uint32_t fixed_stream,
                      uint8_t channel, const LiveFrameInfo& info, const std::vector<uint8_t>& payload);

  // --- The key wait --------------------------------------------------------------------------------------------------
  /** What a look came to. */
  enum class KeyLook {
    /** Not the current wait's (the key came, the session stopped, a newer wait began): nothing to do. */
    Stale,
    /** The key is there: the owner starts (and ends the wait). */
    Ready,
    /** Not yet: the next look is armed (the owner may ask its carrier again). */
    Again,
    /** The looks are spent: the owner gives up (and ends the wait). */
    GaveUp,
  };

  /** The looks a wait makes (tests: 0 looks once, at once, and gives up). */
  void SetKeyWaitRounds(int rounds) { key_rounds_ = rounds < 0 ? 0 : rounds; }

  /**
   * Wait for the key for `who`: the first look is due after a round, or at once (as the next event) when the wait
   * makes no rounds. True: a round runs first (the owner may ask its carrier for the key meanwhile).
   */
  bool BeginKeyWait(LiveParticipantId who);
  /** The look `due` came: `key_present` is asked only when a look may still find it. */
  KeyLook OnKeyPollDue(const live_pair_path_event::KeyPollDue& due, const std::function<bool()>& key_present);
  /** The wait is over (the key came, it gave up, the session stopped): later looks are stale. */
  void EndKeyWait();
  bool KeyWaiting() const { return key_waiting_; }
  /** Whom the wait is for (empty: no one named). */
  const LiveParticipantId& KeyWaitFor() const { return key_who_; }

  void SetPolicy(const ILivePolicy& policy) { policy_ = &policy; }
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
  bool Current(uint64_t seq) const;
  bool MediaReady() const;
  void BeginAttempt(uint64_t seq, int attempt);
  void OnLinkReady(uint64_t seq, int attempt, mesh::PeerReachCoordinator::ReachRoe reached);
  void OpenBundle(uint64_t seq, int attempt);
  void ArmWatchdog(uint64_t seq, int attempt);
  void OnWatchdog(uint64_t seq, int attempt);
  void OnAttemptFinished(uint64_t seq, int attempt, LiveTransportRoe connected);
  void Finish(uint64_t seq, LiveTransportRoe result);
  void CancelTimers();
  const char* Role() const;
  ILiveTransport& transport_;
  mesh::PeerReachCoordinator& reach_;
  std::atomic<uint64_t> seq_{0};
  std::atomic<bool> inflight_{false};
  std::atomic<bool> shut_down_{false};
  OwnerOutbox<ConnectEvent> connect_outbox_;

  // Calls owner.
  LivePairConnectRequest request_;
  LivePairConnectHooks hooks_;
  mesh::PeerReachId reach_id_ = 0;
  int attempt_current_ = 0;
  bool attempt_reused_link_ = false;
  bool fresh_link_next_ = false;
  OwnerExecutor::TimerId retry_timer_id_ = 0;
  OwnerExecutor::TimerId watchdog_timer_id_ = 0;
  int attempt_timeout_ms_;

  // Diag lines of the sequence (owner). Reset by Start.
  LiveConnectEnvProbe diag_probe_;
  std::chrono::steady_clock::time_point diag_started_;
  int diag_attempts_ = 0;
  mesh::PeerLinkKind diag_kind_ = mesh::PeerLinkKind::Unknown;
  int diag_family_ = 0;
  bool diag_reach_failed_ = false;
  mesh::PeerReachCoordinator::Err diag_reach_err_ = mesh::PeerReachCoordinator::Err::Ok;
  ShareWord diag_why_ = "none";
  LiveConnectEnv DiagEnv() const;
  int64_t DiagMs() const;
  // The recovery.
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
  // The key wait.
  int key_rounds_;
  const std::chrono::milliseconds key_round_;
  bool key_waiting_ = false;
  LiveParticipantId key_who_;
  uint64_t key_wait_ = 0;
};

} // namespace pbr

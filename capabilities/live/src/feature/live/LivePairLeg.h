#pragma once

#include "amp/L1/Clock.h"
#include "domain/call_media/ICallMediaTransport.h"
#include "feature/live/CallConnectDiag.h"
#include "feature/live/LiveEngineHandle.h"
#include "feature/live/LiveEvents.h"
#include "feature/live/LivePairEvents.h"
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
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

/** One connect sequence: the link to reach and the pair bundle to open on it. */
struct LivePairConnectRequest {
  /** Bundle params (call_id / epoch / key / glare role) — passed to the transport as-is. */
  CallMediaDirectConnectParams params;
  CallMediaDirectCallbacks callbacks;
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
  std::function<void(CallMediaRoe result)> on_finished;
};

/**
 * A session's pair leg (live-sessions S3, DESIGN § Components; calls' CallMediaConnectCoordinator made neutral): one
 * Amp bundle to one participant. Its connect sequence: per attempt, reach a link (PeerReachCoordinator) then open the
 * bundle on it (ICallMediaTransport::ConnectAsync), with a per-attempt watchdog (B42) and up to kConnectAttempts
 * retries; a failed attempt that ran on a reused or dead link asks the next reach for a fresh link (B39); the Diag
 * channel's connect lines (CallConnectDiag). And its receive side on the transport's I/O (`Receive`, through a
 * `ReceiveGate` the owner sets). Knows the bundle protocol, not the product (no seat, planner or relay seat); the
 * bundle itself runs on the mesh's io lane under the leg coordinator's lock (domain/call_media), as before.
 *
 * Outbound only: inbound hellos are the device's doorway's (CallMediaDoorway, V056; LiveDevice's in S3's last item).
 * Which path the pair rides, standby, upgrade and re-anchor stay the product's path (S4: the path manager).
 *
 * Threading: passive, on the owner (`kMediaSessionsOwner`, THREADING.md § Owner runners, LS006). Its timers, reach /
 * bundle results come back through its outbox as `ConnectEvent`s, handled by `Handle` (the owner routes them).
 * `InFlight()` is safe from any thread.
 */
class LivePairLeg : public Module {
public:
  LivePairLeg(ICallMediaTransport& transport, mesh::PeerReachCoordinator& reach);

  /** A peer reach that found no link, as this layer's code (CODED_FAILURE.md: wrap the child). */
  static CallMediaFailure WrapReachFailure(const mesh::PeerReachCoordinator::Failure& child);
  ~LivePairLeg() override;

  LivePairLeg(const LivePairLeg&) = delete;
  LivePairLeg& operator=(const LivePairLeg&) = delete;

  /** Aborts any sequence in flight, then starts a new one. After Shutdown: fails the callbacks. */
  void Start(LivePairConnectRequest request, LivePairConnectHooks hooks);
  /**
   * Invalidates the sequence, cancels timers and the pending reach, clears InFlight. Completes
   * nothing (the caller initiated it — THREADING.md Cancel / Abort contract).
   */
  void Abort();
  /** Abort and refuse later Starts. */
  void Shutdown();

  /** Where its events go (the bridge wraps them). */
  void SetOutbox(OwnerOutbox<ConnectEvent> outbox);
  /** One of its own events, back on the owner. */
  void Handle(ConnectEvent& event);

  bool InFlight() const { return inflight_.load(std::memory_order_acquire); }

  /** Per-attempt ConnectAsync timeout (<= 0 = production default). */
  void SetAttemptTimeoutMsForTest(int timeout_ms);

  /**
   * What the connect lines of the Diag channel read of this device and the mesh (owner; empty =
   * lines without it). Cleared when the mesh ports are detached.
   */
  void SetDiagProbe(CallConnectEnvProbe probe);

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
                      uint8_t channel, const CallMediaFrameInfo& info, const std::vector<uint8_t>& payload);

private:
  bool Current(uint64_t seq) const;
  bool MediaReady() const;
  void BeginAttempt(uint64_t seq, int attempt);
  void OnLinkReady(uint64_t seq, int attempt, mesh::PeerReachCoordinator::ReachRoe reached);
  void OpenBundle(uint64_t seq, int attempt);
  void ArmWatchdog(uint64_t seq, int attempt);
  void OnWatchdog(uint64_t seq, int attempt);
  void OnAttemptFinished(uint64_t seq, int attempt, CallMediaRoe connected);
  void Finish(uint64_t seq, CallMediaRoe result);
  void CancelTimers();
  const char* Role() const;
  ICallMediaTransport& transport_;
  mesh::PeerReachCoordinator& reach_;
  std::atomic<uint64_t> seq_{0};
  std::atomic<bool> inflight_{false};
  std::atomic<bool> shut_down_{false};
  OwnerOutbox<ConnectEvent> outbox_;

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
  CallConnectEnvProbe diag_probe_;
  std::chrono::steady_clock::time_point diag_started_;
  int diag_attempts_ = 0;
  mesh::PeerLinkKind diag_kind_ = mesh::PeerLinkKind::Unknown;
  int diag_family_ = 0;
  bool diag_reach_failed_ = false;
  mesh::PeerReachCoordinator::Err diag_reach_err_ = mesh::PeerReachCoordinator::Err::Ok;
  ShareWord diag_why_ = "none";
  CallConnectEnv DiagEnv() const;
  int64_t DiagMs() const;
};

} // namespace pbr

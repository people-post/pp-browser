#pragma once

#include "common/media_engine/IMediaSessionEngine.h"
#include "common/media_engine/MediaPacket.h"
#include "feature/live/ILivePolicy.h"
#include "feature/live/LiveEngineHandle.h"
#include "feature/live/LiveEvents.h"
#include "feature/live/LiveFrameChannel.h"
#include "feature/live/LivePairPath.h"
#include "feature/live/LiveParticipant.h"
#include "feature/live/LiveRelayPath.h"
#include "feature/live/LiveRelaySeat.h"
#include "feature/live/LiveSendPort.h"
#include "lib/live/LivePathKind.h"
#include "lib/live/ParticipantLiveness.h"
#include "lib/live/LiveKeyRing.h"
#include "lib/live/LiveMediaClaim.h"

#include "common/Error.h"
#include "common/runtime/OwnerOutbox.h"

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * What a product lends a session's relay path when it opens it (live-sessions S5c): the product's words and wires the
 * session cannot spell — its frame context, the relay's send port and attach ports (the device's relay client), its
 * signals — and its clock. Each outlives the path (the product closes the path before it lets go of them).
 */
struct LiveRelayPathSpec {
  /** The product's AEAD context for every frame (calls: CallMediaSfuContext(call id)). */
  std::string frame_context;
  /** Where frames go now (null: nowhere yet; `FrameChannel()->SetSendPort` swaps it). */
  std::shared_ptr<LiveSendPort> send;
  /** The device's relay client and dial registry, read at each attach. */
  LiveRelaySeat::PortsFn seat_ports;
  ILiveSignals* signals = nullptr;
  const pp::adp::Clock* clock = nullptr;
};

/** What a product lends a session's pair path when it opens it: the device's transport and the pair's reach. */
struct LivePairPathSpec {
  ILiveTransport* transport = nullptr;
  mesh::PeerReachCoordinator* reach = nullptr;
  /** The answerer's key wait: this many looks, one every `key_round`. */
  int key_rounds = 0;
  std::chrono::milliseconds key_round{0};
};

/**
 * One live session (live-sessions LS001, DESIGN § Components): what a session is while it lives, whichever product
 * holds it — today calls' CallMedia, one per admission of a call (a failed, open call keeps it for Retry, V056 3). Its
 * state has one writer, the owner (`kMediaSessionsOwner`, LS002): the products' runners host it; it never posts,
 * schedules or waits (LS006).
 *
 * - **The engine.** It is the only object that starts, re-points and stops the media engine for the session (V057);
 *   its legs get the handle (`Engine()`): whether the engine runs this session and for which leg, and the data plane.
 * - **The keys.** One epoch key ring (`Keys()`, V003 / V068), created with the session and outliving every leg and
 *   seat (DESIGN § Threads rule 3): a reattach or a move to another relay changes the seat, never the ring. The product
 *   mints and sends keys (settled question 1); the ring holds them and V068's hold. The ring is thread-safe: the data
 *   threads seal and open with it.
 * - **The participants** (LS007): one `LiveParticipant` per remote participant the product admits (`Admit`, `Remove`:
 *   calls' workflow on each roster change), its stream id computed once and its V067 clock held; the paths read who is
 *   in the session here, never the product's roster.
 * - **The participants' liveness.** The session's watch over their clocks (V067: `Liveness()`, the checks of the
 *   session as a whole), on the windows the product's policy gives for the session (`ILivePolicy::Liveness`).
 * - **The product's policy** (`Policy()`, live-sessions S4): what the session may do, asked at each choice (DESIGN §
 *   Ports); the product's object, lent for the session's life.
 * - **Its events** (`Outbox()`): what its paths find — who left, who is quiet, cut off, taken as gone, a give-up with
 *   its `LiveErrorCode` — go up as `LiveEvent`s through the outbox the product gives the session, never as a path's
 *   return value (DESIGN § The surface).
 *
 * - **Its paths** (S5c): the relay path with its seat and frame channel, and the pair path, each held here for as long as
 *   the product keeps it open (`OpenRelayPath`, `OpenPairPath`: the product lends what only it can name, and closes
 *   the path before it lets go of that). The product's paths command them through the session (`TakeSeat`,
 *   `ConnectPair`) and read them (`RelayPath()`, `PairPath()`); the device's media claim (`SetMediaClaim`) is what
 *   the engine's start for a path holds.
 */
class LiveSession : private ILiveParticipantsOwner {
public:
  /**
   * `engine` outlives the session (the one who builds the engine keeps both); so does `policy`, the product's, which
   * gives the participants' liveness windows here and answers the session's choices later.
   */
  LiveSession(std::string session_id, IMediaSessionEngine& engine, const ILivePolicy& policy);
  LiveSession(const LiveSession&) = delete;
  LiveSession& operator=(const LiveSession&) = delete;

  const std::string& Id() const { return session_id_; }
  /** The product's policy for the session (owner; its quote gate on any thread). */
  const ILivePolicy& Policy() const { return policy_; }

  // --- The engine (owner) ------------------------------------------------------------------------
  /** The session's handle on the engine, lent (shared) to its legs. */
  const std::shared_ptr<LiveEngineHandle>& Engine() const { return engine_handle_; }
  /** The device's media claim (null: none bound — a harness); lent, it outlives the session. */
  void SetMediaClaim(LiveMediaClaim* claim) { claim_ = claim; }
  LiveMediaClaim* MediaClaim() const { return claim_; }
  /** Take the device's media claim for this session (a path is about to start; another session's media lets go). */
  void HoldMediaClaim() {
    if (claim_) {
      (void)claim_->Acquire(session_id_);
    }
  }
  /**
   * Run the engine for this session on `path` (Pair / RelaySeat), sending with `send`: the device's media claim taken
   * for it (another session's media let go), the engine started — or re-pointed when it already runs this session —
   * and the claim marked started. Fails when the claim will not hold this session.
   */
  Roe<void> StartEngineFor(LivePathKind path, MediaPacketSendFn send);
  /**
   * The pair link may go now that the relay seat carries the session (Pair → Relay is a hand-off, never back): true
   * while this session holds the device's media claim (none bound: always). `token` is the claim it holds then.
   */
  bool MayHandOffPair(LiveMediaClaim::Token* token) const;
  /** Run the engine for this session (start, or re-point its send when it already runs it), sending with `send`. */
  Roe<void> StartEngine(MediaPacketSendFn send);
  /** The engine now runs this session for `leg` (after its start held). */
  void NoteEngineStarted(LivePathKind leg);
  /** Stop the engine, whichever session it runs (a drifted engine is worse than a stop). */
  void StopEngine();
  /** The engine runs a session, or is still in packet mode: there is something to stop. */
  bool EngineUp() const { return engine_.IsActive() || engine_.IsPacketMode(); }
  /** The session the engine runs (empty: none), for the owner's logs and its leftover check. */
  std::string EngineRunningSession() const { return engine_.ActiveSessionId(); }

  // --- This device's capture (owner) -------------------------------------------------------------
  void SetMuted(bool muted) { engine_.SetMuted(muted); }
  Roe<void> SetCamera(bool enabled, int display_rotation_degrees);
  bool CameraOn() const { return engine_.IsCameraEnabled(); }
  void RequestKeyframe() { engine_.RequestVideoKeyframe(); }

  // --- The participants (owner) ----------------------------------------------------------------
  /** `who` is in the session, the product says (its roster): admitted, or back. */
  const LiveParticipant& Admit(const LiveParticipantId& who, LiveRole role = LiveRole::PublisherAndSubscriber) {
    return participants_.Admit(who, role);
  }
  /** `who`'s sender state, as the product's wire says it (V060). */
  void SetSenderState(const LiveParticipantId& who, const LiveSenderState& sender) {
    participants_.SetSenderState(who, sender);
  }
  /** `who` is out of the session, the product says (a leave, the roster, a removal). */
  void Remove(const LiveParticipantId& who) { participants_.Remove(who); }
  const LiveParticipant* Find(const LiveParticipantId& who) const { return participants_.Find(who); }
  /** This device, as the product names it: its own stream is computed once from it (the view's `local_stream_id`). */
  void SetSelf(const LiveParticipantId& self);
  /**
   * The stream `who` publishes on: the participant's (computed once when admitted), else computed here — the one place
   * the product asks for a stream id (it never hashes an identity itself, LS007).
   */
  uint32_t StreamIdOf(const LiveParticipantId& who) const;
  /** The session and its participants now, whole (owner): the product publishes it in its snapshot. */
  LiveSessionView View() const;
  /** The table, lent to the session's paths. */
  const LiveParticipants& Participants() const override { return participants_; }

  // --- The keys and the liveness watch -----------------------------------------------------------
  /** The session's key ring (one, for its whole life): lent to the leg that seals and opens its frames. */
  const std::shared_ptr<LiveKeyRing>& Keys() const { return keys_; }
  /** The participants' liveness watch (owner only; each clock is its participant's). */
  ParticipantLivenessWatch& Liveness() { return liveness_; }
  const ParticipantLivenessWatch& Liveness() const { return liveness_; }

  // --- Its paths (owner) -------------------------------------------------------------------------------
  /** Open the relay path (its seat and frame channel with it) on what the product lends; one at a time. */
  LiveRelayPath& OpenRelayPath(LiveRelayPathSpec spec);
  /** The relay path goes (path, seat, then channel; frames a data thread still holds the channel for drop). */
  void CloseRelayPath();
  LiveRelayPath* RelayPath() { return relay_path_.get(); }
  const LiveRelayPath* RelayPath() const { return relay_path_.get(); }
  LiveRelaySeat* RelaySeat() { return relay_seat_.get(); }
  /** The relay path's data plane (shared with the relay's I/O and the engine's send function). */
  const std::shared_ptr<LiveFrameChannel>& FrameChannel() const { return frame_channel_; }
  /** Open the pair path on what the product lends; one at a time. */
  LivePairPath& OpenPairPath(LivePairPathSpec spec);
  void ClosePairPath() { pair_path_.reset(); }
  LivePairPath* PairPath() { return pair_path_.get(); }
  const LivePairPath* PairPath() const { return pair_path_.get(); }

  // --- The product's commands to its paths (owner) -----------------------------------------------------
  /** Take the relay seat `at` names (the product's choice of relay, V054 / B007); `done` hears how it went. */
  void TakeSeat(LiveSeatAttach at, std::function<void(Roe<void>)> done);
  /** Move the relay seat to the one `at` names (the product's choice, V054): the seat on another relay goes first. */
  void MoveSeat(LiveSeatAttach at, std::function<void(Roe<void>)> done);
  /** Leave the relay seat (a move or a re-pick is the product's to finish). */
  void LeaveSeat();
  /** The session's media stopped: its relay path lets go of everything (flights, seat, streams, liveness, recovery). */
  void StopRelayPath();
  /** Connect the pair to its participant as the product asks (who dials is the product's, V038). */
  void ConnectPair(LivePairConnectRequest request, LivePairConnectHooks hooks);

  // --- Its events ----------------------------------------------------------------------------------
  /** Where the session's events go (the product's handler, on the owner); lent to its paths. */
  void SetOutbox(OwnerOutbox<LiveEvent> outbox);
  const OwnerOutbox<LiveEvent>& Outbox() const { return events_; }

private:
  const std::string session_id_;
  IMediaSessionEngine& engine_;
  const ILivePolicy& policy_;
  const std::shared_ptr<LiveEngineHandle> engine_handle_;
  const std::shared_ptr<LiveKeyRing> keys_ = std::make_shared<LiveKeyRing>();
  // What its relay path tells it about its participants (ILiveParticipantsOwner): the session writes the table.
  void OnLivenessStepped(const ParticipantLivenessStep& step) override { participants_.ApplyLivenessStep(step); }
  void OnStreamDropped(const LiveParticipantId& who) override { participants_.Forget(who); }
  void OnClocksReset() override { participants_.ResetClocks(); }

  LiveParticipants participants_;
  LiveParticipantId self_;
  uint32_t local_stream_id_ = 0;
  ParticipantLivenessWatch liveness_;
  OwnerOutbox<LiveEvent> events_;
  LiveMediaClaim* claim_ = nullptr;
  // Its paths, in the order they go: the relay path before its seat, the seat before its channel.
  std::shared_ptr<LiveFrameChannel> frame_channel_;
  std::unique_ptr<LiveRelaySeat> relay_seat_;
  std::unique_ptr<LiveRelayPath> relay_path_;
  std::unique_ptr<LivePairPath> pair_path_;
};

} // namespace pbr

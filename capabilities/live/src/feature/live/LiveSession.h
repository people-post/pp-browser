#pragma once

#include "common/media_engine/IMediaSessionEngine.h"
#include "common/media_engine/MediaPacket.h"
#include "feature/live/ILivePolicy.h"
#include "feature/live/LiveEngineHandle.h"
#include "feature/live/LiveEvents.h"
#include "feature/live/LiveParticipant.h"
#include "lib/live/LivePathKind.h"
#include "lib/live/ParticipantLiveness.h"
#include "lib/live/LiveKeyRing.h"

#include "common/Error.h"
#include "common/runtime/OwnerOutbox.h"

#include <memory>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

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
 * The path manager it will route comes in the next steps (S4); until then the product's paths drive the legs through
 * what this lends, and ask its policy.
 */
class LiveSession {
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
  LiveParticipant& Admit(const LiveParticipantId& who, LiveRole role = LiveRole::PublisherAndSubscriber) {
    return participants_.Admit(who, role);
  }
  /** `who` is out of the session, the product says (a leave, the roster, a removal). */
  void Remove(const LiveParticipantId& who) { participants_.Remove(who); }
  LiveParticipant* Find(const LiveParticipantId& who) { return participants_.Find(who); }
  /** The table, lent to the session's paths. */
  LiveParticipants& Participants() { return participants_; }
  const LiveParticipants& Participants() const { return participants_; }

  // --- The keys and the liveness watch -----------------------------------------------------------
  /** The session's key ring (one, for its whole life): lent to the leg that seals and opens its frames. */
  const std::shared_ptr<LiveKeyRing>& Keys() const { return keys_; }
  /** The participants' liveness watch (owner only; each clock is its participant's). */
  ParticipantLivenessWatch& Liveness() { return liveness_; }
  const ParticipantLivenessWatch& Liveness() const { return liveness_; }

  // --- Its events ----------------------------------------------------------------------------------
  /** Where the session's events go (the product's handler, on the owner); lent to its paths. */
  void SetOutbox(OwnerOutbox<LiveEvent> outbox) { events_ = std::move(outbox); }
  const OwnerOutbox<LiveEvent>& Outbox() const { return events_; }

private:
  const std::string session_id_;
  IMediaSessionEngine& engine_;
  const ILivePolicy& policy_;
  const std::shared_ptr<LiveEngineHandle> engine_handle_;
  const std::shared_ptr<LiveKeyRing> keys_ = std::make_shared<LiveKeyRing>();
  LiveParticipants participants_;
  ParticipantLivenessWatch liveness_;
  OwnerOutbox<LiveEvent> events_;
};

} // namespace pbr

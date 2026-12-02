#pragma once

#include "common/media_engine/IMediaSessionEngine.h"
#include "common/media_engine/MediaEngineHealth.h"
#include "common/media_engine/MediaPacket.h"
#include "common/media_engine/MediaTargets.h"
#include "lib/live/LiveLegKind.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <utility>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * One live session's handle on the one media engine (V057, live-sessions S3: calls' CallEngine, neutral): what the
 * session's legs may know and do with it. Whether the engine runs this session, and for which leg, is one fact: the
 * session's owner (the only object that starts or stops the engine; calls' `CallMedia` today) records the leg it
 * started it for; a stop from anywhere ends it. The legs never read the engine's session id. The data plane writes
 * (packets, targets, budgets, drops) reach the engine only while it runs this session. Owned by the session and lent
 * (shared) to its legs; any thread (the pair leg's receive and the relay seat's frames arrive on the transport's I/O).
 */
class LiveEngineHandle {
public:
  LiveEngineHandle(std::string session_id, IMediaSessionEngine& engine)
      : session_id_(std::move(session_id)), engine_(engine) {}
  LiveEngineHandle(const LiveEngineHandle&) = delete;
  LiveEngineHandle& operator=(const LiveEngineHandle&) = delete;

  const std::string& SessionId() const { return session_id_; }

  // --- Who holds the media -------------------------------------------------------------------
  /** The engine runs this session. */
  bool Runs() const;
  /** The engine runs this session, started for `leg`. */
  bool RunsOn(LiveLegKind leg) const;
  /** The engine runs a session that is not this one (another session's media, or a leftover). */
  bool RunsAnother() const;
  /** The session the engine runs, for logs only. */
  std::string RunningSessionForLog() const { return engine_.ActiveSessionId(); }

  // --- The data plane (only while the engine runs this session) ------------------------------
  /** An inbound packet for this session; false (dropped) when the engine runs no session of this one. */
  bool Deliver(const MediaPacket& packet);
  /** A publisher left the session (V067): the engine lets go of its stream. */
  void ReleaseRemoteStream(uint32_t stream_id);
  void NoteOutboundDrop();
  void NoteUplinkBudget(int64_t per_user_up_bps);
  void ApplyTargets(const MediaTargets& targets);

  // --- What the engine reports (the running session's) ---------------------------------------
  double PathPressure() const { return engine_.PathPressure(); }
  MediaEngineHealth HealthSnapshot() const { return engine_.HealthSnapshot(); }
  bool IsCameraEnabled() const { return engine_.IsCameraEnabled(); }
  bool IsMuted() const { return engine_.IsMuted(); }
  bool HasLocalCapture() const { return engine_.HasLocalCapture(); }
  int64_t StartedAtMs() const { return engine_.StartedAtMs(); }

  // --- The session's own ----------------------------------------------------------------------
  /**
   * The session's owner started (or re-pointed) the engine for `leg`. Only the object that starts the engine calls it,
   * right after its start held (V057: never a leg).
   */
  void NoteStarted(LiveLegKind leg) { started_on_.store(leg, std::memory_order_release); }

private:
  const std::string session_id_;
  IMediaSessionEngine& engine_;
  std::atomic<LiveLegKind> started_on_{LiveLegKind::None};
};

} // namespace pbr

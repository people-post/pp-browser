#pragma once

#include "common/media_engine/MediaEngineHealth.h"
#include "common/media_engine/MediaPacket.h"
#include "common/media_engine/MediaTargets.h"
#include "common/Error.h"

#include <cstdint>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * The media engine as a live session drives it (live-sessions S3, LS005): which session it runs, the packets in and
 * out, the session's own capture (mute, camera, keyframe) and what it reports. Neutral and headless, so live's engine
 * reaches the engine without the GUI-only `MediaEngine`, which media's lib adapts to it (`MediaEngineAdapter`). The
 * screen's side of the engine (levels, video frames, the audio route) is `IMediaView`'s, not this. The engine
 * synchronizes itself: any thread.
 */
class IMediaSessionEngine {
public:
  virtual ~IMediaSessionEngine() = default;

  // --- Which session runs ----------------------------------------------------------------------
  /**
   * Run session `session_id` duplex (capture + send, receive + play), sending with `send`. A start for the session
   * that already runs re-points its send; one for another session retires the running one first.
   */
  virtual Roe<void> StartDuplex(const std::string& session_id, MediaPacketSendFn send) = 0;
  /** Retire the running session; returns at once (its cleanup runs on a thread of its own). */
  virtual void Stop() = 0;
  virtual bool IsActive() const = 0;
  /** The session runs in packet mode (a send function set): with IsActive, what a stop of a leftover checks. */
  virtual bool IsPacketMode() const = 0;
  /** The running session's id (empty: none). */
  virtual std::string ActiveSessionId() const = 0;
  /** When the running session started, on the monotonic clock (0: none). */
  virtual int64_t StartedAtMs() const = 0;

  // --- The data plane --------------------------------------------------------------------------
  /** An inbound packet for the running session (opened, demuxed: plaintext Opus / H264). */
  virtual void OnInboundPacket(const MediaPacket& packet) = 0;
  /** A remote publisher left: its stream's track and decoder go. */
  virtual void ReleaseRemoteStream(uint32_t stream_id) = 0;
  /** The send path dropped a packet (raises the path's pressure). */
  virtual void NoteOutboundDrop() = 0;
  /** The uplink the path last quoted per participant (0: unknown / unbounded). */
  virtual void NoteUplinkBudget(int64_t per_user_up_bps) = 0;
  /** What to send at, from the session's adaptation policy. */
  virtual void ApplyTargets(const MediaTargets& targets) = 0;

  // --- The session's own capture ---------------------------------------------------------------
  virtual void SetMuted(bool muted) = 0;
  virtual bool IsMuted() const = 0;
  /** The camera on / off, with the display rotation the caller read on UI. */
  virtual Roe<void> SetCameraEnabled(bool enabled, int display_rotation_degrees) = 0;
  virtual bool IsCameraEnabled() const = 0;
  /** False when the microphone did not open (silence is sent). */
  virtual bool HasLocalCapture() const = 0;
  /** Send a keyframe next (a receiver asked). */
  virtual void RequestVideoKeyframe() = 0;

  // --- What it reports -------------------------------------------------------------------------
  /** 0..1 receive / path pressure, for adaptation. */
  virtual double PathPressure() const = 0;
  virtual MediaEngineHealth HealthSnapshot() const = 0;
};

} // namespace pbr

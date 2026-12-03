#pragma once

#include "amp/L1/Clock.h"
#include "common/media_engine/MediaPacket.h"
#include "feature/live/LiveEngineHandle.h"
#include "feature/live/LivePathView.h"
#include "feature/live/LiveSendPort.h"
#include "lib/live/ParticipantLiveness.h"
#include "lib/live/LiveKeyRing.h"
#include "mesh/l4/shared/MediaFrame.h"

#include "common/Module.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

/**
 * A relay seat's data plane (live-sessions S3, DESIGN § Components; calls' LiveFrameChannel made neutral): seals
 * the engine's packets with the session's key ring under the product's frame context and hands them to the send port,
 * opens the seat's frames and hands the wanted ones to the session's engine handle, and keeps the publisher streams.
 *
 * Threads (DESIGN § Threads): the owner (the leg's path) changes what the data threads read only by publishing a new
 * `LivePathView` whole (rule 2); the frame sink (relay I/O) and the send function (the engine's capture thread) load it
 * once per frame and hold the channel, never owner state. A transport is reached through its closable port (rule 4);
 * no key, no frame, in either direction (rule 5). What the data threads learn — each publisher's last fresh frame, the
 * frames no key opened — is counted here (atomics, and the freshness under its own lock) for the owner to read.
 *
 * Its clock is the path's (`MonotonicNowClock` in the product, a test's `VirtualClock`): the keys' windows and the
 * frames' freshness count on it; it is read on the data threads too and outlives the channel and what it built.
 */
class LiveFrameChannel : public Module, public std::enable_shared_from_this<LiveFrameChannel> {
public:
  /**
   * `session_id` names the session in logs; `frame_context` is the product's AEAD context for every frame (calls:
   * CallMediaSfuContext(call id)); `send` the port frames go to now (null: none yet).
   */
  LiveFrameChannel(std::string session_id, std::string frame_context, std::shared_ptr<LiveEngineHandle> engine,
                   std::shared_ptr<LiveSendPort> send, const pp::adp::Clock& clock);

  // --- The view (owner) -------------------------------------------------------------------------
  /** What the data threads read now. */
  std::shared_ptr<const LivePathView> View() const;
  /** Frames go to `port` from now (null: nowhere; each send a counted drop). */
  void SetSendPort(std::shared_ptr<LiveSendPort> port);

  // --- Keys (V003) ----------------------------------------------------------------------------
  /** A committed seat: the session's ring seals and takes the session's rotations. */
  void MakeLive(std::shared_ptr<LiveKeyRing> keys);
  bool HasLiveKeys() const;
  /**
   * A rotation: the live ring opens with `key` at `epoch` from now (no-op without a live ring). `hold_for`: this device
   * minted it — the streams of the others to see sealing with it before this one does (V068).
   */
  void InstallKey(uint32_t epoch, const ByteVector& key, const std::vector<uint32_t>& hold_for = {});

  // --- Frames (built on the owner, run on the data threads) -------------------------------------
  /**
   * Inbound seat frames → opened with `keys` (the session's ring) → the engine; dropped until `ready`, and for a stream
   * not wanted (never subscribed, or its publisher left). A frame that opened and advanced its sender's sequence marks
   * its publisher alive (V067).
   */
  std::function<void(mesh::MediaDataFrame)> MakeFrameSink(std::shared_ptr<LiveKeyRing> keys,
                                                          std::shared_ptr<std::atomic<bool>> ready);
  /**
   * The engine's packets → sealed with the live ring's newest key → the send port, as this device's publisher stream
   * (the one it has when this is built). The view is read per frame: a ring made live later, or a new port, is used
   * from then on without a new send function.
   */
  MediaPacketSendFn MakeSendFn();

  // --- Publisher streams (owner) ----------------------------------------------------------------
  uint32_t LocalStreamId() const { return local_stream_id_.load(); }
  void SetLocalStreamId(uint32_t id);
  void AddRemoteStream(uint32_t id);
  /** V067: `id`'s publisher left: its frames are dropped from now, its liveness and keyframe ask forgotten. */
  void DropRemoteStream(uint32_t id);
  /** When a fresh frame of `id` last opened (V067), on the channel's clock; 0: none since it was added. */
  int64_t LastFreshFrameMs(uint32_t id) const;
  /** When a frame last came that no key of the ring opened, on the channel's clock; 0: none. */
  int64_t LastUnopenedFrameMs() const { return last_unopened_ms_.load(std::memory_order_relaxed); }
  /** Frames that came and no key of the ring opened, since the seat was joined (media health; V068). */
  uint64_t UnopenedFrames() const { return unopened_frames_.load(std::memory_order_relaxed); }
  std::vector<uint32_t> RemoteStreams() const;
  size_t RemoteStreamCount() const;
  /** True the first time `stream_id` asks for an IDR (later asks are not sent again). */
  bool FirstVideoRefresh(uint32_t stream_id);
  /** The seat is left: no local publisher, no remote streams. */
  void ResetStreams();

private:
  /** Requires `owner_mu_`: builds the view from the owner's state and publishes it. */
  void PublishLocked();
  /** Data threads: whether a frame of its stream goes on (the current view wants it); notes a fresh one. */
  bool AdmitFrame(const mesh::MediaDataFrame& frame);

  const std::string session_id_;
  const std::string frame_context_;
  const std::shared_ptr<LiveEngineHandle> engine_;
  const pp::adp::Clock& clock_;

  // The owner's state, from which each view is built (any thread may call the owner's methods; they serialize here).
  mutable std::mutex owner_mu_;
  std::shared_ptr<LiveKeyRing> keys_;
  std::unordered_set<uint32_t> wanted_;
  std::shared_ptr<LiveSendPort> send_;
  std::unordered_set<uint32_t> video_refresh_sent_;
  std::atomic<uint32_t> local_stream_id_{0};

  // The published view (swapped whole; loaded once per frame).
  mutable std::mutex view_mu_;
  std::shared_ptr<const LivePathView> view_;

  // What the data threads learn, for the owner to read.
  mutable std::mutex fresh_mu_;
  PublisherFrameFreshness freshness_;
  std::unordered_map<uint32_t, int64_t> last_fresh_ms_;
  std::atomic<int64_t> last_unopened_ms_{0};
  std::atomic<uint64_t> unopened_frames_{0};
};

} // namespace pbr

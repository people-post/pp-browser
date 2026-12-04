#pragma once

#include "common/runtime/OwnerOutbox.h"
#include "lib/live/LiveRole.h"
#include "mesh/l4/media_relay/client/IMediaRelayClient.h"
#include "mesh/media_plane/MediaRelayAttach.h"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <variant>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

/** What a relay seat reports to its owner (through the outbox it was given; the owner hands each back to it). */
namespace live_seat_event {
/** An attach's answer from the relay (its I/O only reports it). */
struct Attached {
  uint64_t id = 0;
  bool ok = false;
  /** The uplink the relay granted (the quote's), for the session's adaptation. */
  int64_t a_up_bps = 0;
  std::string error;
};
/** The relay client's transport went under the watch `watch` (a stale watch's is dropped). */
struct TransportLost {
  uint64_t watch = 0;
};
} // namespace live_seat_event
using LiveRelaySeatEvent = std::variant<live_seat_event::Attached, live_seat_event::TransportLost>;

/**
 * A session's seat on a media relay (live-sessions S3, DESIGN § Components): the mechanism of taking it and keeping it
 * — the seat request in a role, the attach through the mesh's `AttachToMediaRelayAsync`, the relay client's frame
 * reader, the subscriptions to the others' streams, and the watch for the client's transport loss. Which relay, when
 * to attach, move or reattach, and what to tell the others are its owner's (today calls' group path; S4's path
 * manager and the products' policies). The relay client is this device's one (L013), reached through the ports its
 * owner gives (`PortsFn`: read each time, so a rewired mesh's client is the one used).
 *
 * Passive (LS006): it never posts, schedules or waits; the relay's answers come back as events through its owner's
 * outbox, and the owner hands each to it (`OnAttached`). An attach's completion is a callback the owner handed it,
 * run only from `OnAttached`, on the owner. Owner thread only.
 */
class LiveRelaySeat {
public:
  using PortsFn = std::function<mesh::MediaRelayAttachPorts()>;
  using AttachDone = std::function<void(const live_seat_event::Attached&)>;

  explicit LiveRelaySeat(PortsFn ports) : ports_(std::move(ports)) {}
  /** No unwatch here: the relay may already be gone (its owner unwatches before the mesh's deps change). */
  ~LiveRelaySeat() = default;
  LiveRelaySeat(const LiveRelaySeat&) = delete;
  LiveRelaySeat& operator=(const LiveRelaySeat&) = delete;

  /** Where its events go (the owner's queue); a watch running is taken again with the new outbox. */
  void SetOutbox(OwnerOutbox<LiveRelaySeatEvent> outbox);

  /**
   * The mesh's attach request for a seat in `role` at `relay_peer_id` (`relay_multiaddr`: the dial hint): the relay's
   * session (`session_id`, also the auth), the seats the quote is for and the rates — the product's policy, passed
   * through; the direction the role does not use is 0 (MakeLiveRelaySeatRequest).
   */
  static mesh::MediaRelayAttachRequest Request(LiveRole role, const std::string& session_id, int participants,
                                               int64_t up_bps, int64_t down_bps, const std::string& relay_peer_id,
                                               const std::string& relay_multiaddr);

  /** Attach through the relay client; `done` hears the answer when the owner hands it back (`OnAttached`). */
  void Attach(const mesh::MediaRelayAttachRequest& request, mesh::MediaRelayAttachHooks hooks, AttachDone done);
  /** The relay's answer to an attach of this seat: its `done` runs (once); an unknown id is ignored. */
  void OnAttached(const live_seat_event::Attached& answer);

  /** The relay client starts reading its session's frames (into the attach's frame sink). */
  void StartReading();
  /** Take `stream_id`'s audio and its `video_channel` from the relay. */
  void Subscribe(uint32_t stream_id, uint16_t video_channel);
  /** Leave the relay session. */
  void Detach();

  // --- The loss watch ---------------------------------------------------------------------------
  /** Watch the relay client's transport (no client: nothing to watch). */
  void WatchLoss();
  /** Stop watching; a loss the old watch reported is stale from now. */
  void UnwatchLoss();
  bool IsWatching() const { return loss_observer_ != 0; }
  /** The loss is the current watch's (not one from before an unwatch or a rewire). */
  bool IsCurrent(const live_seat_event::TransportLost& lost) const { return lost.watch == watch_; }
  /** The mesh has a relay client now (one to subscribe on). */
  bool HasRelay() const { return Relay() != nullptr; }
  /** The relay client now (null: the mesh has none). */
  mesh::IMediaRelayClient* Relay() const { return ports_().relay; }
  /** The mesh has a dial registry now (an attach can reach a relay). */
  bool HasDial() const { return ports_().dial != nullptr; }

private:
  const PortsFn ports_;
  OwnerOutbox<LiveRelaySeatEvent> outbox_;
  std::unordered_map<uint64_t, AttachDone> attaches_;
  uint64_t next_attach_ = 0;
  /** Names the current watch: a loss reported by an earlier one is stale. */
  uint64_t watch_ = 0;
  uint64_t loss_observer_ = 0;
};

} // namespace pbr

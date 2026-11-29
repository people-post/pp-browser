#include "domain/call_media/CallMediaLegCoordinator.h"
#include "mesh/shared/LaneFramePoster.h"
#include "amp/link/IoLaneMutex.h"
#include "mesh/types/MediaChannel.h"

#include "mesh/l4/shared/ChannelSessionSlot.h"
#include "mesh/l4/shared/ProductChannelPolicies.h"
#include "amp/L3/ChannelSession.h"
#include "amp/link/PeerLink.h"
#include "lib/calls/CallMediaBundleLogic.h"
#include "lib/calls/CallMediaControlCodec.h"
#include "domain/call_media/CallMediaFrameCrypto.h"
#include "lib/calls/CallMediaSessionLogic.h"
#include "mesh/l4/shared/MediaFrame.h"
#include "common/Logger.h"

#include "common/ValueJson.h"
#include "common/Lifetime.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

namespace {

/**
 * A time on the leg's timer clock (ms); unset = never. That clock is injected: monotonic in the product
 * (MonotonicClock — a wall-clock step must not move a reconnect window), the harness's VirtualClock in
 * tests. It is not amp's clock (WallClock is system_clock): a deadline handed to amp is converted there.
 */
using LegTime = std::optional<int64_t>;

bool Reached(const LegTime& at, const int64_t now) {
  return at && now >= *at;
}

/** Since `then` (0 when unset). */
int64_t MsSince(const int64_t now, const LegTime& then) {
  return then ? now - *then : 0;
}

/** Dogfood filter matches CallLifecycle|StartDuplex — keep that token in messages. */
logging::Logger& CallMediaLegLog() {
  static logging::Logger log = logging::getLogger("CallMediaLeg");
  return log;
}

const char* BundlePhaseName(const CallMediaBundlePhase phase) {
  switch (phase) {
    case CallMediaBundlePhase::Idle:
      return "Idle";
    case CallMediaBundlePhase::OutboundHello:
      return "OutboundHello";
    case CallMediaBundlePhase::InboundHello:
      return "InboundHello";
    case CallMediaBundlePhase::AwaitingMedia:
      return "AwaitingMedia";
    case CallMediaBundlePhase::MediaReady:
      return "MediaReady";
    case CallMediaBundlePhase::Closing:
      return "Closing";
  }
  return "?";
}

std::vector<uint8_t> Utf8Body(const std::string& utf8) {
  return std::vector<uint8_t>(utf8.begin(), utf8.end());
}

bool IsRemoteTerminalReason(const char* reason) {
  return reason && (std::strcmp(reason, "peer_close") == 0 || std::strcmp(reason, "peer_reset") == 0);
}

bool IsPendingCallId(const std::string& call_id) {
  return call_id.rfind("__pending_", 0) == 0;
}

CallMediaFailure Fail(const CallMediaErr code, const std::string& why) {
  return CallMediaFailure::Of(code, why);
}

CallMediaFailure Aborted() {
  return CallMediaFailure::Of(CallMediaErr::Aborted, "call-media aborted");
}

} // namespace

struct CallMediaLegCoordinator::Impl : std::enable_shared_from_this<Impl> {
  /** SendMedia's frames onto their session: posted to the io lane, never waiting for its turn (#816). */
  mesh::LaneFramePoster frame_poster;
  /**
   * One path of a call (call-path-resilience k3): the link its channels are bound on and those
   * channels. The call's identity, key and callbacks stay on the Bundle across paths.
   */
  struct Path {
    /** The link the channels are bound on (set with the first channel). */
    pp::amp::LinkHandle link{};
    pp::amp::ChannelMux* mux = nullptr;
    CallMediaLinkKind kind = CallMediaLinkKind::Unknown;
    /** Path generation within the call (0 = the path the call started on). */
    uint32_t gen = 0;
    std::shared_ptr<pp::amp::ChannelSession> outbound_control;
    std::shared_ptr<pp::amp::ChannelSession> inbound_control;
    std::shared_ptr<pp::amp::ChannelSession> media;
    bool media_bound = false;
    /** k4: last heartbeat / control / media received on this path, and our last heartbeat on it. */
    LegTime last_rx;
    LegTime last_hb_tx;
  };

  struct Bundle {
    CallMediaLegId leg_id{};
    std::string call_id;
    CallMediaBundlePhase phase = CallMediaBundlePhase::Idle;
    bool offerer = false;
    /** Role from the remote's hello (glare); unset until one arrives. */
    std::optional<bool> remote_offerer;
    bool local_cancel = false;
    bool finished = true;
    bool control_ready = false;

    CallMediaDirectConnectParams params;
    CallMediaDirectCallbacks callbacks;
    LegConnected on_finished;
    LegTime deadline;
    /**
     * Authenticated remote PeerId and mux of the link our channels are bound on. The dial alias in
     * params.peer_key can move (EnsureAssociation rebinds a Connected link from `account:` to the
     * PeerId key — one alias per link), so lookups fall back to the remote PeerId and verify the
     * mux is still the one we bound to.
     */
    std::string remote_peer_id;
    /** The path media flows on (k3: candidate / retiring paths join it during a migration). */
    Path active;
    /** k3: the candidate path being brought up (make-before-break). */
    std::optional<Path> candidate;
    /** k3: the previous path after a switch, drained until `path_release` is acknowledged. */
    std::optional<Path> retiring;
    /** k4: a warm fallback path (bound channels, slow heartbeat); failover switches TX to it. */
    std::optional<Path> standby;
    /** k4: the peer sends heartbeats (seen one this call) — only then does silence mean a dead path. */
    bool peer_heartbeats = false;
    LegTime failed_over_at;
    /** k4: set while the call has no path (lost the last one); a migration clears it. */
    LegTime reconnect_deadline;
    bool Reconnecting() const { return reconnect_deadline.has_value(); }
    /**
     * Held `on_path_lost` while a quiet rebind runs (the peer was still connected on another link):
     * raised here unless a migration brings the call back first.
     */
    LegTime path_lost_notify_at;
    /**
     * K014: the peer closed the active path's media channel while its control channel is up — wait
     * until then for that channel's `bye` (the call ended) or close (a lost path).
     */
    LegTime bye_await_deadline;

    struct Migration {
      /** This side drives it (glare winner): opens the channels, sends migrate / path_release. */
      bool initiator = false;
      int64_t deadline = 0;
      /** Initiator: channel opened on the candidate link, waiting for Open (polled on the IO tick). */
      uint32_t pending_control = 0;
      uint32_t pending_media = 0;
      LegFinished done;
      /** k6 `path_add`: the new path becomes the standby; the call stays on its active path. */
      bool standby_only = false;
    };
    std::optional<Migration> migration;
    /** Set at a switch; the driver releases `retiring` from here. */
    bool drove_switch = false;
    LegTime switched_at;
    bool rx_since_switch = false;
    bool release_sent = false;
    /** The direct link this call left for the relay; never auto-migrated back onto. */
    pp::amp::LinkHandle left_direct{};
    /** Earliest next automatic relayed → direct attempt (backoff after one). */
    LegTime next_auto_migrate;
    /** Transport-side seq de-dupe per media channel: overlapping paths can deliver a frame twice. */
    std::unordered_map<uint8_t, CallMediaSeqWindow> rx_seq;
    /** For SendMedia callers that name no sender instance (tests, SendAudio): this leg's own. */
    uint64_t own_instance = mesh::NewMediaSenderInstance();
    /** One per leg, as the media key is (A029 H2): each (channel, seq) once under an instance and epoch. */
    std::shared_ptr<mesh::MediaFrameSendGuard> send_guard = std::make_shared<mesh::MediaFrameSendGuard>();
  };

  pp::amp::MeshRuntime* runtime = nullptr;
  /** The timer clock the coordinator was given: set and cleared with `runtime`. */
  const pp::adp::Clock* clock = nullptr;
  mutable std::mutex mu;
  /**
   * User callbacks (on_connected / on_failed / on_finished) captured while `mu` is held.
   * They are invoked by CallbackLock only after `mu` is released: the transport/bridge
   * callbacks re-enter this coordinator (PrimaryLegId / IsActive), and `mu` is not
   * recursive, so invoking them under the lock deadlocked the Amp IO strand (B16).
   * Named `pending_user_cbs` (not `deferred`) so it does not collide with the Lifetime `io_deferred`.
   */
  std::vector<std::function<void()>> pending_user_cbs;

  struct CallbackLock {
    explicit CallbackLock(Impl& impl) : impl_(impl), lock_(impl.mu) {}
    ~CallbackLock() { unlock(); }
    void unlock() {
      if (!lock_.owns_lock()) {
        return;
      }
      std::vector<std::function<void()>> pending;
      pending.swap(impl_.pending_user_cbs);
      lock_.unlock();
      for (auto& fn : pending) {
        fn();
      }
    }
    Impl& impl_;
    std::unique_lock<std::mutex> lock_;
  };
  InboundHandler inbound;
  /** k3 test seams: a peer that does not answer `migrate` (lost, or gone silent), and a short migrate timeout. */
  std::atomic<bool> ignore_migrate_for_test{false};
  /** k4 test seam: this side sends nothing (media, heartbeats) on paths of this kind — a path gone quiet. */
  std::atomic<CallMediaLinkKind> silenced_kind_for_test{CallMediaLinkKind::Unknown};
  int64_t reconnect_window_ms = kCallMediaReconnectWindowMs;
  /** k3: the driver moves a relayed call onto a direct link to the same peer as soon as one is up. */
  std::atomic<bool> auto_migrate_to_direct{true};
  int64_t migrate_timeout_ms = kCallMediaMigrateTimeoutMs;
  std::atomic<bool> stopped{false};
  std::atomic<bool> started{false};
  std::atomic<uint64_t> next_leg_id{1};
  pp::amp::MeshRuntime::IoTickId io_tick_id = 0;
  /** Guards PostIo(raw this) past Stop — OWNERSHIP.md § Lifetime.
   * IoTick / protocol use weak_ptr(Impl) instead of a separate lifetime ticket. */
  pp::Lifetime io_deferred;

  /** call_id → bundle */
  std::unordered_map<std::string, std::unique_ptr<Bundle>> bundles;
  /** channel_id → (call_id, role) for close/frame ownership checks */
  std::unordered_map<uint32_t, std::pair<std::string, CallMediaChannelRole>> channel_index;

  /** Now on the leg's timer clock. */
  int64_t NowMs() const { return clock ? clock->NowMs() : 0; }

  /** On the io lane, after what was posted before; the post wakes the pump, so the caller never drives it (#816). */
  void PostIo(std::function<void()> task) {
    if (!runtime || stopped.load(std::memory_order_acquire) || !task) {
      return;
    }
    io_deferred.Post(
        [rt = runtime](std::function<void()> t) {
          if (rt) {
            rt->PostToIo(std::move(t));
          }
        },
        std::move(task));
  }

  /** Remote PeerId for the glare tiebreak (dialed alias link first, then the given link). */
  std::string RemotePeerIdForGlare(const pp::amp::PeerLink& link) const {
    std::string remote = link.RemotePeerId();
    if (remote.empty() && !link.PeerKey().empty()) {
      if (const auto* known = runtime->Links().FindLink(link.PeerKey())) {
        remote = known->RemotePeerId();
      }
    }
    return remote;
  }

  /**
   * Antisymmetric glare winner for this bundle: offerer beats answerer; equal roles fall back to
   * the PeerId order. The remote role comes from its hello; until one arrived, assume the
   * complementary role (a normal call).
   */
  bool LocalWinsForBundle(const Bundle& bundle, const pp::amp::PeerLink& fallback_link) const {
    const pp::amp::PeerLink* link = &fallback_link;
    if (!bundle.params.peer_key.empty()) {
      if (const auto* dial = runtime->Links().FindLink(bundle.params.peer_key)) {
        link = dial;
      }
    }
    return LocalWinsCallMediaGlareForRoles(bundle.offerer, bundle.remote_offerer.value_or(!bundle.offerer),
                                           runtime->Links().LocalPeerId(), RemotePeerIdForGlare(*link));
  }

  /**
   * The link `path`'s channels are on: once bound, exactly that link by handle (null when it is
   * gone) — never whatever now holds the dial alias or PeerId, since a direct and a relayed link
   * to one peer coexist (A024). Unbound: the dial alias, then the remote PeerId.
   */
  pp::amp::PeerLink* ResolvePathLink(const Bundle& bundle, const Path& path) const {
    if (!runtime) {
      return nullptr;
    }
    if (path.link.valid()) {
      pp::amp::PeerLink* bound = nullptr;
      (void)runtime->Links().WithLiveLink(path.link, [&](pp::amp::PeerLink& live) { bound = &live; });
      return bound;
    }
    pp::amp::PeerLink* link = nullptr;
    if (!bundle.params.peer_key.empty()) {
      link = runtime->Links().FindLink(bundle.params.peer_key);
    }
    if (!link && !bundle.remote_peer_id.empty()) {
      link = runtime->Links().FindLinkByPeerId(bundle.remote_peer_id);
    }
    return link;
  }

  pp::amp::PeerLink* ResolveLink(const Bundle& bundle) const { return ResolvePathLink(bundle, bundle.active); }

  static void NotePathLink(Path& path, pp::amp::PeerLink& link) {
    if (!path.mux) {
      path.mux = link.Mux();
      path.link = link.Handle();
      path.kind = link.IsCarrierBacked() ? CallMediaLinkKind::Relayed : CallMediaLinkKind::Direct;
    }
  }

  void NoteBoundLink(Bundle& bundle, Path& path, pp::amp::PeerLink& link) {
    if (bundle.params.peer_key.empty()) {
      bundle.params.peer_key = link.PeerKey();
    }
    if (bundle.remote_peer_id.empty()) {
      bundle.remote_peer_id = link.RemotePeerId();
    }
    NotePathLink(path, link);
  }

  bool BundleMatchesLink(const Bundle& bundle, const pp::amp::PeerLink& link) const {
    if (!bundle.params.peer_key.empty() && bundle.params.peer_key == link.PeerKey()) {
      return true;
    }
    return ResolveLink(bundle) == &link;
  }

  bool OtherBundleBusy(const std::string& except_call_id) const {
    for (const auto& [id, bundle] : bundles) {
      if (id == except_call_id || !bundle || IsPendingCallId(id)) {
        continue;
      }
      if (bundle->phase == CallMediaBundlePhase::MediaReady || bundle->phase == CallMediaBundlePhase::AwaitingMedia ||
          bundle->phase == CallMediaBundlePhase::InboundHello) {
        return true;
      }
    }
    return false;
  }

  Bundle* FindByCallId(const std::string& call_id) {
    const auto it = bundles.find(call_id);
    return it == bundles.end() ? nullptr : it->second.get();
  }

  Bundle* FindByLegId(const CallMediaLegId id) {
    if (!id) {
      return nullptr;
    }
    for (auto& [_, bundle] : bundles) {
      if (bundle && bundle->leg_id.value == id.value) {
        return bundle.get();
      }
    }
    return nullptr;
  }

  Bundle* PrimaryBundle() {
    Bundle* ready = nullptr;
    Bundle* active = nullptr;
    for (auto& [id, bundle] : bundles) {
      if (!bundle || IsPendingCallId(id) || bundle->phase == CallMediaBundlePhase::Idle) {
        continue;
      }
      if (bundle->phase == CallMediaBundlePhase::MediaReady) {
        ready = bundle.get();
      } else if (!active) {
        active = bundle.get();
      }
    }
    return ready ? ready : active;
  }

  const Bundle* PrimaryBundle() const { return const_cast<Impl*>(this)->PrimaryBundle(); }

  void IndexChannel(const uint32_t channel_id, const std::string& call_id, const CallMediaChannelRole role) {
    channel_index[channel_id] = {call_id, role};
  }

  void UnindexChannel(const uint32_t channel_id) { channel_index.erase(channel_id); }

  static bool PathOwnsRole(const Path& path, const CallMediaChannelRole role, const pp::amp::ChannelSession* session) {
    if (!session) {
      return false;
    }
    switch (role) {
      case CallMediaChannelRole::OutboundControl:
        return path.outbound_control.get() == session;
      case CallMediaChannelRole::InboundControl:
        return path.inbound_control.get() == session;
      case CallMediaChannelRole::Media:
        return path.media.get() == session;
    }
    return false;
  }

  bool OwnsRole(const Bundle& bundle, const CallMediaChannelRole role, const pp::amp::ChannelSession* session) const {
    return PathOwnsRole(bundle.active, role, session);
  }

  /** True when CloseQuiet/ReleaseHandlers may safely touch the path's mux. */
  bool MuxAliveForPath(const Bundle& bundle, const Path& path) const {
    pp::amp::PeerLink* link = ResolvePathLink(bundle, path);
    return link && link->Mux() && link->Phase() == pp::amp::PeerLinkPhase::Connected;
  }

  bool MuxAliveForBundle(const Bundle& bundle) const { return MuxAliveForPath(bundle, bundle.active); }

  /** The path's PeerLink was erased (DropLink) — its ChannelSessions' mux may already be dangling. */
  bool PathLinkMissing(const Bundle& bundle, const Path& path) const {
    if (!runtime || (!path.link.valid() && bundle.params.peer_key.empty() && bundle.remote_peer_id.empty())) {
      return false;
    }
    return ResolvePathLink(bundle, path) == nullptr;
  }

  bool PeerLinkMissing(const Bundle& bundle) const { return PathLinkMissing(bundle, bundle.active); }

  void DropPathRole(const Bundle& bundle, Path& path, const CallMediaChannelRole role) {
    pp::amp::PeerLink* link = ResolvePathLink(bundle, path);
    std::shared_ptr<pp::amp::ChannelSession>* slot = nullptr;
    switch (role) {
      case CallMediaChannelRole::OutboundControl:
        slot = &path.outbound_control;
        break;
      case CallMediaChannelRole::InboundControl:
        slot = &path.inbound_control;
        break;
      case CallMediaChannelRole::Media:
        slot = &path.media;
        path.media_bound = false;
        break;
    }
    if (*slot) {
      UnindexChannel((*slot)->ChannelId());
    }
    mesh::CloseQuietSlot(*slot, link);
  }

  void DropRole(Bundle& bundle, const CallMediaChannelRole role) { DropPathRole(bundle, bundle.active, role); }

  void DropPath(const Bundle& bundle, Path& path) {
    DropPathRole(bundle, path, CallMediaChannelRole::OutboundControl);
    DropPathRole(bundle, path, CallMediaChannelRole::InboundControl);
    DropPathRole(bundle, path, CallMediaChannelRole::Media);
  }

  /** Which of the bundle's paths holds `session` in `role` (null: none). */
  Path* PathOwning(Bundle& bundle, const CallMediaChannelRole role, const pp::amp::ChannelSession* session) {
    if (PathOwnsRole(bundle.active, role, session)) {
      return &bundle.active;
    }
    if (bundle.candidate && PathOwnsRole(*bundle.candidate, role, session)) {
      return &*bundle.candidate;
    }
    if (bundle.retiring && PathOwnsRole(*bundle.retiring, role, session)) {
      return &*bundle.retiring;
    }
    if (bundle.standby && PathOwnsRole(*bundle.standby, role, session)) {
      return &*bundle.standby;
    }
    return nullptr;
  }

  /** The path of `bundle` whose media channel is `session` (null: none). */
  Path* PathOwningMedia(Bundle& bundle, const pp::amp::ChannelSession* session) {
    return session ? PathOwning(bundle, CallMediaChannelRole::Media, session) : nullptr;
  }

  /** The bundle and path holding `session` in `role` (nulls: none). */
  std::pair<Bundle*, Path*> FindPathOwner(const CallMediaChannelRole role, const pp::amp::ChannelSession* session) {
    for (auto& [_, bundle] : bundles) {
      if (bundle) {
        if (Path* path = PathOwning(*bundle, role, session)) {
          return {bundle.get(), path};
        }
      }
    }
    return {nullptr, nullptr};
  }

  /** The bundle + path whose control channel (either direction) is `session`. */
  std::pair<Bundle*, Path*> FindControlOwner(const pp::amp::ChannelSession* session) {
    const auto outbound = FindPathOwner(CallMediaChannelRole::OutboundControl, session);
    return outbound.first ? outbound : FindPathOwner(CallMediaChannelRole::InboundControl, session);
  }

  void FinishBundle(Bundle& bundle, CallMediaRoe result) {
    if (bundle.finished) {
      return;
    }
    bundle.finished = true;
    LegConnected cb = std::move(bundle.on_finished);
    bundle.on_finished = {};
    if (cb) {
      pending_user_cbs.push_back([cb = std::move(cb), result = std::move(result)]() mutable { cb(std::move(result)); });
    }
  }

  void EraseBundle(const std::string& call_id) {
    auto* bundle = FindByCallId(call_id);
    if (!bundle) {
      return;
    }
    DropPath(*bundle, bundle->active);
    if (bundle->candidate) {
      DropPath(*bundle, *bundle->candidate);
    }
    if (bundle->retiring) {
      DropPath(*bundle, *bundle->retiring);
    }
    if (bundle->standby) {
      DropPath(*bundle, *bundle->standby);
    }
    if (bundle->migration && bundle->migration->done) {
      pending_user_cbs.push_back(
          [done = std::move(bundle->migration->done)]() { done(Error("call-media: call ended")); });
    }
    bundles.erase(call_id);
  }

  void TearDownBundle(Bundle& bundle, const bool finish_with_abort, const bool notify_failed,
                      const CallMediaFailure& failure) {
    const std::string& fail_message = failure.message;
    const std::string call_id = bundle.call_id;
    CallMediaLegLog().info << "CallMediaLeg teardown call_id=" << call_id << " peer=" << bundle.params.peer_key
                           << " phase=" << BundlePhaseName(bundle.phase) << " abort=" << (finish_with_abort ? 1 : 0)
                           << " notify=" << (notify_failed ? 1 : 0) << " reason=" << fail_message;
    const bool was_ready = bundle.phase == CallMediaBundlePhase::MediaReady;
    bundle.local_cancel = bundle.local_cancel || finish_with_abort;
    bundle.phase = CallMediaBundlePhase::Closing;
    if (!bundle.finished) {
      if (finish_with_abort) {
        FinishBundle(bundle, Aborted());
      } else {
        if (notify_failed && bundle.callbacks.on_failed && !fail_message.empty()) {
          pending_user_cbs.push_back([on_failed = bundle.callbacks.on_failed, failure]() { on_failed(failure); });
        }
        FinishBundle(bundle, failure);
      }
    } else if (was_ready && notify_failed && !finish_with_abort && bundle.callbacks.on_failed) {
      // K014: a leg that connected finished at MediaReady, but its end still goes up — as a dropped
      // call, never left for the product's connect-health timer to call a connect timeout.
      const CallMediaFailure dropped =
          Fail(CallMediaErr::Dropped, detail::AppendFrom("amp call-media: call dropped", "leg", fail_message));
      pending_user_cbs.push_back([on_failed = bundle.callbacks.on_failed, dropped]() { on_failed(dropped); });
    }
    EraseBundle(call_id);
  }

  void EnterMediaReady(Bundle& bundle) {
    if (bundle.phase == CallMediaBundlePhase::MediaReady) {
      return;
    }
    if (!bundle.control_ready || !bundle.active.media_bound) {
      return;
    }
    bundle.phase = CallMediaBundlePhase::MediaReady;
    bundle.active.last_rx = NowMs();
    if (bundle.callbacks.on_connected) {
      pending_user_cbs.push_back(bundle.callbacks.on_connected);
    }
    FinishBundle(bundle, {});
  }

  void TryEnterMediaReady(Bundle& bundle) { EnterMediaReady(bundle); }

  /**
   * Waits on the channel's own link (by handle): a direct and a relayed link to one peer coexist. `deadline_ms`
   * is on the timer clock; amp takes one on its own, so the time left carries over, not the instant.
   */
  void ScheduleWhenChannelOpen(const pp::amp::LinkHandle link, const uint32_t channel_id, const int64_t deadline_ms,
                               std::function<void(bool open)> done) {
    if (!runtime || !link.valid()) {
      done(false);
      return;
    }
    const int64_t remaining_ms = std::max<int64_t>(0, deadline_ms - NowMs());
    const int64_t amp_deadline_ms = runtime->GetEndpoint().GetClock().NowMs() + remaining_ms;
    runtime->Links().WhenChannelOpenOnLink(link, channel_id, amp_deadline_ms, std::move(done));
  }

  pp::amp::PeerLink* LiveLink(const pp::amp::LinkHandle handle) const {
    pp::amp::PeerLink* link = nullptr;
    if (runtime && handle.valid()) {
      (void)runtime->Links().WithLiveLink(handle, [&](pp::amp::PeerLink& live) { link = &live; });
    }
    return link;
  }

  /** What one io tick found due; acted on bundle by bundle, each under its own lock (TickDeadlines). */
  struct DueLegs {
    std::vector<std::string> timed_out;
    std::vector<std::string> link_lost;
    std::vector<std::string> reconnect_expired;
    std::vector<std::string> stale_placeholders;
  };

  /** IO tick: every leg's deadlines and (live calls) paths, on the timer clock. */
  void TickDeadlines() {
    const int64_t now = NowMs();
    DueLegs due;
    {
      CallbackLock lock(*this);
      for (auto& [call_id, bundle] : bundles) {
        if (bundle) {
          SweepBundle(call_id, *bundle, now, due);
        }
      }
    }
    ActOnDueLegs(due);
  }

  /** Under `mu`: tick a live call's paths, and note what is due for `call_id`. */
  void SweepBundle(const std::string& call_id, Bundle& bundle, const int64_t now, DueLegs& due) {
    if (IsPendingCallId(call_id)) {
      // An inbound control channel that never said hello / migrate within its deadline.
      if (Reached(bundle.deadline, now)) {
        due.stale_placeholders.push_back(call_id);
      }
      return;
    }
    if (bundle.phase == CallMediaBundlePhase::Idle || bundle.phase == CallMediaBundlePhase::Closing) {
      return;
    }
    // k3/k4 paths first: a lost active link fails over to the standby, or waits for a new
    // path (reconnect window), before it counts as lost.
    if (bundle.phase == CallMediaBundlePhase::MediaReady) {
      TickPaths(bundle, now);
      if (bundle.Reconnecting()) {
        if (Reached(bundle.path_lost_notify_at, now)) {
          CallMediaLegLog().info << "CallMediaLeg quiet rebind did not land call_id=" << call_id;
          NotifyPathLost(bundle);
        }
        if (Reached(bundle.reconnect_deadline, now)) {
          due.reconnect_expired.push_back(call_id);
        }
        return;
      }
    }
    // PeerLink drop leaves ChannelSession mux_ dangling — tear down before L4 touches it.
    // Do not treat Handshaking as lost (FindLink still present until DropLink).
    // OutboundHello may not have FindLink yet while EnsureAssociation starts — prefer the
    // connect deadline over peer-link-lost (avoids racing TearDown vs dial).
    if (PeerLinkMissing(bundle)) {
      const bool outbound_dialing = bundle.phase == CallMediaBundlePhase::OutboundHello &&
                                    runtime->Links().GetLinkSnapshot(bundle.params.peer_key).has_endpoint;
      if (!outbound_dialing) {
        due.link_lost.push_back(call_id);
        return;
      }
    }
    if (!bundle.finished && Reached(bundle.deadline, now) && bundle.phase != CallMediaBundlePhase::MediaReady) {
      due.timed_out.push_back(call_id);
    }
  }

  void ActOnDueLegs(const DueLegs& due) {
    for (const auto& call_id : due.stale_placeholders) {
      CallbackLock lock(*this);
      EraseBundle(call_id);
    }
    for (const auto& call_id : due.reconnect_expired) {
      CallbackLock lock(*this);
      if (auto* bundle = FindByCallId(call_id); bundle && bundle->Reconnecting()) {
        CallMediaLegLog().warning << "CallMediaLeg reconnect window expired call_id=" << call_id;
        // Reported up as a dropped call (TearDownBundle: the leg had connected).
        TearDownBundle(*bundle, /*finish_with_abort=*/false, /*notify_failed=*/true,
                       Fail(CallMediaErr::Closed, "amp call-media: no path within the reconnect window"));
      }
    }
    for (const auto& call_id : due.link_lost) {
      CallbackLock lock(*this);
      auto* bundle = FindByCallId(call_id);
      if (bundle && CallMediaBundlePhaseIsActive(bundle->phase)) {
        TearDownBundle(*bundle, /*finish_with_abort=*/false, /*notify_failed=*/true,
                       Fail(CallMediaErr::Closed, "amp call-media: peer link lost"));
      }
    }
    for (const auto& call_id : due.timed_out) {
      CallbackLock lock(*this);
      auto* bundle = FindByCallId(call_id);
      if (!bundle || bundle->finished) {
        continue;
      }
      CallMediaLegLog().info << "CallMediaLeg timeout call_id=" << call_id << " peer=" << bundle->params.peer_key
                             << " phase=" << BundlePhaseName(bundle->phase)
                             << " role=" << (bundle->offerer ? "offerer" : "answerer");
      TearDownBundle(*bundle, /*finish_with_abort=*/false, /*notify_failed=*/false,
                     Fail(CallMediaErr::Timeout, "amp call-media connect timed out"));
    }
  }

  /**
   * A channel's close callback runs on whichever thread drove it: a media send that hits a dead
   * channel closes it on the sender's thread. Close handling takes `mu` and then the link manager's
   * lock — the IO pump takes them the other way round — so it always runs on the IO strand.
   */
  void PostChannelClosed(const std::string& call_id, const CallMediaChannelRole role,
                         const std::shared_ptr<pp::amp::ChannelSession>& session, const char* reason) {
    PostIo([this, self = shared_from_this(), call_id, role, session, why = std::string(reason ? reason : "")]() {
      OnChannelClosed(call_id, role, session, why.c_str());
    });
  }

  static CallMediaPathSlot SlotOf(const Bundle& bundle, const Path* path) {
    if (bundle.candidate && path == &*bundle.candidate) {
      return CallMediaPathSlot::Candidate;
    }
    if (bundle.retiring && path == &*bundle.retiring) {
      return CallMediaPathSlot::Retiring;
    }
    if (bundle.standby && path == &*bundle.standby) {
      return CallMediaPathSlot::Standby;
    }
    return CallMediaPathSlot::Active;
  }

  void OnChannelClosed(const std::string& /*call_id*/, const CallMediaChannelRole role,
                       const std::shared_ptr<pp::amp::ChannelSession>& session, const char* reason) {
    CallbackLock lock(*this);
    auto [bundle, path] = FindPathOwner(role, session.get());
    if (!bundle) {
      return;
    }
    CallMediaChannelCloseInput in;
    in.placeholder = IsPendingCallId(bundle->call_id);
    in.slot = SlotOf(*bundle, path);
    in.phase = bundle->phase;
    in.role = role;
    in.local_cancel = bundle->local_cancel;
    in.remote_terminal = IsRemoteTerminalReason(reason);
    const std::string why = reason ? reason : "";
    switch (const CallMediaChannelCloseAction action = RouteCallMediaChannelClose(in)) {
      case CallMediaChannelCloseAction::DropPlaceholder:
        EraseBundle(bundle->call_id);
        return;
      case CallMediaChannelCloseAction::AbandonCandidate:
        AbandonMigrationLinkLost(*bundle, "candidate path channel closed (" + why + ")");
        return;
      case CallMediaChannelCloseAction::DropRetiring:
        DropPath(*bundle, *bundle->retiring);
        bundle->retiring.reset();
        return;
      case CallMediaChannelCloseAction::DropStandby:
        CallMediaLegLog().info << "CallMediaLeg standby path closed call_id=" << bundle->call_id << " reason=" << why;
        DropPath(*bundle, *bundle->standby);
        bundle->standby.reset();
        return;
      case CallMediaChannelCloseAction::ActivePathClosed:
        OnActivePathClosed(*bundle, role, reason);
        return;
      case CallMediaChannelCloseAction::DropInboundControl:
        DropRole(*bundle, CallMediaChannelRole::InboundControl);
        return;
      case CallMediaChannelCloseAction::Ignore:
        return;
      case CallMediaChannelCloseAction::TearDownQuietly:
      case CallMediaChannelCloseAction::TearDownReported: {
        const std::string message = "call-media stream closed (" + (why.empty() ? std::string("unknown") : why) + ")";
        // The peer closing or resetting the stream is a clean end (the bridge keeps a call the hop carries).
        TearDownBundle(*bundle, /*finish_with_abort=*/false, action == CallMediaChannelCloseAction::TearDownReported,
                       Fail(in.remote_terminal ? CallMediaErr::StreamClosed : CallMediaErr::Closed, message));
        return;
      }
    }
  }

  /** K014 input for the active path of `bundle` losing a channel in `role`. */
  CallMediaActiveCloseInput ActiveCloseInput(const Bundle& bundle, const CallMediaChannelRole role,
                                             const bool remote_close) const {
    CallMediaActiveCloseInput in;
    in.role = role;
    in.remote_close = remote_close;
    in.control_open = bundle.active.outbound_control || bundle.active.inbound_control;
    in.retiring_alive = bundle.retiring && !PathLinkMissing(bundle, *bundle.retiring);
    in.standby_alive = bundle.standby && !PathLinkMissing(bundle, *bundle.standby);
    return in;
  }

  /** K014: one of a live call's active-path channels closed, not by this end (DecideCallMediaActiveClose). */
  void OnActivePathClosed(Bundle& bundle, const CallMediaChannelRole role, const char* reason) {
    const std::string why = std::string("active path closed (") + (reason ? reason : "") + ")";
    const CallMediaActiveCloseAction action =
        DecideCallMediaActiveClose(ActiveCloseInput(bundle, role, IsRemoteTerminalReason(reason)));
    if (action == CallMediaActiveCloseAction::AwaitControl) {
      DropPathRole(bundle, bundle.active, CallMediaChannelRole::Media);
      bundle.bye_await_deadline = NowMs() + kCallMediaByeAwaitMs;
      CallMediaLegLog().info << "CallMediaLeg media channel closed by the peer call_id=" << bundle.call_id
                             << " — waiting " << kCallMediaByeAwaitMs << "ms for its control channel";
      return;
    }
    LoseActivePath(bundle, action, why);
  }

  /** The active path is gone: fall back, fail over, or wait for a new path (never the call's end). */
  void LoseActivePath(Bundle& bundle, const CallMediaActiveCloseAction action, const std::string& why) {
    bundle.bye_await_deadline = {};
    switch (action) {
      case CallMediaActiveCloseAction::FallBackToRetiring:
        FallBackToRetiring(bundle, why);
        return;
      case CallMediaActiveCloseAction::FailOverToStandby:
        FailOverToStandby(bundle, why);
        // A path whose channel closed is no standby (FailOverToStandby keeps a merely silent one).
        if (bundle.standby) {
          DropPath(bundle, *bundle.standby);
          bundle.standby.reset();
        }
        return;
      case CallMediaActiveCloseAction::AwaitControl:
      case CallMediaActiveCloseAction::PathLost:
        EnterPathLost(bundle, why);
        return;
    }
  }

  /** IO tick: the peer closed the active media channel and its control channel said nothing since. */
  void MaybeEndByeAwait(Bundle& bundle, const int64_t now) {
    if (!Reached(bundle.bye_await_deadline, now)) {
      return;
    }
    bundle.bye_await_deadline = {};
    if (bundle.active.media || bundle.Reconnecting()) {
      return; // a migration replaced the path meanwhile
    }
    const auto in = ActiveCloseInput(bundle, CallMediaChannelRole::Media, /*remote_close=*/false);
    LoseActivePath(bundle, DecideCallMediaActiveClose(in), "active media channel closed, no bye");
  }

  /** K014: this end ended the call — `bye` on the active path's control channel, ahead of its close. */
  void SayBye(Bundle& bundle) {
    if (bundle.phase != CallMediaBundlePhase::MediaReady || bundle.Reconnecting() || !MuxAliveForBundle(bundle)) {
      return; // nothing live to say it on: the peer hears it from call_leave
    }
    auto& control = bundle.active.outbound_control ? bundle.active.outbound_control : bundle.active.inbound_control;
    if (!control) {
      return;
    }
    const bool sent = control->EnqueueOutbound(Utf8Body(EncodeCallMediaBye()));
    CallMediaLegLog().info << "CallMediaLeg bye call_id=" << bundle.call_id << " sent=" << (sent ? 1 : 0);
  }

  /** K014: the peer ended the call. The leg goes now; its call's end comes on the control lane. */
  void HandleBye(const pp::amp::ChannelSession* session) {
    CallbackLock lock(*this);
    auto [bundle, path] = FindControlOwner(session);
    if (!bundle || IsPendingCallId(bundle->call_id) || bundle->phase != CallMediaBundlePhase::MediaReady ||
        bundle->local_cancel) {
      return;
    }
    CallMediaLegLog().info << "CallMediaLeg peer ended the call (bye) call_id=" << bundle->call_id;
    if (bundle->callbacks.on_remote_ended) {
      pending_user_cbs.push_back(bundle->callbacks.on_remote_ended);
    }
    TearDownBundle(*bundle, /*finish_with_abort=*/false, /*notify_failed=*/false,
                   Fail(CallMediaErr::StreamClosed, "amp call-media: the peer ended the call (bye)"));
  }

  void OpenMediaOutbound(Bundle& bundle) {
    pp::amp::PeerLink* link = ResolveLink(bundle);
    if (!link || !link->Mux()) {
      TearDownBundle(bundle, false, false,
                     Fail(CallMediaErr::ChannelFailed, "amp call-media: no link for media channel"));
      return;
    }
    auto channel_id = link->Mux()->OpenOutbound(kCallMediaDirectProtocolId, pp::amp::CallMediaChannelPolicy());
    if (!channel_id) {
      TearDownBundle(bundle, false, false, Fail(CallMediaErr::ChannelFailed, channel_id.error().message));
      return;
    }
    const auto call_id = bundle.call_id;
    const auto leg_id = bundle.leg_id;
    const int64_t deadline = bundle.deadline.value_or(NowMs());
    ScheduleWhenChannelOpen(
        link->Handle(), *channel_id, deadline,
        [this, self = shared_from_this(), call_id, leg_id, channel_id = *channel_id](const bool open) {
          CallbackLock lock(*this);
          auto* bundle = FindByCallId(call_id);
          if (!bundle || bundle->leg_id.value != leg_id.value) {
            return;
          }
          if (!open) {
            if (bundle->phase == CallMediaBundlePhase::OutboundHello ||
                bundle->phase == CallMediaBundlePhase::AwaitingMedia) {
              TearDownBundle(*bundle, false, false,
                             Fail(CallMediaErr::ChannelFailed, "amp call-media: media channel open failed"));
            }
            return;
          }
          auto* resolved = ResolveLink(*bundle);
          if (!resolved) {
            TearDownBundle(*bundle, false, false, Fail(CallMediaErr::Closed, "amp call-media: peer link missing"));
            return;
          }
          BindMediaChannel(*bundle, *resolved, channel_id);
          TryEnterMediaReady(*bundle);
        });
  }

  void BindControlChannel(Bundle& bundle, pp::amp::PeerLink& link, const uint32_t channel_id,
                          const CallMediaChannelRole role) {
    BindControlChannel(bundle, bundle.active, link, channel_id, role);
  }

  void BindControlChannel(Bundle& bundle, Path& path, pp::amp::PeerLink& link, const uint32_t channel_id,
                          const CallMediaChannelRole role) {
    NoteBoundLink(bundle, path, link);
    auto channel_session = std::make_shared<pp::amp::ChannelSession>();
    const std::string call_id = bundle.call_id;
    channel_session->Bind(
        *link.Mux(), channel_id, pp::amp::CallMediaControlChannelPolicy(),
        [this, self = shared_from_this(), call_id, role, channel_session](Roe<std::vector<uint8_t>> frame) {
          if (!frame) {
            return false;
          }
          const std::string json_utf8(frame->begin(), frame->end());
          HandleControlJson(call_id, role, channel_session, json_utf8);
          return true;
        },
        [this, self = shared_from_this(), call_id, role, channel_session](const char* reason) {
          PostChannelClosed(call_id, role, channel_session, reason);
        });
    IndexChannel(channel_id, call_id, role);
    if (role == CallMediaChannelRole::OutboundControl) {
      path.outbound_control = std::move(channel_session);
    } else {
      path.inbound_control = std::move(channel_session);
    }
  }

  void BindMediaChannel(Bundle& bundle, pp::amp::PeerLink& link, const uint32_t channel_id) {
    BindMediaChannel(bundle, bundle.active, link, channel_id);
  }

  void BindMediaChannel(Bundle& bundle, Path& path, pp::amp::PeerLink& link, const uint32_t channel_id) {
    NoteBoundLink(bundle, path, link);
    auto channel_session = std::make_shared<pp::amp::ChannelSession>();
    const std::string call_id = bundle.call_id;
    std::weak_ptr<pp::amp::ChannelSession> weak_session = channel_session;
    channel_session->Bind(
        *link.Mux(), channel_id, pp::amp::CallMediaChannelPolicy(),
        [this, self = shared_from_this(), call_id, weak_session](Roe<std::vector<uint8_t>> frame) {
          if (!frame) {
            return false;
          }
          return HandleMediaBody(call_id, weak_session.lock().get(), *frame);
        },
        [this, self = shared_from_this(), call_id, channel_session](const char* reason) {
          PostChannelClosed(call_id, CallMediaChannelRole::Media, channel_session, reason);
        });
    IndexChannel(channel_id, call_id, CallMediaChannelRole::Media);
    path.media = std::move(channel_session);
    path.media_bound = true;
  }

  bool HandleMediaBody(const std::string& call_id, const pp::amp::ChannelSession* from,
                       const std::vector<uint8_t>& frame) {
    CallMediaDirectCallbacks cbs;
    CallMediaDirectConnectParams params;
    {
      CallbackLock lock(*this);
      auto* bundle = FindByCallId(call_id);
      if (!bundle || bundle->phase != CallMediaBundlePhase::MediaReady) {
        return true;
      }
      cbs = bundle->callbacks;
      params = bundle->params;
    }
    auto decoded = mesh::DecodeMediaDataFrame(frame);
    if (!decoded) {
      return true;
    }
    auto plain =
        mesh::OpenMediaFrame(params.media_key, CallMediaDirectContext(params.call_id), params.media_epoch, *decoded);
    if (!plain) {
      return true;
    }
    decoded->payload = std::move(*plain);
    {
      CallbackLock lock(*this);
      auto* bundle = FindByCallId(call_id);
      if (!bundle) {
        return true;
      }
      if (from && bundle->active.media.get() == from) {
        bundle->rx_since_switch = true;
      }
      if (Path* path = PathOwningMedia(*bundle, from)) {
        path->last_rx = NowMs();
      }
      if (!bundle->rx_seq[static_cast<uint8_t>(decoded->channel_id)].Accept(decoded->seq)) {
        return true; // the same frame over the other path
      }
    }
    const auto channel = static_cast<uint8_t>(decoded->channel_id);
    if (cbs.on_media) {
      const CallMediaFrameInfo info{
          .seq = decoded->seq, .mark = decoded->mark, .capture_ts = decoded->capture_ts, .instance = decoded->instance};
      cbs.on_media(channel, info, decoded->payload);
    } else if (channel == mesh::kMediaChannelAudio && cbs.on_audio) {
      cbs.on_audio(decoded->payload);
    }
    return true;
  }

  Bundle* FindByInboundSession(const std::shared_ptr<pp::amp::ChannelSession>& session) {
    for (auto& [_, bundle] : bundles) {
      if (bundle && bundle->active.inbound_control == session) {
        return bundle.get();
      }
    }
    return nullptr;
  }

  void RekeyPendingToCallId(Bundle& pending, const std::string& call_id) {
    if (pending.call_id == call_id) {
      return;
    }
    auto node = bundles.extract(pending.call_id);
    if (!node) {
      return;
    }
    node.key() = call_id;
    node.mapped()->call_id = call_id;
    if (node.mapped()->active.inbound_control) {
      IndexChannel(node.mapped()->active.inbound_control->ChannelId(), call_id, CallMediaChannelRole::InboundControl);
    }
    bundles.insert(std::move(node));
  }

  void HandleControlJson(const std::string& known_call_id, const CallMediaChannelRole role,
                         const std::shared_ptr<pp::amp::ChannelSession>& channel_session,
                         const std::string& json_utf8) {
    const auto parsed = DecodeCallMediaControl(json_utf8);
    if (!parsed) {
      return;
    }
    const CallMediaControlType type = parsed->type;
    {
      // k4: anything on a path's control channel proves the path alive; `hb` only does that.
      CallbackLock lock(*this);
      auto [bundle, path] = FindControlOwner(channel_session.get());
      if (path) {
        path->last_rx = NowMs();
      }
      if (type == CallMediaControlType::Heartbeat) {
        if (bundle) {
          bundle->peer_heartbeats = true;
          // The peer's active-path heartbeat on our standby: it moved there — follow (both ends then
          // agree without waiting out their own silence timers).
          if (parsed->active && bundle->standby && path == &*bundle->standby &&
              bundle->phase == CallMediaBundlePhase::MediaReady && !bundle->candidate && !bundle->retiring) {
            FailOverToStandby(*bundle, "peer moved to this path");
          }
        }
        return;
      }
    }
    if (type == CallMediaControlType::Hello) {
      HandleInboundHello(channel_session, *parsed);
      return;
    }
    if (type == CallMediaControlType::HelloAck) {
      HandleHelloAck(known_call_id, role, *parsed);
      return;
    }
    // k3 path migration: routed by the channel, not the call id captured at bind (the responder's
    // candidate channel was bound as a placeholder).
    if (type == CallMediaControlType::Migrate || type == CallMediaControlType::PathAdd) {
      if (!ignore_migrate_for_test.load(std::memory_order_relaxed)) {
        HandleMigrate(channel_session, *parsed, /*standby_only=*/type == CallMediaControlType::PathAdd);
      }
    } else if (type == CallMediaControlType::MigrateAck) {
      HandleMigrateAck(channel_session.get(), *parsed);
    } else if (type == CallMediaControlType::PathRelease) {
      HandlePathRelease(channel_session, *parsed);
    } else if (type == CallMediaControlType::PathReleaseAck) {
      HandlePathReleaseAck(channel_session.get(), *parsed);
    } else if (type == CallMediaControlType::Bye) {
      HandleBye(channel_session.get());
    }
  }

  // ---- k3 make-before-break migration --------------------------------------------------------

  /** Initiator: open a candidate path for `leg_id` on `target` (a Connected link to the peer). */
  void BeginMigration(const CallMediaLegId leg_id, const pp::amp::LinkHandle target, LegFinished done) {
    CallbackLock lock(*this);
    BeginMigrationLocked(leg_id, target, std::move(done));
  }

  void BeginMigrationLocked(const CallMediaLegId leg_id, const pp::amp::LinkHandle target, LegFinished done,
                            const bool standby_only = false) {
    const auto fail = [&](const std::string& why) {
      if (done) {
        pending_user_cbs.push_back([done = std::move(done), why]() { done(Error("call-media migrate: " + why)); });
      }
    };
    Bundle* bundle = FindByLegId(leg_id);
    if (!bundle || bundle->phase != CallMediaBundlePhase::MediaReady) {
      return fail("no live call");
    }
    if (bundle->candidate || bundle->retiring || bundle->migration) {
      return fail("migration in progress");
    }
    pp::amp::PeerLink* link = nullptr;
    (void)runtime->Links().WithLiveLink(target, [&](pp::amp::PeerLink& live) { link = &live; });
    if (!link || !link->Mux() || link->Phase() != pp::amp::PeerLinkPhase::Connected) {
      return fail("candidate link not connected");
    }
    if (link->Mux() == bundle->active.mux) {
      if (done) {
        pending_user_cbs.push_back([done = std::move(done)]() {
          done(Error(static_cast<int32_t>(CallMediaErr::AlreadyOnLink), "call-media migrate: already on that link"));
        });
      }
      return;
    }
    if (standby_only && bundle->standby) {
      return fail("the call already has a standby");
    }
    if (bundle->standby && link->Mux() == bundle->standby->mux) {
      DropPath(*bundle, *bundle->standby); // fresh channels on that link replace the warm ones
      bundle->standby.reset();
    }
    auto channel = link->Mux()->OpenOutbound(kCallMediaDirectProtocolId, pp::amp::CallMediaControlChannelPolicy());
    if (!channel) {
      return fail(channel.error().message);
    }
    Path candidate;
    NotePathLink(candidate, *link);
    candidate.gen = bundle->active.gen + 1;
    bundle->candidate = std::move(candidate);
    Bundle::Migration migration;
    migration.initiator = true;
    migration.deadline = NowMs() + migrate_timeout_ms;
    migration.pending_control = *channel;
    migration.done = std::move(done);
    migration.standby_only = standby_only;
    bundle->migration = std::move(migration);
    CallMediaLegLog().info << "CallMediaLeg " << (standby_only ? "standby add" : "migrate")
                           << " start call_id=" << bundle->call_id << " path_gen=" << bundle->candidate->gen
                           << " to=" << (bundle->candidate->kind == CallMediaLinkKind::Relayed ? "relayed" : "direct");
  }

  /**
   * The candidate's link went away (a punched link lost the dual-dial election): it cannot be tried
   * again, so the auto-migrate backoff must not keep the driver off the link that won (an unused
   * cold link lives only ~5 s).
   */
  void AbandonMigrationLinkLost(Bundle& bundle, const std::string& why) {
    bundle.next_auto_migrate = {};
    AbandonMigration(bundle, why);
  }

  /** Drop the candidate path; the call stays on its active path. */
  void AbandonMigration(Bundle& bundle, const std::string& why) {
    CallMediaLegLog().info << "CallMediaLeg migrate abandoned call_id=" << bundle.call_id << " reason=" << why;
    if (bundle.candidate) {
      DropPath(bundle, *bundle.candidate);
      bundle.candidate.reset();
    }
    if (bundle.migration) {
      if (bundle.migration->done) {
        pending_user_cbs.push_back(
            [done = std::move(bundle.migration->done), why]() { done(Error("call-media migrate: " + why)); });
      }
      bundle.migration.reset();
    }
  }

  /** The candidate's media flows: a migration switches onto it, a `path_add` keeps it as standby. */
  void CompleteCandidate(Bundle& bundle) {
    if (bundle.migration && bundle.migration->standby_only) {
      AdoptCandidateAsStandby(bundle);
    } else {
      SwitchToCandidate(bundle);
    }
  }

  /** k6 (K003): the added path becomes the call's warm standby; TX stays where it is. */
  void AdoptCandidateAsStandby(Bundle& bundle) {
    LegFinished done;
    if (bundle.migration) {
      done = std::move(bundle.migration->done);
      bundle.migration.reset();
    }
    Path added = std::move(*bundle.candidate);
    bundle.candidate.reset();
    added.last_rx = NowMs();
    if (bundle.standby) {
      DropPath(bundle, *bundle.standby);
    }
    CallMediaLegLog().info << "CallMediaLeg standby added call_id=" << bundle.call_id << " path_gen=" << added.gen
                           << " path=" << (added.kind == CallMediaLinkKind::Relayed ? "relayed" : "direct");
    bundle.standby = std::move(added);
    if (done) {
      pending_user_cbs.push_back([done = std::move(done)]() { done(Roe<void>()); });
    }
  }

  /** Standby → active, active → retiring. TX follows at once; RX already accepts either path. */
  void SwitchToCandidate(Bundle& bundle) {
    const bool drove = bundle.migration && bundle.migration->initiator;
    LegFinished done;
    if (bundle.migration) {
      done = std::move(bundle.migration->done);
      bundle.migration.reset();
    }
    if (bundle.Reconnecting()) {
      // The active path is the lost one's empty placeholder: nothing to drain or release. Unbound,
      // it would even resolve to the new link by alias and pass for a live standby.
      CallMediaLegLog().info << "CallMediaLeg reconnected call_id=" << bundle.call_id
                             << (bundle.path_lost_notify_at ? " (quiet rebind)" : "");
      bundle.reconnect_deadline = {};
      bundle.path_lost_notify_at = {};
      bundle.retiring.reset();
    } else {
      bundle.retiring = std::move(bundle.active);
    }
    bundle.active = std::move(*bundle.candidate);
    bundle.candidate.reset();
    bundle.active.last_rx = NowMs();
    if (bundle.retiring && bundle.active.kind == CallMediaLinkKind::Relayed &&
        bundle.retiring->kind == CallMediaLinkKind::Direct) {
      bundle.left_direct = bundle.retiring->link;
    }
    bundle.drove_switch = drove;
    bundle.switched_at = NowMs();
    bundle.rx_since_switch = false;
    bundle.release_sent = false;
    CallMediaLegLog().info << "CallMediaLeg migrate switched call_id=" << bundle.call_id
                           << " path_gen=" << bundle.active.gen
                           << " path=" << (bundle.active.kind == CallMediaLinkKind::Relayed ? "relayed" : "direct")
                           << " driver=" << (drove ? 1 : 0);
    if (bundle.callbacks.on_path_changed) {
      pending_user_cbs.push_back([cb = bundle.callbacks.on_path_changed, kind = bundle.active.kind]() { cb(kind); });
    }
    if (done) {
      pending_user_cbs.push_back([done = std::move(done)]() { done(Roe<void>()); });
    }
  }

  /** Responder: a `migrate` on a new control channel (bound as a placeholder bundle). */
  void HandleMigrate(const std::shared_ptr<pp::amp::ChannelSession>& session, const CallMediaControl& msg,
                     const bool standby_only) {
    CallbackLock lock(*this);
    Bundle* holder = FindByInboundSession(session);
    if (!holder || !IsPendingCallId(holder->call_id)) {
      return;
    }
    const std::string& call_id = msg.call_id;
    const uint32_t gen = msg.path_gen;
    const uint32_t epoch = msg.media_epoch;
    const auto reject = [&](const char* why) {
      CallMediaLegLog().info << "CallMediaLeg migrate reject call_id=" << call_id << " reason=" << why;
      (void)session->EnqueueOutbound(Utf8Body(EncodeCallMediaMigrateAck(false, gen, why)));
      EraseBundle(holder->call_id);
    };
    Bundle* target = FindByCallId(call_id);
    if (!target || target->phase != CallMediaBundlePhase::MediaReady) {
      return reject("no live call");
    }
    if (epoch != target->params.media_epoch) {
      return reject("media_epoch");
    }
    if (target->retiring || (target->migration && !target->migration->initiator)) {
      return reject("busy");
    }
    if (gen != target->active.gen + 1) {
      return reject("path_gen");
    }
    pp::amp::PeerLink* link = ResolvePathLink(*holder, holder->active);
    if (!link) {
      return reject("link gone");
    }
    if (link->Mux() == target->active.mux) {
      return reject("same path");
    }
    if (standby_only && target->standby) {
      return reject("standby present");
    }
    if (target->migration && target->migration->initiator) {
      // Both ends started a migration at once: the glare winner's goes ahead (offerer, then PeerId).
      if (LocalWinsForBundle(*target, *link)) {
        return reject("busy");
      }
      AbandonMigration(*target, "yielded to the peer's migration");
    }
    Path candidate = std::move(holder->active);
    holder->active = Path{};
    EraseBundle(holder->call_id); // the placeholder only: its channel now belongs to the call
    candidate.gen = gen;
    IndexChannel(candidate.inbound_control->ChannelId(), call_id, CallMediaChannelRole::InboundControl);
    target->candidate = std::move(candidate);
    Bundle::Migration migration;
    migration.initiator = false;
    migration.deadline = NowMs() + kCallMediaMigrateTimeoutMs;
    migration.standby_only = standby_only;
    target->migration = std::move(migration);
    (void)session->EnqueueOutbound(Utf8Body(EncodeCallMediaMigrateAck(true, gen)));
    CallMediaLegLog().info << "CallMediaLeg migrate accept call_id=" << call_id << " path_gen=" << gen;
  }

  /** Initiator: the responder's answer on the candidate control channel. */
  void HandleMigrateAck(const pp::amp::ChannelSession* session, const CallMediaControl& msg) {
    CallbackLock lock(*this);
    auto [bundle, path] = FindControlOwner(session);
    if (!bundle || !bundle->candidate || path != &*bundle->candidate || !bundle->migration ||
        !bundle->migration->initiator) {
      return;
    }
    if (!msg.ok) {
      return AbandonMigration(*bundle, "peer refused (" + msg.error + ")");
    }
    pp::amp::PeerLink* link = ResolvePathLink(*bundle, *bundle->candidate);
    if (!link || !link->Mux()) {
      return AbandonMigration(*bundle, "candidate link lost");
    }
    auto media = link->Mux()->OpenOutbound(kCallMediaDirectProtocolId, pp::amp::CallMediaChannelPolicy());
    if (!media) {
      return AbandonMigration(*bundle, media.error().message);
    }
    bundle->migration->pending_media = *media;
  }

  /** Responder: the driver releases the old path. */
  void HandlePathRelease(const std::shared_ptr<pp::amp::ChannelSession>& session, const CallMediaControl& msg) {
    CallbackLock lock(*this);
    auto [bundle, path] = FindControlOwner(session.get());
    if (!bundle || path != &bundle->active) {
      return;
    }
    const uint32_t gen = msg.path_gen;
    if (bundle->retiring && bundle->retiring->gen == gen) {
      KeepRetiringAsStandby(*bundle);
    }
    (void)session->EnqueueOutbound(Utf8Body(EncodeCallMediaPathRelease(/*ack=*/true, gen)));
  }

  /** Initiator: the release is acknowledged — close the old path. */
  void HandlePathReleaseAck(const pp::amp::ChannelSession* session, const CallMediaControl& msg) {
    CallbackLock lock(*this);
    auto [bundle, path] = FindControlOwner(session);
    if (!bundle || path != &bundle->active || !bundle->retiring) {
      return;
    }
    const uint32_t gen = msg.path_gen;
    if (bundle->retiring->gen == gen) {
      KeepRetiringAsStandby(*bundle);
    }
  }

  /**
   * k4 (K002): the released path stays as the call's warm standby — channels bound, slow heartbeat —
   * rather than closing. One standby; a relayed one is preferred (it survives NAT / network changes).
   */
  void KeepRetiringAsStandby(Bundle& bundle) {
    Path released = std::move(*bundle.retiring);
    bundle.retiring.reset();
    const bool keep =
        !PathLinkMissing(bundle, released) && (!bundle.standby || (released.kind == CallMediaLinkKind::Relayed &&
                                                                   bundle.standby->kind != CallMediaLinkKind::Relayed));
    if (!keep) {
      DropPath(bundle, released);
      CallMediaLegLog().info << "CallMediaLeg path released call_id=" << bundle.call_id << " path_gen=" << released.gen;
      return;
    }
    if (bundle.standby) {
      DropPath(bundle, *bundle.standby);
    }
    released.last_rx = NowMs();
    CallMediaLegLog().info << "CallMediaLeg path released to standby call_id=" << bundle.call_id
                           << " path_gen=" << released.gen
                           << " path=" << (released.kind == CallMediaLinkKind::Relayed ? "relayed" : "direct");
    bundle.standby = std::move(released);
  }

  /**
   * The active path died right after a switch while the path the call left is still retiring (bound,
   * alive, not yet released): TX goes back onto it — e.g. a punched link lost to the dual-dial election
   * a moment after the call moved onto it. The peer, losing the same link, does the same.
   */
  void FallBackToRetiring(Bundle& bundle, const std::string& why) {
    Path dead = std::move(bundle.active);
    bundle.active = std::move(*bundle.retiring);
    bundle.retiring.reset();
    bundle.active.last_rx = NowMs();
    bundle.failed_over_at = NowMs();
    bundle.release_sent = false;
    // The dead link is gone, so there is nothing to ping-pong with: another direct link to the peer
    // (the dual-dial winner) may be taken at once — an unused cold link lives only ~5 s.
    bundle.next_auto_migrate = {};
    DropPath(bundle, dead);
    CallMediaLegLog().warning << "CallMediaLeg back onto the path it left call_id=" << bundle.call_id
                              << " reason=" << why << " path_gen=" << bundle.active.gen
                              << " path=" << (bundle.active.kind == CallMediaLinkKind::Relayed ? "relayed" : "direct");
    if (bundle.callbacks.on_path_changed) {
      pending_user_cbs.push_back([cb = bundle.callbacks.on_path_changed, kind = bundle.active.kind]() { cb(kind); });
    }
  }

  /** k4: TX onto the standby at once (no handshake — its channels are bound; RX takes every path). */
  void FailOverToStandby(Bundle& bundle, const std::string& why) {
    bundle.failed_over_at = NowMs();
    Path old_active = std::move(bundle.active);
    bundle.active = std::move(*bundle.standby);
    bundle.standby.reset();
    bundle.active.last_rx = NowMs();
    if (bundle.active.kind == CallMediaLinkKind::Relayed && old_active.kind == CallMediaLinkKind::Direct) {
      bundle.left_direct = old_active.link;
    }
    CallMediaLegLog().warning << "CallMediaLeg failover call_id=" << bundle.call_id << " reason=" << why
                              << " to=" << (bundle.active.kind == CallMediaLinkKind::Relayed ? "relayed" : "direct")
                              << " path_gen=" << bundle.active.gen;
    if (!PathLinkMissing(bundle, old_active)) {
      old_active.last_rx = NowMs();
      bundle.standby = std::move(old_active); // silent, not gone: it may come back
    } else {
      DropPath(bundle, old_active);
    }
    if (bundle.callbacks.on_path_changed) {
      pending_user_cbs.push_back([cb = bundle.callbacks.on_path_changed, kind = bundle.active.kind]() { cb(kind); });
    }
  }

  /**
   * k4: the call lost its last path. It stays MediaReady on a dead active path for the reconnect
   * window; a migration onto a new link (the offerer re-anchors, the answerer accepts) recovers it.
   */
  void EnterPathLost(Bundle& bundle, const std::string& why) {
    if (bundle.Reconnecting()) {
      return;
    }
    bundle.bye_await_deadline = {};
    const CallMediaLinkKind lost_kind = bundle.active.kind;
    const pp::amp::LinkHandle lost_link = bundle.active.link;
    Path lost;
    lost.gen = bundle.active.gen; // the next path is gen + 1
    DropPath(bundle, bundle.active);
    bundle.active = std::move(lost);
    bundle.reconnect_deadline = NowMs() + reconnect_window_ms;
    CallMediaLegLog().warning << "CallMediaLeg path lost call_id=" << bundle.call_id << " reason=" << why
                              << " — reconnecting (window " << reconnect_window_ms << "ms)";
    pp::amp::PeerLink* other = QuietRebindTarget(bundle, lost_kind, lost_link);
    if (!other) {
      NotifyPathLost(bundle);
      return;
    }
    // The peer is still connected on another link (e.g. the loser of a dual-dial election was the
    // one the call had bound): the driver moves the call there now and nobody hears of the loss
    // unless that fails to land within the grace.
    bundle.path_lost_notify_at = NowMs() + kCallMediaQuietRebindGraceMs;
    const bool drive = LocalWinsForBundle(bundle, *other);
    CallMediaLegLog().info << "CallMediaLeg quiet rebind call_id=" << bundle.call_id
                           << " to=" << (other->IsCarrierBacked() ? "relayed" : "direct")
                           << " drive=" << (drive ? 1 : 0) << " phase=" << BundlePhaseName(bundle.phase);
    if (drive) {
      BeginMigrationLocked(bundle.leg_id, other->Handle(), [call_id = bundle.call_id](Roe<void> moved) {
        if (!moved) {
          CallMediaLegLog().info << "CallMediaLeg quiet rebind failed call_id=" << call_id << " ("
                                 << moved.error().message << ")";
        }
      });
    }
  }

  void NotifyPathLost(Bundle& bundle) {
    bundle.path_lost_notify_at = {};
    if (bundle.callbacks.on_path_lost) {
      pending_user_cbs.push_back(bundle.callbacks.on_path_lost);
    }
  }

  /** A Connected link to the peer other than `lost_link`: the lost path's class first. */
  pp::amp::PeerLink* QuietRebindTarget(const Bundle& bundle, const CallMediaLinkKind lost_kind,
                                       const pp::amp::LinkHandle lost_link) const {
    if (!runtime || bundle.remote_peer_id.empty()) {
      return nullptr;
    }
    const auto first =
        lost_kind == CallMediaLinkKind::Relayed ? pp::amp::TransportClass::Carrier : pp::amp::TransportClass::Adp;
    const auto second =
        first == pp::amp::TransportClass::Adp ? pp::amp::TransportClass::Carrier : pp::amp::TransportClass::Adp;
    for (const auto transport : {first, second}) {
      pp::amp::PeerLink* link = runtime->Links().FindConnectedLinkByPeerId(bundle.remote_peer_id, transport);
      if (link && link->Mux() && link->Handle() != lost_link && link->Handle() != bundle.left_direct) {
        return link;
      }
    }
    return nullptr;
  }

  /** k4 heartbeat on a path's control channel (either direction), at most every `every`. */
  void MaybeHeartbeat(Path& path, const int64_t now, const int64_t every_ms, const bool active) {
    auto& control = path.outbound_control ? path.outbound_control : path.inbound_control;
    if (!control || (path.last_hb_tx && now - *path.last_hb_tx < every_ms) ||
        path.kind == silenced_kind_for_test.load(std::memory_order_relaxed)) {
      return;
    }
    path.last_hb_tx = now;
    (void)control->EnqueueOutbound(Utf8Body(EncodeCallMediaHeartbeat(active)));
  }

  /** Initiator: migrate to the peer's Connected link of `kind` (direct ADP / relay carrier). */
  void BeginMigrationToKind(const CallMediaLegId leg_id, const CallMediaLinkKind kind, LegFinished done,
                            const bool standby_only = false) {
    CallbackLock lock(*this);
    Bundle* bundle = FindByLegId(leg_id);
    pp::amp::PeerLink* link =
        bundle && !bundle->remote_peer_id.empty()
            ? runtime->Links().FindConnectedLinkByPeerId(bundle->remote_peer_id, kind == CallMediaLinkKind::Relayed
                                                                                     ? pp::amp::TransportClass::Carrier
                                                                                     : pp::amp::TransportClass::Adp)
            : nullptr;
    if (!link) {
      if (done) {
        pending_user_cbs.push_back([done = std::move(done), kind]() {
          done(Error(std::string("call-media migrate: no connected ") +
                     (kind == CallMediaLinkKind::Relayed ? "relayed" : "direct") + " link to the peer"));
        });
      }
      return;
    }
    BeginMigrationLocked(leg_id, link->Handle(), std::move(done), standby_only);
  }

  /**
   * k3: a relayed call whose peer is now reachable over a direct link (a punch landed, or it
   * dialed us) moves there — the driver starts it; the other side only answers. Never back onto
   * the direct link the call left for the relay (it had stopped delivering: TX-only escalation).
   */
  void MaybeAutoMigrate(Bundle& bundle, const int64_t now) {
    if (!auto_migrate_to_direct.load(std::memory_order_relaxed) || bundle.active.kind != CallMediaLinkKind::Relayed ||
        bundle.migration || bundle.candidate || bundle.retiring ||
        (bundle.next_auto_migrate && now < *bundle.next_auto_migrate) || bundle.remote_peer_id.empty()) {
      return;
    }
    pp::amp::PeerLink* direct =
        runtime->Links().FindConnectedLinkByPeerId(bundle.remote_peer_id, pp::amp::TransportClass::Adp);
    if (!direct || direct->Mux() == bundle.active.mux || direct->Handle() == bundle.left_direct ||
        !LocalWinsForBundle(bundle, *direct)) {
      return;
    }
    bundle.next_auto_migrate = now + kCallMediaAutoMigrateBackoffMs;
    CallMediaLegLog().info << "CallMediaLeg direct link up for relayed call_id=" << bundle.call_id << " — migrating";
    BeginMigrationLocked(bundle.leg_id, direct->Handle(), {});
  }

  /** IO tick, under `mu`: one live call's paths — bye wait, link checks, failover, heartbeats, migration, release. */
  void TickPaths(Bundle& bundle, const int64_t now) {
    MaybeEndByeAwait(bundle, now);
    if (bundle.standby && PathLinkMissing(bundle, *bundle.standby)) {
      CallMediaLegLog().info << "CallMediaLeg standby link gone call_id=" << bundle.call_id;
      DropPath(bundle, *bundle.standby);
      bundle.standby.reset();
    }
    if (bundle.retiring && !bundle.candidate && PathLinkMissing(bundle, bundle.active) &&
        !PathLinkMissing(bundle, *bundle.retiring)) {
      FallBackToRetiring(bundle, "active link lost");
    }
    if (!bundle.candidate && !bundle.retiring) {
      CheckActivePath(bundle, now);
    }
    MaybeHeartbeat(bundle.active, now, kCallMediaActiveHeartbeatMs, true);
    if (bundle.standby) {
      MaybeHeartbeat(*bundle.standby, now, kCallMediaStandbyHeartbeatMs, false);
    }
    MaybeAutoMigrate(bundle, now);
    if (bundle.migration && !TickMigration(bundle, now)) {
      return; // abandoned
    }
    if (bundle.retiring) {
      TickRetiring(bundle, now);
    }
  }

  CallMediaFailoverInput FailoverInput(const Bundle& bundle, const int64_t now) const {
    CallMediaFailoverInput in;
    in.active_link_lost = PathLinkMissing(bundle, bundle.active);
    in.active_silence_ms = MsSince(now, bundle.active.last_rx);
    in.peer_heartbeats = bundle.peer_heartbeats;
    in.have_standby = bundle.standby.has_value();
    in.standby_link_alive = bundle.standby && !PathLinkMissing(bundle, *bundle.standby);
    in.standby_silence_ms = bundle.standby ? MsSince(now, bundle.standby->last_rx) : 0;
    if (bundle.failed_over_at) {
      in.since_failover_ms = MsSince(now, bundle.failed_over_at);
    }
    in.awaiting_bye = bundle.bye_await_deadline.has_value();
    return in;
  }

  /** k4: the active path lost or silent — onto the standby, or the call has no path left. */
  void CheckActivePath(Bundle& bundle, const int64_t now) {
    const CallMediaFailoverInput in = FailoverInput(bundle, now);
    if (ShouldFailOverToStandby(in)) {
      FailOverToStandby(bundle, in.active_link_lost ? "active link lost" : "active path silent");
    } else if (!bundle.Reconnecting() && ShouldEnterPathLost(in)) {
      EnterPathLost(bundle, in.active_link_lost ? "active link lost, no standby" : "active path silent, no standby");
    }
  }

  /** k3: the candidate's link and deadline, and (initiator) its channels opening. False: abandoned. */
  bool TickMigration(Bundle& bundle, const int64_t now) {
    auto& m = *bundle.migration;
    pp::amp::PeerLink* link = bundle.candidate ? ResolvePathLink(bundle, *bundle.candidate) : nullptr;
    if (!link || !link->Mux()) {
      AbandonMigrationLinkLost(bundle, "candidate link lost");
      return false;
    }
    if (now >= m.deadline) {
      AbandonMigration(bundle, "timed out");
      return false;
    }
    if (!m.initiator) {
      return true;
    }
    if (m.pending_control != 0 && !PollCandidateControl(bundle, *link)) {
      return false;
    }
    return m.pending_media == 0 || PollCandidateMedia(bundle, *link);
  }

  /** Initiator: the candidate control channel opened — bind it and send `migrate` / `path_add`. */
  bool PollCandidateControl(Bundle& bundle, pp::amp::PeerLink& link) {
    auto& m = *bundle.migration;
    const auto state = link.Mux()->State(m.pending_control);
    if (state == pp::amp::ChannelState::Closed) {
      AbandonMigration(bundle, "candidate control channel refused");
      return false;
    }
    if (state != pp::amp::ChannelState::Open) {
      return true;
    }
    const uint32_t channel = m.pending_control;
    m.pending_control = 0;
    BindControlChannel(bundle, *bundle.candidate, link, channel, CallMediaChannelRole::OutboundControl);
    const auto& control = bundle.candidate->outbound_control;
    if (!control || !control->EnqueueOutbound(Utf8Body(EncodeCallMediaMigrate(
                        bundle.call_id, bundle.params.media_epoch, bundle.candidate->gen, m.standby_only)))) {
      AbandonMigration(bundle, "migrate send failed");
      return false;
    }
    return true;
  }

  /** Initiator: the candidate media channel opened — bind it; the candidate is complete. */
  bool PollCandidateMedia(Bundle& bundle, pp::amp::PeerLink& link) {
    auto& m = *bundle.migration;
    const auto state = link.Mux()->State(m.pending_media);
    if (state == pp::amp::ChannelState::Closed) {
      AbandonMigration(bundle, "candidate media channel refused");
      return false;
    }
    if (state == pp::amp::ChannelState::Open) {
      const uint32_t channel = m.pending_media;
      m.pending_media = 0;
      BindMediaChannel(bundle, *bundle.candidate, link, channel);
      CompleteCandidate(bundle);
    }
    return true;
  }

  /** k3 make-before-break: release (driver) or drop the path the call left. */
  void TickRetiring(Bundle& bundle, const int64_t now) {
    CallMediaRetiringInput in;
    in.link_lost = PathLinkMissing(bundle, *bundle.retiring);
    in.since_switch_ms = MsSince(now, bundle.switched_at);
    in.drove_switch = bundle.drove_switch;
    in.release_sent = bundle.release_sent;
    in.can_send = bundle.active.outbound_control != nullptr;
    in.rx_since_switch = bundle.rx_since_switch;
    switch (DecideCallMediaRetiring(in)) {
      case CallMediaRetiringAction::Drop:
        DropPath(bundle, *bundle.retiring);
        bundle.retiring.reset();
        return;
      case CallMediaRetiringAction::Keep:
        return;
      case CallMediaRetiringAction::SendRelease:
        bundle.release_sent = bundle.active.outbound_control->EnqueueOutbound(
            Utf8Body(EncodeCallMediaPathRelease(/*ack=*/false, bundle.retiring->gen)));
        return;
    }
  }

  /** A `hello` on an inbound control channel: admit it under the lock, then ask the inbound handler. */
  void HandleInboundHello(const std::shared_ptr<pp::amp::ChannelSession>& channel_session,
                          const CallMediaControl& hello) {
    if (!channel_session || hello.call_id.empty()) {
      return;
    }
    std::string peer_key;
    {
      CallbackLock lock(*this);
      const auto admitted = AdmitInboundHello(channel_session, hello);
      if (!admitted) {
        return;
      }
      peer_key = *admitted;
    }
    AskInboundHandler(channel_session, hello, peer_key);
  }

  /**
   * Under `mu`: validate the hello's channel and link, settle it against the call's existing bundle (glare),
   * adopt its channel into that bundle. The link's peer key when the leg goes on to the handler.
   */
  std::optional<std::string> AdmitInboundHello(const std::shared_ptr<pp::amp::ChannelSession>& channel_session,
                                               const CallMediaControl& hello) {
    Bundle* holder = FindByInboundSession(channel_session);
    pp::amp::PeerLink* link = holder ? ResolveLink(*holder) : nullptr;
    if (!link) {
      return std::nullopt;
    }
    Bundle* target = FindByCallId(hello.call_id);
    // PB-018: once a call's bundle is bound to a peer, a hello for it from another PeerId (anyone
    // who learned the call id can dial) neither joins it nor replaces it while it reconnects.
    // (params.peer_key is a dial alias that can move; remote_peer_id is the authenticated peer.)
    const bool from_another_peer = target && target != holder && !target->remote_peer_id.empty() &&
                                   !link->RemotePeerId().empty() && target->remote_peer_id != link->RemotePeerId();
    const bool on_placeholder = IsPendingCallId(holder->call_id);
    if (on_placeholder && target && target != holder && target->Reconnecting() && !from_another_peer) {
      // k4: a peer that lost the path the old way (tear down, redial) sends a fresh hello: take it
      // instead of waiting out the window for a migration it will never send.
      CallMediaLegLog().info << "CallMediaLeg fresh hello replaces reconnecting call_id=" << hello.call_id;
      EraseBundle(hello.call_id);
      target = nullptr;
    }
    if (on_placeholder && target && target != holder &&
        RejectHelloForExistingCall(*holder, *target, *link, channel_session, hello, from_another_peer)) {
      return std::nullopt;
    }
    target = on_placeholder ? AdoptHelloChannel(*holder, target, *link, hello) : holder;
    if (!target || !SettleHelloGlare(*target, *link, channel_session, hello)) {
      return std::nullopt;
    }
    return link->PeerKey();
  }

  /**
   * A hello on a new channel for a call that already has a bundle: decide against that bundle BEFORE
   * touching it. A rejected hello (e.g. a second hello for a live call) must answer and close only its own
   * channel — evicting the live inbound control first sent the peer a Close and failed the call. True: rejected.
   */
  bool RejectHelloForExistingCall(Bundle& holder, Bundle& target, const pp::amp::PeerLink& link,
                                  const std::shared_ptr<pp::amp::ChannelSession>& channel_session,
                                  const CallMediaControl& hello, const bool from_another_peer) {
    const auto saved_remote_offerer = target.remote_offerer;
    target.remote_offerer = hello.sender_offerer;
    CallMediaInboundHelloContext pre = InboundHelloContext(target, link, hello.call_id);
    pre.from_another_peer = from_another_peer;
    const auto decision = DecideCallMediaInboundHello(pre);
    if (decision != CallMediaInboundHelloDecision::RejectBusy &&
        decision != CallMediaInboundHelloDecision::RejectGlare &&
        decision != CallMediaInboundHelloDecision::RejectPeer) {
      return false;
    }
    target.remote_offerer = saved_remote_offerer;
    const char* reason = decision == CallMediaInboundHelloDecision::RejectBusy    ? "busy"
                         : decision == CallMediaInboundHelloDecision::RejectGlare ? "glare"
                                                                                  : "peer";
    CallMediaLegLog().info << "CallMediaLeg inbound hello reject call_id=" << hello.call_id
                           << " peer=" << link.PeerKey() << " reason=" << reason << " (existing bundle kept)";
    (void)channel_session->EnqueueOutbound(Utf8Body(EncodeCallMediaHelloAck(false, reason)));
    EraseBundle(holder.call_id); // the placeholder and its new channel only
    return true;
  }

  /** The placeholder's channel joins the call's bundle, or the placeholder becomes the call's bundle. */
  Bundle* AdoptHelloChannel(Bundle& holder, Bundle* target, const pp::amp::PeerLink& link,
                            const CallMediaControl& hello) {
    if (target && target != &holder) {
      DropRole(*target, CallMediaChannelRole::InboundControl);
      target->active.inbound_control = std::move(holder.active.inbound_control);
      if (target->params.peer_key.empty()) {
        target->params.peer_key = link.PeerKey();
      }
      if (target->active.inbound_control) {
        IndexChannel(target->active.inbound_control->ChannelId(), hello.call_id, CallMediaChannelRole::InboundControl);
      }
      EraseBundle(holder.call_id);
      return target;
    }
    RekeyPendingToCallId(holder, hello.call_id);
    target = FindByCallId(hello.call_id);
    if (target) {
      // A call born from the peer's hello: we hold the other role. (An answerer's hello can
      // reach the offerer before its own media starts; the offerer then joins this bundle.)
      target->offerer = !hello.sender_offerer;
    }
    return target;
  }

  CallMediaInboundHelloContext InboundHelloContext(const Bundle& target, const pp::amp::PeerLink& link,
                                                   const std::string& call_id) const {
    CallMediaInboundHelloContext ctx;
    ctx.phase = target.phase;
    ctx.has_outbound_control = static_cast<bool>(target.active.outbound_control);
    ctx.offerer = target.offerer;
    ctx.local_wins_glare = LocalWinsForBundle(target, link);
    ctx.other_bundle_busy = OtherBundleBusy(call_id);
    return ctx;
  }

  /** Glare against our own outbound hello: reject the inbound, or take it (yielding ours). True: taken. */
  bool SettleHelloGlare(Bundle& target, const pp::amp::PeerLink& link,
                        const std::shared_ptr<pp::amp::ChannelSession>& channel_session,
                        const CallMediaControl& hello) {
    // Record the dialer's role before deciding glare (antisymmetric winner needs both roles).
    target.remote_offerer = hello.sender_offerer;
    const auto decision = DecideCallMediaInboundHello(InboundHelloContext(target, link, hello.call_id));
    if (decision == CallMediaInboundHelloDecision::RejectBusy ||
        decision == CallMediaInboundHelloDecision::RejectGlare) {
      const bool busy = decision == CallMediaInboundHelloDecision::RejectBusy;
      CallMediaLegLog().info << "CallMediaLeg inbound hello reject call_id=" << hello.call_id
                             << " peer=" << link.PeerKey() << " reason=" << (busy ? "busy" : "glare");
      (void)channel_session->EnqueueOutbound(Utf8Body(EncodeCallMediaHelloAck(false, busy ? "busy" : "glare")));
      DropRole(target, CallMediaChannelRole::InboundControl);
      if (busy && !target.active.outbound_control && target.phase == CallMediaBundlePhase::Idle) {
        EraseBundle(target.call_id);
      }
      return false;
    }
    if (decision == CallMediaInboundHelloDecision::AcceptAndYield) {
      DropRole(target, CallMediaChannelRole::OutboundControl);
      target.control_ready = false;
    }
    target.phase = CallMediaBundlePhase::InboundHello;
    if (target.params.peer_key.empty()) {
      target.params.peer_key = link.PeerKey();
    }
    target.finished = false;
    if (!target.deadline) {
      target.deadline = NowMs() + kCallMediaConnectTimeoutMs;
    }
    CallMediaLegLog().info << "CallMediaLeg inbound hello call_id=" << hello.call_id << " peer=" << link.PeerKey()
                           << " decision="
                           << (decision == CallMediaInboundHelloDecision::AcceptAndYield ? "yield"
                               : decision == CallMediaInboundHelloDecision::Accept       ? "accept"
                                                                                         : "other")
                           << " local_offerer=" << (target.offerer ? 1 : 0);
    return true;
  }

  /**
   * The handler answers asynchronously (the calls owner waits for the media key without a thread). Asked
   * after the mux stack unwinds; the answer comes back onto IO (AckInboundHello).
   */
  void AskInboundHandler(const std::shared_ptr<pp::amp::ChannelSession>& channel_session, const CallMediaControl& hello,
                         const std::string& peer_key) {
    CallMediaDirectConnectParams params;
    params.call_id = hello.call_id;
    params.media_epoch = hello.media_epoch;
    params.offerer = hello.sender_offerer;
    params.peer_key = peer_key;
    InboundHandler handler;
    {
      CallbackLock lock(*this);
      handler = inbound;
    }
    if (!handler) {
      RejectHelloWithoutHandler(channel_session, hello.call_id);
      return;
    }
    auto answer = [this, self = shared_from_this(), channel_session, peer_key, call_id = hello.call_id](
                      CallMediaDirectConnectParams answer_params, CallMediaDirectCallbacks answer_cbs) mutable {
      PostIo([this, self, channel_session, answer_params = std::move(answer_params), answer_cbs = std::move(answer_cbs),
              peer_key, call_id]() mutable {
        AckInboundHello(channel_session, peer_key, call_id, std::move(answer_params), std::move(answer_cbs));
      });
    };
    PostIo([self = shared_from_this(), params, handler = std::move(handler), answer = std::move(answer)]() mutable {
      handler(params, std::move(answer));
    });
  }

  void RejectHelloWithoutHandler(const std::shared_ptr<pp::amp::ChannelSession>& channel_session,
                                 const std::string& call_id) {
    (void)channel_session->EnqueueOutbound(Utf8Body(EncodeCallMediaHelloAck(false, "no handler")));
    CallbackLock lock(*this);
    auto* bundle = FindByCallId(call_id);
    if (!bundle) {
      return;
    }
    DropRole(*bundle, CallMediaChannelRole::InboundControl);
    if (!bundle->active.outbound_control) {
      EraseBundle(call_id);
    } else {
      bundle->phase = CallMediaBundlePhase::OutboundHello;
    }
  }

  /** On IO: the handler's answer — `hello_ack` and await the media channel, or reject. */
  void AckInboundHello(const std::shared_ptr<pp::amp::ChannelSession>& channel_session, const std::string& peer_key,
                       const std::string& call_id, CallMediaDirectConnectParams answer_params,
                       CallMediaDirectCallbacks answer_cbs) {
    CallbackLock lock(*this);
    auto* bundle = FindByCallId(call_id);
    if (!bundle || bundle->phase != CallMediaBundlePhase::InboundHello) {
      return;
    }
    pp::amp::PeerLink* resolved = ResolveLink(*bundle);
    if (!resolved) {
      return;
    }
    if (LocalWinsForBundle(*bundle, *resolved) && bundle->active.outbound_control) {
      DropRole(*bundle, CallMediaChannelRole::InboundControl);
      bundle->phase = CallMediaBundlePhase::OutboundHello;
      return;
    }
    if (answer_params.media_key.empty() || answer_params.call_id.empty()) {
      (void)channel_session->EnqueueOutbound(Utf8Body(EncodeCallMediaHelloAck(false, "rejected")));
      TearDownBundle(*bundle, false, false, Fail(CallMediaErr::HelloRejected, "amp call-media: inbound rejected"));
      return;
    }
    if (!bundle->leg_id) {
      bundle->leg_id = CallMediaLegId{next_leg_id.fetch_add(1, std::memory_order_relaxed)};
    }
    bundle->params = std::move(answer_params);
    bundle->callbacks = std::move(answer_cbs);
    // Bridge inbound handler remaps peer_key to account: for mixer stream ids. Amp PeerLink
    // stays under mesh PeerId — keep that for ResolveLink / PeerLinkMissing (HL004 dual-SNAT).
    if (!peer_key.empty()) {
      bundle->params.peer_key = peer_key;
    }
    bundle->phase = CallMediaBundlePhase::AwaitingMedia;
    if (!channel_session->EnqueueOutbound(Utf8Body(EncodeCallMediaHelloAck(true)))) {
      TearDownBundle(*bundle, false, false, Fail(CallMediaErr::HelloRejected, "amp call-media: hello ack failed"));
      return;
    }
    bundle->control_ready = true;
    TryEnterMediaReady(*bundle);
  }

  void HandleHelloAck(const std::string& call_id, const CallMediaChannelRole role, const CallMediaControl& ack) {
    CallbackLock lock(*this);
    auto* bundle = FindByCallId(call_id);
    if (!bundle) {
      return;
    }
    CallMediaHelloAckContext ctx;
    ctx.phase = bundle->phase;
    ctx.ack_ok = ack.ok;
    ctx.from_outbound_control = role == CallMediaChannelRole::OutboundControl;
    ctx.offerer = bundle->offerer;
    ctx.local_wins_glare = [&] {
      if (auto* resolved = ResolveLink(*bundle)) {
        return LocalWinsForBundle(*bundle, *resolved);
      }
      return true;
    }();
    switch (DecideCallMediaHelloAck(ctx)) {
      case CallMediaHelloAckDecision::IgnoreStale:
        return;
      case CallMediaHelloAckDecision::YieldOutbound:
        DropRole(*bundle, CallMediaChannelRole::OutboundControl);
        bundle->control_ready = false;
        if (bundle->active.inbound_control) {
          bundle->phase = CallMediaBundlePhase::InboundHello;
        }
        return;
      case CallMediaHelloAckDecision::Fail:
        TearDownBundle(*bundle, false, false, Fail(CallMediaErr::HelloRejected, "amp call-media: hello rejected"));
        return;
      case CallMediaHelloAckDecision::ProceedToMedia:
        bundle->control_ready = true;
        bundle->phase = CallMediaBundlePhase::AwaitingMedia;
        OpenMediaOutbound(*bundle);
        return;
    }
  }

  void HandleInboundChannel(pp::amp::PeerLink& link, const uint32_t channel_id) {
    if (stopped.load(std::memory_order_acquire) || !link.Mux()) {
      return;
    }
    const auto cls = link.Mux()->Class(channel_id);
    if (cls == pp::amp::ChannelClass::RealtimeControl) {
      CallbackLock lock(*this);
      auto pending = std::make_unique<Bundle>();
      pending->leg_id = CallMediaLegId{next_leg_id.fetch_add(1, std::memory_order_relaxed)};
      // Unique per placeholder: channel ids restart at 1 on every link, so a placeholder left on
      // one link (an ignored migrate) collided with the next link's channel 1 — the emplace below
      // kept the old entry and `raw` dangled (use-after-free).
      pending->call_id =
          std::string("__pending_") + std::to_string(pending->leg_id.value) + "_" + std::to_string(channel_id);
      pending->params.peer_key = link.PeerKey();
      pending->deadline = NowMs() + kCallMediaPlaceholderTimeoutMs;
      pending->finished = true;
      pending->phase = CallMediaBundlePhase::Idle;
      const std::string pending_id = pending->call_id;
      auto* raw = pending.get();
      if (!bundles.emplace(pending_id, std::move(pending)).second) {
        return;
      }
      BindControlChannel(*raw, link, channel_id, CallMediaChannelRole::InboundControl);
      return;
    }
    if (cls == pp::amp::ChannelClass::Realtime) {
      CallbackLock lock(*this);
      // k3: the driver's media channel on our accepted candidate path completes the switch.
      for (auto& [_, bundle] : bundles) {
        if (bundle && bundle->candidate && bundle->migration && !bundle->migration->initiator &&
            !bundle->candidate->media_bound && bundle->candidate->mux == link.Mux()) {
          BindMediaChannel(*bundle, *bundle->candidate, link, channel_id);
          CompleteCandidate(*bundle);
          return;
        }
      }
      Bundle* target = nullptr;
      for (auto& [_, bundle] : bundles) {
        if (bundle && BundleMatchesLink(*bundle, link) && bundle->phase == CallMediaBundlePhase::AwaitingMedia &&
            !bundle->active.media_bound) {
          target = bundle.get();
          break;
        }
      }
      if (!target) {
        for (auto& [_, bundle] : bundles) {
          if (bundle && BundleMatchesLink(*bundle, link) && bundle->control_ready && !bundle->active.media_bound) {
            target = bundle.get();
            break;
          }
        }
      }
      if (!target) {
        return;
      }
      BindMediaChannel(*target, link, channel_id);
      TryEnterMediaReady(*target);
    }
  }

  /** Dual-dial: StartLeg arrived after inbound already claimed this call_id. */
  bool AdoptOutboundIntoExisting(Bundle& existing, const CallMediaLegId leg_id, const bool local_offerer,
                                 CallMediaDirectCallbacks& callbacks, LegConnected& on_finished, const int timeout_ms) {
    const auto phase = existing.phase;
    if (phase != CallMediaBundlePhase::InboundHello && phase != CallMediaBundlePhase::AwaitingMedia &&
        phase != CallMediaBundlePhase::MediaReady) {
      return false;
    }
    existing.leg_id = leg_id;
    existing.offerer = local_offerer; // our own role: authoritative over what the inbound hello implied
    existing.deadline = NowMs() + (timeout_ms > 0 ? timeout_ms : kCallMediaConnectTimeoutMs);
    // Inbound worker may not have installed answer callbacks yet.
    if (!existing.callbacks.on_audio && !existing.callbacks.on_media && !existing.callbacks.on_connected) {
      existing.callbacks = std::move(callbacks);
    }
    if (existing.finished) {
      // MediaReady (or failed) settled before dialer callback was attached.
      LegConnected cb = std::move(on_finished);
      if (cb) {
        CallMediaRoe result = phase == CallMediaBundlePhase::MediaReady ? CallMediaRoe{} : CallMediaRoe(Aborted());
        pending_user_cbs.push_back(
            [cb = std::move(cb), result = std::move(result)]() mutable { cb(std::move(result)); });
      }
      return true;
    }
    existing.on_finished = std::move(on_finished);
    return true;
  }

  /** One outbound leg's control-channel open (retried while the association is not ready). */
  struct OutboundOpen {
    CallMediaLegId leg_id;
    std::string peer_key;
    std::string call_id;
    CallMediaDirectConnectParams params;
    int64_t deadline = 0;
  };

  /**
   * Open the leg's control channel on a Connected link to the peer (#235 — the relay carrier, even
   * while a redial holds the dial key), dialing first when none is up. Each pass resolves again, so
   * a carrier that comes up mid-dial is used; the channel is always opened on a known link handle.
   */
  void OpenOutboundControl(OutboundOpen open, const int retries) {
    if (retries == 0) {
      CallMediaLegLog().info << "CallMediaLeg OpenChannel invoke call_id=" << open.call_id << " peer=" << open.peer_key;
    }
    auto on_channel = [this, self = shared_from_this(), open, retries](const pp::amp::LinkHandle bound,
                                                                       pp::amp::PeerLinkManager::ChannelRoe channel) {
      OnOutboundControlOpened(open, retries, bound, std::move(channel));
    };
    // Any Connected link to the peer (the relay carrier included) — a dial in flight under the key
    // must not hide it (#235). The handle pins the wait to that link.
    if (pp::amp::PeerLink* link = runtime->Links().ResolveConnectedLink(open.peer_key)) {
      const pp::amp::LinkHandle bound = link->Handle();
      if (retries > 0 || link->IsCarrierBacked()) {
        CallMediaLegLog().info << "CallMediaLeg OpenChannel on connected link call_id=" << open.call_id
                               << " peer=" << open.peer_key
                               << " path=" << (link->IsCarrierBacked() ? "relayed" : "direct");
      }
      runtime->Links().OpenChannelOnLink(*link, kCallMediaDirectProtocolId, pp::amp::CallMediaControlChannelPolicy(),
                                         [on_channel, bound](pp::amp::PeerLinkManager::ChannelRoe channel) mutable {
                                           on_channel(bound, std::move(channel));
                                         });
      return;
    }
    // Nothing up: dial, then open on the link the next pass resolves. Never open by key — the
    // channel id belongs to one mux, and its link must be the one we wait on and bind (PR #239).
    // The association being up does not mean a Connected link resolves under the key (it may not yet,
    // or the key maps elsewhere): report it as not ready, so the next pass goes through the retry
    // limit, the deadline and the bundle's liveness like any other wait — never a bare re-post.
    runtime->Links().EnsureAssociation(
        open.peer_key, [on_channel](pp::amp::PeerLinkManager::LinkRoe associated) mutable {
          using Links = pp::amp::PeerLinkManager;
          on_channel(pp::amp::LinkHandle{},
                     Links::ChannelRoe::error(associated ? Links::Failure::Of(Links::Err::AssociationNotReady,
                                                                              "amp call-media: no connected link yet")
                                                         : associated.error()));
        });
  }

  void OnOutboundControlOpened(const OutboundOpen& open, const int retries, const pp::amp::LinkHandle bound,
                               pp::amp::PeerLinkManager::ChannelRoe channel) {
    CallbackLock lock(*this);
    auto* bundle = FindByCallId(open.call_id);
    if (!bundle || bundle->leg_id.value != open.leg_id.value) {
      return;
    }
    if (!channel) {
      const bool assoc_not_ready = pp::amp::PeerLinkManager::IsAssociationNotReady(channel.error());
      if (assoc_not_ready && retries < 500 && !bundle->finished && NowMs() < open.deadline) {
        if (retries == 0 || (retries % 50) == 0) {
          CallMediaLegLog().info << "CallMediaLeg OpenChannel wait call_id=" << open.call_id
                                 << " peer=" << open.peer_key << " retries=" << retries
                                 << " err=" << channel.error().message;
        }
        lock.unlock();
        PostIo([this, self = shared_from_this(), open, retries]() { OpenOutboundControl(open, retries + 1); });
        return;
      }
      CallMediaLegLog().info << "CallMediaLeg OpenChannel fail call_id=" << open.call_id << " peer=" << open.peer_key
                             << " retries=" << retries << " err=" << channel.error().message;
      if (bundle->phase == CallMediaBundlePhase::OutboundHello) {
        TearDownBundle(*bundle, false, false, WrapLinkFailure(channel.error()));
      }
      return;
    }
    if (retries > 0) {
      CallMediaLegLog().info << "CallMediaLeg OpenChannel ok call_id=" << open.call_id << " peer=" << open.peer_key
                             << " after_retries=" << retries;
    }
    auto* link = LiveLink(bound); // the link the channel was opened on (its id is that mux's)
    if (!link) {
      CallMediaLegLog().info << "CallMediaLeg OpenChannel ok but link missing call_id=" << open.call_id
                             << " peer=" << open.peer_key;
      if (bundle->phase == CallMediaBundlePhase::OutboundHello) {
        TearDownBundle(*bundle, false, false, Fail(CallMediaErr::Closed, "amp call-media: peer link missing"));
      }
      return;
    }
    // Glare loser (or inbound-first admit) already left OutboundHello — abandon this open.
    if (bundle->phase != CallMediaBundlePhase::OutboundHello) {
      if (link->Mux()) {
        (void)link->Mux()->CloseChannel(*channel, "call-media glare yield");
      }
      return;
    }
    const pp::amp::LinkHandle handle = link->Handle();
    const uint32_t channel_id = *channel;
    lock.unlock();
    ScheduleWhenChannelOpen(handle, channel_id, open.deadline,
                            [this, self = shared_from_this(), open, handle, channel_id](const bool opened) {
                              OnOutboundControlReady(open, handle, channel_id, opened);
                            });
  }

  void OnOutboundControlReady(const OutboundOpen& open, const pp::amp::LinkHandle handle, const uint32_t channel_id,
                              const bool opened) {
    CallbackLock lock(*this);
    auto* bundle = FindByCallId(open.call_id);
    if (!bundle || bundle->leg_id.value != open.leg_id.value) {
      return;
    }
    auto* link = LiveLink(handle);
    if (!opened) {
      if (bundle->phase == CallMediaBundlePhase::OutboundHello) {
        CallMediaLegLog().info << "CallMediaLeg channel open failed call_id=" << open.call_id
                               << " peer=" << open.peer_key;
        TearDownBundle(*bundle, false, false, Fail(CallMediaErr::ChannelFailed, "amp call-media: channel open failed"));
      } else if (link && link->Mux()) {
        (void)link->Mux()->CloseChannel(channel_id, "call-media glare yield");
      }
      return;
    }
    if (bundle->phase != CallMediaBundlePhase::OutboundHello) {
      if (link && link->Mux()) {
        (void)link->Mux()->CloseChannel(channel_id, "call-media glare yield");
      }
      return;
    }
    if (!link) {
      TearDownBundle(*bundle, false, false, Fail(CallMediaErr::Closed, "amp call-media: peer link missing"));
      return;
    }
    BindControlChannel(*bundle, *link, channel_id, CallMediaChannelRole::OutboundControl);
    if (!bundle->active.outbound_control ||
        !bundle->active.outbound_control->EnqueueOutbound(
            Utf8Body(EncodeCallMediaHello(open.params.call_id, open.params.media_epoch, open.params.offerer)))) {
      CallMediaLegLog().info << "CallMediaLeg hello write failed call_id=" << open.call_id << " peer=" << open.peer_key;
      TearDownBundle(*bundle, false, false, Fail(CallMediaErr::ChannelFailed, "amp call-media: hello write failed"));
      return;
    }
    CallMediaLegLog().info << "CallMediaLeg hello sent call_id=" << open.call_id << " peer=" << open.peer_key
                           << " role=" << (open.params.offerer ? "offerer" : "answerer");
  }

  void BeginOutboundLeg(const CallMediaLegId leg_id, const CallMediaDirectConnectParams& params,
                        CallMediaDirectCallbacks callbacks, LegConnected on_finished, const int timeout_ms) {
    if (stopped.load(std::memory_order_acquire)) {
      if (on_finished) {
        on_finished(Aborted());
      }
      return;
    }
    const std::string peer_key = params.peer_key;
    const std::string call_id = params.call_id;
    int64_t deadline = 0;
    {
      CallbackLock lock(*this);
      if (auto* existing = FindByCallId(params.call_id)) {
        if (AdoptOutboundIntoExisting(*existing, leg_id, params.offerer, callbacks, on_finished, timeout_ms)) {
          return;
        }
        TearDownBundle(*existing, true, false, Aborted());
      }
      std::vector<std::string> others;
      for (auto& [id, bundle] : bundles) {
        if (bundle && CallMediaBundlePhaseIsActive(bundle->phase) && !IsPendingCallId(id)) {
          others.push_back(id);
        }
      }
      for (const auto& id : others) {
        if (auto* b = FindByCallId(id)) {
          TearDownBundle(*b, true, false, Aborted());
        }
      }
      auto bundle = std::make_unique<Bundle>();
      bundle->leg_id = leg_id;
      bundle->call_id = params.call_id;
      bundle->params = params;
      bundle->callbacks = std::move(callbacks);
      bundle->on_finished = std::move(on_finished);
      bundle->finished = false;
      bundle->offerer = params.offerer;
      bundle->deadline = NowMs() + (timeout_ms > 0 ? timeout_ms : kCallMediaConnectTimeoutMs);
      bundle->phase = CallMediaBundlePhase::OutboundHello;
      deadline = *bundle->deadline;
      bundles.emplace(params.call_id, std::move(bundle));
    }

    {
      const auto snap = runtime->Links().GetLinkSnapshot(peer_key);
      const bool connected = runtime->Links().IsConnected(peer_key);
      std::string ma;
      if (auto preferred = runtime->Links().PreferredMultiaddr(peer_key)) {
        ma = *preferred;
      }
      CallMediaLegLog().info << "CallMediaLeg outbound begin call_id=" << call_id << " peer=" << peer_key
                             << " role=" << (params.offerer ? "offerer" : "answerer")
                             << " has_endpoint=" << (snap.has_endpoint ? 1 : 0) << " connected=" << (connected ? 1 : 0)
                             << " ma=" << (ma.empty() ? "(none)" : ma);
    }

    OpenOutboundControl(OutboundOpen{leg_id, peer_key, call_id, params, deadline}, 0);
  }
};

CallMediaLegCoordinator::CallMediaLegCoordinator(pp::amp::MeshRuntime& runtime, const pp::adp::Clock& timer_clock)
    : impl_(std::make_shared<Impl>()), runtime_(runtime), timer_clock_(timer_clock) {
  impl_->runtime = &runtime_;
  impl_->clock = &timer_clock_;
}

CallMediaLegCoordinator::~CallMediaLegCoordinator() {
  Stop();
}

void CallMediaLegCoordinator::Start() {
  if (impl_->started.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  impl_->runtime = &runtime_;
  impl_->clock = &timer_clock_;
  impl_->stopped.store(false, std::memory_order_release);
  // At the runtime's cadence while a call holds a bundle (its deadlines and path checks); idle without one, so an
  // idle app's pump is not woken for it.
  impl_->io_tick_id = runtime_.AddIoDueTick([weak = std::weak_ptr(impl_)]() -> std::chrono::milliseconds {
    auto impl = weak.lock();
    if (!impl) {
      return pp::amp::MeshRuntime::kIoTickIdle;
    }
    impl->TickDeadlines();
    std::lock_guard lock(impl->mu);
    return impl->bundles.empty() ? pp::amp::MeshRuntime::kIoTickIdle : std::chrono::milliseconds(0);
  });
  runtime_.Links().SetProtocolHandler(
      kCallMediaDirectProtocolId,
      [weak = std::weak_ptr(impl_)](pp::amp::LinkHandle handle, const std::string& /*remote_peer_id*/,
                                    const uint32_t ch) {
        if (auto impl = weak.lock()) {
          if (!impl->runtime) {
            return;
          }
          impl->runtime->Links().WithLiveLink(handle,
                                              [&](pp::amp::PeerLink& link) { impl->HandleInboundChannel(link, ch); });
        }
      });
}

void CallMediaLegCoordinator::Stop() {
  // Idempotent: the destructor Stops again, possibly after MeshHost::Stop freed the runtime.
  if (!impl_->started.exchange(false, std::memory_order_acq_rel)) {
    return;
  }
  impl_->stopped.store(true, std::memory_order_release);
  runtime_.RemoveIoTick(impl_->io_tick_id);
  impl_->io_tick_id = 0;
  runtime_.Links().RemoveProtocolHandler(kCallMediaDirectProtocolId);
  // Tear down synchronously: a PostIo(raw Impl*) races if the caller destroys then Pumps
  // (macOS: "mutex lock failed: Invalid argument"). Strand before the coordinator lock — IO
  // callbacks hold the strand, so an off-IO Stop taking `mu` first can invert against MeshPump
  // (see CircuitClientCoordinator::AbortInflight).
  runtime_.WithIoLock([this]() {
    Impl::CallbackLock lock(*impl_);
    std::vector<std::string> ids;
    for (auto& [id, _] : impl_->bundles) {
      ids.push_back(id);
    }
    for (const auto& id : ids) {
      if (auto* b = impl_->FindByCallId(id)) {
        impl_->TearDownBundle(*b, true, false, Aborted());
      }
    }
  });
  ClearInboundHandler();
  // Poison already-queued PostIo(self) work before dropping runtime.
  impl_->io_deferred.Invalidate();
  // Drop runtime before callers destroy MeshRuntime / harness (posted answers may still land).
  impl_->runtime = nullptr;
  impl_->clock = nullptr;
}

void CallMediaLegCoordinator::SetInboundHandler(InboundHandler handler) {
  Impl::CallbackLock lock(*impl_);
  impl_->inbound = std::move(handler);
}

void CallMediaLegCoordinator::ClearInboundHandler() {
  Impl::CallbackLock lock(*impl_);
  impl_->inbound = nullptr;
}

CallMediaFailure CallMediaLegCoordinator::WrapLinkFailure(const pp::amp::PeerLinkManager::Failure& link) {
  using LinkErr = pp::amp::PeerLinkManager::Err;
  CallMediaErr code = CallMediaErr::LinkFailed;
  switch (link.GetCode()) {
    case LinkErr::TransportFailed:
      code = CallMediaErr::StaleLink; // B39: the next attempt drops this link and dials fresh
      break;
    case LinkErr::EndpointNotRegistered:
    case LinkErr::VersionMismatch: // the peer answered in another version: as the reach reads it (unreachable)
      code = CallMediaErr::Unreachable;
      break;
    case LinkErr::ChannelOpenFailed:
      code = CallMediaErr::ChannelFailed;
      break;
    default:
      code = CallMediaErr::LinkFailed;
      break;
  }
  return CallMediaFailure::Of(code, detail::AppendFrom("amp call-media: control channel failed", "link", link.message));
}

CallMediaLegId CallMediaLegCoordinator::StartLeg(const CallMediaDirectConnectParams& params,
                                                 CallMediaDirectCallbacks callbacks, LegConnected on_finished,
                                                 const int timeout_ms) {
  if (!impl_->started.load(std::memory_order_acquire)) {
    if (on_finished) {
      runtime_.PostToIo([on_finished = std::move(on_finished)]() mutable {
        on_finished(Fail(CallMediaErr::NotStarted, "call-media service not started"));
      });
    }
    return {};
  }
  if (params.peer_key.empty() || params.call_id.empty() || params.media_key.empty()) {
    if (on_finished) {
      const char* which = params.peer_key.empty() ? "peer_key" : params.call_id.empty() ? "call_id" : "media_key";
      CallMediaLegLog().info << "CallMediaLeg reject invalid params missing=" << which << " call_id=" << params.call_id
                             << " peer=" << params.peer_key << " media_key_len=" << params.media_key.size();
      runtime_.PostToIo([on_finished = std::move(on_finished)]() mutable {
        on_finished(Fail(CallMediaErr::BadRequest, "amp call-media: invalid connect params"));
      });
    }
    return {};
  }
  // Direct ADP endpoint or circuit-backed nested Session ([A024]) already Connected. Read under the io lock on purpose:
  // a leg's start is setup, and a registration made a moment ago (through mesh's dial registry) is in the book only
  // there, not yet in what the lane published (#816 step 5).
  pp::amp::IoLaneMutex::SetupScope leg_start;
  if (!runtime_.Links().GetLinkSnapshot(params.peer_key).has_endpoint &&
      !runtime_.Links().IsConnected(params.peer_key)) {
    if (on_finished) {
      runtime_.PostToIo([on_finished = std::move(on_finished)]() mutable {
        on_finished(Fail(CallMediaErr::Unreachable, "amp call-media: peer not reachable (no endpoint or nested link)"));
      });
    }
    return {};
  }

  const CallMediaLegId leg_id{impl_->next_leg_id.fetch_add(1, std::memory_order_relaxed)};
  impl_->PostIo([impl = impl_, leg_id, params, callbacks = std::move(callbacks), on_finished = std::move(on_finished),
                 timeout_ms]() mutable {
    impl->BeginOutboundLeg(leg_id, params, std::move(callbacks), std::move(on_finished), timeout_ms);
  });
  return leg_id;
}

void CallMediaLegCoordinator::CancelLeg(const CallMediaLegId id) {
  impl_->PostIo([impl = impl_, id]() {
    Impl::CallbackLock lock(*impl);
    if (auto* b = impl->FindByLegId(id)) {
      impl->TearDownBundle(*b, true, false, Aborted());
    }
  });
}

void CallMediaLegCoordinator::HangUpLeg(const CallMediaLegId id) {
  if (!id) {
    return;
  }
  impl_->PostIo([impl = impl_, id]() {
    Impl::CallbackLock lock(*impl);
    if (auto* b = impl->FindByLegId(id)) {
      impl->SayBye(*b);
      impl->TearDownBundle(*b, true, false, Aborted());
    }
  });
}

void CallMediaLegCoordinator::HangUpCall(const std::string& call_id) {
  if (call_id.empty() || IsPendingCallId(call_id)) {
    return;
  }
  impl_->PostIo([impl = impl_, call_id]() {
    Impl::CallbackLock lock(*impl);
    if (auto* b = impl->FindByCallId(call_id)) {
      impl->SayBye(*b);
      impl->TearDownBundle(*b, true, false, Aborted());
    }
  });
}

void CallMediaLegCoordinator::DetachLeg(const CallMediaLegId id) {
  if (!id) {
    return;
  }
  impl_->PostIo([impl = impl_, id]() {
    Impl::CallbackLock lock(*impl);
    if (auto* b = impl->FindByLegId(id)) {
      impl->TearDownBundle(*b, true, false, Aborted());
    }
  });
}

void CallMediaLegCoordinator::DetachCall(const std::string& call_id) {
  if (call_id.empty() || IsPendingCallId(call_id)) {
    return;
  }
  impl_->PostIo([impl = impl_, call_id]() {
    Impl::CallbackLock lock(*impl);
    if (auto* b = impl->FindByCallId(call_id)) {
      impl->TearDownBundle(*b, true, false, Aborted());
    }
  });
}

void CallMediaLegCoordinator::DetachCallUnlessActive(const std::string& call_id) {
  if (call_id.empty() || IsPendingCallId(call_id)) {
    return;
  }
  impl_->PostIo([impl = impl_, call_id]() {
    Impl::CallbackLock lock(*impl);
    if (auto* b = impl->FindByCallId(call_id); b && !CallMediaBundlePhaseIsActive(b->phase)) {
      impl->TearDownBundle(*b, true, false, Aborted());
    }
  });
}

void CallMediaLegCoordinator::DetachAll() {
  impl_->PostIo([impl = impl_]() {
    Impl::CallbackLock lock(*impl);
    std::vector<std::string> ids;
    for (const auto& [id, bundle] : impl->bundles) {
      if (bundle && !IsPendingCallId(id)) {
        ids.push_back(id);
      }
    }
    for (const auto& id : ids) {
      if (auto* b = impl->FindByCallId(id)) {
        impl->TearDownBundle(*b, true, false, Aborted());
      }
    }
  });
}

bool CallMediaLegCoordinator::IsLegActive(const CallMediaLegId id) const {
  if (!id) {
    return false;
  }
  Impl::CallbackLock lock(*impl_);
  const auto* bundle = impl_->FindByLegId(id);
  return bundle && CallMediaBundlePhaseIsActive(bundle->phase);
}

bool CallMediaLegCoordinator::IsActive() const {
  Impl::CallbackLock lock(*impl_);
  const auto* bundle = impl_->PrimaryBundle();
  return bundle && CallMediaBundlePhaseIsActive(bundle->phase);
}

CallMediaLegId CallMediaLegCoordinator::PrimaryLegId() const {
  Impl::CallbackLock lock(*impl_);
  const auto* bundle = impl_->PrimaryBundle();
  return bundle ? bundle->leg_id : CallMediaLegId{};
}

CallMediaDirectConnectParams CallMediaLegCoordinator::ActiveParams() const {
  Impl::CallbackLock lock(*impl_);
  const auto* bundle = impl_->PrimaryBundle();
  return bundle ? bundle->params : CallMediaDirectConnectParams{};
}

std::string CallMediaLegCoordinator::ActiveRemotePeerId() const {
  Impl::CallbackLock lock(*impl_);
  const auto* bundle = impl_->PrimaryBundle();
  return bundle ? bundle->remote_peer_id : std::string{};
}

CallLinkCounters CallMediaLegCoordinator::ActiveLinkCounters() const {
  pp::amp::LinkHandle link{};
  {
    Impl::CallbackLock lock(*impl_);
    const auto* bundle = impl_->PrimaryBundle();
    if (!bundle || bundle->active.kind == CallMediaLinkKind::Unknown) {
      return {};
    }
    link = bundle->active.link;
  }
  // What the io lane published: read after every task of the calls owner, so never under the io lock (#816). And not
  // under the coordinator's lock: the lane takes it inside link callbacks.
  const auto stats = runtime_.PublishedConnectionStats(link);
  if (!stats) {
    return {};
  }
  return CallLinkCounters{.available = true,
                          .link_id = link.id.value,
                          .reliable_sent = stats->reliable_sent,
                          .retransmits = stats->retransmits,
                          .srtt_ms = stats->srtt_ms};
}

CallMediaLinkKind CallMediaLegCoordinator::ActiveLinkKind() const {
  Impl::CallbackLock lock(*impl_);
  const auto* bundle = impl_->PrimaryBundle();
  return bundle ? bundle->active.kind : CallMediaLinkKind::Unknown;
}

CallMediaLegPhase CallMediaLegCoordinator::LegPhase(const CallMediaLegId id) const {
  if (!id) {
    return CallMediaLegPhase::Closed;
  }
  Impl::CallbackLock lock(*impl_);
  const auto* bundle = impl_->FindByLegId(id);
  if (!bundle) {
    return CallMediaLegPhase::Closed;
  }
  return CallMediaBundlePhaseToLegPhase(bundle->phase);
}

CallMediaSessionPhase CallMediaLegCoordinator::Phase() const {
  Impl::CallbackLock lock(*impl_);
  const auto* bundle = impl_->PrimaryBundle();
  if (!bundle) {
    return CallMediaSessionPhase::Idle;
  }
  return CallMediaBundlePhaseToSessionPhase(bundle->phase);
}

CallMediaBundlePhase CallMediaLegCoordinator::BundlePhase(const CallMediaLegId id) const {
  if (!id) {
    return CallMediaBundlePhase::Idle;
  }
  Impl::CallbackLock lock(*impl_);
  const auto* bundle = impl_->FindByLegId(id);
  return bundle ? bundle->phase : CallMediaBundlePhase::Idle;
}

void CallMediaLegCoordinator::MigrateLeg(const CallMediaLegId id, const pp::amp::LinkHandle link, LegFinished done) {
  impl_->PostIo(
      [impl = impl_, id, link, done = std::move(done)]() mutable { impl->BeginMigration(id, link, std::move(done)); });
}

void CallMediaLegCoordinator::SetIgnoreMigrateForTest(const bool ignore) {
  impl_->ignore_migrate_for_test.store(ignore, std::memory_order_relaxed);
}

void CallMediaLegCoordinator::MigrateLegToKind(const CallMediaLegId id, const CallMediaLinkKind kind,
                                               LegFinished done) {
  impl_->PostIo([impl = impl_, id, kind, done = std::move(done)]() mutable {
    impl->BeginMigrationToKind(id, kind, std::move(done));
  });
}

void CallMediaLegCoordinator::AddStandbyLegOfKind(const CallMediaLegId id, const CallMediaLinkKind kind,
                                                  LegFinished done) {
  impl_->PostIo([impl = impl_, id, kind, done = std::move(done)]() mutable {
    impl->BeginMigrationToKind(id, kind, std::move(done), /*standby_only=*/true);
  });
}

void CallMediaLegCoordinator::SetAutoMigrateToDirect(const bool enable) {
  impl_->auto_migrate_to_direct.store(enable, std::memory_order_relaxed);
}

void CallMediaLegCoordinator::SetSilencedPathKindForTest(const CallMediaLinkKind kind) {
  impl_->silenced_kind_for_test.store(kind, std::memory_order_relaxed);
}

size_t CallMediaLegCoordinator::PlaceholderCountForTest() const {
  Impl::CallbackLock lock(*impl_);
  size_t count = 0;
  for (const auto& [call_id, bundle] : impl_->bundles) {
    if (bundle && IsPendingCallId(call_id)) {
      ++count;
    }
  }
  return count;
}

void CallMediaLegCoordinator::SetReconnectWindowForTest(const std::chrono::milliseconds window) {
  Impl::CallbackLock lock(*impl_);
  impl_->reconnect_window_ms = window.count();
}

void CallMediaLegCoordinator::SetMigrateTimeoutForTest(const std::chrono::milliseconds timeout) {
  Impl::CallbackLock lock(*impl_);
  impl_->migrate_timeout_ms = timeout.count();
}

CallMediaPathState CallMediaLegCoordinator::PathState(const CallMediaLegId id) const {
  Impl::CallbackLock lock(*impl_);
  CallMediaPathState state;
  if (const auto* bundle = impl_->FindByLegId(id)) {
    state.active_kind = bundle->active.kind;
    state.active_gen = bundle->active.gen;
    state.candidate = bundle->candidate.has_value();
    state.standby = bundle->standby.has_value();
    state.standby_kind = bundle->standby ? bundle->standby->kind : CallMediaLinkKind::Unknown;
    state.reconnecting = bundle->Reconnecting();
    state.retiring = bundle->retiring.has_value();
  }
  return state;
}

Roe<void> CallMediaLegCoordinator::SendMedia(const CallMediaLegId id, const uint8_t channel,
                                             const std::vector<uint8_t>& payload, const uint32_t seq,
                                             const uint8_t mark, const uint64_t instance, const uint32_t capture_ts) {
  std::shared_ptr<pp::amp::ChannelSession> session;
  CallMediaDirectConnectParams params;
  std::shared_ptr<mesh::MediaFrameSendGuard> guard;
  uint64_t own_instance = 0;
  {
    Impl::CallbackLock lock(*impl_);
    auto* bundle = impl_->FindByLegId(id);
    if (!bundle || bundle->phase != CallMediaBundlePhase::MediaReady) {
      return Error("amp call-media: not in media ready");
    }
    if (!bundle->active.media) {
      if (bundle->bye_await_deadline) {
        return Roe<void>(); // K014: the peer closed the media channel; its bye may follow — drop the frame quietly
      }
      return Error("amp call-media: not in media ready");
    }
    session = bundle->active.media;
    params = bundle->params;
    guard = bundle->send_guard;
    own_instance = bundle->own_instance;
    if (bundle->active.kind == impl_->silenced_kind_for_test.load(std::memory_order_relaxed)) {
      return Roe<void>(); // test: this path went quiet
    }
  }
  // One media frame (A029 H2): the stream id is the sender's (0 on a 1:1 call: the instance tells the two ends'
  // nonces apart); the leg's send guard keeps every (channel, seq) once under an instance and epoch.
  mesh::MediaDataFrame frame;
  frame.channel_id = channel;
  frame.channel_type = mesh::MediaChannelTypeFor(channel);
  frame.seq = seq;
  frame.mark = mark;
  frame.instance = instance != 0 ? instance : own_instance;
  frame.capture_ts = capture_ts;
  if (!guard->Admit(frame.instance, params.media_epoch, channel, seq)) {
    return Error("amp call-media: a frame's seq did not move forward");
  }
  if (auto sealed = mesh::SealMediaFrame(params.media_key, CallMediaDirectContext(params.call_id), params.media_epoch,
                                         frame, payload);
      !sealed) {
    return sealed.error();
  }
  auto framed = std::make_shared<std::vector<uint8_t>>(mesh::EncodeMediaDataFrame(frame));
  // The channel session is io-affine: the enqueue runs on the io lane, posted from the capture thread and never waiting
  // for the lane's turn (#816), or it races the mesh pump on the same session — a link drop orphaning the session
  // cleared its queue mid-push (hard-w5 cold-upgrade answerer SIGSEGV, 2026-09-29). Not under the callback lock: a
  // failed write fails the channel synchronously and its closed callback takes that lock (io lock → callback lock, as
  // the io tick). Same rule as MediaRelayClientCoordinator::SendFrame. Past the frames that may wait, refused.
  if (!impl_->frame_poster.Post(runtime_, [session, framed] { return session->EnqueueOutbound(std::move(*framed)); })) {
    return Error("amp call-media: send queue full");
  }
  return Roe<void>();
}

Roe<void> CallMediaLegCoordinator::SendAudio(const CallMediaLegId id, const std::vector<uint8_t>& opus_payload,
                                             const uint32_t seq, const uint8_t mark) {
  return SendMedia(id, mesh::kMediaChannelAudio, opus_payload, seq, mark);
}

} // namespace pbr

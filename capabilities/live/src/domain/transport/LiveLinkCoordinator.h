#pragma once

#include "amp/L1/Clock.h"
#include "amp/link/MeshRuntime.h"
#include "lib/live/LiveBundleLogic.h"
#include "domain/transport/ILiveTransport.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include "common/PbrCompat.h"

namespace pbr {

/** A call's paths (call-path-resilience k3): the one media flows on, and a migration's others. */
struct LivePathState {
  LiveLinkKind active_kind = LiveLinkKind::Unknown;
  uint32_t active_gen = 0;
  /** A candidate path is being brought up (migration in flight). */
  bool candidate = false;
  /** k4: a warm fallback path the call can fail over to. */
  bool standby = false;
  LiveLinkKind standby_kind = LiveLinkKind::Unknown;
  /** k4: the call lost its last path and waits (reconnect window) for a new one. */
  bool reconnecting = false;
  /** The previous path is draining after a switch. */
  bool retiring = false;
};

/**
 * Non-blocking `/pp/realtime/1.0.0` over AMP channel bundles on MeshRuntime.
 * One call attempt = session_id-keyed control+media bundle ([A021]).
 * Product uses LiveAmpTransport as the single entry when MeshHost Amp is up ([A020]).
 * Every deadline and path timer (connect, migrate, heartbeats, silence, bye wait, reconnect window —
 * LiveBundleLogic.h) runs on `timer_clock`, checked on the runtime's io tick. The product passes a
 * monotonic one (MonotonicClock::Process(): amp's WallClock is system_clock, and a wall-clock step must not
 * stretch or cut a call's windows); a harness that runs the runtime on a VirtualClock passes that same clock,
 * so advancing it moves both. A deadline handed to amp (a channel-open wait) is converted to amp's clock.
 */
class LiveLinkCoordinator {
public:
  /** A migration / standby result. */
  using LinkFinished = std::function<void(Roe<void> result)>;
  /** A connect's result, coded (LiveTransportErr). */
  using LinkConnected = std::function<void(LiveTransportRoe result)>;

  /** Opening the control channel failed at the link: our code, the link's chain in `message`. */
  static LiveTransportFailure WrapLinkFailure(const pp::amp::PeerLinkManager::Failure& link);
  using InboundHandler = LiveInboundHandler;

  /** `timer_clock` outlives the coordinator. */
  LiveLinkCoordinator(pp::amp::MeshRuntime& runtime, const pp::adp::Clock& timer_clock);
  ~LiveLinkCoordinator();

  LiveLinkCoordinator(const LiveLinkCoordinator&) = delete;
  LiveLinkCoordinator& operator=(const LiveLinkCoordinator&) = delete;

  void Start();
  void Stop();

  /** See ILiveTransport::SetInboundHandler — called on IO, answers on any thread. */
  void SetInboundHandler(InboundHandler handler);
  void ClearInboundHandler();

  /** Returns leg id immediately; completion via `on_finished` when MediaReady or error. */
  LiveLinkId StartLink(const LivePairConnectParams& params, LivePairCallbacks callbacks, LinkConnected on_finished = {},
                       int timeout_ms = static_cast<int>(kLiveConnectTimeoutMs));

  void CancelLink(LiveLinkId id);
  /** Drop leg `id`'s bundle; an empty or gone id drops nothing (never another call's bundle). */
  void DetachLink(LiveLinkId id);
  /** Drop `session_id`'s bundle; another call's is untouched. Empty id: nothing. */
  void DetachSession(const std::string& session_id);
  /**
   * DetachSession unless `session_id`'s bundle is active (a hello admitted, connecting, ready) when it runs on the
   * IO strand — where inbound hellos are admitted, so one that lands after a caller's IsActive() is kept.
   */
  void DetachSessionUnlessActive(const std::string& session_id);
  /** Device level (shutdown): drop every call's bundle. */
  void DetachAll();
  /**
   * K014: this end ended the call — a live leg says `bye` on its active path (best-effort, no ack;
   * the same mux carries it ahead of the channels' close), then is detached. Empty or gone id: nothing.
   */
  void HangUpLink(LiveLinkId id);
  /** HangUpLink for `session_id`'s bundle: a late hang-up of an ended call leaves the next call alone. */
  void HangUpSession(const std::string& session_id);

  bool IsLinkActive(LiveLinkId id) const;
  bool IsActive() const;
  LiveLinkId PrimaryLinkId() const;
  LivePairConnectParams ActiveParams() const;
  LiveLinkKind ActiveLinkKind() const;
  std::string ActiveRemotePeerId() const;
  /** Any thread: the primary bundle's active link, read under the link strand (not under this lock). */
  LiveLinkCounters ActiveLinkCounters() const;
  LiveLinkPhase LinkPhase(LiveLinkId id) const;
  /** Transitional: maps active bundle phase → LivePairSessionPhase for existing tests. */
  LivePairSessionPhase Phase() const;
  LiveBundlePhase BundlePhase(LiveLinkId id) const;

  /**
   * k3 make-before-break: move leg `id`'s media to `link` (a Connected link to the same peer —
   * e.g. a punched direct link while the call runs on a relay). Either side may start one; if both
   * do at once the glare winner's goes ahead (offerer, then PeerId order). `done` gets OK once media
   * flows on the new path (the old one is then released), or why the call stayed where it was:
   * peer refused / yielded / no answer (timeout: the `migrate` or its ack lost, or the peer gone), candidate lost.
   * Runs on IO; `done` on the IO strand.
   */
  void MigrateLink(LiveLinkId id, pp::amp::LinkHandle link, LinkFinished done);
  /** MigrateLink onto the peer's Connected link of `kind` (direct ADP or relay carrier). */
  void MigrateLinkToKind(LiveLinkId id, LiveLinkKind kind, LinkFinished done);
  /**
   * k6 (K003): bring the peer's Connected link of `kind` up as the call's warm standby — the same
   * handshake as a migration (`path_add`), but TX stays on the active path. Refused when the call
   * already has a standby; unanswered, it times out like a migration. `done` on the IO strand.
   */
  void AddStandbyLinkOfKind(LiveLinkId id, LiveLinkKind kind, LinkFinished done);
  LivePathState PathState(LiveLinkId id) const;
  /**
   * Default on: when a relayed call's peer becomes reachable over a Connected direct link (a punch
   * landed, or the peer dialed), the driver migrates the call there (`MigrateLink`), retrying after
   * a 10 s backoff (`kLiveAutoMigrateBackoffMs`). Off for tests that drive `MigrateLink` themselves.
   */
  void SetAutoMigrateToDirect(bool enable);
  /** Test: never answer `migrate` / `path_add` — as when the message is lost or the peer stops answering. */
  void SetIgnoreMigrateForTest(bool ignore);
  void SetMigrateTimeoutForTest(std::chrono::milliseconds timeout);
  /** Test: send nothing (media, heartbeats) on paths of `kind` — the path goes quiet, its link stays up. */
  void SetSilencedPathKindForTest(LiveLinkKind kind);
  void SetReconnectWindowForTest(std::chrono::milliseconds window);
  /** Test: inbound control channels held while waiting for their hello / migrate. */
  size_t PlaceholderCountForTest() const;

  /**
   * One media frame on the call's active path (A029 H2). `instance` is the sender's (the media engine's, with the
   * seq counters it numbers); 0 = this coordinator's own. A seq that does not move forward on its channel under the
   * same instance and key epoch is refused (it would repeat a nonce). `capture_ts`: when the payload was captured, ms
   * on the instance's clock (V066).
   */
  Roe<void> SendMedia(LiveLinkId id, uint8_t channel, const std::vector<uint8_t>& payload, uint32_t seq,
                      uint8_t mark = 0, uint64_t instance = 0, uint32_t capture_ts = 0);
  Roe<void> SendAudio(LiveLinkId id, const std::vector<uint8_t>& opus_payload, uint32_t seq, uint8_t mark = 0);

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
  pp::amp::MeshRuntime& runtime_;
  const pp::adp::Clock& timer_clock_;
};

} // namespace pbr

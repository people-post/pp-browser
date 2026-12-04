#pragma once

#include "lib/live/LivePairSessionTypes.h"

#include <bitset>
#include <climits>
#include <cstdint>

namespace pbr {

struct LiveLinkId {
  uint64_t value = 0;
  explicit operator bool() const { return value != 0; }
};

/** Public leg view used by tests / callers (maps from bundle phase). */
enum class LiveLinkPhase {
  Closed = 0,
  ControlHello,
  AwaitingMedia,
  MediaReady,
};

/** AMP-native call-media bundle phase (not a libp2p stream phase). */
enum class LiveBundlePhase {
  Idle = 0,
  OutboundHello,
  InboundHello,
  AwaitingMedia,
  MediaReady,
  Closing,
};

enum class LiveChannelRole {
  OutboundControl = 0,
  InboundControl,
  Media,
};

enum class LiveInboundHelloDecision {
  /** Adopt inbound; no outbound to abandon. */
  Accept = 0,
  /** Abandon outbound control, then adopt inbound (lost glare). */
  AcceptAndYield,
  /** Session busy — reject inbound. */
  RejectBusy,
  /** Local wins glare — reject inbound, keep outbound. */
  RejectGlare,
  /** The call's bundle belongs to another peer (PB-018) — reject inbound, keep the bundle. */
  RejectPeer,
};

struct LiveInboundHelloContext {
  LiveBundlePhase phase = LiveBundlePhase::Idle;
  bool has_outbound_control = false;
  bool offerer = false;
  /** Role-aware, antisymmetric winner (LocalWinsPairGlareForRoles). */
  bool local_wins_glare = true;
  /** Another call already bound/media-ready on this peer coordinator. */
  bool other_bundle_busy = false;
  /**
   * The call's bundle is bound to an authenticated PeerId other than the hello's. Anyone who learned
   * the call id can send one; a peer that lost glare must not take a stranger's hello as the answer.
   */
  bool from_another_peer = false;
};

LiveInboundHelloDecision DecideLiveInboundHello(const LiveInboundHelloContext& ctx);

enum class LiveHelloAckDecision {
  ProceedToMedia = 0,
  Fail,
  IgnoreStale,
  YieldOutbound,
};

struct LiveHelloAckContext {
  LiveBundlePhase phase = LiveBundlePhase::Idle;
  bool ack_ok = false;
  bool from_outbound_control = false;
  bool offerer = false;
  bool local_wins_glare = true;
};

LiveHelloAckDecision DecideLiveHelloAck(const LiveHelloAckContext& ctx);

/** Which of a call's paths holds a channel (call-path-resilience k3 / k4). */
enum class LivePathSlot {
  /** The path media flows on. */
  Active = 0,
  /** A migration's / `path_add`'s path being brought up. */
  Candidate,
  /** The path the call just left, draining until its release. */
  Retiring,
  /** The warm fallback. */
  Standby,
};

/** A channel of one of a leg's paths closed (either end, any reason). */
struct LiveChannelCloseInput {
  /** The leg is an inbound placeholder: its control channel never said hello / migrate. */
  bool placeholder = false;
  LivePathSlot slot = LivePathSlot::Active;
  LiveBundlePhase phase = LiveBundlePhase::Idle;
  LiveChannelRole role = LiveChannelRole::OutboundControl;
  /** This end cancelled the leg. */
  bool local_cancel = false;
  /** The peer closed or reset the channel (`peer_close` / `peer_reset`). */
  bool remote_terminal = false;
};

enum class LiveChannelCloseAction {
  /** It carried no call: drop the placeholder. */
  DropPlaceholder = 0,
  /** The migration (or standby add) failed: the call stays where it is. */
  AbandonCandidate,
  /** Expected while (or after) the old path is released — never a failure. */
  DropRetiring,
  /** The call loses its standby only. */
  DropStandby,
  /** K014: a live call's active path closed under it — DecideLiveActiveClose says what next. */
  ActivePathClosed,
  /** Dual-dial: the peer's abandoned outbound (our inbound) closed while ours wins — drop that slot only. */
  DropInboundControl,
  /** A leg that is not connecting yet. */
  Ignore,
  /** The connecting leg fails, unreported (this end cancelled, or a local / link-side close). */
  TearDownQuietly,
  /** The connecting leg fails and says so (`on_failed`): the peer closed or reset the channel. */
  TearDownReported,
};

/** Where a closed channel's leg goes: by the path that held it, then the leg's phase. */
LiveChannelCloseAction RouteLiveChannelClose(const LiveChannelCloseInput& in);

/** Map AMP bundle phase → libp2p session phase for transitional Phase() API. */
LivePairSessionPhase LiveBundlePhaseToSessionPhase(LiveBundlePhase phase);

LiveLinkPhase LiveBundlePhaseToLinkPhase(LiveBundlePhase phase);

bool LiveBundlePhaseIsActive(LiveBundlePhase phase);

// --- The leg's timers -------------------------------------------------------------------------
// Every one is milliseconds on the mesh runtime's clock (amp `Endpoint::GetClock()`): the leg
// coordinator reads no other clock, so a VirtualClock harness drives them all.

/** A leg's connect (control hello → media ready) when its caller sets none; an inbound hello's leg too. */
inline constexpr int64_t kLiveConnectTimeoutMs = 15000;
/** An inbound control channel is held (a placeholder) this long for its `hello` / `migrate`. */
inline constexpr int64_t kLivePlaceholderTimeoutMs = 15000;
/** k3: a candidate path must be up and acknowledged within this, or the call stays where it is. */
inline constexpr int64_t kLiveMigrateTimeoutMs = 5000;
/** k3: between automatic attempts to move a relayed call onto a direct link. */
inline constexpr int64_t kLiveAutoMigrateBackoffMs = 10000;
/** k4 (K008): a call without any path waits this long for a new one before it fails. */
inline constexpr int64_t kLiveReconnectWindowMs = 30000;
/** k4 (K008): heartbeat cadence per path role, and when a silent path counts as dead. */
inline constexpr int64_t kLiveActiveHeartbeatMs = 500;
inline constexpr int64_t kLiveStandbyHeartbeatMs = 10000;
inline constexpr int64_t kLiveActiveSilenceFailoverMs = 1500;
/**
 * With no standby to fail over to, a path silent this long while the peer heartbeats is lost
 * (Reconnecting…, then the reconnect window): the peer's app died or its network went, and the
 * link under the path can take most of a minute to notice (its liveness window follows the
 * keepalive cadence).
 */
inline constexpr int64_t kLiveActiveSilenceLostMs = 3000;
inline constexpr int64_t kLiveStandbyStaleMs = 25000;
/**
 * k7: a call that lost its path while the peer is still connected on another link moves there
 * quietly; the loss is reported (`on_path_lost`, "Reconnecting…") only if that has not landed by then.
 */
inline constexpr int64_t kLiveQuietRebindGraceMs = 1000;
/** After a failover, silence alone does not switch again for this long (the peer is still moving). */
inline constexpr int64_t kLiveFailoverHoldDownMs = 3000;
/**
 * K014: the peer closed the active path's media channel while the path's control channel is still
 * up. The media channel's CLOSE is best-effort and can overtake the reliable `bye` sent before it,
 * so the path waits this long for that channel's `bye` (the call ended) or its own close (a lost
 * path) before it counts as lost.
 */
inline constexpr int64_t kLiveByeAwaitMs = 1500;

/** k3: after a switch, the old path is released once media arrived on the new one and this long passed ... */
inline constexpr int64_t kLiveRetireAfterSwitchMs = 1000;
/** ... or after this long regardless (a muted / silent peer). */
inline constexpr int64_t kLiveRetireAtMostMs = 5000;
/** A retiring path whose release was never acknowledged is dropped after this. */
inline constexpr int64_t kLiveRetireAbandonMs = 10000;

/** K014: one of the active path's channels of a live (MediaReady) call closed — not by this end. */
struct LiveActiveCloseInput {
  LiveChannelRole role = LiveChannelRole::Media;
  /** The peer closed or reset the channel (vs. the link going or a write failing). */
  bool remote_close = false;
  /** The active path still has a bound control channel. */
  bool control_open = false;
  /** The path the call just left is still draining on a live link. */
  bool retiring_alive = false;
  /** A warm standby on a live link. */
  bool standby_alive = false;
};

enum class LiveActiveCloseAction {
  /** Drop the media channel and wait (kLiveByeAwaitMs) for the control channel's word. */
  AwaitControl,
  /** Back onto the path the call just left. */
  FallBackToRetiring,
  /** TX onto the standby. */
  FailOverToStandby,
  /** No path left: the reconnect window (the offerer re-anchors). */
  PathLost,
};

/**
 * K014: a close the peer did not announce with `bye` is a lost path — never the call's end (that
 * comes with `bye`, or with the peer's call_leave on the control lane): the path falls back, fails
 * over, or waits for a new one exactly as for a dead link.
 */
LiveActiveCloseAction DecideLiveActiveClose(const LiveActiveCloseInput& in);

struct LiveFailoverInput {
  bool active_link_lost = false;
  /** Since anything (heartbeat, control, media) arrived on the active path. */
  int64_t active_silence_ms = 0;
  /** The peer sends heartbeats (seen at least one this call): silence then means a dead path. */
  bool peer_heartbeats = false;
  bool have_standby = false;
  bool standby_link_alive = false;
  int64_t standby_silence_ms = 0;
  /** Since this end last failed over (large when never). */
  int64_t since_failover_ms = INT64_MAX;
  /**
   * K014: the peer closed the active media channel and the path waits (kLiveByeAwaitMs) for its control
   * channel's `bye` or close. Silence decides nothing meanwhile — the wait's end does; a lost link still does.
   */
  bool awaiting_bye = false;
};

/**
 * k4 failover: switch TX to the standby path when the active one is lost, or silent 1.5 s while the
 * peer is known to heartbeat (a muted mic still heartbeats and sends silence frames — only a dead
 * path goes quiet) and no `bye` is awaited. Never onto a standby that is itself gone or stale.
 */
bool ShouldFailOverToStandby(const LiveFailoverInput& in);

/** k4: the active path is lost and there is no failover — its link went, or it went silent. */
bool ShouldEnterPathLost(const LiveFailoverInput& in);

/**
 * Receive-side seq de-dupe for one media channel (call-path-resilience k3): while two paths
 * overlap a frame can arrive on both. Remembers the last kWindow seqs below the highest seen. A
 * seq more than kWindow behind the highest is a sender restart (the bridge resets its seq on a
 * new session), accepted and re-anchored.
 */
class LiveSeqWindow {
public:
  static constexpr uint32_t kWindow = 1024;
  /** True the first time `seq` is seen (deliver), false for a duplicate. */
  bool Accept(uint32_t seq);

private:
  bool have_ = false;
  uint32_t highest_ = 0;
  std::bitset<kWindow> seen_; // bit i = highest_ - i
};

struct LiveRetiringInput {
  bool link_lost = false;
  int64_t since_switch_ms = 0;
  /** This end drove the switch (it releases the old path; the peer acknowledges). */
  bool drove_switch = false;
  bool release_sent = false;
  bool can_send = false;
  /** Media arrived on the new path since the switch. */
  bool rx_since_switch = false;
};

enum class LiveRetiringAction { Keep, Drop, SendRelease };

/** k3 make-before-break: what happens to the path a call just left. */
LiveRetiringAction DecideLiveRetiring(const LiveRetiringInput& in);

} // namespace pbr

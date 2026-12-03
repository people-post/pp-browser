# Live sessions — design

**Status:** proposed 2026-11-30; accepted by Hongwei 2026-12-01 (LS001–LS006 as written, the open questions on their
defaults). Decisions: [DECISIONS.md](DECISIONS.md) (LS001–LS006); steps: [PHASES.md](PHASES.md). Measured on `docs/live-sessions-design` (stacked on #889, CR029 move 4d).

## Goal

One live-session engine in `live`, composed by calls and broadcast. Live owns the mechanism of a realtime media
session — who is in it by role, its keys, its legs, its paths and their recovery — and products own what the session
means: who may join, how control reaches people, and what the session may do (migrate, spend, give up). Every step
keeps behaviour, wire and stored data unchanged; the code moves only after a simulator and byte pins hold it (LS004).

## Where we are

Move 4 (CR029, "Move 4, as agreed") gave `live` the vocabulary and the pure logic: roles and the relay seat request
(`lib/live/LiveSession`, `LiveRole.h` since S3), the key ring (`SfuKeyRing`), the planners' tables, the path policy, the seat
(`CallMediaSeat`), and the pair leg's transport (`domain/call_media`: `CallMediaAmpTransport`,
`CallMediaLegCoordinator`, about 3500 lines, the bundles on the mesh's io lane). The stateful paths stayed in calls:

| Today (calls `feature/calls`, lines .h+.cpp) | What it does |
|---|---|
| `CallHopPath` (3405) | Hop planner, SoftMigrate, attach, guest reattach, subscriptions, liveness tick, key install — one hop state (V057 6) |
| `CallHopMediaChannel` (279) | Hop data plane: seal / open with the attach's ring, publisher streams, freshness (V067) |
| `CallDirectPath` (2450) | Pair planner: key wait, connect, TX-only escalation, standby, upgrade, re-anchor, failed-open Retry |
| `CallMediaConnectCoordinator` (504), `CallConnectDiag` (429) | Pair connect sequence over `PeerReachCoordinator`; its diagnostics |
| `CallMediaDoorway` (293) | Device level: inbound pair hellos parked until their key, handed to the call they name |
| `CallMedia` (530), `LiveCallMedia` (191), `CallEngine` (124) | A call's media: engine handle, its two paths, Direct → Hop hand-off; one per admission |
| `CallHopService` (45), `CallHopRanking` (269), `CallHopPlanning` (327) | Device level: relay deps, hop ranking (contacts ∪ directory ∪ DHT ∪ seeds), V050 planning |
| `lib/calls`: `CallParticipantLiveness`, `CallHopAttachLogic`, `SoftMigrateLogic`, `CallHopJoinLogic`, `CallHopPlan`, `PeerCapsLogic` (~1500) | Pure decisions the paths run |

Broadcast runs its own copy of the relay-seat mechanism: `BroadcasterWorkflow` (attach in order, a capture-thread
`Sender`, re-attach on loss) and `BroadcastViewerWorkflow` (attach, frame sink on relay I/O, re-admit on loss).

### The bug class this design must remove

Found 2026-11-30 (S0 fixes them in today's code, `fix/hop-media-channel`):

1. **A guest reattach seals with a stale key ring.** Each attach makes its own `SfuKeyRing` (`HopAttach::keys`).
   `StartGuestReattach` points rotations at the new ring (`channel_->MakeLive(at.keys)`) but does not restart the
   engine ("the engine is already live"), so the engine keeps the send function `MakeHopSendFn` built from the first
   attach's ring. After the next rotation (V003) this device seals with a key the others are dropping.
2. **The hop sender races the relay's teardown.** `CallHopMediaChannel::MakeSendFn` runs on the engine's capture
   threads and reads `relay_.relay`, a raw pointer reached through a reference to `CallHopService::relay_deps_` —
   which the owner overwrites on mesh stop (`CallStack` → `SetMediaRelayDeps({})`) and rebuilds after a rewire. No
   lifetime token is checked on that path; the read is a data race and the client may be gone.
3. **Cleartext branches.** `MakeFrameSink` delivers a frame unopened when the ring holds no key; `MakeSendFn` sends
   `pkt.payload` when `Current()` has none. Both break B003 / V004 (every hop carries opaque frames only).

All three are one shape: a data thread holding a value or reference whose owner replaces it, with no rule saying
what a data thread may hold. The pair leg does not have them (its leg coordinator refuses a bundle without a
`media_key` and keeps its own lock); the broadcaster's `Sender` holds a raw relay pointer too, safe today only by the
hub's teardown order (L015) — S2 pins it.

## Target

```
  calls (feature/calls)                              broadcast (feature/broadcast)
  invites, ring, lifecycle (LiveCall), roster +      tickets, program keys (B004), tips, the
  guests (V062), summaries, billing, key minting     ladder (B007), video levels (B009), viewer UI
  (V003/V068), who picks the hop (V050/V054)
     │ owns its LiveSessions; fills the ports          │ owns its LiveSessions; fills the ports
     ▼ commands down                    events up ▲    ▼
 ┌───────────────────────────── live: feature/live ─────────────────────────────┐
 │ LiveSession — one per session; its state's one writer, on kMediaSessionsOwner │
 │   participants by role · epoch key ring (one per session) · liveness          │
 │   engine handle · topology: Pair │ Hop │ Tree                                 │
 │   LivePathManager — choice, standby, re-anchor, migrate, reattach (mechanism) │
 │   legs: LivePairLeg (Amp bundle: connect, doorway, data plane)                │
 │         LiveRelaySeat (media_relay: attach, subscriptions, data plane)        │
 │ LiveDevice — one per device: pair doorway, media seat, relay seat, deps view  │
 └───────────────────────────────────────────────────────────────────────────────┘
   live lib/live (pure: planners, path policy, key ring, liveness, seat request, errors as codes)
   live domain/call_media (Amp transport, leg coordinator, seal contexts)
   media (the engine, through a neutral port) · pp-cpp-mesh (reach, media_relay client, AttachToMediaRelayAsync)
```

Composition, not inheritance (LS001): a product holds `LiveSession`s and passes its ports in; there is no base class
for a call or a show, and live never names either.

### Components

| Component | Responsibility | State owner | Today's code |
|---|---|---|---|
| `LiveSession` | The session's facts: participants (opaque id, role, stream id, liveness), the key ring, which topology and legs, the engine handle; routes leg events; emits events up | `kMediaSessionsOwner`, sole writer | `CallMedia`, the hop state clusters of `CallHopPath`, `ParticipantLivenessWatch` |
| `LivePathManager` | Which leg carries media; standby (K003), upgrade, re-anchor (K011, K013–K015), TX-only escalation, Pair → Hop hand-off (#431, monotonic V050), relay move, reattach with backoff, attach-wait, give-up — asking `ILivePolicy` at each choice | owner, inside the session | `CallDirectPath`'s Upgrade/Standby/Reanchor events, `CallHopPath`'s migrate flight, attach wait and guest reattach loop, broadcast's re-attach / re-admit loops |
| `LivePairLeg` | One Amp bundle to one participant: connect sequence over `PeerReachCoordinator`, glare, key wait, inbound hellos, receive gate, diagnostics | owner (control); its bundle on the io lane under the leg coordinator's lock | `CallMediaConnectCoordinator`, `CallConnectDiag`, pair parts of `CallDirectPath`, `domain/call_media` (already live's) |
| `LiveRelaySeat` | One seat on one `media_relay` in a role: the seat request (`MakeLiveRelaySeatRequest`), attach through `AttachToMediaRelayAsync`, subscriptions, publisher stream, loss observer | owner (control) | attach / reattach in `CallHopPath`, the attach loops of both broadcast workflows |
| `LiveFrameChannel` | A relay seat's data plane: seal with the session's ring under the product's frame context, open, admit wanted streams, freshness, drop counters | data threads, by the rules below | `CallHopMediaChannel`, broadcast's `Sender` and viewer `FrameSink` |
| `LiveDevice` | Device-level, never a "current session": the pair doorway (hello → session by id), the media seat (`CallMediaSeat`: one session has media, V036 / V055 3), the one relay client session (L013), a published view of the mesh's relay deps | owner | `CallMediaDoorway`, `CallHopService::RelayDeps`, the seat, `LiveCallMedia`'s stop-except |

`LiveSession` is the call level of V056 made neutral: it lives from the product's admission to its close (a failed,
open call keeps its session for Retry, V056 3). Only the session touches the engine (V057 1).

### Topologies

- **Pair:** two participants on a pair leg (direct, punched, or circuit-relayed; relayed standby per K003/K013).
  Calls' 1:1 and a group call before its third join (V038, V050).
- **Hop:** every participant on one relay seat as publisher and subscriber; one relay per session (B002: calls never
  tree). A group call from its third join; Pair → Hop is a hand-off, never back.
- **Tree:** one publisher seat and many subscriber seats, each on whichever relay the product's admission chose.
  Live does not build the tree: relays do (L005, B007), and the ladder that picks a viewer's relay is broadcast's.
  Live attaches, receives, and reports a lost seat; `ILivePolicy` says whether to retry the same relay or ask the
  product for another (the viewer's re-admission). Migration is off for it (B001, `MayMigrate` false).

## Threads

| Thread | Runs | May touch |
|---|---|---|
| `pp-media-sess` (`kMediaSessionsOwner`) | `LiveSession`, the path manager, legs' control, `LiveDevice`; the products' runners (`CallStack`, `BroadcastHub`) | session state (only writer); publishes views |
| Mesh io lane (`MeshPump`) | the pair leg coordinator (bundles, failover, its own lock), `PeerReachCoordinator`, relay client control | posts events to the owner; reads the pair leg's published view |
| Relay I/O (the `media_relay` client's frame reader) | inbound relay frames → open → engine | the seat's published view, the session's key ring (own lock), atomics |
| Engine capture, video and silence-keeper threads (`pp.keeper`, V067) | outbound packets → seal → send | the seat's or leg's published view, the key ring, a send port |
| Mesh `work` executor | attach continuations (`AttachToMediaRelayAsync`) | events to the owner only |

Rules (LS002), each against one of the bugs above:

1. **One writer.** Session state is written on the owner by the session and its owned parts; everything else sends
   it events (V055, V057 2). Data threads write only atomics and counters the owner reads on its tick (freshness,
   unopened frames), as `CallHopMediaChannel` does today.
2. **Data threads read a published view, never owner state.** The owner publishes `std::shared_ptr<const
   LiveLegView>` (the wanted streams, the local stream id, the frame context, the send port) and swaps it whole;
   a data thread loads it once per frame. No closure on a data thread captures something the owner may replace.
3. **Keys belong to the session.** One `SfuKeyRing` per session, created with it and outliving every leg and seat;
   legs never make their own. A reattach or a relay move changes the seat, not the ring (bug 1).
4. **A transport is reached through a closable port.** `LiveSendPort` (`shared_ptr`, `Send` returns false once
   closed) wraps the relay client or the pair bundle; the owner closes every port before the mesh's relay deps
   change, in L015's order (detach dependents → rewire → rebind). An in-flight send holds the port, never the client
   behind a reference (bug 2).
5. **No key, no frame.** Seal and open fail closed and count the drop (B003, V004); the session reports `KeyNeeded`
   (bug 3).
6. **Clocks and timers are injected.** Path code takes `pp::adp::Clock` from its owner (the leg's `MonotonicClock`;
   since S2's first step, #904, also the reads that were `util::MonotonicNowMs()` — 8 in `CallHopPath`, 4 in
   `CallHopMediaChannel`, 3 in `CallDirectPath` plus its 2 `steady_clock` reads, 2 in `CallMediaDoorway`); timers are
   delayed events from the runner (THREADING § Owner runners rule 2). The simulator drives both.
7. **Passive components.** Nothing in `feature/live` posts, schedules or waits (LS006): the products' runners host the
   sessions they create, and `check_owner_runners.sh` gets a `feature/live` row with no runner.

## Ports

Neutral vocabulary only (L002's litmus, V048): no *call*, *roster*, *guest*, *program*, *ticket*, *show*, *hop owner*.
Identifiers are opaque strings. Sketch (`capabilities/live/src/feature/live/LivePorts.h`):

```cpp
using LiveSessionId = std::string;   // a call id; a show's join handle
using LiveParticipant = std::string; // an account id (calls); a mesh PeerId (broadcast)

struct LiveSessionSpec {
  LiveSessionId id;
  LiveRole role;                     // this device's (lib/live)
  LiveTopology topology;             // Pair, Hop, Tree
  std::string relay_frame_context;   // the product's AEAD context bytes, e.g. CallMediaSfuContext(id)
  uint32_t local_stream_id = 0;      // PublisherStreamIdForIdentity(the product's identity)
};

class ILiveAdmission {               // who may take part, in which role
public:
  virtual ~ILiveAdmission() = default;
  virtual bool Admits(const LiveSessionId&, const LiveParticipant&, LiveRole) const = 0;
  /** A pair hello's mesh PeerId → the participant (empty: unknown; the hello is refused). */
  virtual LiveParticipant ParticipantForPeer(const LiveSessionId&, const std::string& peer_id) const = 0;
  /** The session still wants media (the doorway's session_open). */
  virtual bool Open(const LiveSessionId&) const = 0;
};

struct LiveSeatNotice { std::string relay_peer_id, relay_addr; uint32_t stream_id = 0; };
struct LiveSeatTrouble { std::string relay_peer_id, error; std::vector<std::string> reachable; };
struct LiveSeatRefused { LiveParticipant who; std::string reason; };
struct LivePunch { bool offer = true; ByteVector body; };
struct LiveGaveUpReaching {};
struct LiveKeyframeWanted { uint32_t stream_id = 0; };
struct LiveCaps { bool hosts_relay = false; std::string mobility; };
using LiveSignal = std::variant<LiveSeatNotice, LiveSeatTrouble, LiveSeatRefused, LivePunch, LiveGaveUpReaching,
                                LiveKeyframeWanted, LiveCaps>;

class ILiveSignals {                 // how session control reaches participants (fire and forget)
public:
  virtual ~ILiveSignals() = default;
  virtual void Send(const LiveSessionId&, const std::vector<LiveParticipant>& to, LiveSignal) = 0;
};                                   // inbound: the product decodes its wire, then LiveSession::OnSignal(from, signal)

class ILivePolicy {                  // what the session may do (S4: feature/live/ILivePolicy.h, as built)
public:
  virtual ~ILivePolicy() = default;
  virtual LivePathPolicy PathPolicy(const LiveSessionId&) const = 0;     // today's DecideCallPathPolicy (K013)
  virtual bool MayMigrate(const LiveSessionId&, LiveMigration) const = 0; // PairToHop, HopToPair, RelayMove; B001: Tree none
  virtual std::vector<LiveRelayCandidate> RelayCandidates(const LiveSessionId&) const = 0; // best first
  virtual LiveQuoteGate QuoteGate(const LiveSessionId&) const = 0;        // the payment gate, run on the relay's I/O
  virtual std::chrono::milliseconds AttachWait(const LiveSessionId&) const = 0; // waiting to be told the relay (45 s)
  virtual LiveRecovery Recovery(const LiveSessionId&, LiveLoss) const = 0;  // quick attempts, backoff, steady pace
  virtual LiveLivenessWindows Liveness(const LiveSessionId&) const = 0;     // quiet / gone (V067: 3 s / 30 s)
};
struct LiveRecovery { ms first_wait, after_network_move; int quick_attempts; std::vector<ms> backoff; ms steady_retry; };
enum class LiveLoss { RelaySeat, PairPath, PairDirect, PairStandby };  // a seat; a pair's path, direct link, standby
// LiveRelayCandidate, LiveRelayQuote: the mesh's MeshHopCandidate, MediaRelayQuote; LivePathPolicy: lib/live's
// CallPathPolicy (renamed in S5); LiveQuoteGate: std::function<Roe<void>(const LiveRelayQuote&)>.

namespace live_event {               // up, through the session's OwnerOutbox<LiveEvent>
struct Joined { LiveParticipant who; LiveRole role; };
struct Left { LiveParticipant who; LiveLeftWhy why; };    // bye, leave signal, gone (V067)
struct Quiet { std::vector<LiveParticipant> who; };       // V067: tiles read "Reconnecting…"
struct Degraded { LiveLegKind leg; LiveDegradation what; }; // TX-only, path lost, seat lost
struct Restored { LiveLegKind leg; };
struct PathChanged { LivePathKind now; };                 // direct / punched / relayed / relay seat
struct SeatTrouble { LiveParticipant from; LiveSeatTrouble detail; }; // the product decides who moves the seat
struct KeyNeeded { uint32_t epoch = 0; };                 // a hello or frames name an epoch the ring lacks
struct ShutOut {};                                        // V067 8: frames come and none opens
struct GaveUp { LiveErrorCode code; };                    // codes; the product owns the words
}
```

`ILivePolicy` as built in S4 (step a) differs from the first sketch in three places. The quote's gate is handed out
(`QuoteGate`, a function holding nothing) rather than asked (`AcceptQuote`): the mesh runs it on the relay client's
I/O thread, where a call into the product's object would hold owner state on a data thread (§ Threads rule 2).
There is no `Rates`: the product builds the seat request per attach (`LiveRelaySeat::Request`, its rates
included), so the path manager never sizes a seat and stays neutral (S4b's choice; calls size it as before:
`QuoteWantUpBps` up, times the others down). `LiveLoss` names what a session recovers: a relay
seat's transport (the guest reattach), and the pair's (S4c) — its last path (the re-anchor: at once, `after_network_move`
once the links settle, `steady_retry` after a miss), its direct link (the upgrade's punches) and its relayed standby (the
standby's asks); the last two give up (no steady pace), their first try after `first_wait`. Broadcast's B010 brings the
steps' start-over after a stable window and the viewer's give-up (S6). The path manager is two classes so far, one per
leg kind — `LivePathManager` (relay seat, S4b) and `LivePairPathManager` (pair, S4c) — each held by the path that drives
it until the session routes them (S5). A pair's own move onto a direct link (K013: never for a Mobile pair) stays
the pair's `PathPolicy` (`upgrade_to_direct`), not a `MayMigrate` answer. Calls answer the port with
`CallLivePolicy` (today's decisions, each pinned); a live session takes its product's policy when it is made
(`LiveSession(id, engine, policy)`, the participants' windows from `Liveness`) and lends it to its legs.

`ILiveSignals` as built in S5 (`feature/live/ILiveSignals.h`; the signals in `lib/live/LiveSignal.h`, so lib/ can name
them) differs from the sketch where the wire needed it: a refused seat carries a reason code (`LiveSeatRefusal`), not a
string — calls write the refusal's sentence on their wire themselves; a punch carries its fields (epoch, window,
addresses, peer), not an opaque body; an empty `to` is everyone else the product counts in the session (every fan-out
today). The ids are `lib/live/LiveIds.h`'s. The first `live_event` types came with their first reader (S5: calls' group
path reading `LiveRelayLeg`'s liveness step): `Left {who, Departed | Gone}`, `Quiet`, `CutOff {on, carrying}` and
`TakenAsGone` (the sketch's `ShutOut` split into what V067 8 reports: cut off, then asked back), `GaveUp
{LiveErrorCode}`, and `KeyNeeded {who}` (a pair's offerer before each attempt). They come back from the call that ran
the step (a passive part's answer), not yet through a session outbox: the session routes its legs in a later step.

Commands down are plain methods on the owner: `Start(spec)`, `ConnectPair(participant, offerer)`,
`TakeSeat(relay, auth)`, `MoveSeat(relay)`, `InstallKey(epoch, key, hold_for)`, `AddParticipant` /
`DropParticipant`, `OnSignal`, `OnNetworkMoved`, `Retry`, `Close`. A product decides; live does.

## How calls and broadcast map onto it

| Today's class | Target home |
|---|---|
| `CallHopMediaChannel` | live `LiveFrameChannel` (S3) |
| `CallHopPath`: attach, guest reattach, subscriptions, publisher announce, relay-loss watch | live `LiveRelaySeat` (S3) and `LivePathManager` (S4) |
| `CallHopPath`: who picks (V054), planned hop (V050), guest hints and refuse (V029), eject, `call_sfu_attach*` | calls `CallHopPolicy` filling `ILivePolicy` / `ILiveSignals` (S5) |
| `CallDirectPath`: connect, key wait, bundle callbacks, receive gate | live `LivePairLeg` (S3) |
| `CallDirectPath`: standby, upgrade, re-anchor, TX-only escalation, failure decision | live `LivePathManager` (S4), decisions already in `lib/live` |
| `CallDirectPath`: failed-open Retry, offerer key resend, chrome reports | calls (S5): Retry is a command, the resend answers `KeyNeeded` |
| `CallMediaConnectCoordinator`, `CallConnectDiag` | live, with the pair leg (S3) |
| `CallMediaDoorway`, `CallHopService::RelayDeps`, `CallMediaSeat` use | live `LiveDevice` (S3) |
| `CallMedia`, `CallEngine`, `LiveCallMedia` | live `LiveSession`, `LiveEngineHandle`; calls keeps a map call → session and its V050 decide-on-accept (S3, S5) |
| `CallHopRanking`, `CallHopPlanning` | calls: inputs to `ILivePolicy::RelayCandidates` (contacts, V030 caps, privacy T4) |
| `CallReachSignals` | calls: the punch carrier behind `ILiveSignals` (`LivePunch`) |
| `ParticipantLivenessWatch`, `PublisherFrameFreshness`, `CallHopAttachLogic` (attach wait) | `lib/live` (S3–S4); thresholds from `ILivePolicy::Liveness` |
| `SoftMigrateLogic`, `CallHopJoinLogic`, `CallHopPlan`, `PeerCapsLogic` | stay `lib/calls` (who picks, joins, caps) |
| `CallMediaKeyExchange`, `ICallMediaKeyStore` | stay calls (mint, wrap, send, persist; V011) — the ring is live's |
| `BroadcasterWorkflow`: `Sender`, attach in order, re-attach | live `LiveRelaySeat` as Publisher + `LiveFrameChannel` (S6); program, key, tips stay |
| `BroadcastViewerWorkflow`: attach, `FrameSink`, re-admit loop | live `LiveRelaySeat` as Subscriber (S6); ticket, ladder, video level stay |

**What stays product.** Calls: invites, ringing, `LiveCall` and its phase, roster and guests, summaries, billing, key
minting and distribution, who picks and when (V050, V054), its relay ranking, its words. Broadcast: tickets, program
keys (B004: stable, no rotation on leave), tips and announce, the ladder (B007), video levels (B009), its words.

## Wire

Unchanged in S0–S6 (Hongwei, 2026-11-30). Live speaks `LiveSignal`s; each product maps them to its wire:

| `LiveSignal` | Calls' wire (unchanged) | Broadcast |
|---|---|---|
| `LiveSeatNotice` | `call_sfu_attach` | the tip's hop and L1 hints (announce) |
| `LiveSeatTrouble` | `call_sfu_attach_failed` (V029) | none: the viewer re-admits through the ladder |
| `LiveSeatRefused` | `call_hop_refuse` | the hop's admission Refuse |
| `LivePunch` | `call_punch_offer` / `call_punch_answer` | none |
| `LiveGaveUpReaching` | `call_connect_give_up` (H013) | none |
| `LiveKeyframeWanted` | `call_video_refresh` | none |
| `LiveCaps` | `caps` in `call_invite` / `call_accept`, `call_caps_update` (V030, K005) | none |

Bytes live already puts on the wire stay as they are and stay pinned: the relay's `call_id` field (L006), the seal
contexts (`call-media|`, `call-media-sfu|`, `broadcast-media|`, passed in as `relay_frame_context`), the stream ids,
the call-media control codec, the Amp protocol id. A neutral `live_*` family (S7) is a new signal set beside
`call_*`: under release 1's range rule ([RC001](../release-compatibility/DECISIONS.md#rc001--compatibility-within-a-supported-range-from-release-1-on);
the freeze in [COMPATIBILITY.md](../../docs/contracts/COMPATIBILITY.md) until release 1 ships) an app must keep
sending and reading `call_*` while any supported release lacks `live_*`, so it needs an item on the
[release-compatibility work list](../release-compatibility/INVENTORY.md#4-release-1-work-list) before it starts.

## The fake-network simulator (S2)

A deterministic, in-process network for live's tests, built **before** any path code moves (LS004), first against
today's `CallHopPath` / `CallDirectPath` so its traces pin today's behaviour.

- **Where:** `pp_live_testing`, used by live's, calls' and broadcast's tests: in
  `capabilities/live/src/domain/call_media/testing/` (the layer whose ports it fakes) until S3 brought `feature/live`
  into the gate; in `capabilities/live/src/feature/live/testing/` since.
- **Clock and owner:** a manual clock (`pp::adp::Clock`, which rule 6's injected reads take), a `QueueOwnerExecutor`
  drained step by step (`DrainUntil`, [TEST_STRATEGY § Deterministic tests](../../docs/ops/TEST_STRATEGY.md#deterministic-tests)).
  No real threads: the data-plane "threads" are steps the simulator runs in a fixed order, and a seed per test drives
  every random choice. Same seed, same trace.
- **What it simulates:** devices and links with delay, loss and reorder; a link going down and back; a relay (quote,
  accept or refuse, capacity full, forward by stream id, its session dropped, the relay gone); roaming (an address
  change, `OnLocalNetworkMoved`, a mobility class flip, K012–K013); NAT matrices where direct fails and punched or
  circuit works (K015; V025: no auto-relay for a pair); one-way media (TX-only); a mesh rewire while frames flow
  (bug 2); a rotation during a reattach (bug 1); a device asleep past the window (V067 6).
- **What it fakes:** `ICallMediaTransport` (pair bundles), `IMediaRelayClient`, `IDialRegistry`,
  `ICircuitHopReach` (fakes of each exist in calls' and live's tests today), and the engine port: each participant
  sends a sealed audio frame every 40 ms (V067 1) and records what it receives.
- **What it checks:** a golden trace per scenario — the events up (today's `DirectReport` / `HopReport`, later
  `LiveEvent`), frames delivered per participant, drops by cause — plus invariants on every step: no cleartext
  frame, no send after a port closed, one writer (debug owner asserts).
- **Where the traces are:** one golden file per scenario beside the tests that record it —
  `capabilities/calls/src/feature/calls/tests/live_traces/` (`pair_*`, `hop_*`: `call_live_traces_pair_test`,
  `call_live_traces_hop_test`) and `capabilities/broadcast/src/feature/broadcast/tests/live_traces/`
  (`broadcast_*`). A line is `+<ms> <who> <what>`: the reports up, the transport's and the relay's events, and per
  window the frames that reached each participant (`frames A:25`) and what each opened by sender and key epoch
  (`opened C@2:25`), never a line per frame; the lines of one millisecond are sorted, so two steps at the same
  manual time may swap. `PP_UPDATE_LIVE_TRACES=1` rewrites the files, for a change made on purpose (LS004: in a
  named commit with the reason).

## Repo-readiness

`live` must build and test with only what is below it, headless, so it can leave with the realtime repo
(CR003 / CR027) or alone when a second app needs it (CR005). Blockers found, and the step that removes each:

| Blocker | Where | Step |
|---|---|---|
| The engine is GUI-only: path code uses `lib/media/MediaEngine.h` (`MediaPacket`, `PacketSendFn`, `StartDuplex`), and `pp_lib_media` exists only when `PP_BROWSER_HEADLESS` is off (calls' and broadcast's features too) | `CallHopMediaChannel`, `CallMedia`, `CallEngine`; `capabilities/media/CMakeLists.txt` | S3: a neutral engine port (packet type in `pp_media_common`), the app adapts `MediaEngine` — done: `IMediaSessionEngine` and `MediaPacket` in `common/media_engine`, `MediaEngineAdapter` in media's lib, built beside the engine (`CallStack`; `ProductStack` with `LiveDevice`) |
| The pricing hook: the hop quote gate calls `InitiationPricing::CheckRelayQuotePayable`; live may not include pricing | `CallHopPath::RelayQuotePricingGate` | S4: `ILivePolicy::QuoteGate` — done: calls' `CallLivePolicy` holds the pricing call; the hop path asks the port |
| User text: 31 `Localized(...)` calls in the two paths; `CallNoticeIsLocalizedCopy` compares against translated copy; the `call.*` keys are pp-browser's catalogs | `CallHopPath`, `CallDirectPath`, `lib/live/CallMediaErrorText` | S5: live reports `LiveErrorCode`s; products own words ([capability-repos § Rules](../capability-repos/DESIGN.md#rules) 1) — done: `CallMediaErrorText` is calls', its copy check gone (calls' notices carry their key), live's give-ups are codes; left: the quality label keys in `common/media/CallMediaHealth` (the app's words) |
| Contacts and caps in relay ranking (`IContactBook`, `MeshNodeReputation`, V030 caps learned from call control) | `CallHopRanking` | stays calls, behind `ILivePolicy::RelayCandidates` |
| Call vocabulary in live's names (`Call*` files, `common/media/`, `domain/call_media/`) | live | S5 renames (LS003); wire names unchanged |
| The gate and the standalone build know no `feature/live` | `check_capability_edges.py`, `cmake/PpBrowserCapabilities.cmake`, `check_owner_runners.sh` | S3; a `capabilities` CI job for `-DPP_CAPABILITIES=live` in S5 |
| Namespaces stay `pbr::` with mirrored include paths | all | deferred as for every capability (capability-repos DESIGN open question 1) |

## Risks and pins

| Risk | Pinned by |
|---|---|
| A move changes behaviour nobody notices until a phone does | S2's golden traces, run before and after every step; the compose tests (`call_group_stack_compose_test`, `call_dual_stack_compose_test`, broadcast's three-node test) |
| A wire byte moves | Byte pins: the path signals' JSON (`call_sfu_attach*`, `call_hop_refuse`, `call_media_key`, `call_caps_update`, `call_punch_*`, `call_connect_give_up`, `call_video_refresh`), the seat request (4d), stream ids and seal contexts (4a), a sealed frame for a fixed key / epoch / seq, the call-media control codec |
| A timing moves | Constants pinned: V067 3 s / 30 s / 75 s, V068 3 s hold and grace, guest reattach (3 quick at 400 ms × n, then 3 s), K008 cadences, broadcast's recovery ([B010](../peer-scoped-broadcast/DECISIONS.md#b010--relay-loss-recovery-only-end-ends-a-show-a-viewer-stops-after-30-s-without-media): 0.5, 1, 2, 4 s then 5 s, steps start over after 30 s stable, viewer stops after 30 s without media) |
| The simulator is not the network | S6 waits for the lab on real NATs (Leo's pp-lab runner): B-HARD-GROUP-CALL-NAT, B-HARD-BCAST-NAT, the COLD phases |
| Broadcast inherits a call habit (rotation, migration) | `MayMigrate` false and no rotation for Tree, pinned by a simulator scenario (B001, B004) |
| One relay client session per mesh host (L013) | `LiveDevice` arbitrates it as today; a call and a show at once stay refused with a reason |
| The doorway's parked hellos and the seat move device level twice | `LiveDevice` built in S3 in one PR with its tests (`call_media_test`, `live_call_media_test` moved) |

## Status lines that change on acceptance

Changed on acceptance (S1), in the same PR, each with a link to the LS entry:

- media-client-layers [L001](../media-client-layers/DECISIONS.md#l001--broadcast-is-a-sibling-feature-of-calls-not-part-of-the-call-path):
  "amended by LS001: the shared part is a stateful engine by composition; still no base class".
- media-client-layers [L009](../media-client-layers/DECISIONS.md#l009--relay-attach-is-a-stateless-capability-recovery-stays-with-each-feature):
  "superseded as to recovery mechanism by LS001; the attach stays a stateless function in the mesh".
- peer-scoped-broadcast [B008](../peer-scoped-broadcast/DECISIONS.md#b008--broadcast-client-code-leaves-the-call-stack):
  "amended by LS001: broadcast shares live's engine, not only neutral layers".
- p2p-av-calls [V056](../p2p-av-calls/DECISIONS.md#v056--device-level-and-call-level-the-media-paths-are-per-call-objects)
  and [V057](../p2p-av-calls/DECISIONS.md#v057--the-calls-media-is-the-paths-only-way-to-the-engine-parts-report-events):
  "decision 6's split limit superseded by LS002; the device and call levels move to live's `LiveDevice` and
  `LiveSession`".
- capability-repos [CR029](../capability-repos/DECISIONS.md#cr029--two-axes-audience-layers-and-planes-below-thin-products):
  a note under "Move 4, as agreed": "the `Call*` names stay" amended by LS003.
- `capabilities/live/docs/README.md` and `lib/live/LiveSession.h`'s comment ("no session class").

## Open questions (Hongwei), with the default taken if none

All five settled: the default (Hongwei, 2026-12-01). Each is recorded under the decision it belongs to in
[DECISIONS.md](DECISIONS.md) (1 and 5 under LS001, 2 and 3 under LS003, 4 under LS006).

1. **Who mints and sends keys.** Settled: the default (Hongwei, 2026-12-01). Default: the product (calls rotates on
   leave and sends `call_media_key`, V003 / V068; broadcast keeps one key per show in its tickets, B004). Live holds
   the ring and V068's hold. Alternative: rotation in live with the wrap and send behind `ILiveSignals` — more shared,
   but it pulls calls' key store in.
2. **The name `LiveSession`.** Settled: the default (Hongwei, 2026-12-01). `lib/live/LiveSession.h` already holds
   `LiveRole` and the seat request. Default: that file becomes `lib/live/LiveRole.h` in S3, and
   `feature/live/LiveSession` is the session.
3. **Rename directories with the identifiers (LS003)?** Settled: the default (Hongwei, 2026-12-01). Default: one
   mechanical PR at the end of S5 renames files, types and the `common/media/`, `domain/call_media/` paths together;
   wire strings and `call.*` text keys stay.
4. **A call and a broadcast at once.** Settled: the default (Hongwei, 2026-12-01). Default: still refused (L013, one
   relay client session per host); per-holder client sessions stay a pp-cpp-mesh Later item. The engine does not
   block it.
5. **Liveness for broadcast.** Settled: the default (Hongwei, 2026-12-01). Default: none added; Tree keeps today's
   behaviour (a viewer watches its seat, not each viewer). Turning on publisher liveness for viewers is a product
   change for later.

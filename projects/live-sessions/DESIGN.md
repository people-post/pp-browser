# Live sessions — design

**Status:** proposed 2026-11-30; accepted by Hongwei 2026-12-01 (LS001–LS006 as written, the open questions on their
defaults). § Target's session and participants: [LS007](DECISIONS.md#ls007--session-and-participants-the-only-things-a-product-and-its-ui-see),
accepted by Hongwei 2026-12-03; built in S5c (§ Components, "As built in S5c"). Decisions: [DECISIONS.md](DECISIONS.md) (LS001–LS007); steps: [PHASES.md](PHASES.md). Measured on `docs/live-sessions-design` (stacked on #889, CR029 move 4d).

## Goal

One live-session engine in `live`, composed by calls and broadcast. Live owns the mechanism of a realtime media
session — who is in it by role, its keys, its legs, its paths and their recovery — and products own what the session
means: who may join, how control reaches people, and what the session may do (migrate, spend, give up). Every step
keeps behaviour, wire and stored data unchanged; the code moves only after a simulator and byte pins hold it (LS004).

## Where we are

Move 4 (CR029, "Move 4, as agreed") gave `live` the vocabulary and the pure logic: roles and the relay seat request
(`lib/live/LiveSession`, `LiveRole.h` since S3), the key ring (`LiveKeyRing`), the planners' tables, the path policy, the seat
(`LiveMediaClaim`), and the pair leg's transport (`domain/transport`: `LiveAmpTransport`,
`LiveLinkCoordinator`, about 3500 lines, the bundles on the mesh's io lane). The stateful paths stayed in calls:

| Today (calls `feature/calls`, lines .h+.cpp) | What it does |
|---|---|
| `CallHopPath` (3405) | Hop planner, SoftMigrate, attach, guest reattach, subscriptions, liveness tick, key install — one hop state (V057 6) |
| `LiveFrameChannel` (279) | Hop data plane: seal / open with the attach's ring, publisher streams, freshness (V067) |
| `CallDirectPath` (2450) | Pair planner: key wait, connect, TX-only escalation, standby, upgrade, re-anchor, failed-open Retry |
| `LivePairPath` (504), `LiveConnectDiag` (429) | Pair connect sequence over `PeerReachCoordinator`; its diagnostics |
| `LiveDoorway` (293) | Device level: inbound pair hellos parked until their key, handed to the call they name |
| `CallMedia` (530), `LiveCallMedia` (191), `LiveEngineHandle` (124) | A call's media: engine handle, its two paths, Direct → Hop hand-off; one per admission |
| `CallHopService` (45), `CallHopRanking` (269), `CallHopPlanning` (327) | Device level: relay deps, hop ranking (contacts ∪ directory ∪ DHT ∪ seeds), V050 planning |
| `lib/calls`: `CallParticipantLiveness`, `CallHopAttachLogic`, `SoftMigrateLogic`, `CallHopJoinLogic`, `CallHopPlan`, `PeerCapsLogic` (~1500) | Pure decisions the paths run |

Broadcast runs its own copy of the relay-seat mechanism: `BroadcasterWorkflow` (attach in order, a capture-thread
`Sender`, re-attach on loss) and `BroadcastViewerWorkflow` (attach, frame sink on relay I/O, re-admit on loss).

### The bug class this design must remove

Found 2026-11-30 (S0 fixes them in today's code, `fix/hop-media-channel`):

1. **A guest reattach seals with a stale key ring.** Each attach makes its own `LiveKeyRing` (`HopAttach::keys`).
   `StartGuestReattach` points rotations at the new ring (`channel_->MakeLive(at.keys)`) but does not restart the
   engine ("the engine is already live"), so the engine keeps the send function `MakeHopSendFn` built from the first
   attach's ring. After the next rotation (V003) this device seals with a key the others are dropping.
2. **The hop sender races the relay's teardown.** `LiveFrameChannel::MakeSendFn` runs on the engine's capture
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

A product and its UI see two things in live: **`LiveSession`**, one per session, and **`LiveParticipant`**, one per
remote participant in it ([LS007](DECISIONS.md#ls007--session-and-participants-the-only-things-a-product-and-its-ui-see),
proposed). What is the same for everyone in a session belongs to the session. In a group call on a relay that is one
path, one capture, one encode, one seal and send, one bitrate, one key ring and one recovery for the whole call (V050:
from the third join one relay seat carries everyone; V004: a frame is sealed once). What belongs to one remote
participant is the participant's: their stream, decode, liveness, state and stats. Legs, seats, path managers,
relays, migration and rotation sit behind the session.

```
  calls (feature/calls)                               broadcast (feature/broadcast)
  invites, ring, lifecycle (LiveCall), roster +       tickets, program keys (B004), tips, the
  guests (V062), summaries, billing, key minting      ladder (B007), video levels (B009), viewer UI
  (V003/V068), who picks the hop (V050/V054)
     │ holds its LiveSessions; fills ILivePolicy, ILiveSignals        │ same
     ▼ "me" → the session, "them" → a participant      events up ▲    ▼
 ┌──────────────────────── live: feature/live, what products and UIs see ────────────────────────┐
 │ LiveSession: one per session; owner pp-media-sess, the only writer                             │
 │   me: start, mute, camera, retry, close · keys in · the product's signals in · events up       │
 │   LiveParticipant per remote participant: id, role, stream, their sender state, liveness,       │
 │     what we take of them, stats; in a pair topology, the link to them                          │
 │   LiveSessionView: the session and each participant, published whole, read on any thread       │
 ├──────────────────────────────── hidden behind the session ─────────────────────────────────────┤
 │ the key ring (one per session) · the engine handle · the events' outbox                        │
 │ paths: LivePairPath (Amp bundle) · LiveRelayPath + LiveRelaySeat + LiveFrameChannel            │
 │ LiveDevice: one per device; pair doorway, media seat, relay view (lent to both products)       │
 └─────────────────────────────────────────────────────────────────────────────────────────────────┘
   live lib/live (pure: planners, path policy, key ring, liveness, seat request, errors as codes)
   live domain/transport (Amp transport, leg coordinator, seal contexts)
   media (the engine, through IMediaSessionEngine; per-stream decode and playout stay there)
   pp-cpp-mesh (reach, media_relay client, AttachToMediaRelayAsync)
```

Composition, not inheritance (LS001): a product holds `LiveSession`s and passes its ports in; there is no base class
for a call or a show, and live never names either. A peer-does-everything class (network, audio, video and path per
peer) fits a 1:1 call but not a group on a relay, where those are one per call (LS007, Alternatives).

### Components

Each component as a card ([COMPONENTS.md](../../docs/architecture/COMPONENTS.md)): what it owns, its thread, what
comes in and goes out, what it asks a policy, how it fails, what tests it, and its size. **Session** and
**Participant** are what the product and its UI see. **Path**, **Sender**, **Receiver** and **Keys** sit behind the
session. **Signals** and **Policy** are ports the product fills, and **Device** is device level.

| Card | Owns | Thread | Commands in | Events out | Policy asked | Fails how | Tested by | Size (today → target) |
|---|---|---|---|---|---|---|---|---|
| **Session** (`LiveSession`) | The session: its participants, its paths (the relay path with its seat and frame channel; the pair path), the engine's start under the device's claim, "me" (muted, camera), its view (`LiveSessionView`) | owner (`kMediaSessionsOwner`), sole writer (its participants included: its paths report through `ILiveParticipantsOwner`); builds the view whole for the product's snapshot | as built: `Admit`, `Remove`, `SetSenderState`, `SetSelf`, `OpenRelayPath` / `CloseRelayPath`, `OpenPairPath` / `ClosePairPath`, `TakeSeat`, `MoveSeat`, `LeaveSeat`, `StopRelayPath`, `ConnectPair`, `StartEngineFor`, `HoldMediaClaim`, `MayHandOffPair`, `SetMuted`, `SetCamera`, `StreamIdOf`, `View`; target adds `InstallKey`, `OnSignal`, `OnNetworkMoved`, `Retry`, `Close` | `Left`, `Quiet`, `CutOff`, `TakenAsGone`, `GaveUp {LiveErrorCode}` through its outbox (the product's); target adds `Joined`, `Heard`, `PathChanged` | `MayMigrate`, `Liveness` | `GaveUp` with a code; a failed, open session stays for `Retry` (V056 3) | `live_session_test` on `FakeLivePolicy` (participants, claim, paths); the simulator; S2's 25 traces | 126 → 395 (S5c), target ~600 (the paths' sequencing from calls) |
| **Participant ×N** (`LiveParticipant`, its table `LiveParticipants`) | One remote participant: id, role, stream id (computed once), sender state (`LiveSenderState`, the product's), V067 clock and quiet (`LiveParticipantClock`); a departed one stays until its leave is reported | owner; written only by the session, read const by its paths and through the view (`LiveParticipantView`) | `Admit` / `Remove` / `SetSenderState` (through the session), the watch's stepped clocks (applied by the session); target adds `SetWantVideo`, `RequestKeyframe` | through the session, carrying its id | `Liveness` windows, through the session | taken as gone → `Left {Gone}`, its stream released | `live_session_test`; the liveness tests with participant-held clocks; S5c's per-participant trace lines and screen pin | 218 + 62 (the view) as built in S5c |
| **Path** (one at a time: pair link \| relay seat) | Its link or seat, its streams and its recovery (LS003 3). Pair: `LivePairPath` (connect, upgrade, standby, re-anchor, TX-only, the key wait). Relay: `LiveRelayPath` on its `LiveRelaySeat` (attach, subscriptions, reattach, move, announce) | owner (control); the pair bundle on the io lane under the leg coordinator's lock; relay frames on relay I/O | connect, take / move the seat, `OnSignal`, `OnNetworkMoved`, close | `PathChanged`, `Degraded` / `Restored`, `SeatTrouble`, `GaveUp` | `PathPolicy`, `Recovery(loss)`, `RelayCandidates`, `QuoteGate`, `AttachWait`, `MayMigrate` | each loss runs `Recovery`'s schedule, then `GaveUp` | the path managers' tests; 9 pair and 14 hop traces | pair 580 + 284; relay 201 + part of 936 + 335 |
| **Sender** | My outgoing media after the engine encodes: seal with the current key under the product's frame context, send through the send port; the bitrate asked of the engine (adaptation) | the engine's capture and keeper threads read the leg's view; adaptation on the owner | the owner publishes the view; adaptation targets | drop counters (the owner reads them) | none (adaptation's tables are `lib/live`'s) | no key or a closed port → a counted drop (§ Threads rules 4, 5) | `live_frame_channel_test` (the sealed-frame pin), adaptation tests | the send half of `LiveFrameChannel`, `LiveSendPort` (77), adaptation in `LiveRelayPath` |
| **Receiver ×stream** | One remote stream's intake: wanted or not, opened under the ring, freshness (seq per channel and instance), handed to the engine's decoder for that stream. Decode and playout stay the engine's | relay I/O (the io lane in a pair) reads the view and writes freshness and counters; the engine's threads decode | want or drop the stream (the owner, through the view) | last-fresh times, unopened counts (read on the owner's tick) | none | no key → counted, `KeyNeeded`; frames that never open → cut off (V067 8) | `live_frame_channel_test`; the engine's stream tests | the sink half of `LiveFrameChannel`; the engine's per-stream maps |
| **Keys** | The session's epochs: which seals, which open, V068's hold, a pair's key wait | its own lock, any thread | `Install(epoch, key, hold)`, `NoteOpened` | `KeyNeeded` | none (the product mints, LS001) | no key → seal and open fail closed | the key ring's tests; the rotation-in-reattach trace | `LiveKeyRing` 166 + `LivePairPath` 110 |
| **Signals** (port; calls fill it with `CallLiveSignals`) | Nothing in live: the mapping of `LiveSignal`s onto the product's wire | owner | `Send(session, to, signal)` | the product decodes its wire, then `OnSignal` | — | fire and forget | the `call_*` byte pins | 28; calls' 82 + 125 |
| **Policy** (port; calls fill it with `CallLivePolicy`) | Nothing: the product's answers | owner | the questions above | — | — | — | the pinned constants (V067, V068, guest reattach, K008) | 113; calls' 166 |
| **Device** (`LiveDevice`) | Device level: the pair doorway, the media seat, the relay view | owner | lend, reset | to the session named by the hello or attach | — | a hello for no open session is refused | the doorway's and the seat's tests | 118 + 316 + 348 |

**As built in S5c** (LS007; COMPONENTS.md's checklist run on each card):
- The session holds its paths, and calls command it where a path starts, moves, leaves or stops (`ConnectPair`,
  `TakeSeat`, `LeaveSeat`, `StopRelayPath`; `MoveSeat` is built and tested, while calls' two moves still leave and
  take in separate steps because calls' gates and the flight's claim sit between them). The path drivers are gone:
  `CallMedia` holds calls' two paths, and their tests fake the transport and ports instead. What is not done: calls'
  `CallHopPath` and `CallDirectPath` still sequence the paths' own steps — the relay path's flight, attach wait and
  recovery (about 150 calls), the pair path's upgrade, standby, re-anchor and key wait (about 60). Moving that into
  the paths behind policy ports is the next design step; it is where calls' paths shrink to policy.
- The participant (Q9's alternative, as settled): it holds the peer's state only; the pair's link is the session's
  `LivePairPath`. Each participant's V067 clock and quiet are its own; the watch keeps the session-wide checks and
  returns stepped clocks, which the session — the participants' one writer — applies. The view carries `quiet`, not a
  liveness enum; level and stats are not in it yet (the engine keeps them by stream; PHASES S5 "Later"). A
  participant's mobility class stays in `LivePathMobility` (by session and participant): caps come with the invite,
  before the call's session admits anyone.
- One writer: the session and its parts, on the owner. The product's workflow tells the session who is in during the
  same owner step that writes its rows, so every read the paths make sees the rows' word.

`LiveSession` is the call level of V056 made neutral: it lives from the product's admission to its close (a failed,
open call keeps its session for Retry, V056 3). Only the session touches the engine (V057 1).

### The surface (sketch)

Neutral vocabulary (§ Ports): no *call*, *roster*, *guest*, *program* or *ticket*. `LiveParticipantId` is today's
`LiveParticipant` string alias, renamed in S5b so the class can take the name.

```cpp
class LiveSession {                     // feature/live; owner thread only, unless marked
public:
  LiveSession(LiveSessionSpec, IMediaSessionEngine&, const ILivePolicy&, ILiveSignals&, LiveDevice&,
              OwnerOutbox<LiveEvent>&);
  // me
  Roe<void> Start();                    // takes the seat and the engine; the path manager picks the leg
  void SetMuted(bool);
  Roe<void> SetCamera(bool on, int display_rotation_degrees);
  void Retry();                         // a failed, open session (V056 3)
  void Close();
  // the product's decisions and inputs
  LiveParticipant& Admit(const LiveParticipantId&, LiveRole);  // the product's roster says they are in
  void Remove(const LiveParticipantId&, LiveLeftWhy);          // a leave, a removal, an ejection
  void ConnectPair(const LiveParticipantId&, bool offerer);   // Pair: who dials is the product's (V038)
  void TakeSeat(const LiveRelayCandidate&);                    // Hop / Tree: which relay is the product's (V054, B007)
  void MoveSeat(const LiveRelayCandidate&);                    // asked of MayMigrate; Pair → Hop included
  void InstallKey(uint32_t epoch, ByteVector key, std::chrono::milliseconds hold_for); // minted by the product (LS001)
  void OnSignal(const LiveParticipantId& from, const LiveSignal&);
  void OnNetworkMoved();
  // reads
  LiveParticipant* Find(const LiveParticipantId&);
  template <class F> void ForEachParticipant(F&&) const;
  std::shared_ptr<const LiveSessionView> View() const;  // any thread
};

class LiveParticipant {                 // owned by its session; owner thread only
public:
  const LiveParticipantId& Id() const;
  LiveRole Role() const;
  uint32_t StreamId() const;            // PublisherStreamIdForIdentity(id), once
  void SetSenderState(LiveSenderState); // muted, camera, on hold, paused: what the product's wire says
  void SetWantVideo(bool);              // subscribe to their video, or not (audio always: V067)
  void RequestKeyframe();
  LiveParticipantView View() const;     // id, role, stream, sender state, liveness, has video, level, stats
};

struct LiveParticipantView { LiveParticipantId id; LiveRole role; uint32_t stream_id;
  LiveSenderState sender; LiveLiveness liveness; bool video = false; float level = 0; LiveStreamStats stats; };
struct LiveSessionView { LiveSessionId id; LivePathKind path; bool muted, camera_on;
  std::vector<LiveParticipantView> participants; };
```

Events up keep the `live_event` set (`Left`, `Quiet`, `CutOff`, `TakenAsGone`, `GaveUp`, `KeyNeeded`) and gain
`Joined {who}` and `Heard {who}` (back from quiet). Every per-person event carries a `LiveParticipantId`. They go
through the session's outbox, never as return values from a leg.

**Threads.** The session and its participants live on the owner, which writes everything. After each step the owner
publishes `LiveSessionView` (a `shared_ptr<const>`, swapped whole: rule 2 below). Data threads keep reading the leg's
`LivePathView` and never a participant. The UI reads the view through its product's snapshot (calls: `CallUiState`)
and sends commands through the product's UI backend by participant id. Frames are still read from `IMediaView` by the
participant's `stream_id` from the view, not hashed again.

### Topologies

- **Pair:** one participant, whose link is a pair leg (direct, punched or circuit-relayed; relayed standby per K003 /
  K013). Calls' 1:1, and a group call before its third join (V038, V050). The pair's path manager is the session's.
- **Hop:** every participant on one relay seat; the seat, the frame channel, the encode and the key ring are the
  session's, and each participant holds its stream (wanted, fresh, liveness, decode as a stream id in the engine).
  One relay per session (B002: calls never tree). A group call from its third join. Pair → Hop is a hand-off, never
  back: the participants stay and only the session's leg changes (the pair link goes once the others are heard, #431).
- **Tree:** one publisher seat and many subscriber seats, each on whichever relay the product's admission chose.
  A viewer's session has one participant, the publisher. A broadcaster's has none, because nothing knows its viewers
  today (the ticket server sees each one and keeps none). Live does not build the tree: relays do (L005, B007), and
  the ladder that picks a viewer's relay is broadcast's. Live attaches, receives and reports a lost seat; `ILivePolicy`
  says whether to retry the same relay or ask the product for another (the viewer's re-admission). Migration is off
  for it (B001, `MayMigrate` false). B010's viewer stop (30 s without media after a relay loss) stays broadcast's.

### What the product and the UI see

- **Calls:** its own `LiveCall` and rows, invites, ring, guests and who may remove them (V062), key minting and
  rotation (V003 / V068), who picks the hop (V050 / V054); and, in live, `LiveSession`, `LiveParticipant`, the events,
  the lent `LiveDevice`, and the two ports it fills (`ILivePolicy`, `ILiveSignals`). Today calls include 42 of live's
  headers; this would be about 8.
- **The UI:** the product's snapshot with the `LiveSessionView` in it, `IMediaView` for frames and levels, and its
  own per-tile state (spotlight, speaking ring, names, textures). "Me" buttons go to the session; "them" (a tile's
  video, a keyframe, remove a guest) go to a participant by id, or to calls for calls' rules (removal is calls'
  `call_remove`, then `Remove`).
- **Hidden:** legs, seats, the frame channel, send ports, path managers, the key ring and its hold, the doorway, the
  leg coordinator, relays and their ranking, migration, rotation, liveness's mechanism.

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
   unopened frames), as `LiveFrameChannel` does today.
2. **Data threads read a published view, never owner state.** The owner publishes `std::shared_ptr<const
   LivePathView>` (the wanted streams, the local stream id, the frame context, the send port) and swaps it whole;
   a data thread loads it once per frame. No closure on a data thread captures something the owner may replace.
3. **Keys belong to the session.** One `LiveKeyRing` per session, created with it and outliving every leg and seat;
   legs never make their own. A reattach or a relay move changes the seat, not the ring (bug 1).
4. **A transport is reached through a closable port.** `LiveSendPort` (`shared_ptr`, `Send` returns false once
   closed) wraps the relay client or the pair bundle; the owner closes every port before the mesh's relay deps
   change, in L015's order (detach dependents → rewire → rebind). An in-flight send holds the port, never the client
   behind a reference (bug 2).
5. **No key, no frame.** Seal and open fail closed and count the drop (B003, V004); the session reports `KeyNeeded`
   (bug 3).
6. **Clocks and timers are injected.** Path code takes `pp::adp::Clock` from its owner (the leg's `MonotonicClock`;
   since S2's first step, #904, also the reads that were `util::MonotonicNowMs()` — 8 in `CallHopPath`, 4 in
   `LiveFrameChannel`, 3 in `CallDirectPath` plus its 2 `steady_clock` reads, 2 in `LiveDoorway`); timers are
   delayed events from the runner (THREADING § Owner runners rule 2). The simulator drives both.
7. **Passive components.** Nothing in `feature/live` posts, schedules or waits (LS006): the products' runners host the
   sessions they create, and `check_owner_runners.sh` gets a `feature/live` row with no runner.

## Ports

Neutral vocabulary only (L002's litmus, V048): no *call*, *roster*, *guest*, *program*, *ticket*, *show*, *hop owner*.
Identifiers are opaque strings. Sketch (`capabilities/live/src/feature/live/LivePorts.h`):

```cpp
using LiveSessionId = std::string;   // a call id; a show's join handle
using LiveParticipantId = std::string; // an account id (calls); a mesh PeerId (broadcast); `LiveParticipant` until S5b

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
  virtual bool Admits(const LiveSessionId&, const LiveParticipantId&, LiveRole) const = 0;
  /** A pair hello's mesh PeerId → the participant (empty: unknown; the hello is refused). */
  virtual LiveParticipantId ParticipantForPeer(const LiveSessionId&, const std::string& peer_id) const = 0;
  /** The session still wants media (the doorway's session_open). */
  virtual bool Open(const LiveSessionId&) const = 0;
};

struct LiveSeatNotice { std::string relay_peer_id, relay_addr; uint32_t stream_id = 0; };
struct LiveSeatTrouble { std::string relay_peer_id, error; std::vector<std::string> reachable; };
struct LiveSeatRefused { LiveParticipantId who; std::string reason; };
struct LivePunch { bool offer = true; ByteVector body; };
struct LiveGaveUpReaching {};
struct LiveKeyframeWanted { uint32_t stream_id = 0; };
struct LiveCaps { bool hosts_relay = false; std::string mobility; };
using LiveSignal = std::variant<LiveSeatNotice, LiveSeatTrouble, LiveSeatRefused, LivePunch, LiveGaveUpReaching,
                                LiveKeyframeWanted, LiveCaps>;

class ILiveSignals {                 // how session control reaches participants (fire and forget)
public:
  virtual ~ILiveSignals() = default;
  virtual void Send(const LiveSessionId&, const std::vector<LiveParticipantId>& to, LiveSignal) = 0;
};                                   // inbound: the product decodes its wire, then LiveSession::OnSignal(from, signal)

class ILivePolicy {                  // what the session may do (S4: feature/live/ILivePolicy.h, as built)
public:
  virtual ~ILivePolicy() = default;
  virtual LivePathPolicy PathPolicy(const LiveSessionId&) const = 0;     // today's DecideCallPathPolicy (K013)
  virtual bool MayMigrate(const LiveSessionId&, LiveMigration) const = 0; // PairToRelay, RelayToPair, RelayMove; B001: Tree none
  virtual std::vector<LiveRelayCandidate> RelayCandidates(const LiveSessionId&) const = 0; // best first
  virtual LiveQuoteGate QuoteGate(const LiveSessionId&) const = 0;        // the payment gate, run on the relay's I/O
  virtual std::chrono::milliseconds AttachWait(const LiveSessionId&) const = 0; // waiting to be told the relay (45 s)
  virtual LiveRecovery Recovery(const LiveSessionId&, LiveLoss) const = 0;  // quick attempts, backoff, steady pace
  virtual LiveLivenessWindows Liveness(const LiveSessionId&) const = 0;     // quiet / gone (V067: 3 s / 30 s)
};
struct LiveRecovery { ms first_wait, after_network_move; int quick_attempts; std::vector<ms> backoff; ms steady_retry; };
enum class LiveLoss { RelaySeat, PairPath, PairDirect, PairStandby };  // a seat; a pair's path, direct link, standby
// LiveRelayCandidate, LiveRelayQuote: the mesh's MeshHopCandidate, MediaRelayQuote; LivePathPolicy: lib/live's
// LivePathPolicy (renamed in S5); LiveQuoteGate: std::function<Roe<void>(const LiveRelayQuote&)>.

namespace live_event {               // up, through the session's OwnerOutbox<LiveEvent>
struct Joined { LiveParticipantId who; LiveRole role; };
struct Left { LiveParticipantId who; LiveLeftWhy why; };    // bye, leave signal, gone (V067)
struct Quiet { std::vector<LiveParticipantId> who; };     // V067: tiles read "Reconnecting…"
struct Degraded { LivePathKind leg; LiveDegradation what; }; // TX-only, path lost, seat lost
struct Restored { LivePathKind leg; };
struct PathChanged { LivePathKind now; };                 // direct / punched / relayed / relay seat
struct SeatTrouble { LiveParticipantId from; LiveSeatTrouble detail; }; // the product decides who moves the seat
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
steps' start-over after a stable window and the viewer's give-up (S6). The path manager was two classes, one per
path kind (relay seat, S4b; pair, S4c), each held by the product's path that drives it; S5b folded each into its path,
`LiveRelayPath` and `LivePairPath`, which the session routes in S5c. A pair's own move onto a direct link (K013: never for a Mobile pair) stays
the pair's `PathPolicy` (`upgrade_to_direct`), not a `MayMigrate` answer. Calls answer the port with
`CallLivePolicy` (today's decisions, each pinned); a live session takes its product's policy when it is made
(`LiveSession(id, engine, policy)`, the participants' windows from `Liveness`) and lends it to its legs.

`ILiveSignals` as built in S5 (`feature/live/ILiveSignals.h`; the signals in `lib/live/LiveSignal.h`, so lib/ can name
them) differs from the sketch where the wire needed it: a refused seat carries a reason code (`LiveSeatRefusal`), not a
string — calls write the refusal's sentence on their wire themselves; a punch carries its fields (epoch, window,
addresses, peer), not an opaque body; an empty `to` is everyone else the product counts in the session (every fan-out
today). The ids are `lib/live/LiveIds.h`'s. The first `live_event` types came with their first reader (S5: calls' group
path reading `LiveRelayPath`'s liveness step): `Left {who, Departed | Gone}`, `Quiet`, `CutOff {on, carrying}` and
`TakenAsGone` (the sketch's `ShutOut` split into what V067 8 reports: cut off, then asked back), `GaveUp
{LiveErrorCode}`, and `KeyNeeded {who}` (a pair's offerer before each attempt). They come back from the call that ran
the step (a passive part's answer), not yet through a session outbox: the session routes its legs in a later step.

Commands down are plain methods on the owner: the session's and the participant's surface in § The surface
(`Admit` / `Remove` were the first sketch's `AddParticipant` / `DropParticipant`). A product decides; live does.

## How calls and broadcast map onto it

What each class a call touches today ([CALLS § Every class a call touches](../../docs/architecture/CALLS.md#every-class-a-call-touches-as-built))
becomes under LS007. **Hidden** means it is kept but held by the session, so no product or UI code reaches it.

| Today's class | Becomes |
|---|---|
| `LiveSession` | **The façade.** It gains the participants, the legs and path managers, the outbox and the published view |
| — | **`LiveParticipant`** (new), with `LiveParticipantView` |
| `ParticipantLivenessWatch` | Each participant's clocks become `LiveParticipant`'s part. V067 8's "everyone at once" and "shut out" checks stay session-level |
| `PublisherFrameFreshness`, the channel's last-fresh times | Stay in `LiveFrameChannel` (data threads). The owner reads them into each participant's liveness |
| `LiveFrameChannel`, `LivePathView`, `LiveSendPort`, `LiveKeyRing` | Kept, hidden (the session's) |
| `LiveRelaySeat`, `LiveRelayPath` (the relay leg and its path manager, folded in S5b) | Kept, hidden: the session holds them (`CallHopPath` does today). The path reads the session's participants, not the product's roster port |
| `LivePairPath` (the pair leg, its path manager and the key wait, folded in S5b), `LiveConnectDiag`, `LiveInboundReply` | Kept, hidden: the participant's link in Pair, the session holds it (`CallDirectPath` does today) |
| `LiveEngineHandle` | Folded into `LiveSession` |
| `LivePathMobility` | The remote's class becomes `LiveParticipant`'s part (today it is one per call, so it assumes 1:1); this device's own class stays the session's |
| `LiveDevice`, `LiveDoorway`, `LiveMediaClaim` | Kept (device level, lent; LS006) |
| `LiveHealth` | Kept; its label keys went to the app (S5b: `CallQualityText`) |
| `CallMedia`, `LiveCallMedia` | Stay calls': call id → `LiveSession`, and V050's decide-on-accept. The engine, the Direct → Hop hand-off, mute, camera and keyframes are the session's |
| `CallDirectPath` | Stays calls' as policy: the planner's bookkeeping on calls' arming, the connect request from the roster, the failure's words and reports, Retry, the key resend. Its live parts go to the session |
| `CallHopPath` | Stays calls' as policy: who picks (V054), the planned hop (V050), guests and refusal (V029 / V062), ejection, N ≥ 3, the inbound attach gate. Its live parts go to the session |
| `CallDirectDriver`, `CallHopDriver` | Removed once `CallMedia` talks to the session instead of to the paths |
| Calls' aliases of `LiveEngineHandle`, `LiveFrameChannel` and the pair leg | Removed (S5b) |
| `CallLivePolicy`, `CallLiveSignals`, `CallReachSignals` | Stay calls' (the ports it fills). The punch carrier is addressed by participant id, not "the active call's peer" |
| `CallHopService`, `CallHopRanking`, `CallHopPlanning`, `SoftMigrateLogic`, `CallHopJoinLogic`, `CallHopPlan`, `PeerCapsLogic` | Stay calls' (who picks, joins, caps; inputs to `RelayCandidates`) |
| `CallSessionWorkflow`, `LiveCall`, the rows, `CallMediaKeyExchange`, `ICallMediaKeyStore` | Stay calls'. On a roster change the workflow calls `Admit`, `Remove` and `SetSenderState`; keys are minted here and installed into the session |
| `CallUiState`, `CallUiBackend`, `CallReads` | Stay calls'. The snapshot carries the `LiveSessionView` (`quiet_participants` goes into it); per-participant commands go by id; the rows still give names, guests and who may remove whom |
| `CallPresenter`, `CallMediaFrame`, `CallRosterCache`, `CallVideoTiles`, `CallActiveSpeaker`, `CallController`, the renderer | Stay the UI's. They read each participant from the view (its stream id included, never hashed again) and keep their own tile state |
| `MediaEngine`, `IMediaSessionEngine`, `MediaEngineAdapter`, `IMediaView` | Kept. Decode and playout stay per stream in the engine; a participant holds its stream id and releases it on `Remove` |
| `BroadcasterWorkflow`: `Sender`, attach in order, re-attach | A Tree `LiveSession` with no participants (S6); the program, key and tips stay |
| `BroadcastViewerWorkflow`: attach, `FrameSink`, re-admit loop | A Tree `LiveSession` with one participant, the publisher (S6); the ticket, the ladder (B007), video levels and B010's stop stay |

**The count as built (S5c,
[CALLS § Every class a call touches](../../docs/architecture/CALLS.md#every-class-a-call-touches-as-built)).** Classes
in all went from 81 to 82 (`LiveParticipant`, `LiveParticipants`, `LiveSessionView` added; the two path drivers
removed); per-peer state from 29 places to 24 — the participant, data-thread state by stream, calls' own records, the
doorway and mobility before admission, and the UI's tile state — and calls and the UI hash no stream id. Calls still
include about as many of live's headers: its paths still reach live's paths' steps through the session.

**The count (target).**
- **Calls, the product, touches 2 objects and 2 ports.** It holds `LiveSession` and `LiveParticipant` and fills `ILivePolicy` and `ILiveSignals`, plus the events and the lent `LiveDevice`. Today calls reaches 20 of live's stateful types through 42 headers.
- **The UI reads 2 sources, not 3.** One snapshot with the view in it, plus `IMediaView`, instead of the rows, the snapshot and the engine's view, with stream ids hashed in two more places.
- **Per-peer state.** The 14 places in live and calls' paths that hold it become one `LiveParticipant` plus the hidden per-stream state. Calls keeps its 6 (rows, `LiveCall`, planning, its books); the UI keeps its tile state.
- **Classes in all.** These fall only from 81 to about 75. The gain is in what the product and the UI must know, not in the number of classes behind the session.

**What stays product.**
- **Calls:** invites, ringing, `LiveCall` and its phase, the roster and guests, summaries, billing, minting and distributing keys, who picks the hop and when (V050, V054), its relay ranking, and its words.
- **Broadcast:** tickets, program keys (B004: stable, no rotation on leave), tips and announce, the ladder (B007), video levels (B009), B010's viewer stop, and its words.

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
  `capabilities/live/src/domain/transport/testing/` (the layer whose ports it fakes) until S3 brought `feature/live`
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
- **What it fakes:** `ILiveTransport` (pair bundles), `IMediaRelayClient`, `IDialRegistry`,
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
| The engine is GUI-only: path code uses `lib/media/MediaEngine.h` (`MediaPacket`, `PacketSendFn`, `StartDuplex`), and `pp_lib_media` exists only when `PP_BROWSER_HEADLESS` is off (calls' and broadcast's features too) | `LiveFrameChannel`, `CallMedia`, `LiveEngineHandle`; `capabilities/media/CMakeLists.txt` | S3: a neutral engine port (packet type in `pp_media_common`), the app adapts `MediaEngine` — done: `IMediaSessionEngine` and `MediaPacket` in `common/media_engine`, `MediaEngineAdapter` in media's lib, built beside the engine (`CallStack`; `ProductStack` with `LiveDevice`) |
| The pricing hook: the hop quote gate calls `InitiationPricing::CheckRelayQuotePayable`; live may not include pricing | `CallHopPath::RelayQuotePricingGate` | S4: `ILivePolicy::QuoteGate` — done: calls' `CallLivePolicy` holds the pricing call; the hop path asks the port |
| User text: 31 `Localized(...)` calls in the two paths; `CallNoticeIsLocalizedCopy` compares against translated copy; the `call.*` keys are pp-browser's catalogs | `CallHopPath`, `CallDirectPath`, `lib/live/CallMediaErrorText` | S5: live reports `LiveErrorCode`s; products own words ([capability-repos § Rules](../capability-repos/DESIGN.md#rules) 1) — done: `CallMediaErrorText` is calls', its copy check gone (calls' notices carry their key), live's give-ups are codes; left: the quality label keys in `common/live/LiveHealth` (the app's words) |
| Contacts and caps in relay ranking (`IContactBook`, `MeshNodeReputation`, V030 caps learned from call control) | `CallHopRanking` | stays calls, behind `ILivePolicy::RelayCandidates` |
| Call vocabulary in live's names (`Call*` files, `common/live/`, `domain/transport/`) | live | S5 renames (LS003); wire names unchanged |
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
| What the call screen shows per person changes when it reads the participants' view instead of the rows, the snapshot and its own stream-id hashes (LS007) | A per-participant screen pin first (S5c): per window, each `CallScreen::Member` and roster row (stream id, muted, video, on hold, paused, reconnecting, guest, has video) on the simulator's 1:1, group and guest scenarios, equal before and after each step |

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
   mechanical PR at the end of S5 renames files, types and the `common/live/`, `domain/transport/` paths together;
   wire strings and `call.*` text keys stay.
4. **A call and a broadcast at once.** Settled: the default (Hongwei, 2026-12-01). Default: still refused (L013, one
   relay client session per host); per-holder client sessions stay a pp-cpp-mesh Later item. The engine does not
   block it.
5. **Liveness for broadcast.** Settled: the default (Hongwei, 2026-12-01). Default: none added; Tree keeps today's
   behaviour (a viewer watches its seat, not each viewer). Turning on publisher liveness for viewers is a product
   change for later.

### LS007's (settled by Hongwei, 2026-12-03)

6. **Objects or snapshots for the UI?** Settled: the default (Hongwei, 2026-12-03). Snapshots. The UI reads `LiveSessionView` inside its product's
   snapshot and sends commands by participant id, because a participant lives on the owner thread (THREADING §
   Owner threads rule 2). Alternative: the UI holds participant objects that post to the owner. That gives a nicer
   call site, but every getter would then be a cross-thread read.
7. **Per-participant volume and "mute for me" in scope?** Settled: the default (Hongwei, 2026-12-03). Not now. The view leaves room for them. The
   engine has no gain per stream (it mixes every track, then applies one gain), so either one is a new engine knob and
   a product change. Alternative: add `SetVolume` and `SetMutedForMe` to `LiveParticipant` with S5c.
8. **Whose is a participant's sender state (muted, camera, on hold, paused)?** Settled: the default (Hongwei, 2026-12-03). The product's wire (calls'
   `CallRoster`, V060), which calls hands to the participant (`SetSenderState`). Live carries it and does not derive it.
   Alternative: live infers "camera on" from video arriving. This would be one fewer wire field later, but it is wrong
   while a camera is paused.
9. **Where does a pair's link sit?** Settled: the alternative (Hongwei, 2026-12-03, with the vocabulary in LS003: the session's `LivePairPath` owns the link, as the Path card says; the participant holds that peer's state only). Was the default: in the participant (it is that peer's link), driven by the session's
   pair path manager. Alternative: the session holds the pair leg and the participant only points at it. This keeps
   every leg in one place, but in 1:1 the participant would then hold nothing about its link.
10. **The broadcast viewer's publisher liveness.** Settled: the default (Hongwei, 2026-12-03). Unchanged in S6. B010's stop counts from a relay loss, so a
   silent publisher on a healthy relay is not noticed; LS001 settled that no liveness is added. With a participant it
   would be one window on its last-heard time, but that is a product change for later (B010).

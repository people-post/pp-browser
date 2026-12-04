# Live sessions — design

**Status:** proposed 2026-11-30; accepted by Hongwei 2026-12-01 (LS001–LS006 as written, the open questions on their
defaults). § Target's session and participants: [LS007](DECISIONS.md#ls007--session-and-participants-the-only-things-a-product-and-its-ui-see),
accepted by Hongwei 2026-12-03; built in S5c (§ Components, "As built in S5c"). § Paths run their own sequence:
[LS008](DECISIONS.md#ls008--a-path-runs-its-own-sequence-products-command-and-answer), accepted by Hongwei 2026-12-04
with one amendment (the relay path is the sequencer only; its seated work in three components), steps in S5d (built,
then shelved: it added lines). § One machine per fact (target):
[LS009](DECISIONS.md#ls009--one-state-machine-per-real-fact-planners-are-pure-functions-completions-carry-the-owners-epoch),
proposed 2026-12-04, awaiting Hongwei; steps in S5e. Decisions: [DECISIONS.md](DECISIONS.md) (LS001–LS009); steps: [PHASES.md](PHASES.md). Measured on `docs/live-sessions-design` (stacked on #889, CR029 move 4d).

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
| **Session** (`LiveSession`) | The session: its participants, its paths (the relay path with its seat and frame channel; the pair path), the engine's start under the device's claim, "me" (muted, camera), its view (`LiveSessionView`); from S5d also the participants' liveness step (LS008 5) and the Pair → Relay hand-off's wait (#431) | owner (`kMediaSessionsOwner`), sole writer (its participants included: its paths report through `ILiveParticipantsOwner`); builds the view whole for the product's snapshot | as built: `Admit`, `Remove`, `SetSenderState`, `SetSelf`, `OpenRelayPath` / `CloseRelayPath`, `OpenPairPath` / `ClosePairPath`, `TakeSeat`, `MoveSeat`, `LeaveSeat`, `StopRelayPath`, `ConnectPair`, `StartEngineFor`, `HoldMediaClaim`, `MayHandOffPair`, `SetMuted`, `SetCamera`, `StreamIdOf`, `View`; target adds `InstallKey`, `OnSignal`, `OnNetworkMoved`, `Retry`, `Close` | `Left`, `Quiet`, `CutOff`, `TakenAsGone`, `GaveUp {LiveErrorCode}` through its outbox (the product's); target adds `Joined`, `Heard`, `PathChanged` | `MayMigrate`, `Liveness` | `GaveUp` with a code; a failed, open session stays for `Retry` (V056 3) | `live_session_test` on `FakeLivePolicy` (participants, claim, paths); the simulator; S2's 25 traces | 126 → 395 (S5c), target ~600 (the paths' sequencing from calls) |
| **Participant ×N** (`LiveParticipant`, its table `LiveParticipants`) | One remote participant: id, role, stream id (computed once), sender state (`LiveSenderState`, the product's), V067 clock and quiet (`LiveParticipantClock`); a departed one stays until its leave is reported | owner; written only by the session, read const by its paths and through the view (`LiveParticipantView`) | `Admit` / `Remove` / `SetSenderState` (through the session), the watch's stepped clocks (applied by the session); target adds `SetWantVideo`, `RequestKeyframe` | through the session, carrying its id | `Liveness` windows, through the session | taken as gone → `Left {Gone}`, its stream released | `live_session_test`; the liveness tests with participant-held clocks; S5c's per-participant trace lines and screen pin | 218 + 62 (the view) as built in S5c |
| **Path** (one at a time: pair link \| relay seat) | Its link or seat, its streams, its recovery (LS003 3) and its **sequence** ([LS008](DECISIONS.md#ls008--a-path-runs-its-own-sequence-products-command-and-answer), accepted): a state machine that runs its own steps and timers. Relay (`LiveRelayPath` on `LiveRelaySeat`): **the sequencer only** (LS008 5) — Idle, Waiting, Taking, Seated, Recovering, Stopped, the relay planner's phases made the path's, and the flight; one state, one owner, not split. Its seated work is three parts it owns: `LiveRelayStreams`, `LiveKeyInstall`, `LiveSendAdaptation` (their cards below). Pair (`LivePairPath`): Idle, KeyWait, Connecting, Live (its upgrade and standby inside), DegradedTxOnly, Reconnecting, Stopping — the pair planner's; no seated work to take out (its Live sub-machines are its recovery). § Paths run their own sequence | owner: every step, fence and timer; the pair bundle on the io lane under the link coordinator's lock; relay frames on relay I/O | through the session. Relay: `ExpectSeat`, `TakeSeat`, `MoveSeat`, `LeaveSeat`, `StopRelayPath`. Pair: `ConnectPair`, `AwaitPairKey`, `PairKeyArrived`, `RetryPair`, `PairPolicyChanged`, `ReleasePair`, `StopPair`. Both: `OnSignal`, `OnNetworkMoved`, `InstallKey`, and its own timers handed back by the runner | `RelayStateChanged`, `SeatTaken`, `SeatLeft`, `TakeFailed`, `PickFailed`, `SeatWaitExpired`; `PairStateChanged`, `KeyNeeded`, `Degraded` / `Restored`; `GaveUp {code}` | `ILivePolicy`: `MayMigrate`, `PathPolicy`, `Recovery(loss)`, `AttachWait`, `QuoteGate`. The host's answers: `LoadKey`, `SeatRequest`, `MayStart`, `Admits` (relay); `KeyStored`, `ExpectsRelay` (pair) | a loss runs `Recovery`'s schedule, then `GaveUp`; a refused gate leaves the state as it was; a late answer from an older flight is fenced off | the paths' tests on fakes; 9 pair and 14 hop traces, plus S5d's pins first | relay 1269, pair 935 (S5c); after S5d the relay sequencer about 800–1000 (plus its three parts, about 350 together), the pair about 1400 |
| **Relay streams** (`LiveRelayStreams`, owned by the relay path; LS008 5) | The seat's streams: this device's announce and its 2 s repeat, the publishers announced, the subscriptions on the seat, a first subscribe's keyframe ask (V034), a leaver's stream dropped | owner | from the path: `Seated(relay, local_stream)` / `Unseated()`, `OnSeatNotice`, `Sync()` (an admit, a settle), `Drop(who)`, `Clear()`; its repeat timer back through the path's outbox | `LiveSeatNotice` and `LiveKeyframeWanted` through the product's `ILiveSignals`; a dropped stream to the session (`ILiveParticipantsOwner`) | none (the video channel is the product's, from the path's ports) | a repeat for a seat no longer held is skipped; a subscribe on a seat that went is dropped | a new `live_relay_streams_test` on fakes; the hop traces' fan-out, subscribe and keyframe lines | about 200, from `LiveRelayPath` (S5d) |
| **Key install** (`LiveKeyInstall`, owned by the relay path; LS008 5) | When the product's keys go into the session's ring for the seat: the take at an attach (an older or the same epoch changes nothing), a rotation's install while seated, and V068's hold for a key minted here (it seals once each other participant is seen sealing with it, or at the bound). The ring itself stays the session's (LS002 rule 3) | owner; the ring has its own lock | `Take(epoch, key)`, `Install(epoch, key, minted_here)`, `SeatLive(bool)` | none (a key that arrives while no seat is live waits for the next take, as today) | none (the product mints, LS001) | no key → the take fails closed | the key ring's tests; `hop_v068_hold_*`, the rotation-in-reattach trace | about 50, from `LiveRelayPath` (S5d) |
| **Send adaptation** (`LiveSendAdaptation`, owned by the relay path; LS008 5) | This device's send targets on the seat (V024): the quote's uplink budget, the engine's and the relay's pressure, the steadier, the last decision logged. The tables stay `lib/live`'s `LiveAdaptation` | owner | `SetQuote(up_bps)`, `Refresh(camera_wanted, video_allowed)`, `Reset()` | none: it applies `MediaTargets` through the engine handle | none (the product's video leave comes with `Refresh`) | — | adaptation's tests (`lib/live`) and a unit test on a fake engine handle | about 60, from `LiveRelayPath` (S5d) |
| **Sender** | My outgoing media after the engine encodes: seal with the current key under the product's frame context, send through the send port; the bitrate asked of the engine (adaptation) | the engine's capture and keeper threads read the leg's view; adaptation on the owner | the owner publishes the view; adaptation targets | drop counters (the owner reads them) | none (adaptation's tables are `lib/live`'s) | no key or a closed port → a counted drop (§ Threads rules 4, 5) | `live_frame_channel_test` (the sealed-frame pin), adaptation tests | the send half of `LiveFrameChannel`, `LiveSendPort` (77), adaptation in `LiveRelayPath` (S5d: `LiveSendAdaptation`) |
| **Receiver ×stream** | One remote stream's intake: wanted or not, opened under the ring, freshness (seq per channel and instance), handed to the engine's decoder for that stream. Decode and playout stay the engine's | relay I/O (the io lane in a pair) reads the view and writes freshness and counters; the engine's threads decode | want or drop the stream (the owner, through the view) | last-fresh times, unopened counts (read on the owner's tick) | none | no key → counted, `KeyNeeded`; frames that never open → cut off (V067 8) | `live_frame_channel_test`; the engine's stream tests | the sink half of `LiveFrameChannel`; the engine's per-stream maps |
| **Keys** | The session's epochs: which seals, which open, V068's hold, a pair's key wait | its own lock, any thread | `Install(epoch, key, hold)`, `NoteOpened` | `KeyNeeded` | none (the product mints, LS001) | no key → seal and open fail closed | the key ring's tests; the rotation-in-reattach trace | `LiveKeyRing` 166 + `LivePairPath` 110; the relay seat's installs: `LiveKeyInstall` (S5d) |
| **Signals** (port; calls fill it with `CallLiveSignals`) | Nothing in live: the mapping of `LiveSignal`s onto the product's wire | owner | `Send(session, to, signal)` | the product decodes its wire, then `OnSignal` | — | fire and forget | the `call_*` byte pins | 28; calls' 82 + 125 |
| **Policy** (port; calls fill it with `CallLivePolicy`) | Nothing: the product's answers | owner | the questions above | — | — | — | the pinned constants (V067, V068, guest reattach, K008) | 113; calls' 166 |
| **Device** (`LiveDevice`) | Device level: the pair doorway, the media seat, the relay view | owner | lend, reset | to the session named by the hello or attach | — | a hello for no open session is refused | the doorway's and the seat's tests | 118 + 316 + 348 |

**As built in S5c** (LS007; COMPONENTS.md's checklist run on each card):
- The session holds its paths, and calls command it where a path starts, moves, leaves or stops (`ConnectPair`,
  `TakeSeat`, `LeaveSeat`, `StopRelayPath`; `MoveSeat` is built and tested, while calls' two moves still leave and
  take in separate steps because calls' gates and the flight's claim sit between them). The path drivers are gone:
  `CallMedia` holds calls' two paths, and their tests fake the transport and ports instead. What is not done: calls'
  `CallHopPath` and `CallDirectPath` still sequence the paths' own steps — the relay path's flight, attach wait and
  recovery (164 uses), the pair path's upgrade, standby, re-anchor and key wait (67). Moving that into the paths is
  [LS008](DECISIONS.md#ls008--a-path-runs-its-own-sequence-products-command-and-answer) (accepted; § Paths run their
  own sequence below) and S5d; it is where calls' paths shrink to policy.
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

### Paths run their own sequence (LS008)

[LS008](DECISIONS.md#ls008--a-path-runs-its-own-sequence-products-command-and-answer), accepted by Hongwei 2026-12-04,
amended: the relay path is the sequencer only (§ The relay path), and both open questions took their defaults
(§ Settled). It applies [COMPONENTS.md](../../docs/architecture/COMPONENTS.md) rules 3 and 4 to the two paths. Each path is
a state machine on the owner that runs its own steps, fences and timers. The product does three things only:
(a) it **commands what** (start, leave, move, stop; admit, remove), (b) it **answers** what the path asks
(`ILivePolicy` for the session's choices; the path's host port for what only the product holds — its key, its seat
request, its gates), and (c) it **reacts** to the events the path reports up. It never calls a path's step, fence,
claim or timer, and it never reads a path's state to decide that path's next step.

#### Where calls sequence the paths today

Measured on `main` after S5c (#948): `CallHopPath` touches the relay path 164 times (156 `path_.` in the `.cpp`, 2 in
the header, 6 session seat commands), `CallDirectPath` the pair path 67 times (59 `pair_.` in the `.cpp`, 6 in the
header, 2 session commands). Beside them `CallHopPath` reaches the device's attach ticket 17 times (`seat_ports->`),
and `CallDirectPath` the reach and the link coordinator 50 times (`reach_.`, `direct_.`) for the acts of the path's own
recovery. By group:

| Group | Uses | Sequencing → into the path | Stays calls' (a decision, a read for one, a command) | Calls' functions today |
|---|---|---|---|---|
| **Relay: flight and migrate** — the claim, the generation fences, the relay attaching / attached, a move held during a flight, an inbound notice coalesced or deferred, the pick's walk, the settle after a flight, the leave before a take | 95 | ~70: `ClaimFlight` / `ClaimFlightAt` / `ReleaseFlight` / `OwnsFlight` / `IsGenerationCurrent`, `SetAttachingRelay`, `Set` / `TakePendingMove`, the seven `Finish*` / `Settle*` steps, the attach ticket beside them, the walk (`TryPickHop`, `AttachPickedHop`), the three `MayMigrate` asks (the path asks them itself) | ~25 reads of `Seated`, `InFlight`, `AttachWaiting`, `AttachedRelay` as inputs to calls' own tables (`DecideRemoteAcceptHop`, `DecideJoinedCountHop`, `ExpectsGroupAttach`, `DecideHopFailure`, `DecideSoftMigrate`, `DecideRepickOnHop`): they read the path's state (`RelayState`) instead | `RunSoftMigrate`, `OnRemoteAcceptJoined`, `OnJoinedCountObserved`, `OnInboundSfuAttach*`, `FlushPending*`, `AttachLocalToSfuAsync`, `ClaimHopAttachFlight` |
| **Relay: attach wait** | 11 | 8: begin, clear on a seat, the deadline's dispatch, its cancel on stop | 3: the expiry's verdict (`PollSfuAttachWait`: N ≥ 3, the pair still carries), now calls' reaction to `SeatWaitExpired` | `BeginSfuAttachWait` (14 callers), `OnAttachWaitTimerFire`, `PollPendingSfuAttach` |
| **Relay: recovery** (a guest's reattach; its loop is the path's since S4b) | 11 | 4: the retry's dispatch, a client lost across a rewire, the network move | 7 reads for the screen's reason (`Recovery()`, `IsAwaitingSfuRecovery`): the path's state in the view | `HandlePathEvent`, `OnRelayDepsChanged` |
| **Relay: the hand-off and the seat's settle** (#431: the pair stays until the relay is heard; the 3.5 s settle; a self hop's late announce) | 6 | 6: the session's (it holds both paths and `MayHandOffPair`) | — | `ReleaseDirect*` |
| **Relay: announce and streams** | 14 | 9: the picked relay's 2 s re-announce (a second copy of the path's own `AnnounceDue`), subscriptions after a settle, a notice's publisher | 5: who re-announces to a late joiner (the owner, V050) | `RefanOut*`, `SyncSfuSubscriptions`, `NoteRemotePublisherFromAttach` |
| **Relay: adaptation** | 2 | 2: the quote's budget, re-judged on the path's own events | the video leave (`video_allowed`), the product's | `OnSeatAnswered`, `RefreshAdaptation` |
| **Relay: keys** | 2 | — | 2: the key loaded at a take (`LoadKey`) and a rotation's install (`InstallKey`): an answer and a command already | `LoadKey`, `InstallMediaKey` |
| **Relay: liveness, planner, wiring** | 23 | 9: the liveness step's "our media is live" (the path's own state), the relay planner's phase (`BuildHopPlannerContext`, `SetHopPlannerPhase`; the table is `lib/live`'s), the routing of the path's events | 14: open, close, stop, ports, `IsActiveCallForTopology`'s reads, the screen's reads | `OnLivenessDue`, `Apply`, `Handle*` |
| **Pair: upgrade (k3, K013)** | 11 | 11: arm, schedule, cancel, the punch (`reach_.UpgradeToDirect`), its still-wanted checks (phase Live, on a relayed link) | — (whether: `PathPolicy`, asked already) | `ArmDirectUpgrade`, `OnDirectUpgradeFire` |
| **Pair: standby (K003, K013)** | 13 | 13: arm, schedule, cancel, the ask (`reach_.Ensure`, then `AddStandby`), its checks | — (whether, and its priority: `PathPolicy`) | `ArmRelayStandby`, `OnRelayStandbyFire` |
| **Pair: re-anchor (k4, K012, K014)** | 9 | 9: schedule, cancel, the reach (with the first connect's reach policy, H013's relays included), the migrate, "already on that link" | — (`DecideOnNetworkChange` is `lib/live`'s) | `Reanchor`, `OnLocalNetworkChanged` |
| **Pair: TX-only (k3-4, B44)** | 5 | 5: once per session, the circuit under the live call, the break-before-make restart | — (`ShouldEscalateTxOnlyPair` is `lib/live`'s) | `MaybeEscalateTxOnlyDirect`, `EscalateTxOnlyViaCircuit` |
| **Pair: key wait (V015)** | 15 | 12: begin, the look each round, the end on arrival, stop or teardown | 3: whether the key is stored (calls' store), the inbox nudge, the give-up's words | `DeferAnswererUntilMediaKey`, `OnKeyPollDue`, `StartDeferredAnswerer` |
| **Pair: connect and lifecycle** | 14 | 3: `InFlight` read by the health tick | 11: `ConnectPair` (who dials, V038; the peer's key; H013's relays; the seed park), abort, stop, close, ports, test knobs | `StartDirectConnect`, `StopMeshMedia` |
| **Total** | relay 164, pair 67 | relay ~108, pair ~53 | relay ~56, pair ~14 | |

So "about 150 and 60" overstates what can leave calls: about a third of the relay path's uses are reads that feed
calls' own V050 / V054 tables, and those stay (as reads of the path's state, not of its flight). What leaves is every
step, fence, claim and timer.

#### The relay path

`LiveRelayPath`'s state is the relay planner's phase made its own: `Waiting` is `WaitingAttach`, `Taking` is
`Migrating` while it walks a ranked choice and `Attaching` while one attach runs, `Seated` is `Live`, `Stopped` is
`Stopping`. `DecideLiveRelayPlannerPhase` (`lib/live`) stays the guard on each transition; the path runs it, not calls.

**The sequencer only** (LS008 5, Hongwei's amendment). `LiveRelayPath` holds this one state machine and the flight:
one state with one owner (COMPONENTS rule 1), so it is not split further, at about 800–1000 lines. What runs while
seated changes for other reasons (rule 3) and goes to three small parts the path owns and drives on its transitions:
`LiveRelayStreams` (announce, subscriptions, a leaver's stream), `LiveKeyInstall` (the ring's installs and V068's hold)
and `LiveSendAdaptation` (the send targets). The participants' liveness step goes to the session, which owns the
participants and their watch; the path tells it whether the seat carries the media. One relay's attach preparation
(register its address, the circuit reach, dialable or not) is the seat's (`LiveRelaySeat`, which already owns the
attach), so the walk in Taking only moves from one candidate to the next.

- **Idle**: no seat, nothing in flight.
- **Waiting**: the product expects to be told the relay (`ExpectSeat`); the deadline is `AttachWait`.
- **Taking {choice, index}**: one **flight**: one generation, the device's attach ticket (`LiveMediaClaim::BeginAttach`,
  one relay attach per device, L013), the key loaded, the attach, the commit. It walks the choice one candidate at a
  time: register the address, the circuit reach, dialable or skip, take, next on a failure.
- **Seated {relay, own}**: the seat carries the session. Entering it starts the parts (`LiveRelayStreams` announces and
  subscribes, `LiveKeyInstall` goes live, `LiveSendAdaptation` takes the quote) and tells the session the media is on the
  seat (its liveness step runs); leaving it stops them.
- **Recovering {attempt}**: a guest's seat lost its transport: `Recovery(RelaySeat)`'s schedule; Seated again on success.
- **Stopped**: every continuation of an older flight is fenced off.
- Beside the state, **at most one held choice**: a take asked during a flight coalesces when it names the relay being
  taken, and otherwise waits (the latest wins). It runs when the flight ends, if the product's start gate still admits
  it. This is today's inbound gate and `PendingMove` in one place.

```
             ExpectSeat                       AttachWaitDue ─▶ SeatWaitExpired
   Idle ────────────────▶ Waiting ────────────────────────────┘ (the product: LeaveSeat, StopRelayPath, or ExpectSeat again)
    │ TakeSeat(choice)       │ TakeSeat(choice)
    ▼                        ▼
   gates: MayMigrate(PairToRelay) while the pair carries · host.MayStart(target)   (refused: the state stays)
    ▼
   Taking{choice, i} ── flight: generation + attach ticket ── host.LoadKey ── attach ── commit: host.Admits, flight current
    │  candidate i fails ─▶ Taking{i+1};  none left ─▶ PickFailed{failures} ─▶ back to Waiting or Idle
    │  TakeSeat during the flight: the same relay ─▶ coalesced;  another ─▶ held, run at the flight's end
    ▼ committed: SeatTaken{relay, fresh}
   Seated{relay} ── its parts: LiveRelayStreams · LiveKeyInstall · LiveSendAdaptation;  the session's liveness step
    │  MoveSeat(choice) ── MayMigrate(RelayMove) ─▶ SeatLeft ─▶ Taking   (one flight from the leave to the commit)
    │  LeaveSeat ─▶ SeatLeft ─▶ Idle
    │  transport lost (a guest) ─▶ Recovering{1} ── quick attempts, backoff, steady pace ─▶ Seated
    │                               OnNetworkMoved: the attempts start over
   any ── StopRelayPath ─▶ Stopped   (the generation moves: an attach answering late is dropped)
```

```cpp
/** The product's choice of relay (V054, B007): one someone announced, or a ranked list to walk. */
struct LiveSeatChoice {
  std::vector<LiveRelayCandidate> ranked;  // best first; one entry for an announced seat
  LiveParticipantId told_by;               // who announced it (empty: the product's own pick)
};
enum class LiveRelayState { Idle, Waiting, Taking, Seated, Recovering, Stopped };

class LiveSession {                        // the relay path's commands; the path stays hidden (LS007)
public:
  void ExpectSeat();                       // wait to be told the relay (ILivePolicy::AttachWait)
  void TakeSeat(LiveSeatChoice);           // Idle / Waiting → Taking; during a flight: coalesced or held
  void MoveSeat(LiveSeatChoice);           // Seated → MayMigrate(RelayMove) → SeatLeft → Taking
  void LeaveSeat();                        // → SeatLeft → Idle (the product stays on the pair)
  void StopRelayPath();                    // → Stopped
  LiveRelayState RelayState() const;       // also in LiveSessionView: the screen's reason
};

class ILiveRelayPathHost {                 // the product's per-seat answers; none of them drives a step
public:
  virtual Roe<void> LoadKey(LiveSeatAttach& at) = 0;                       // the product's key (LS001)
  virtual mesh::MediaRelayAttachRequest SeatRequest(const LiveSeatNotice& target) = 0;
  virtual std::string RelayAddr(const std::string& relay) = 0;
  virtual bool MayHostSeats() = 0;
  virtual int64_t OwnRelayUpBps() = 0;
  virtual uint32_t LocalStream() = 0;
  virtual bool MayStart(const LiveSeatNotice& target, const LiveParticipantId& told_by) = 0; // new: the start gate
  virtual Roe<void> Admits(const LiveSeatAttach& at) = 0;                  // the commit gate
};                                         // today's tell-the-host calls (OnSeatLive, OnReattaching, …) become events

namespace live_event {                     // up through the session's outbox, beside Left, Quiet, CutOff, GaveUp
struct RelayStateChanged { LiveRelayState now; std::string relay; int attempt = 0; };
struct SeatTaken { std::string relay; bool own_relay = false; bool fresh = false; };
struct SeatLeft { std::string relay; };
struct TakeFailed { LiveSeatNotice target; std::string detail; };
struct PickFailed { std::vector<std::string> failures; };
struct SeatWaitExpired { bool in_flight = false; };
struct SeatWanted { int attempt = 0; };    // recovery's AskProduct target (a Tree viewer): the product admits, then TakeSeat
}
```

**Timers** are `LiveRelayPathEvent`s armed on the session's injected clock through the path's outbox and handed back by
the product's runner (LS006; THREADING § Owner runners rule 2). Today's (`AttachWaitDue`, `RetryDue`, `AnnounceDue` —
now `LiveRelayStreams`'s, routed by the path — `LivenessDue` — now the session's — and `Continue`) gain the walk's reach result, the 3.5 s settle and the #431 keep-the-pair recheck (both the
session's), and B010's two for S6 (`StableDue`, `GiveUpDue`). The runner's handler is one line,
`session.Handle(event)`; today `CallHopPath::HandlePathEvent` decides what each one means.

#### Moves: where the gates between leave and take go

`MoveSeat` is built (S5c) but unused: today calls leaves, runs its gates, claims the flight and takes. Each gate, and
where it goes:

| Gate today (in calls, between `LeaveSeat` and `TakeSeat`) | Kind | Goes to |
|---|---|---|
| Whether to move at all: `DecideRepickOnHop`; a notice moves a guest only when the owner sent it (`IsStickyInitiator`, V050); a joiner's one re-pick (`hop_hint_repicked_`) | product decision | stays calls': it decides, then commands `MoveSeat` |
| `MayMigrate(RelayMove)`, asked by calls through the path | policy | asked by the path inside `MoveSeat`, before it leaves; refused: the seat stays |
| Which relays and in what order (`RankHopsForSoftMigrate`: scope, its own Node on a LAN, the planned or named hop first) | product decision | the command's argument, `LiveSeatChoice::ranked` |
| The row's hop (`NoteCallHop({})`, then the picked one) | product's record | calls reacts to `SeatLeft` and `SeatTaken` |
| The flight: its generation, the relay attaching, a move asked during it | mechanism | the path: one flight from the leave to the commit |
| The device's attach ticket (`BeginAttach`: coalesced, deferred for another relay, rejected; `EndAttachIfMatching`), reached today through calls' `CallHopPathSeatPorts` | mechanism, device level (L013) | the path takes it from the session's claim (`LiveSession::MediaClaim`); calls' attach ports go |
| Each candidate's reach (register the address, the circuit reach, dialable or skip) | mechanism | the path's walk |
| The key (`LoadKey`) | product's answer | the host, asked at each take (as today) |
| The commit: the media claim's token (`AllowsPathOp`), the relay path's arming, the media cancel stamp, the call still active | the token is mechanism; the rest a product decision | the token check is the session's (it holds the claim); the rest is the host's `Admits`, asked at the commit (as today) |

So decisions come before the command or as answers the path asks, and mechanism runs inside one flight. The move stays
break before make, as today: one relay client session per host (L013) gives the seat no second relay to make first.

#### The pair path

`LivePairPath`'s state is the pair planner's phase made its own (`LivePairPlannerPhase`: Idle, Arming, KeyWait,
Connecting, Live, DegradedTxOnly, Reconnecting, Stopping). Live holds two sub-machines, the upgrade and the standby;
the TX-only escalation happens once per session. The connect sequence (reach, bundle, watchdog, B39's fresh link) is
the path's already. The path keeps the connect request it was given, so a re-anchor and an escalation's restart reach
the peer with the same policy and H013's relays, without asking calls again.

It has no seated work to take out (LS008 5): Live's upgrade and standby are its recovery, the sequence itself; its
receive side is already a data-plane function on its gate (`Receive`, `ReceiveGate`); its connect diagnostics are
already `LiveConnectDiag`; and it has no adaptation of its own. It stays one sequencer, at about 1400 lines after S5d.

```
  Idle ─ConnectPair(request, offerer)────────────▶ Connecting ── attempts: reach → bundle ──▶ Live
   └─AwaitPairKey(who)─▶ KeyWait ─PairKeyArrived──┘   │ all failed: GaveUp{code} (B44: a recovered direct path commits)
        │ a look every key_round, KeyNeeded{who} each round; rounds spent ─▶ GaveUp{KeyTimeout}
  Live ── sub-machines, each "whether" from PathPolicy and paced by Recovery:
   │  upgrade (on a relayed link, upgrade_to_direct): Off ─▶ Armed{n} ─UpgradeDue─▶ Punching ─miss─▶ Armed{n+1} │ spent ─▶ Off
   │  standby (on a direct link, want_relay_standby): Off ─▶ Armed{n} ─StandbyDue─▶ Asking ─▶ Up │ Armed{n+1} │ spent ─▶ Off
   │  PairPolicyChanged, or a move onto a relayed link: both re-arm;  OnNetworkMoved: DecideOnNetworkChange
   ├─ TX-only (once): DegradedTxOnly ── a circuit under the call ─▶ Live │ fails ─▶ restart: Connecting, circuit forced
   └─ last path lost (K014) ─▶ Reconnecting ── re-anchor Now │ AfterNetworkMove │ AfterMiss ── reach → migrate ─▶ Live
  any ── StopPair ─▶ Stopping ─▶ Idle;   ReleasePair (the relay seat carries the session) ─▶ Idle, no report
```

```cpp
class LiveSession {                        // the pair path's commands
public:
  void ConnectPair(LivePairConnectRequest, bool offerer);  // who dials is the product's (V038); its request (H013)
  void AwaitPairKey(const LiveParticipantId& who);          // the answerer before its key (V015): KeyWait
  void PairKeyArrived();                                     // the product stored the key: KeyWait → Connecting
  void RetryPair();                                          // a failed, open session (V056 3)
  void PairPolicyChanged();                                  // a mobility class flipped (K013): PathPolicy asked again
  void ReleasePair();                                        // the relay seat carries the session (Pair → Relay)
  void StopPair();
};
class ILivePairPathHost {                  // the product's answers to the key wait's look and the health tick
public:
  virtual bool KeyStored(const LiveParticipantId& who) = 0;  // S5d: calls' store; later the session's ring (InstallKey)
  virtual bool ExpectsRelay() = 0;                           // the health tick: the product expects a relay (V050)
};
namespace live_event {
struct PairStateChanged { LivePairPlannerPhase now; LiveLinkKind link; };
// KeyNeeded {who} each round (calls asks its inbox), Degraded {TxOnly} / Restored, GaveUp {KeyTimeout, …}
}
```

**Timers:** `UpgradeDue`, `StandbyDue`, `ReanchorDue`, `KeyPollDue` (today), plus the reach and migrate results as the
path's own events (today they are `OnOwner` lambdas in calls) and the escalation's restart. Calls' connect-failure
decision (`DecideConnectFailure`, B44) stays where it is in S5d: its acts are calls' words and reports. The 1 s health
tick that calls the TX-only check moves with the escalation: its inputs are the pair's own, two session facts (a relay
attach in flight, the seat live) and one product fact, whether the product expects a relay (V050; calls'
`ExpectsGroupMedia`), which the pair's host answers (`ExpectsRelay`).

#### Broadcast's Tree on the same relay path (S6)

Broadcast uses the relay path as it stands after S5d, with [B010](../peer-scoped-broadcast/DECISIONS.md#b010--relay-loss-recovery-only-end-ends-a-show-a-viewer-stops-after-30-s-without-media)'s
recovery as its policy answers. `LiveRecovery` gains three fields, which calls leaves at their defaults:

```cpp
struct LiveRecovery {                      // + for B010 (S6)
  // … first_wait, after_network_move, quick_attempts, backoff, steady_retry (as built)
  std::chrono::milliseconds stable_window{0};  // the steps start over only after this long seated (0: at once, calls)
  std::chrono::milliseconds give_up_after{0};  // seatless this long since the loss: GaveUp (0: never)
  LiveRecoveryTarget target = LiveRecoveryTarget::SameRelay; // SameRelay (calls' guest), Candidates, AskProduct
};
```

- **The broadcaster:** a Tree session with no participants. It commands `TakeSeat` with its hops in order and never
  `ExpectSeat`. `MayMigrate` is false (B001). `Recovery(RelaySeat)` is B010: a first wait of 0.5 s, then 1, 2 and 4 s,
  four quick passes, then 5 s each; `stable_window` 30 s; `give_up_after` 0, so only End ends a show; `target`
  Candidates, its hops with the same one first. It reacts to `RelayStateChanged` (Recovering, Live).
- **The viewer:** one participant, the publisher. It commands `TakeSeat` with the relay its admission chose. Recovery
  uses the same steps, with `stable_window` 30 s, `give_up_after` 30 s and `target` AskProduct. Each pass is a
  `SeatWanted`; broadcast re-admits through its ladder (B007) and commands `TakeSeat`. `GaveUp` is its "stream
  interrupted", with Retry (B010 4).
- B010 counts "without media" from the loss and the path counts "no seat". These are the same today, because frames
  flow once the seat is live. A publisher who is silent on a healthy relay stays unnoticed (settled question 10).

#### Settled

Both open questions of LS008 took their defaults (Hongwei, 2026-12-04):
1. **A take held during a flight asks the product again before it runs:** the path holds one choice and asks the
   host's `MayStart(target, told_by)` when it runs it (calls' inbound-notice decision), so a stale notice is dropped as
   today.
2. **The attach wait's expiry is an event,** `SeatWaitExpired`; calls reacts with its leave or with `ExpectSeat` again
   (`PollSfuAttachWait` decides, as today). No `ILivePolicy` question for it.

#### What calls keeps

- **`CallHopPath`:** who picks (V054) and the rank (V035, V050's planned hop); when a group forms (N ≥ 3, the owner,
  the invitee's accept); guests and refusals (V029, V062); the inbound notice's acceptance (the host's `MayStart`) and
  the commit gate (`Admits`); the key and the seat request; its rows and words; and its reactions to the path's events.
  It holds no `LiveRelayPath&`.
- **`CallDirectPath`:** the connect request (who dials, the peer's key, H013's relays, the seed park); the
  failure's words and reports around `DecideConnectFailure`; Retry; the key store and the inbox. It holds no
  `LivePairPath&`.

### One machine per fact (target)

[LS009](DECISIONS.md#ls009--one-state-machine-per-real-fact-planners-are-pure-functions-completions-carry-the-owners-epoch),
proposed 2026-12-04 and waiting for Hongwei. Agreed with him that day: a call is complicated because too many
state machines describe the same few facts and keep each other in step through callbacks and events. The generation
counters, fences and flight claims, calls' reads of the path's state, and planners whose stored phase copies the
path's state all follow from that. S5d moved code between layers and calls plus live grew by 666 lines
(PHASES § S5d, "Shelved"), because moving code does not remove a second machine. The inventory, measured on `main`, is
[CALLS § State machines a call runs](../../docs/architecture/CALLS.md#state-machines-a-call-runs-as-built): 18
machines in calls and live and 36 fences. Eight of the machines hold one fact: the way the call's bytes flow.

The target is **one machine per real fact**. Everything else becomes a pure decision function
(`state, event, policy → next state and actions`, called by the machine's owner), an answer from a port or the
policy, or plain data. Async completions carry their owner's epoch, which is checked once, at the owner's one entry
point.

#### The three machines

| Machine | Owner (thread: `kMediaSessionsOwner`) | States | Events in | Data it holds | Epoch |
|---|---|---|---|---|---|
| **1. The call** (social lifecycle; calls' `LiveCall`) | `CallSessionWorkflow`, its one writer (V055). The stored rows are its persisted image, written in the same step from the same transition | Calling, Ringing, Accepting, Joined, Ended (as today). Each invitee's social state is the row's: Invited, Ringing, Joined, Left, Declined, Missed | Placed, invite arrived, accept clicked / landed / failed, a peer accepted / declined / left, leave clicked, declined, ended (with a reason), answered elsewhere, expired, superseded, rejoining | The end reason; origin; `live_since_ms` (set on the path's first Live); the activity line; the peers backup for unreadable rows | `LiveCall::Instance()` (exists) |
| **2. The path** (how the bytes flow; live's, one per `LiveSession`) | The session; `LivePairPath` and `LiveRelayPath` become its **executors**: they hold the link or the seat, the streams and the frames, run the actions they are given and report completions. They keep no state of their own about the sequence | **Idle**; **Pair**: KeyWait, Connecting, Live, TxOnly, Reconnecting; **HandingOff** (the pair carries while the relay is taken: #431); **Relay**: Waiting, Taking, Seated, Recovering; **Failed** (open: V056 3); **Stopped**. 13 in all | Commands: `ConnectPair`, `AwaitPairKey` / `PairKeyArrived`, `ExpectSeat`, `TakeSeat(choice, why)`, `MoveSeat`, `LeaveSeat`, `Retry`, `Stop`, `OnNetworkMoved`, `PairPolicyChanged`. Completions: link ready, bundle ready or failed, path lost or migrated, TX-only seen, seat answered / taken / lost, take failed, relay heard. Timers: wait expired, retry, upgrade, standby, re-anchor, key look | Pair: link kind, offerer, the peer, the upgrade's, standby's and re-anchor's attempts, TX-only once. Relay: the choice being walked and **why** (the product's tag), the one held choice, the relay, the attempts, the wait's deadline. Failed: the code and `MediaFailure`'s kind | `path_epoch_`, bumped by a command that supersedes: `Stop`, `Retry`, `LeaveSeat`, `ConnectPair`, a `TakeSeat` that replaces the choice. A hint's re-pick or a held move is an input inside Taking and does not bump it (V035 4: "bumps on Leave / teardown, not on every hop hint") |
| **3. The participant** (each person present and heard; live's `LiveParticipant`) | The session (its one writer, as built in S5c) | Admitted (not heard yet), Heard, Quiet, Gone, Left: one enum in place of `in_session_` and the clock's three bools | `Admit`, `Remove(why)` (from calls' rows, in the same step), the liveness step's sample | Id, role, stream id, sender state, the V067 clock's times | Its admission number: a rejoin is a new admission |

The path's transitions, top level (each box's sub-states run their own table):

```
 Idle ─ConnectPair─▶ Pair{KeyWait → Connecting → Live ⇄ TxOnly, Live ⇄ Reconnecting}
 Idle ─ExpectSeat─▶ Relay.Waiting ─TakeSeat─▶ Relay.Taking ─taken─▶ Relay.Seated ─lost─▶ Relay.Recovering ─taken─▶ Seated
 Pair.* ─TakeSeat─▶ HandingOff ─relay heard─▶ Relay.Seated   (the pair goes; never back: V050)
 any ─gave up─▶ Failed ─Retry─▶ Idle            any ─Stop─▶ Stopped
```

There is one top-level state because the fact is one: a session's bytes go one way at a time, and the hand-off
between them is the session's (`MayHandOffPair`). Today the Status, both planners and `MayHandOffPair` each hold that
fact. The two sub-tables stay apart because a link and a seat recover differently (LS008's reason). This is the narrow
form of LS008's rejected "one machine for both paths": one state, two transition functions.

#### What each machine becomes

Numbers are the rows of [CALLS § The machines](../../docs/architecture/CALLS.md#the-machines).

| # | Today | Becomes | Step |
|---|---|---|---|
| 1 | `LiveCall` | **Machine 1**. It loses the media Status and the path, which become projections | S5e 7 |
| 2 | The stored session row | **Data**: machine 1's persisted image. Unchanged | — |
| 3 | The stored participant rows | **Data**: each invitee's social state (machine 1's, persisted). Presence is machine 3's, admitted in the same step as today | — |
| 4 | The media Status (`CallMediaStatus`, `CallMediaPath`) | **A pure projection**, `CallMediaStatusOf(const LiveCall&, const LivePathState&)`. "Hop for good" holds because the path never goes back. The arming ports go, and their gates become pure functions of the projection | S5e 7 |
| 5 | The pair planner's phase | **Machine 2's Pair sub-states**. The table becomes the pure `DecidePairStep`. Arming and Stopping go: Arming was a request the Status refused, and Stopping lasts one step | S5e 5 |
| 6 | The relay planner's phase | **Machine 2's Relay sub-states**. Calls' gate at its 10 sites becomes the pure `DecideRelayIntent` over calls' facts and the path's state | S5e 4 |
| 7 | The relay path's 12 flags | **Machine 2's Relay sub-states and their data**. `LiveRelayPath` keeps the mechanism (the seat, streams, adaptation, key install) as an executor | S5e 4, S5e 9 |
| 8 | The pair path's flags | **Machine 2's Pair data**. `LivePairPath` keeps the connect sequence's mechanism | S5e 5, S5e 8 |
| 9 | `CallDirectPath`'s media session | Failed is **machine 2's**, and `MediaFailure` becomes Failed's data. `stopping_` goes (Stopped) | S5e 5, S5e 6 |
| 10 | The inbound attach gate | **Data**: machine 2's one held choice | S5e 9 |
| 11 | `LiveMediaClaim` | Keeps the bound session and its token: a real device fact (V036). Its **attach ticket is removed**: only the bound session takes a seat, and its path's Taking state is the one attach | S5e 2 |
| 12 | `LiveParticipant` | **Machine 3**, with an explicit enum | S5e 3 |
| 13 | The session's liveness | **Data** of the session ("me"), stepped by the watch's pure step. No change | — |
| 14 | `LiveRelaySeat` | **Mechanism** inside the relay executor. No change | — |
| 15 | The pair bundle | **Stays**: the wire protocol, on the io lane under its own lock (V033). This is another fact on another thread. The path reads its completions, never its phase | — |
| 16–18 | Doorway, key hold, mobility | **Stay**: other facts | — |
| 19, 20 | Broadcast's two workflows | In S6, broadcast's Tree runs on machine 2. Their phases become projections of it, and their tickets and ladder stay broadcast's data. `show_` and `watch_` already follow the epoch rule | S6 |

**Counts, today → target:** machines in calls and live 18 → 8 (the three, plus the claim's binding, the doorway, the
key hold, mobility and the bundle). Enumerated states for facts 1–3 on the owner go from 45 to 23: machine 1's 5,
the path's 13 and the participant's 5. Today there are 45 (`LiveCallState` 5, `CallSessionState` 3,
`CallParticipantState` 6, `CallMediaStatus` 11, `CallMediaPath` 3, the pair planner's 8, the relay planner's 6,
`MediaFailure` 3) and about 30 flags. The rows' 9 values stay as stored data. Fences go from 36 to 19 (§ The epoch
rule). `CallMediaStatus` has 18 writes today, fed by 26 status reports from the paths; after, it has none.

#### Planners as pure functions (sketch)

```cpp
// lib/live: pure. No phase is stored outside the session's one LivePathState.
struct LivePathState {
  enum class Kind : uint8_t { Idle, PairKeyWait, PairConnecting, PairLive, PairTxOnly, PairReconnecting,
                              HandingOff, RelayWaiting, RelayTaking, RelaySeated, RelayRecovering, Failed, Stopped };
  Kind kind = Kind::Idle;
  uint64_t epoch = 0;
  LivePairData pair;    // link kind, offerer, peer, upgrade / standby / re-anchor attempts, TX-only once
  LiveRelayData relay;  // choice and why, the held choice, relay, attempts, wait deadline
};
struct LivePathStep { LivePathState next; std::vector<LivePathAction> actions; };  // actions: reach, open, punch,
                                                                                  // take, leave, arm a timer, report
LivePathStep DecidePairStep(const LivePathState&, const LivePairInput&, const LivePathPolicy&, const LiveRecovery&);
LivePathStep DecideRelayStep(const LivePathState&, const LiveRelayInput&, const LiveRelayAnswers&);  // MayStart, Admits

// calls: pure. They read the path's state and never store a phase.
CallMediaStatus CallMediaStatusOf(const LiveCall& call, const LivePathState& path);       // the screen's Status
CallRelayIntent DecideRelayIntent(const CallHopFacts& facts, const LivePathState& path);  // V050, V025, V048: the 10 sites
CallTakeReaction DecideTakeEnded(LiveTakeWhy why, const LiveTakeOutcome& outcome,         // V029: ask the owner;
                                 const CallHopFacts& facts);                              // V062: eject; superseded: none
```

The session runs the step: `Handle(event)` checks the epoch, calls the step function for the current top-level
state, stores `next`, runs the actions through its executors, and reports a state change once, after the step.
Products read `LivePathState` (or its view) for their own decisions and their screen. They never drive a step.

#### The epoch rule

1. **Each machine has one epoch, kept by its owner.** It is bumped only by a command that supersedes earlier work
   (above, per machine).
2. **Everything async carries the epoch it was issued under**: a completion, a timer, a deferred step, an answer from
   another thread. The session wraps its events in one envelope (`LiveSessionEvent{epoch, event}`), so no event type
   grows a field, and pp-cpp-common's `OwnerOutbox` does not change.
3. **The owner checks it once, at its one entry point**, before any step runs. `LiveSession::Handle` checks the
   path's epoch, the workflow's entry checks the call's instance, and the participant table checks the admission. A
   step never checks it again. A timer whose state has moved on is dropped by the same check: its event names the
   state it was armed in.
4. **Data threads keep reading published views** (LS002). The view carries the epoch, so a data-thread gate compares
   it if it needs to, and keeps no counter of its own.

This is THREADING § Owner runners rule 5 ("async work carries its identity"), made one number per machine and one
check per entry. Broadcast's workflows already work this way.

| Fences today ([CALLS](../../docs/architecture/CALLS.md#generation-counters-fences-and-claims)) | Target |
|---|---|
| G1 `media_cancel_gen_`, G3 / G4 the path serials, G11 the flight generation, G12 / G13 the attach wait's and the liveness step's arms, G17 the connect sequence, G18 the key wait, G19 the timers' currency, G10 the seed park's epoch | **The path's epoch** (one) |
| C1 the flight claim, C3 the inbound gate, C4 the held move, C5 one reattach, C6 one connect | **The path's state**: Taking, Recovering and Connecting, with one held choice as data. Not claims |
| C2 the attach ticket | **Removed** (row 11 above) |
| C7 one resume, A3 `stopping_` (13 step entries) | **The path's state** (Failed → Idle once; Stopped), checked at the entry |
| G8 the peer bye's number | **The participant's admission** |
| G2 the call instance | **Machine 1's epoch** (kept) |
| G5 the doorway's, G6 the runner's, G7 the workflow's follow-ups, G16 the claim's token | **Kept**. Each is already one check at its owner's entry |
| G9 the send function's generation, G14 / G15 the seat's watch and attach ids, G20 the wire's path generation, A1 / A2 / A4–A9 lifetimes and data-thread gates | **Kept**: a data thread, a mechanism's correlation, the wire, or teardown (OWNERSHIP § Lifetime) |

**36 → 19**: 20 generations become 11 (9 kept, plus the path's epoch and the participant's admission). The 7 claims
become states or data. The 9 alive flags become 8.

#### What it would save (estimates)

These are conservative and are measured on `main`. For each step, the method is:
1. Take the lines of the functions, fields and declarations that become dead, from a scan of `.cpp` function bodies
   plus their header lines.
2. Subtract the new code, sized like its nearest existing equivalent.
3. Where a step moves code as well as deleting it, cut the net by about a third (S5d's lesson: a move grows glue).

Tests are not counted. The baseline is calls plus live, non-test `.h` and `.cpp`: 37,253 lines (calls 24,431, live
12,822).

| Step (PHASES § S5e) | Dead (measured) | New (estimated) | Net, conservative |
|---|---|---|---|
| 2. The claim's attach ticket goes | `LiveMediaClaim`'s attach part 73 + its header about 30; the seat ports' five fields and `CallDevice`'s five lambdas about 17; the bound branch of `ClaimHopAttachFlight` and three ticket reads about 35 | 0–10 | **−110** |
| 3. The participant's enum and the bye by admission | the bye's number and its settling, about 25; the clock's bools | about 10 | **−15** |
| 4. The relay state is the path's | `SetHopPlannerPhase` 9, the stored phase, `Apply` 38 → about 15, its context 12 → 8, the planner's phase enum and names about 35 → 20, about 10 one-line flag accessors, `Recovery` 17 → 10 | the path's state with its log and its change report, about 25 | **−40** |
| 5. The pair state is the pair path's | `SetDirectPlannerPhase` 16 → 12 in live, `Apply` 65 → 40, its context 16 → 10, the `inflight_` and `key_waiting_` flags, part of the media session's flags | about 20 | **−40** |
| 6. The epoch at the entries | the path serials and their routing about 45, the `seq` parameters through six functions about 20, the timer and key wait currency about 18, `stopping_` and its companion checks at 13 entries about 30, the two arms about 10, C5 / C6 about 10 | the envelope and two entry checks, about 30 | **−70** |
| 7. The Status becomes a projection | in `LiveCalls`: `SetStatus` 30 → 12 and the `Note*` / `Report*` / `RequestDirectArming` writes about 110 with their declarations about 40. `CallMediaStatusLogic` 93 → about 50; `CallDevice`'s routing and arming wiring about 32; the paths' progress reports and their types about 30; the arming ports about 27; G1 about 12 | the projection with "Hop for good" and Deciding, about 60; its change report about 15 | **−150** |
| 8. The pair's recovery acts in the pair path | glue only: `HandlePathEvent` 24, building `Facts` about 20, the `Arm*` about 20, `OnKeyPollDue` 22 → 8, about 20 of the 58 round trips. The acts (about 300 lines) move as they are | events and the pair host's two answers, about 40 | **−40** (it may be 0) |
| 9. The flight is the Taking state | the seven `Finish*` / `Settle*` steps 152 → one reaction of about 60; `ReleaseHopAttachFlightOnError` 17; `FlushPendingInboundSfuAttach` 16 and `FlushPendingHopPrefer` 30; the inbound gate and its deferral about 20; `SettleInboundSfuAttachWithoutDial` 44 → 20; what is left of `ClaimHopAttachFlight` about 15; the path's flight API about 35 → 20 | the take's why, the outcome event and the held choice's `MayStart`, about 60 | **−120** |
| **Total** | | | **about −600** (range −400 to −850) |

That is about 1.6% of calls and live. The other measures move more: machines 18 → 8, fences 36 → 19, the Status's
writes and reports 18 + 26 → 0, and the relay path's public surface (about 40 primitives) shrinks to commands,
`State()` and `Handle`.
`CallHopPath` and `CallDirectPath` shrink by about 300 and 150 lines. Most of their size is calls' own decisions and
words (V050, V054, V029, V062, Retry, the connect request), which stay.

#### What this does not do

- **It does not make calls' path classes small.** What they decide stays calls'. They lose the machinery that kept
  the other machines in step.
- **It does not finish LS008's moves.** The three seated parts (`LiveRelayStreams`, `LiveKeyInstall`,
  `LiveSendAdaptation`) and the liveness step's move to the session are not built in S5e (S5d measured them adding
  lines). They come back only if a part gains a reason to change of its own.
- **It changes no wire, no stored data and no timing.** Where a step changes the order in which reports go up, the
  pins come first (PHASES § S5e).

#### LS009's open questions (Hongwei), with the default taken if none

1. **One top-level path machine, or two plus a hand-off flag?** Default: one, with two sub-tables. The fact is one,
   and four places hold it today. Alternative: keep `LivePairPath` and `LiveRelayPath` as two machines, and give the
   session a hand-off flag. That leaves the Status as a projection over two states, plus a flag.
2. **The claim's attach ticket: remove it, or keep it as a debug check?** Default: remove it. Only the bound session
   takes a seat (`Admits` checks the token), and L013 / LS006 keep a call and a show from running at once.
   Alternative: keep `BeginAttach` as an assertion in Debug builds.
3. **LS008 5's three seated parts and the liveness step to the session?** Default: not in S5e. Alternative: bring
   them from the shelved branch, as they were.
4. **The traces' `report progress` lines.** Default: S5e 1 adds a `status` line (the device's Status and phase on
   each change) to every trace, and S5e 7 drops the internal `report progress` lines in a named commit while the
   `status` lines stay equal. Alternative: keep emitting a progress report from each path state change, so the
   traces stay byte-equal. That costs about 30 lines.
5. **S5e 8, the pair's acts.** Default: only if its measure shows a reduction. Alternative: do it anyway, for LS008's
   "calls holds no `LivePairPath&`".
6. **Where the epoch rides.** Default: in live's envelope (`LiveSessionEvent`). Alternative: an epoch in
   pp-cpp-common's `OwnerOutbox`, which needs a release of that repo and a pin bump.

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

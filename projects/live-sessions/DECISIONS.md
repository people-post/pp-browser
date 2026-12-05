# Live sessions — decisions

Prefix **LS**. LS001–LS006 proposed 2026-11-30 and accepted as written by Hongwei on 2026-12-01 (LS007 accepted
2026-12-03; LS008 accepted 2026-12-04, with one amendment; LS009 proposed 2026-12-04, awaiting Hongwei), with DESIGN's five open
questions on their defaults (each under the decision it belongs to, "Settled with it"). The Status lines of the
decisions they supersede or amend changed in the same PR ([DESIGN § Status lines](DESIGN.md#status-lines-that-change-on-acceptance)).
Context for all of them: Hongwei's direction of 2026-11-30 — think beyond earlier decisions that were shaped by caution
about weaker agents (L001, L009, V057 6's split limit, "keep `Call*` names"), driven by code quality and a likely second
app needing the same base capabilities; keep single writer per state, no cleartext media, broadcast is not a big group
call, and no higher-layer vocabulary in ports as real principles.

---

## LS001 — One live-session engine in `live`, by composition; policy stays per product

**Date:** 2026-11-30  
**Status:** Accepted (Hongwei, 2026-12-01). Supersedes [L009](../media-client-layers/DECISIONS.md#l009--relay-attach-is-a-stateless-capability-recovery-stays-with-each-feature)
as to the recovery *mechanism* ("loss recovery … stay in the feature"); amends
[L001](../media-client-layers/DECISIONS.md#l001--broadcast-is-a-sibling-feature-of-calls-not-part-of-the-call-path)
("shares only feature-neutral lower layers") and
[B008](../peer-scoped-broadcast/DECISIONS.md#b008--broadcast-client-code-leaves-the-call-stack); refines
[CR029](../capability-repos/DECISIONS.md#cr029--two-axes-audience-layers-and-planes-below-thin-products)'s "one
live-session type with roles" and its "Move 4, as agreed" ("not a class hierarchy" stands).

**Context:** Move 4 gave live a vocabulary and pure logic; the stateful paths (`CallHopPath`, `CallDirectPath` and
their parts, about 8000 lines) stayed calls', and broadcast's two workflows each run their own attach, frames and
re-attach. L009 kept recovery per feature because a stateful coordinator "would re-couple the features"; reading the
code now, the recovery *loops* are the same (attach in order, back off, retry the same relay, then give up or ask) and
only the *choices* differ (which relay, how many tries, whether to move).

**Decision:** `live` gets a `feature/live` layer with `LiveSession` (one per session), its paths (`LivePairPath`,
`LiveRelayPath` on `LiveRelaySeat` and `LiveFrameChannel`; the legs and path managers of S3–S5, named by LS003) and
`LiveDevice`. Products compose it: they own their sessions
and fill `ILiveAdmission`, `ILiveSignals` and `ILivePolicy`; live reports events up. No base class, no product
names in live. Calls keeps invites, ring, lifecycle, roster and guests, summaries, billing, key minting, who picks the
hop; broadcast keeps tickets, programs, the ladder, video levels, the viewer UI. `AttachToMediaRelayAsync` stays a
stateless mesh function (L009's attach part holds).

**Rationale:** One implementation of the hard part (paths, recovery, keys on data threads) instead of two and a half;
the products shrink to what they mean. B001 holds as policy: a Tree session's `MayMigrate` is false and its key never
rotates on leave (B004).

**Alternatives:** Keep L001/L009 as they are and only split `CallHopPath`'s data plane (V057 6's cn6b) — leaves
broadcast's copies and the bug class in two places; a base class per product (rejected by L001 and still rejected:
policies differ); one live runner thread for both products (LS006).

**Settled with it** (Hongwei, 2026-12-01: [DESIGN § Open questions](DESIGN.md#open-questions-hongwei-with-the-default-taken-if-none) 1 and 5 take their
defaults): the products mint and send keys (calls rotates on leave and sends `call_media_key`, V003 / V068; broadcast
keeps one key per show in its tickets, B004); live holds the ring and V068's hold. No liveness is added for broadcast:
a Tree session keeps today's behaviour (a viewer watches its seat), and publisher liveness for viewers is a later
product change.

## LS002 — The single writer moves with the state

**Date:** 2026-11-30  
**Status:** Accepted (Hongwei, 2026-12-01). Supersedes the split limit of
[V057](../p2p-av-calls/DECISIONS.md#v057--the-calls-media-is-the-paths-only-way-to-the-engine-parts-report-events) 6
("its hop media data plane … may become its own object" — only that part); keeps V057 1–5,
[V055](../p2p-av-calls/DECISIONS.md#v055--call-model-first-one-owner-per-fact-calls-down--events-up-one-media-call-per-device) 1–2
and [THREADING § Owner threads](../../docs/architecture/THREADING.md#owner-threads). Amends
[V056](../p2p-av-calls/DECISIONS.md#v056--device-level-and-call-level-the-media-paths-are-per-call-objects) as to
where the device and call levels live.

**Context:** V057 6 merged the hop state back into one object because V047's split had cut one state in two. The
principle was one writer, not one class; the limit "only the data plane may split" protected it while the hop state
had no other owner. Once the hop state's owner is live's `LiveSession`, the whole state can move with it.

**Decision:** Each piece of a session's state has one writer, on `kMediaSessionsOwner`: the session's facts and its
path manager's in `LiveSession`; the product's facts (`LiveCall`, a show's status) in the product. Data threads
(relay I/O, engine capture / video / keeper, the io lane) follow DESIGN § Threads: they read a published immutable
view, write only atomics the owner reads, reach transports through closable ports, and the key ring is the session's
(one per session). No cleartext branch anywhere (B003, V004).

**Rationale:** The two bugs of 2026-11-30 and the cleartext branches came from data threads holding what the owner
replaces; the rules name what a data thread may hold. The split then follows the facts, not a line count.

**Alternatives:** Keep the hop state in calls and move only the hop's data plane (calls' then, `LiveFrameChannel` now; V057 6 as written) — fixes nothing
for broadcast; a mutex per shared struct (the hop data plane's `mu_` pattern then) — locks a reference to replaced
state as well as an unlocked one does.

## LS003 — Neutral names in live; wire names unchanged

**Date:** 2026-11-30  
**Status:** Accepted (Hongwei, 2026-12-01). Amends CR029 "Move 4, as agreed" ("the `Call*` names stay (they match the
wire's)") and the same line in `capabilities/live/docs/README.md`; applies
[L002](../media-client-layers/DECISIONS.md#l002--shared-layers-must-be-feature-neutral)'s litmus and
[V048](../p2p-av-calls/DECISIONS.md#v048--composition-vocabulary-no-upward-concepts) to live's own code.

**Context:** Live's files are named `Call*` (`CallMediaSeat`, `CallMediaHealth`, `CallMediaLegCoordinator`, …) because
move 4 kept them for include stability and because they match wire names. A second app's broadcast-like product would
read "call" everywhere; L002's test (no *call*, *roster*, *program*, *ticket* in a shared API) fails for live today.

**Decision:** Types, functions and files in live take neutral names (`Live*`, *session*, *participant*, *seat*,
*leg*); the ports never carry product words. Wire stays byte for byte: the `call_*` control types, the relay's
`call_id` field (L006), the seal contexts, the Amp protocol id, the `call.*` text keys. Products pass wire strings
in (e.g. the frame context), so live never spells them. The renames come last (S5), mechanically, in one PR.

**The vocabulary (Hongwei, 2026-12-03),** applied by S5b's rename PR:
1. **Pair** is the 1:1 link, whatever transport carries it; **Relay** is a seat on a media relay. *Direct* stays only
   as a transport kind (a direct link, as against a punched or a circuit-relayed one). *Hop* and *SFU* leave live's
   names (they stay calls' wire words): `CallDirectPlannerLogic` → `LivePairPlanner`, `CallHopPlannerLogic` →
   `LiveRelayPlanner`, `SfuKeyRing` → `LiveKeyRing`.
2. **Seat** is the relay's only. The device's "which session holds the microphone and camera" (`CallMediaSeat`)
   becomes `LiveMediaClaim`.
3. **Path** is a session's one way to its peers, of two kinds: `LivePairPath` and `LiveRelayPath`, each owning its
   link or seat, its streams and its recovery (the two path managers fold in); `LiveRelaySeat` stays the relay
   path's seat. *Leg* leaves live's names.
4. **Folders:** `common/media/` → `common/live/` (media is another capability's name); `domain/call_media/` →
   `domain/transport/` (the Amp transport, the frame crypto, the protocol, the control codec).
5. **Decisions stay the product's:** the neutral `LivePathPolicy` struct stays in live; `DecideCallPathPolicy`
   (K013/K015) moves to calls beside `CallLivePolicy`.
6. **People:** `LiveParticipant` (the class), `LiveParticipantId` (its id), `LiveParticipantView` (the UI's snapshot).
Everything else by one rule: `CallMedia*` / `Call*` in live → `Live*`, dropping *Media* where live implies it
(`CallMediaFrameCrypto` → `LiveFrameCrypto`, `CallMediaDoorway` → `LiveDoorway`, `CallMediaHealth` → `LiveHealth`,
`CallConnectDiag` → `LiveConnectDiag`, `CallTxOnlyEscalateLogic` → `LiveTxOnlyEscalation`); calls' aliases into live go;
calls' own types keep *Call* (`CallLivePolicy`, `CallHopPath`, `CallDirectPath`). Unchanged: wire strings (`call_*`,
`call-media|`, `/pp/realtime/1.0.0`), the `call.*` text keys, metric names and stored values (the byte pins hold them).

**Rationale:** Names say what a thing is (V057 5); the wire is a contract and is pinned separately.

**Alternatives:** Keep `Call*` until a second app arrives (the rename then crosses a repo boundary: a release and a
pin); rename the wire too (needs the release-compatibility rule, S7).

**Settled with it** (Hongwei, 2026-12-01: [DESIGN § Open questions](DESIGN.md#open-questions-hongwei-with-the-default-taken-if-none) 2 and 3 take their
defaults): `lib/live/LiveSession.h` (the roles and the seat request) becomes `lib/live/LiveRole.h` in S3, and
`feature/live/LiveSession` is the session. The renames are one mechanical PR at the end of S5 — files, types and the
`common/media/`, `domain/call_media/` paths together; the wire strings and the `call.*` text keys stay.

## LS004 — The simulator and the pins before any path code moves

**Date:** 2026-11-30  
**Status:** Accepted (Hongwei, 2026-12-01).

**Context:** The paths' behaviour is pinned by unit tests of the pure logic, the compose tests and the lab. The lab is
not available until Leo's pp-lab runner is back; the compose tests drive a happy path with a fake hop. What happens
under relay loss, a rotation mid-reattach or a mesh rewire is pinned nowhere, which is how bugs 1 and 2 shipped.

**Decision:** Before any code moves, S2 adds a deterministic fake-network simulator (manual clock, owner drained step
by step, a seed per test; DESIGN § The fake-network simulator) and byte / field pins for every wire value the paths
put out, and records golden traces against today's `CallHopPath` / `CallDirectPath`. Every later step keeps the traces
equal (or changes them in a named commit with the reason). The wall-clock reads in path code become injected clocks
first.

**Rationale:** "Behaviour unchanged" needs something that would fail if it changed; real networks come back to check
the simulator, not to replace it ([TEST_STRATEGY § Deterministic tests](../../docs/ops/TEST_STRATEGY.md#deterministic-tests)).

**Alternatives:** Move first and rely on the compose tests and the lab (both too coarse for the races this targets);
a sim with real threads and sleeps (flaky by TEST_STRATEGY's rules).

## LS005 — `live` is repo-ready: no app-only dependency

**Date:** 2026-11-30  
**Status:** Accepted (Hongwei, 2026-12-01). Applies [CR027](../capability-repos/DECISIONS.md#cr027--layered-repos-each-born-on-demand-instead-of-one-capabilities-repo)
and the [CR028](../capability-repos/DECISIONS.md#cr028--pp-node-becomes-repo-ready-in-place) pattern to live; the
move itself still waits for a second app ([CR005](../capability-repos/DECISIONS.md#cr005--move-a-capability-only-when-a-second-app-needs-it)).

**Context:** Live builds headless today because the stateful paths are calls'. Moving them brings three app-only
dependencies: the GUI-only engine (`pp_lib_media`), the pricing hook in the hop's quote gate, and user text (31
`Localized` calls, a copy comparison in `CallMediaErrorText`). DESIGN § Repo-readiness lists each.

**Decision:** `feature/live` depends on the base, media's headless common layer, people (as allowed today), the mesh
and Amp only. It reaches the engine through a neutral port the app adapts, the payment gate through `ILivePolicy`,
and reports `LiveErrorCode`s whose words the products own. The gate, the standalone build and a `capabilities` CI job
for `-DPP_CAPABILITIES=live` hold it so.

**Rationale:** Release 1 is branched (`release/app-1.1`) and a second app is likely; making the boundary hold now,
in-tree, costs nothing at release time (CR004).

**Alternatives:** Leave `feature/live` GUI-only like calls' feature (a second app would have to carry SDL and pricing);
move live to its own repo now (CR005: not before a second app needs it).

## LS006 — Live's parts are passive; the products' runners run them

**Date:** 2026-11-30  
**Status:** Accepted (Hongwei, 2026-12-01). Follows [THREADING § Owner runners](../../docs/architecture/THREADING.md#owner-runners)
and [L015](../media-client-layers/DECISIONS.md#l015--a-neutral-meshmediaplane-in-libmesh-owned-by-the-product-hub-lent-to-calls-and-broadcast)'s
owner-and-lend shape.

**Context:** Calls (`CallStack`) and broadcast (`BroadcastHub`) are two runners on one owner thread. The engine could
get a third runner of its own, or its parts could be passive and hosted. The doorway (inbound pair hellos), the seat
and the one relay client session are device level and must serve both products without either owning them.

**Decision:** Everything in `feature/live` is a passive component (no posts, timers or waits; `check_owner_runners.sh`
gets a `feature/live` row with no runner). A product's runner owns the `LiveSession`s it creates and delivers their
events and timers. `LiveDevice` is built by the app's session host (`ProductStack`) and lent to both runners, as the
mesh media plane is (L015); its outputs carry the session id and go to the outbox the session registered.

**Rationale:** Keeps calls' synchronous parent / child hand-offs (stop before start, Direct → Hop) as calls; adds no
queue hop between a product and its session.

**Alternatives:** A `LiveHub` runner on the same owner (every product command becomes an event across runners, and
the hand-offs lose their ordering); `LiveDevice` owned by calls (broadcast would depend on calls, against CR029).

**Settled with it** (Hongwei, 2026-12-01: [DESIGN § Open questions](DESIGN.md#open-questions-hongwei-with-the-default-taken-if-none) 4 takes its default):
a call and a broadcast at once stay refused
([L013](../media-client-layers/DECISIONS.md#l013--viewer-shape-ticket-from-the-publisher-client-side-ladder-direct-attach-to-hops-without-admission):
one relay client session per mesh host; per-holder client sessions stay a pp-cpp-mesh Later item). `LiveDevice`
arbitrates it as today; the engine itself does not block it.
## LS007 — Session and participants: the only things a product and its UI see

**Date:** 2026-12-03  
**Status:** Accepted (Hongwei, 2026-12-03; its open questions settled in [DESIGN § Open questions](DESIGN.md#open-questions-hongwei-with-the-default-taken-if-none)). Builds on [LS001](#ls001--one-live-session-engine-in-live-by-composition-policy-stays-per-product)
(a `LiveSession` per session, by composition) and [LS002](#ls002--the-single-writer-moves-with-the-state) (one writer;
data threads read published views). Keeps [V050](../p2p-av-calls/DECISIONS.md#v050--group-call-topology-11-first-planned-hop-monotonic),
[V055](../p2p-av-calls/DECISIONS.md#v055--call-model-first-one-owner-per-fact-calls-down--events-up-one-media-call-per-device)–[V057](../p2p-av-calls/DECISIONS.md#v057--the-calls-media-is-the-paths-only-way-to-the-engine-parts-report-events),
[V062](../p2p-av-calls/DECISIONS.md#v062--guests-in-a-groups-call-labelled-brought-by-members-removed-by-owner-and-admins),
[V067](../p2p-av-calls/DECISIONS.md#v067--every-participant-sends-every-40-ms-each-device-watches-each-participant),
[V068](../p2p-av-calls/DECISIONS.md#v068--a-rotations-minter-seals-with-the-new-key-once-the-others-hold-it),
[B001](../peer-scoped-broadcast/DECISIONS.md#b001--broadcast-is-not-a-large-group-call),
[B007](../peer-scoped-broadcast/DECISIONS.md#b007--recursive-whitelist-ladder-discovery-admit-or-redirect) and
[B010](../peer-scoped-broadcast/DECISIONS.md#b010--relay-loss-recovery-only-end-ends-a-show-a-viewer-stops-after-30-s-without-media).

**Context:** Hongwei (2026-12-03) found the call design too complicated and asked whether it could be framed per
peer: one class that handles network, audio, video and path, which the user works with. Measured on `main`
([CALLS § Every class a call touches](../../docs/architecture/CALLS.md#every-class-a-call-touches-as-built)), a call
touches 81 classes in six layers. State about a remote participant sits in 29 of them under three keys (identity,
stream id, mesh PeerId), and the stream id is hashed again in four places. Only the 1:1 pair leg stands for one peer.
Calls reaches 20 of live's stateful types. The screen rebuilds each person from three sources every tick.

**Decision:**
1. **Two things up.** A product and its UI see `LiveSession` (one per session) and `LiveParticipant` (one per remote
   participant) in live, beside the product's own lifecycle, invites and roster rules. Legs, seats, the frame channel,
   path managers, the key ring, relays, migration and rotation sit behind the session
   ([DESIGN § Target](DESIGN.md#target)).
2. **"Me" goes to the session.** Start, mute, camera, retry and close belong to the session, and so do the path, the
   capture, the encode, the send, the bitrate, the key ring and recovery. In a group on a relay these are one per
   call: one seat for everyone (V050) and one seal per frame (V004).
3. **"Them" goes to a participant.** A participant holds the identity and role, the stream id (computed once), the
   sender state the product's wire reports (muted, camera, on hold, paused: V060), liveness (V067), what we take of
   them (their video), their stats and, in a pair, the link to them. The product admits and removes participants;
   who may join, be removed or be a guest stays the product's (V062).
4. **Threads as LS002.** The owner writes the session and its participants and publishes one `LiveSessionView`
   whole after each step. Data threads read their leg's view and never a participant; the UI reads the view through
   its product's snapshot and sends commands by participant id.
5. **Topologies map onto it.** A Pair has one participant, whose link is a pair leg. A Hop has every participant
   on the session's one relay seat. In a Tree, a viewer's session has one participant (the publisher) and a
   broadcaster's has none: nothing knows its viewers today. B001, B007 and B010 hold as policy.
6. **Names.** The `LiveParticipant` id alias becomes `LiveParticipantId` in S5b's rename PR, so the class can take
   the name.

It applies [COMPONENTS.md](../../docs/architecture/COMPONENTS.md), the repo-wide rule that a component is what it
owns: one state end to end, one thread, one reason to change, a narrow surface and a policy port, and testable alone.
Each part is written as a card in [DESIGN § Components](DESIGN.md#components).

**Rationale:** The per-peer framing is right for what is per peer, and the participant gives it one home. In a
group, though, the network path, the encode and the keys are not per peer, and the session gives those one home.
The product and the UI then deal with two things whose split follows the topology that V050 already fixed. Nothing
is moved twice: S3–S5 built the hidden parts, and this step is about who holds them and what is exposed.

**Alternatives:**
- **One class per peer doing everything** (network, audio, video, path; Hongwei's question). It fits 1:1. It fights
  a group on a relay: from the third join (V050) there is one path, one encode, one seal and one key ring per call,
  so each peer object would share them through a hidden per-call object anyway, and the migration and rotation
  would touch every peer.
- **Keep today's shape and only tidy the UI's reads.** This leaves 29 places, the three keys and calls holding
  live's legs.
- **A participant per leg instead of per person.** In a Hop there is one leg for everyone, so this is the same
  thing as the session.

**Settled** (Hongwei, 2026-12-03): five questions in [DESIGN § Open questions](DESIGN.md#ls007s-settled-by-hongwei-2026-12-03)
(6–10): objects or snapshots for the UI, per-participant volume, whose sender state it is, where a pair's link sits,
and the broadcast viewer's publisher liveness. Steps: [PHASES § S5](PHASES.md#s5--calls-paths-shrink-to-policy)
(S5b, S5c) and [S6](PHASES.md#s6--broadcast-adopts-the-engine-after-the-lab-confirms).

## LS008 — A path runs its own sequence; products command and answer

**Date:** 2026-12-04  
**Status:** Accepted (Hongwei, 2026-12-04), amended: the relay path is the sequencer only, and its seated work goes to
three small components it owns (decision 5). Both open questions settled on their defaults (Settled with it). Applies
[COMPONENTS.md](../../docs/architecture/COMPONENTS.md) rules 3 and 4
to the session's paths. Builds on [LS001](#ls001--one-live-session-engine-in-live-by-composition-policy-stays-per-product)
(live owns the mechanism, products the policy), [LS002](#ls002--the-single-writer-moves-with-the-state) (the single
writer moves with the state), [LS006](#ls006--lives-parts-are-passive-the-products-runners-run-them) (passive parts;
the runner hands timers back) and [LS007](#ls007--session-and-participants-the-only-things-a-product-and-its-ui-see)
(the paths sit behind the session). Keeps
[V057](../p2p-av-calls/DECISIONS.md#v057--the-calls-media-is-the-paths-only-way-to-the-engine-parts-report-events)'s
single writer and "parts report events" (1, 2, 6) and the decisions the sequences implement, unchanged:
[V050](../p2p-av-calls/DECISIONS.md#v050--group-call-topology-11-first-planned-hop-monotonic),
[V054](../p2p-av-calls/DECISIONS.md#v054--one-hop-picker-durable-relays-first-for-the-group-sfu),
[V062](../p2p-av-calls/DECISIONS.md#v062--guests-in-a-groups-call-labelled-brought-by-members-removed-by-owner-and-admins),
[V067](../p2p-av-calls/DECISIONS.md#v067--every-participant-sends-every-40-ms-each-device-watches-each-participant),
[V068](../p2p-av-calls/DECISIONS.md#v068--a-rotations-minter-seals-with-the-new-key-once-the-others-hold-it);
call-path-resilience's [K003](../call-path-resilience/DECISIONS.md#k003--relay-standby-requested-for-every-call-best-effort-relay-may-refuse),
[K008](../call-path-resilience/DECISIONS.md#k008--liveness-cadence-and-failover-timing),
[K011](../call-path-resilience/DECISIONS.md#k011--a-lost-path-with-another-live-link-to-the-peer-rebinds-quietly)–[K015](../call-path-resilience/DECISIONS.md#k015--a-call-whose-relay-is-the-anchor-races-the-circuit-beside-the-direct-dial-the-app-remembers-its-last-good-relays)
and B44 (a recovered direct path commits); H013 (the answerer's advertised relays, pp-cpp-mesh); and broadcast's
[B010](../peer-scoped-broadcast/DECISIONS.md#b010--relay-loss-recovery-only-end-ends-a-show-a-viewer-stops-after-30-s-without-media),
the second user of the same sequences (S6).

**Context:** S5c put both paths inside the session, and calls command them where a path starts, leaves, moves or stops.
Calls still drive each path's steps, though. `CallHopPath` uses the relay path 164 times: it claims and releases the
flight, fences each continuation by generation, sets the relay being attached, holds a move, coalesces an inbound
notice, walks a pick, settles after a flight, begins and clears the attach wait and dispatches its deadline. It also
takes the device's attach ticket through its own ports (17 more uses). `CallDirectPath` uses the pair path 67 times to
arm, schedule, cancel and act on the upgrade, the standby and the re-anchor, to run the key wait's looks and to note
the TX-only escalation; it makes another 50 calls into the reach and the link coordinator for those acts. So one state
(the path's) is written step by step from two components, and each of calls' path classes changes for two reasons:
calls' rules and the path's mechanics (COMPONENTS rules 1, 3 and 4). `MoveSeat` exists but cannot be used, because
calls' gates and the flight's claim sit between its leave and its take. DESIGN § Paths run their own sequence maps
every use by group.

**Decision:**
1. **A path is a state machine that runs its own sequence.** `LiveRelayPath`'s states are Idle, Waiting, Taking,
   Seated, Recovering and Stopped. `LivePairPath`'s are the pair planner's phases, with the upgrade and the standby as
   sub-machines of Live. Each path owns its steps (the flight and its fences, the pick's walk, the attach wait, the
   settle, the reattach; the punches, the standby's asks, the re-anchor's reach and migrate, the TX-only circuit, the
   key wait's looks) and its timers, armed on the session's injected clock through its outbox and handed back by the
   runner (LS006). The planners' tables (`lib/live`) become the paths' transition guards; their phase bookkeeping
   leaves calls.
2. **The product does three things only.** (a) It **commands what**, through the session: `ExpectSeat`, `TakeSeat`,
   `MoveSeat`, `LeaveSeat`, `StopRelayPath`; `ConnectPair`, `AwaitPairKey`, `PairKeyArrived`, `RetryPair`,
   `PairPolicyChanged`, `ReleasePair`, `StopPair`; `Admit`, `Remove`, `InstallKey`, `OnSignal`, `OnNetworkMoved`.
   (b) It **answers** what a path asks: `ILivePolicy` for the session's choices (`MayMigrate`, `PathPolicy`,
   `Recovery`, `AttachWait`, `QuoteGate`, `Liveness`), and a host port for what only the product holds. The relay's
   host keeps `LoadKey`, `SeatRequest`, `RelayAddr`, `MayHostSeats`, `OwnRelayUpBps`, `LocalStream` and `Admits`, and
   gains `MayStart`. The pair's host is `KeyStored` and `ExpectsRelay`. (c) It **reacts** to events up:
   `RelayStateChanged`, `SeatTaken`, `SeatLeft`, `TakeFailed`, `PickFailed`, `SeatWaitExpired`, `PairStateChanged`,
   `KeyNeeded`, `Degraded` / `Restored`, `GaveUp`. Today's tell-the-host callbacks (`OnSeatLive`, `OnReattaching`, …)
   become events. A product never calls a step, fence, claim or timer of a path, and it never reads a path's state to
   decide that path's next step. It may read the path's state for its own decisions (V050's tables) and its screen.
3. **The gates between leave and take.** The product's choices come before the command: whether to move, who may move
   the group (V050), and the ranked relays (V054), passed as the command's argument. A policy gate is asked by the
   path at its transition: `MayMigrate(RelayMove)` before a move leaves, `MayMigrate(PairToRelay)` before a take
   while the pair carries, the host's `MayStart` when a take starts or a held one runs, and `Admits` at the commit.
   The mechanism runs inside one flight: the generation, the relay being attached, the one held choice (a take for
   the relay being taken coalesces; another waits), each candidate's reach, and the device's attach ticket
   (`LiveMediaClaim`, L013), which the path takes from the session's claim instead of through calls' ports. The
   claim's token check at the commit is the session's. `MoveSeat` is then one command, break before make as today
   (one relay client session per host).
4. **One relay path for both products.** `LiveRecovery` gains `stable_window`, `give_up_after` and a `target`
   (SameRelay, Candidates, AskProduct), so B010's recovery is broadcast's answer to the same path: the broadcaster
   walks its hops, never gives up and starts over after 30 s stable; the viewer asks its ladder for each pass
   (`SeatWanted`, then `TakeSeat`) and gives up after 30 s. Calls answers with today's values (the defaults).
5. **The relay path is the sequencer only** (Hongwei's amendment, 2026-12-04). `LiveRelayPath` holds one state
   machine — Idle → Waiting → Taking → Seated → Recovering → Stopped — and the flight: one state, one owner, not
   split (COMPONENTS rule 1), about 800–1000 lines. What runs while seated is not the sequence, and each part changes
   for its own reason (rule 3), so each is a small component the path owns, with its own card (DESIGN § Components):
   - **`LiveRelayStreams`**: the seat's streams: this device's announce and its repeat, the publishers announced,
     the subscriptions, a first subscribe's keyframe ask, a leaver's stream dropped;
   - **`LiveKeyInstall`**: the product's keys into the session's ring for the seat: the take at an attach (never
     backwards), a rotation's install while seated, and V068's hold for a key minted here;
   - **`LiveSendAdaptation`**: this device's send targets on the seat: the quote's budget, the pressures and the
     steadier (V024; its tables stay `lib/live`'s `LiveAdaptation`).
   The participants' liveness step leaves the path for the session, which owns the participants and their watch
   (LS007); the path only says whether the seat carries the media. The pair path has no seated work to take out: its
   Live state's upgrade and standby are its recovery (the sequence itself), its receive side is already a data-plane
   function on its gate, and its connect diagnostics are already `LiveConnectDiag`.
6. **Behaviour, wire and stored data unchanged** (LS004). The sequences not traced yet are pinned before they move
   (PHASES § S5d, its step 0); every step keeps S2's traces, the byte pins and the screen pin equal.

**Rationale:** A sequence's steps, fences and timers change together and for one reason, so they are one state with
one writer (COMPONENTS rules 1 and 3, LS002). Calls' rules change for another reason. The split also makes calls'
paths what DESIGN said they would be: policy. A path driven step by step from outside cannot be tested alone (rule 5).
Its race fixes (the generation, the coalescing, the late answer dropped) live in whichever caller drives it, and
broadcast would have to drive it again in S6: that is the second copy LS001 set out to remove. With the sequence
inside, broadcast's B010 is a set of answers, not a third driver.

**Alternatives:**
- **Keep calls sequencing, with thinner ports** (the path's primitives behind a narrower interface). This keeps the
  count of uses down, but the state is still written from two components, the races stay in calls, and S6 needs a
  broadcast driver of its own. It changes the shape and leaves the reason to change in the wrong place.
- **A generic workflow engine** (a table-driven state-machine library, or coroutines) shared by both paths. Two
  machines of about six states each do not pay for an engine. THREADING § Owner runners already prescribes explicit
  steps with their identity, and rules out coroutines because they hide the gap between steps. The planners' tables
  in `lib/live` are the right amount of table.
- **One machine for both paths** (a session-level "media path" machine). The two share no state: a pair's link and a
  relay's seat recover differently, and Pair → Relay is a hand-off the session already owns (`MayHandOffPair`). One
  machine would split nothing and merge two reasons to change.
- **Only make `MoveSeat` usable** (move calls' gates into it, leave the rest). This fixes one symptom. The flight and
  the attach wait it needs are the same state as the take, so this is S5d's move step without the flight, the held choice and the walk.

**Settled with it** (Hongwei, 2026-12-04: both on their defaults):
1. **A take held during a flight: does the path ask the product again before it runs it?** Yes (the default). The path
   holds one choice and asks the host's `MayStart(target, told_by)` when it runs it. `MayStart` is calls'
   inbound-notice decision (`ExpectsGroupAttach`, the owner's move), so a notice that has gone stale (the group moved,
   the call left) is dropped as it is today, when `FlushPendingInboundSfuAttach` re-enters `OnInboundSfuAttach`.
   Alternative: the path reports `FlightEnded` and calls keeps its inbound gate and sends the take again. That keeps
   27 uses of the gate in calls and the race fixes beside them.
2. **The attach wait's expiry: an event, or a policy question?** An event, `SeatWaitExpired` (the default), and calls
   reacts with `LeaveSeat` and its leave, or with `ExpectSeat` again (its `PollSfuAttachWait` decides, as today).
   Only calls waits to be told a relay, and COMPONENTS § Stop short of rules out a policy port that only one product
   answers. Alternative: an `ILivePolicy::AfterSeatWait` verdict, with the same behaviour and one more question
   broadcast answers "never".

Steps: [PHASES § S5d](PHASES.md#s5d--the-paths-run-their-own-sequence-ls008).

## LS009 — One state machine per real fact; planners are pure functions; completions carry the owner's epoch

**Date:** 2026-12-04  
**Status:** Proposed (awaiting Hongwei). It would amend [LS008](#ls008--a-path-runs-its-own-sequence-products-command-and-answer):
decision 1 (each path its own machine) becomes one path machine per session, and the paths become its executors.
Decision 3's flight, its generation and the device's attach ticket become the path's Taking state and one epoch.
Decision 5's three seated parts are not built. LS008's decisions 2 (the product commands, answers and reacts), 4 (one
relay path for both products) and 6 (behaviour, wire and stored data unchanged) stand. It applies
[COMPONENTS.md](../../docs/architecture/COMPONENTS.md) rule 1 to the facts, not just the fields, and keeps
[LS007](#ls007--session-and-participants-the-only-things-a-product-and-its-ui-see)'s session and participants,
[V057](../p2p-av-calls/DECISIONS.md#v057--the-calls-media-is-the-paths-only-way-to-the-engine-parts-report-events)'s
single writer and "parts report events", and the decisions the machines implement:
[V035](../p2p-av-calls/DECISIONS.md#v035--scope-aware-softmigrate-hop-pick) (one move in flight; the generation bumps
on leave and teardown, never on a hop hint),
[V029](../p2p-av-calls/DECISIONS.md#v029--durable-hop-rank--guest-hop-hints) (a guest's failed attach asks the
owner) and
[V062](../p2p-av-calls/DECISIONS.md#v062--guests-in-a-groups-call-labelled-brought-by-members-removed-by-owner-and-admins)
(a joiner the move failed for is ejected).

**Context:** Hongwei and Claude agreed on 2026-12-04 that a call is complicated because too many state machines
describe the same few facts and keep each other in step through callbacks and events.
[CALLS § State machines a call runs](../../docs/architecture/CALLS.md#state-machines-a-call-runs-as-built), measured
on `main`, finds 18 machines in calls and live and 36 generation counters, claims and alive flags. Eight of the
machines hold one fact, the way the call's bytes flow:
- the media Status;
- the two planners' phases;
- the relay path's twelve flags;
- the pair path's flags;
- `CallDirectPath`'s media session;
- the inbound attach gate;
- the claim's attach ticket.

The Status is the planners' phases renamed, and it gates the planners: a cycle. The claim's ticket and the relay
path's flight coalesce the same attach twice. `CallHopPath` reads the relay path's state 85 times. LS008's step S5d
moved the relay side's sequencing into `LiveRelayPath` and its three parts, and the shelved branch measured calls
plus live 666 lines larger:
- `CallHopPath` shrank by 297 lines;
- `LiveRelayPath` grew by 175 lines;
- its parts (420 lines) and the session's liveness step (157 lines) were new.

The flight's generation and ends could not leave calls: each trigger claims and finishes in its own way (V035's
"never bump", V029's ask, V062's eject, a superseded take that never reports). The relay planner's phase is fed at ten
of calls' decision points (nine after S5d), and its output is calls' Status. Every moved step kept its fence and
gained a port or an event to reach the machines it served. Moving code does not remove a second machine. That is why the moves were
shelved.

**Decision:**
1. **One machine per real fact.** The call's social lifecycle is calls' `LiveCall` (Calling, Ringing, Accepting,
   Joined, Ended), and the stored rows are its persisted image, written in the same step. The way the bytes flow is
   one path machine per `LiveSession`: Idle, Pair (KeyWait, Connecting, Live, TxOnly, Reconnecting), HandingOff, Relay
   (Waiting, Taking, Seated, Recovering), Failed, Stopped. Each person present and heard is a `LiveParticipant`
   (Admitted, Heard, Quiet, Gone, Left). Other facts keep their own small machines: the device's media claim, the
   doorway, the key ring's hold, mobility, and the pair bundle's wire protocol on the io lane.
2. **Everything else is a pure function, an answer or data.** The planners' tables become step functions
   (`DecidePairStep`, `DecideRelayStep`) that the session calls on its one state, and no phase is stored elsewhere.
   Calls' Status, recovery reason and arming gates are projections of the call and the path. Calls' choices at its
   decision points are pure functions of its facts and the path's state (`DecideRelayIntent`, `DecideTakeEnded`). A
   take carries the product's reason (its *why*), so V029's ask, V062's eject and a superseded take's silence are one
   reaction to `TakeEnded`. `LivePairPath` and `LiveRelayPath` become executors: they hold the link or the seat, run
   the actions they are given and report completions.
3. **Completions carry the owner's epoch, checked once.** Each machine has one epoch: the call's instance, the
   path's epoch and the participant's admission. Only a command that supersedes bumps it; a hint's re-pick or a held
   move does not (V035). Every completion, timer and deferred step carries the epoch it was issued under, and the
   owner's one entry point drops a stale one before any step runs. This replaces the path serials, the media cancel
   generation, the flight generation and its claims, the timers' arms, the connect sequence's and the key wait's
   numbers, `stopping_` at 13 step entries and the attach ticket. Fences go from 36 to 19 (DESIGN § The epoch rule).
4. **Each merge is a step that takes lines out on its own** (PHASES § S5e). It keeps the 38 traces, the byte pins and
   the screen pin equal, or changes a trace in a named commit after the pin that holds the observable. A step that
   does not take lines out does not land.

**Rationale:** When one fact has one machine, nothing keeps machines in step: no progress reports into a second state,
no arming ports back, no second coalescing and no fence in each step. A pure step function can be tested as a table,
and the owner's one check replaces the fences. Broadcast's workflows already have this shape (one phase, and one
`show` or `watch` checked in `Handle`), at 450 and 513 lines with attach, recovery and announce. The estimate is
modest: about 600 lines out of 37,253, with machines 18 → 8 and fences 36 → 19. Hongwei's rule is that complexity
must go down and be measured honestly, and every step is measured.

**Alternatives:**
- **Finish LS008 as planned** (the shelved S5d, then its pair side). It was measured at +666 lines, and the
  overlapping machines all stay, so this moves the problem.
- **Keep the machines and sync them through one event stream or observers.** The syncing is the problem: this
  changes how it is done and keeps it.
- **A statechart or workflow library.** LS008 rejected it. Three machines with tables in `lib/live` do not pay for an
  engine, and THREADING § Owner runners rules out coroutines.
- **One machine for the whole call** (social, path and people). This merges three facts with different lifetimes: a
  failed call stays open (V056 3), and a participant outlives a path change.
- **Keep the Status as the one machine and drive the paths from calls.** This puts the way the bytes flow in calls,
  so broadcast would need its own copy (against LS001).
- **Two path machines plus a hand-off flag in the session.** This was the nearest alternative, and it is open
  question 1. It keeps the Status as a projection over two states and a flag.
- **Do nothing.** The traces hold today's behaviour. The cost is paid at every change of a path: dogfood's
  coalescing fixes were written twice, and S6 would add broadcast as a third driver.

**Open questions** (defaults in [DESIGN § One machine per fact](DESIGN.md#ls009s-open-questions-hongwei-with-the-default-taken-if-none)):
one top-level path machine (default) or two; the attach ticket removed (default) or kept as a check; LS008 5's parts
not built (default); the traces gain `status` lines and lose `report progress` in a named commit (default); the
pair's acts only if they take lines out (default); the epoch in live's envelope (default), not in pp-cpp-common.

Steps: [PHASES § S5e](PHASES.md#s5e--one-machine-per-fact-ls009).

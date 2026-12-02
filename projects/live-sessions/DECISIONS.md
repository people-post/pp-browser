# Live sessions — decisions

Prefix **LS**. All proposed 2026-11-30 and accepted as written by Hongwei on 2026-12-01, with DESIGN's five open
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

**Decision:** `live` gets a `feature/live` layer with `LiveSession` (one per session), its legs (`LivePairLeg`,
`LiveRelaySeat`, `LiveFrameChannel`), `LivePathManager` and `LiveDevice`. Products compose it: they own their sessions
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

**Alternatives:** Keep the hop state in calls and move only `CallHopMediaChannel` (V057 6 as written) — fixes nothing
for broadcast; a mutex per shared struct (today's `CallHopMediaChannel::mu_` pattern) — locks a reference to replaced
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
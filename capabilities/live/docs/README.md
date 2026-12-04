# live — capability docs

The live plane's media session that calls and broadcast share ([CR029](../../../projects/capability-repos/DECISIONS.md#cr029--two-axes-audience-layers-and-planes-below-thin-products)
move 4): above media's devices, codecs and engine, below both products, and without the conversation — a call's
conversation is calls' own business, a show's audience broadcast's. "One live-session type with roles" is one shared
vocabulary and seat — the session id, the publisher and subscriber roles, the keys, the stream ids, the frame contexts
— with each product's workflow on top, not a class hierarchy
([media-client-layers L001](../../../projects/media-client-layers/DECISIONS.md#l001--broadcast-is-a-sibling-feature-of-calls-not-part-of-the-call-path),
[L002](../../../projects/media-client-layers/DECISIONS.md#l002--shared-layers-must-be-feature-neutral): mechanism
only). A group call is everyone publishing, a broadcast one publisher and many viewers. Since 2026-12-01
([live-sessions LS001](../../../projects/live-sessions/DECISIONS.md#ls001--one-live-session-engine-in-live-by-composition-policy-stays-per-product))
the shared part grows into one stateful engine that calls and broadcast compose — still no base class, policy per
product.

Step 4a brought the media session's shared parts from calls. Its common layer (`common/live`, `pp_live_common`): the
leg's health and its terms (`LiveHealth`, from media's engine health), the direct leg's protocol id
(`LiveProtocol`), the `media_relay` stream a publisher sends on (`PublisherStreamIdForIdentity`: FNV-1a of an
identity every subscriber knows — calls give the Account id, broadcast the publisher's mesh PeerId) and the owner
thread the media sessions run on (`MediaSessionsOwner`, which the app registers). Its lib (`lib/live`, `pp_lib_live`):
a media key wrapped for one peer under a pairwise session key (`MediaKeyWrap`, V015; broadcast's join ticket wraps its
show key so, a call's key rides its control-lane copy, M024).

Step 4b brought the media legs from calls. On the mesh's links (`domain/transport`, `pp_domain_transport`): the Amp
transport (`LiveAmpTransport`), the link coordinator (`LiveLinkCoordinator`: a session's pair bundles,
their failover, the io lane they run on), sealing a pair's frames under the context the product passes in (calls'
`CallMediaPairContext` since live-sessions S5c; live's `LiveFrameCrypto` spelled it before); in its lib, what they run:
the direct leg's vocabulary (`LivePairSessionTypes`), its pure decisions (`LivePairSessionLogic`: the phase table,
glare; `LiveBundleLogic`: hello, close, failover) and its control channel's messages (`LiveControlCodec`).
Calls' session drives them; pp-call-probe links them too.

Step 4c brought the pure session logic from calls, to `lib/live`: the media seat, the exclusive lock on the devices'
media with its epoch and attach ticket (`LiveMediaClaim`, V036); this device's mobility class and the pair's path policy
(`LiveMobility`, `LivePathPolicy`, `LivePathMobility`, k6); adaptation to the leg's health (`LiveAdaptation`, which
gives media's engine `MediaTargets`, and the N-way topology); the direct and hop planners' phase tables and decisions
(`LivePairPlanner`, `LivePairPathLogic`, `LiveRelayPlanner`, the N→planner choice
`LivePlannerSelectLogic`, the TX-only escalation `LiveTxOnlyEscalation`, the seeds' park outcome
`SeedParkOutcome`, V039); the leg's errors and their words (`CallMediaError`, `CallMediaErrorText`, calls' again since
live-sessions S5: words are the product's); and a hop attach's epoch key ring (`LiveKeyRing`, V068, from calls'
`feature/calls`). None of it knew calls' vocabulary; calls' paths (`CallDirectPath`, `CallHopPath`) and device run it,
the app's call presenter and call page its words.

Move 4 kept the call names and the folders' old names (they matched the wire's and kept every include path);
[live-sessions LS003](../../../projects/live-sessions/DECISIONS.md#ls003--neutral-names-in-live-wire-names-unchanged)
(2026-12-01, its vocabulary 2026-12-03) amended that, and its S5b renamed them in one PR: live's types, functions,
files and folders take neutral names (`Live*`; Pair and Relay for the two paths, Seat for the relay's only;
`common/live/`, `domain/transport/`), and the wire does not change. Its tests pin the values it puts on the wire
byte for byte (the stream ids, the key wrap's AAD, the call frames' seal contexts `call-media|` and
`call-media-sfu|`).

Step 4d named the roles and the seat they ask a media relay for, one way (`lib/live/LiveRole`, `LiveSession.h` until live-sessions S3 gave that name to the session). The roles
(`LiveRole`): a **publisher** sends the session's media and receives none of it (a broadcaster), a **subscriber**
receives and sends none (a broadcast's viewer), a **publisher and subscriber** does both (everyone in a group call).
The seat a role asks for (`LiveRelaySeatRequest`, from `MakeLiveRelaySeatRequest`): the relay's session id (a call's
id, a show's join handle), the auth the relay admits it by (the session id), the seats the quote is for, and the up
and down rates. The rates are the product's policy and pass through unchanged; live only zeroes the direction the role
does not use (a publisher's down, a subscriber's up). A group call asks up the call's quote want
(`LiveAdaptation::QuoteWantUpBps`: audio, and low video when the call allows it) and down that times the others;
a broadcaster audio and its top video level, a viewer audio and its level. `domain/transport`'s
`ToMediaRelayAttachRequest` makes the mesh's attach request of it at one hop (lib/ may not include the mesh); the
quote's video offer keeps the mesh's default, which a broadcaster replaces with its levels and a viewer clears. Calls'
hop path and broadcast's two workflows build their attach that way; a 1:1 call attaches to no relay, and the hop
planning's quote probes ask only a quote.

Move 4 is done: no step changed the wire or stored data. Calls' hop and direct data paths (`CallHopPath`,
`CallDirectPath`) stay calls' until their split, a follow-up with its own design (PHASES § P5):
[live-sessions](../../../projects/live-sessions/README.md) builds one live-session engine here, which calls and
broadcast compose (accepted 2026-12-01, LS001–LS006; in progress).

Live-sessions S2 added its test library, `pp_live_testing` (test builds only): the deterministic fake-network
simulator live's, calls' and broadcast's tests run the paths on — a manual clock and one queue for the owner, the
mesh's io lane and the data plane (`LiveSim`), links with delay, loss, reorder, down and roaming, and NAT kinds
(`SimNet`), a media relay and its client (`SimRelay`), the pair transport with the mesh's dial and circuit reach
(`SimPair`) and the engine port's 40 ms sender (`SimEngine`), and the golden-trace check (`SimGolden`,
`PP_UPDATE_LIVE_TRACES=1` rewrites a trace). Calls' `call_live_sim_test` runs today's paths on it; their golden traces
are calls' `call_live_traces_*_test` and broadcast's `broadcast_live_traces_test`.

Live-sessions S3 opened its feature level, `feature/live`: the live-session engine calls and broadcast compose
([LS001](../../../projects/live-sessions/DECISIONS.md#ls001--one-live-session-engine-in-live-by-composition-policy-stays-per-product)).
Every part of it is passive ([LS006](../../../projects/live-sessions/DECISIONS.md#ls006--lives-parts-are-passive-the-products-runners-run-them)):
it never posts, schedules or waits; the products' runners (`CallStack`, `BroadcastHub`) host the sessions they create,
and the owner-runner lint holds it to that (a `feature/live` tree with no runner). It names no product and none of
the app's features (the feature-include gate). The simulator moved there with it (`feature/live/testing/`, its own
tests in `feature/live/tests/`), as the design planned once the layer joined the gates.

Its first part (S3, `pp_feature_live`) is a session's handle on the media engine, `LiveEngineHandle` (from calls'
1:1 and group paths, neutral): whether the engine runs this session and for which path (`LivePathKind`: the pair path
or the relay path, in `lib/live`), and the data plane, which
reaches the engine only while it runs the session (V057). It reaches the engine through media's session port
(`IMediaSessionEngine`, with the packet type `MediaPacket`, in media's headless common layer), never the GUI-only
`MediaEngine`; media's lib adapts the engine to it (`MediaEngineAdapter`), and whoever builds the engine builds the
adapter beside it (calls' `CallStack` today).

Then the session itself, `LiveSession` (DESIGN § Components; LS002): one per session, its state written on the owner
(`kMediaSessionsOwner`) only. It is the one object that starts, re-points and stops the engine for the session and
records the leg it started it for (the handle's `NoteStarted` is the session's alone); it lends the legs the handle. It
holds the session's one epoch key ring (`LiveKeyRing`, V003 / V068), created with it and outliving every leg and seat
(DESIGN § Threads rule 3): a reattach or a move to another relay changes the seat, never the ring; the product mints
and sends the keys (settled question 1). And the participants' liveness clocks (`ParticipantLivenessWatch`, V067), on
the product's windows (`LiveLivenessWindows`; calls' `CallLivenessWindows`). The clocks and a frame's freshness check
(`PublisherFrameFreshness`) are `lib/live/ParticipantLiveness` now. Calls' `CallMedia` holds one session per admission of
a call; its group path (`CallHopPath`) takes the session's ring and clocks. The headless `live_session_test` runs it on
a fake engine port.

A relay seat's data plane is `LiveFrameChannel` (from calls' group path):
it seals the engine's packets with the session's ring under the product's frame context (calls pass
`CallMediaSfuContext(call id)`, so the bytes are as they were) and opens the seat's frames for the engine. Its data
threads read only what the owner publishes whole, a `LivePathView` (the ring once a seat is live, the wanted streams,
the local stream, the frame context, the send port), once per frame (DESIGN § Threads rule 2); they reach the
transport through a `LiveSendPort`, which the owner closes before the transport goes — a frame on its way is waited
out, and a closed port takes nothing (rule 4); no key, no frame (rule 5). What they learn — each publisher's last
fresh frame, the frames no key opened — is counted in the channel for the owner. Its tests (`live_frame_channel_test`,
headless) carry the hop's sealed-frame pin and a race of both data threads against the owner's changes.

A session's seat on a media relay is `LiveRelaySeat`: the mechanism of taking and keeping it — the seat request in a
role (`Request`: `MakeLiveRelaySeatRequest` made the mesh's at one hop), the attach through the mesh's
`AttachToMediaRelayAsync`, the relay client's frame reader, the subscriptions to the others' streams, and the watch for
the client's transport loss (a stale watch's loss is dropped). Passive: the relay's answers come back as its events
(`LiveRelaySeatEvent`) through its owner's outbox and the owner hands each back to it; an attach's completion is a
callback run only then, on the owner. Which relay, when to attach, move or reattach, the reattach loop and its backoff
(S4's path manager) and the quote's payment gate (S4, `ILivePolicy::QuoteGate`) are not its; the announce to the others
is the path manager's since S5, through the product's signals. Its tests (`live_relay_seat_test`) run it on the
simulator's relay.

A session's pair link came from calls in S3: one Amp bundle to one participant. Its connect sequence — per attempt a
link from `PeerReachCoordinator`, then the bundle opened on it, a watchdog per attempt, retries on a fresh link, the
give-up — with the Diag channel's connect lines (`LiveConnectDiag`, moved with it), and its receive side on the
transport's I/O (`Receive`, reading only the atomics of its `ReceiveGate`: open, the bound stream, the next bind ask,
whether the relay seat carries the media); since S5b it is part of the pair path, `LivePairPath` (below). The pieces of
a pair are: the bundle, its failover and its io-lane lock, `domain/transport` (`LiveAmpTransport`,
`LiveLinkCoordinator`); the glare and the session phases, `lib/live` (`LivePairSessionLogic`); the connect sequence,
the Diag lines and the receive side, `feature/live` (`LivePairPath`, `LiveConnectDiag`); an inbound hello's
answer-once holder, `feature/live` (`LiveInboundReply`); the doorway that parks inbound hellos until their key
(`LiveDoorway`, LiveDevice's). Its tests: `live_pair_path_test` (the sequence, the Diag lines, the receive side with an
I/O-against-owner race) and `live_connect_diag_test`.

This device's side of every session is `LiveDevice` (LS006): one per device and never a "current session" — the media
seat (`LiveMediaClaim`: one session has the media, V036), the pair doorway (`LiveDoorway`, moved here: an inbound
pair hello parked until its key, handed to the session it names), and the mesh's one relay client (L013) as a published
view (`LiveRelayView`: the attach ports and a `LiveSendPort` onto the client, the old port closed before a rewire's new
one opens). The app's session (`ProductStack`) builds it and lends it to calls' stack (`CallStackDeps::live_device`;
broadcast's in S6); a stack built without one (tests, probes) builds its own; the stack resets it as new when it lets
go. Passive: the runner that holds it drives it. Its tests: `live_device_test`, `live_doorway_test`. The media
engine and its adapter stay with calls' stack until broadcast shares it (S6: today broadcast runs two engines of its
own).

Live-sessions S4 gives a session's choices a port, `ILivePolicy` (`feature/live/ILivePolicy.h`, DESIGN § Ports): what a
session may do, asked of the product that holds it, in neutral words — the pair leg's path policy (`PathPolicy`: punch,
race the circuit, upgrade, the relay's role), whether its media may move between topologies (`MayMigrate`: pair to
hop, hop to pair, to another relay), the relays it could take a seat on, best first (`RelayCandidates`), the payment
gate on a relay's quote (`QuoteGate`: a function the relay client's I/O runs, holding nothing of the owner's), how it
recovers a loss (`Recovery`: quick attempts, the backoff each failure earns, then a steady pace; `LiveRecovery`) and its
participants' liveness windows (`Liveness`). Live owns the mechanism and asks at each choice; the product answers from
its own decisions, and its object outlives every session it is lent to. A `LiveSession` takes its product's policy
when it is made (its participants' windows are the policy's `Liveness`) and lends it to what drives its legs (`Policy()`);
calls answer with `CallLivePolicy` (today's decisions, each pinned), which calls' paths ask until the path manager moves
here (S4b, S4c). The simulator's library has a product's policy as a test writes it (`FakeLivePolicy`: each answer a
field, each ask recorded). Its tests: `live_policy_test`.

Live-sessions S4 brought the path managers, the mechanism of a session's recovery, which S5b folded into the two
paths. The relay path's (S4b): the migrate flight (one move at a time; a generation fences every continuation of an
older one, read on any thread by an attach's still-wanted check) with the relay being attached and attached, a move
asked while a flight runs (it waits for the flight), the attach wait (the policy's `AttachWait`, its deadline on the
owner's clock and its timer), and the seat's recovery loop (the policy's `Recovery`: quick attempts, the backoff each
failure earns, the steady pace; started over on success and on a network move). Leaving a relay for another, and
moving onto one from a pair, are asked of the policy (`MayMigrate`). The pair path's (S4c): the upgrade's punches for a
direct link (whether: the policy's `PathPolicy`, never for a Mobile pair, K013; how often: `Recovery(PairDirect)`), the
asks for a relayed standby (`PathPolicy`, `Recovery(PairStandby)`), the re-anchor of a pair that lost its last path
(`Recovery(PairPath)`: at once, once the links settle after a network move, again after a miss) and their timers, and
the TX-only escalation's once per session. Which relay, who picks it, when to attach, the attach's checks, what to tell
the others, when a wait gives up, the attempts themselves (the reach, the migration, the standby's add) and the pair's
facts stay the product's — today calls' paths, which drive them; the link's own failover, quiet rebind and io-lane lock
stay the link coordinator's. The seat request (and so its rates) stays the product's, built per attach. Their tests:
`live_relay_path_recovery_test`, `live_pair_path_recovery_test`.

Live-sessions S5 gives a session's control a port, `ILiveSignals` (`feature/live/ILiveSignals.h`, DESIGN § Ports):
live speaks neutral signals (`lib/live/LiveSignal.h`: a seat notice, a seat's trouble, a refused seat, a punch, a
pair given up, a keyframe wanted, caps — no words in any of them) and the product carries them on its own wire, fire
and forget, to the participants it names or, naming none, to everyone else it counts in the session; inbound, it
decodes its wire, keeps what is its own and hands the session the rest. Calls carry them as today's `call_*`
messages byte for byte (`CallLiveSignals`). The relay path announces a session's seat through it (`Announce`: now
and once more 2 s later while the seat is still the one announced). S5 moved the rest of the group path's mechanism to
live: the streams the seat carries (each publisher announced — the session's part of an inbound seat notice,
`OnSignal` — and each participant the product counts in, subscribed while seated; a publisher's first subscribe asks
it for a keyframe; a participant out of the session loses its stream), the participants' liveness tick (V067: every
`step_ms` of the product's windows, from the first live attach until the media stops), and taking and keeping the
seat: the attach (the session's relay, or this device's own), the commit's flight generation fence and the engine's
start for the seat, the reattach attempt after a lost transport, the key install into the session's ring (V068's hold)
and adaptation's mechanism — asking the product, through `ILiveRelayPathHost`, for its key, seat request and rates,
admission, the engine's hold and words. The liveness tick's findings go up as `LiveEvent`s
(`feature/live/LiveEvents.h`: who left and why, who is quiet, cut off, taken as gone, `GaveUp` with a `LiveErrorCode`)
through the session's outbox (`LiveSession::Outbox`, S5b), never as a return value; the product reads its roster
through the path's ports and says each event in its own words. A pair waits for the session's key before it starts
(V015: a look every round, at most N looks; the product reads its store), and its offerer raises `KeyNeeded` before
each attempt opens its bundle (the other end may lack the key); the product answers by sending its key again. Live's
lib holds no words: the call screen's error kinds and the text they map to went to calls (`CallMediaError`,
`CallMediaErrorText`), and the quality labels' keys to the app (`CallQualityText`, S5b). Its tests:
`live_signals_test`, `live_relay_path_test`, `live_pair_path_key_wait_test`.

S5b (LS003 3) folded each path's parts into one class a session holds per path: **`LivePairPath`** — the pair link's
connect sequence and receive side, its recovery and its key wait — and **`LiveRelayPath`** — its seat's streams,
taking and keeping the seat, its recovery and announce, the participants' liveness tick; `LiveRelaySeat` stays the
relay path's seat. Each is passive: its timers come back through its owner's outbox (`LivePairPathEvent`,
`LiveRelayPathEvent`; a pair's connect sequence keeps its own `ConnectEvent`s). The same PR moved the hop's seal
context (`CallMediaSfuContext`) and the pair path policy's table (`DecideCallPathPolicy`, K013) to calls, and the
`capabilities` CI job builds and tests live alone, headless (LS005).

S5c ([LS007](../../../projects/live-sessions/DECISIONS.md#ls007--session-and-participants-the-only-things-a-product-and-its-ui-see))
made the session what a product and its UI see. **`LiveParticipant`** (`feature/live/LiveParticipant.h`): one per
remote participant the product admits (`LiveSession::Admit` / `Remove`; calls' workflow on each roster change) — its
id and role, its stream id computed once from the id (`LiveSession::StreamIdOf` answers the product, which never hashes
an identity), the sender state the product's wire reports (`LiveSenderState`, V060: live carries it, never derives
it), and its V067 clock (`LiveParticipantClock`); the session's table, `LiveParticipants`, keeps a participant removed
while its clock runs until the liveness step reports it left. The liveness watch keeps the session's own checks (live
since, cut off, the rejoin asks, who is quiet) and steps each participant's clock. The relay path reads the session's
participants, not the product's roster. The session holds its paths: the relay path with its seat and frame channel
(`OpenRelayPath`, on what the product lends — its seal context, the relay's send and attach ports, its signals and
clock) and the pair path (`OpenPairPath`, on the device's transport and the pair's reach); the product commands them
through it (`TakeSeat`, `ConnectPair`) and closes each before it lets go of what it lent. The engine's start for a path
holds the device's media claim (`StartEngineFor`, `HoldMediaClaim`), and the Pair → Relay hand-off asks the session
whether the pair may go (`MayHandOffPair`). The session's outbox is the product's (calls: `CallMedia`'s). Its view,
`LiveSessionView` (`feature/live/LiveSessionView.h`: each participant's `LiveParticipantView` — id, role, stream id,
sender state, quiet — and this device's own stream), is built whole on the owner; calls' snapshot (`CallUiState`)
carries the shown call's, and the call screen reads people from it. `LivePathMobility` keeps a class per participant.
Live's fields and parameters say session id (`session_id`), never call id; the wire keeps `call_id`. Its tests:
`live_session_test` (the participants, the claim, the paths), the rest as above.

**Paths** (under this folder; includes read as before, e.g. `"common/live/…"`, `"lib/live/…"`,
`"domain/transport/…"`, `"feature/live/…"`): [`src/common/live/`](../src/common/live/),
[`src/lib/live/`](../src/lib/live/), [`src/domain/transport/`](../src/domain/transport/),
[`src/feature/live/`](../src/feature/live/). Its targets are in [`CMakeLists.txt`](../CMakeLists.txt) and its folders'
(all built headless too); its tests carry the CTest label `capability:live`.

**Below it:** media, people, net and the base; its code uses the base and media only (and the mesh and Amp), its media
legs' tests people's and net's libs too, for the mesh's test harness
([capability-repos DESIGN § Target](../../../projects/capability-repos/DESIGN.md#target),
[SRC_LAYOUT § Capabilities (across layers)](../../../docs/architecture/SRC_LAYOUT.md#capabilities-across-layers)).
Above it: calls and broadcast.

## Docs about it

- Architecture: [CALLS](../../../docs/architecture/CALLS.md) (the legs, the hop's relay stream and seat), [MESH](../../../docs/architecture/MESH.md) (call media: a client of the mesh), [THREADING](../../../docs/architecture/THREADING.md) (the io lane, the leg's timers)
- Contracts: [AMP-CHANNEL § Call-media bundle](../../../docs/contracts/AMP-CHANNEL.md#call-media-bundle) (the leg's channels: path migration, failover, `bye`)
- Contracts: [MEDIA_CHANNELS](../../../docs/contracts/MEDIA_CHANNELS.md), [WIRE_SCHEMAS](../../../docs/contracts/WIRE_SCHEMAS.md) (§ Media frames), [MESSAGE_ENCRYPTION](../../../docs/contracts/MESSAGE_ENCRYPTION.md) (`MediaKeyWrap`)
- Projects: [live-sessions](../../../projects/live-sessions/) (the engine, accepted 2026-12-01), [media-client-layers](../../../projects/media-client-layers/), [p2p-av-calls](../../../projects/p2p-av-calls/), [peer-scoped-broadcast](../../../projects/peer-scoped-broadcast/)
- Decisions: [CR003](../../../projects/capability-repos/DECISIONS.md#cr003--calls-and-broadcast-are-one-repo-realtime), [CR029](../../../projects/capability-repos/DECISIONS.md#cr029--two-axes-audience-layers-and-planes-below-thin-products) (move 4, as agreed)

This folder holds the capability's own docs and leaves with its code when the capability leaves pp-browser ([CR025](../../../projects/capability-repos/DECISIONS.md#cr025--documentation-lives-with-what-it-describes-pp-specs-public-holds-shared-contracts-vectors-and-cross-repo-programs), [CR005](../../../projects/capability-repos/DECISIONS.md#cr005--move-a-capability-only-when-a-second-app-needs-it)). The contracts and projects above stay where they are until then; shared ones go to pp-specs after release 1.

# Media client layers — design

Status: [CURRENT_STATE.md](CURRENT_STATE.md) · Order: [PHASES.md](PHASES.md) · Why: [DECISIONS.md](DECISIONS.md)

## Target shape

The class layering this project drew (2026-09, `CallMediaBridge` / `CallTopologyController` in calls, recovery kept
with each feature, L009) is superseded by live-sessions: one live-session engine in `live` that both products compose
([LS001](../live-sessions/DECISIONS.md#ls001--one-live-session-engine-in-live-by-composition-policy-stays-per-product)),
and a `LiveSession` with a `LiveParticipant` per remote participant as the only things a product and its UI see
([LS007](../live-sessions/DECISIONS.md#ls007--session-and-participants-the-only-things-a-product-and-its-ui-see),
proposed). The target is [live-sessions DESIGN § Target](../live-sessions/DESIGN.md#target); what a call touches
today is [CALLS § Every class a call touches](../../docs/architecture/CALLS.md#every-class-a-call-touches-as-built).
What still holds from here is the split of concerns below and the neutral mesh layers under the engine:
`PeerReachCoordinator` (link reach), the stateless `AttachToMediaRelayAsync` (L009's attach part), the circuit hop
reach (L008) and the media device arbiter.

## Shared vs separate

| Concern | Shared layer | Calls policy | Broadcast policy |
|---------|--------------|--------------|------------------|
| Reach a node | `PeerReachCoordinator` (peer or hop; `Reach` / `Await`) | 1:1 peer; group hop | first relay; ticket from publisher (if fetched 1:1) |
| Session on a relay | `AttachToMediaRelayAsync` | group joiner: publish + subscribe N | viewer: receive-only one publisher; broadcaster: publish-only |
| Admission | — | roster / media key | ticket (ML-DSA), admit-or-redirect ladder ([B007](../peer-scoped-broadcast/DECISIONS.md)) |
| Recovery | — (re-run the attach) | re-pick hop, attach wait | re-admit, follow redirect |
| Media | capture / playback pipelines | duplex | one-way per role |
| Devices | `DeviceArbiter` leases | mic + speaker (+ camera) | broadcaster: mic (+ camera); viewer: speaker |
| Frame AEAD label | — | `call-media-sfu\|call_id\|…` | own label, e.g. `broadcast\|program_id\|…` |
| Lifecycle / UI entry | — | invite / ring / accept, `CallLifecycle` | announce → watch / stop; Notifications / banner (no ringing) |

**Neutrality test** for a shared layer: it lives outside both features and its API uses none of *call*, *roster*, *program*, *ticket*. Credentials and session ids are opaque.

## Data plane

Same `media_relay` frames through blind relays for both features ([B002](../peer-scoped-broadcast/DECISIONS.md#b002--broadcast-allows-multi-sfu-media-tree-calls-do-not), [B003](../peer-scoped-broadcast/DECISIONS.md)). `MediaRelayTypes` fields named `call_id` become a neutral session id.

**Relays are viewers of their parent** ([L005](DECISIONS.md#l005--a-tree-relay-pulls-upstream-with-the-viewer-client)): a child relay's upstream leg uses the same viewer client (credential → admit-or-redirect → subscribe) as an end viewer; the relay role is "viewer of parent + server for children". One client flow builds the tree.

Later, relay-side only (not blocked by this design): per-program last-keyframe cache for fast join (matters once viewers get video); end-to-end program key so relays forward frames they cannot open (ticket `wrapped_key_b64`).

## Threading

Superseded: the coordinators and workflows no longer run on the UI thread. Calls' and broadcast's trees and live's
engine run on the media-sessions owner, with data threads reading published views
([live-sessions DESIGN § Threads](../live-sessions/DESIGN.md#threads), [THREADING § Owner runners](../../docs/architecture/THREADING.md#owner-runners)).

## Known gaps found while planning (2026-09-26)

- Viewer attaches with `publisher_stream_id = PublisherStreamIdForLocal()` — i.e. as a publisher.
- Viewer shares group SoftMigrate flight / attach-wait state (`flight_.migrate_generation`, `in_flight`).
- `RequestTicket` / `RequestViewerAttach` client RPCs have no product caller (tests only).
- `CallMediaEngine::StartSfu` always starts capture + send + playback ("one engine serves one call"); `StopMeshMedia` stops a mismatched call's engine.

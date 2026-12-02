# Peer-scoped broadcast — decisions

**Status:** Active (project ADRs). Promote wire outcomes to `docs/contracts/` when shipped.  
**Design:** [DESIGN.md](DESIGN.md) · **Media scale:** [MEDIA_TREE.md](MEDIA_TREE.md) · **Program:** [PROGRAM.md](PROGRAM.md)  
**ADRs:** B001–B010

---

## B001 — Broadcast is not a large group call

**Date:** 2026-09-05  
**Decision:** Live audience scale is a **separate session shape** from group calls. Do **not** raise call soft-max ([V007](../p2p-av-calls/DECISIONS.md#v007--participant-cap-16-soft-engineering-floor-8)) or SoftMigrate into a mass-audience fan-out. Broadcast uses tip → join ticket → realtime attach; pickup is Notifications/banner, not ringing.  
**Rationale:** Call roster, rotate-on-leave, and one-hop SFU assumptions break at large N; stretching them couples UX and load incorrectly.  
**Alternatives:** SoftMigrate to “big SFU” only (rejected — seed egress still ~N); full-mesh (rejected).

---

## B002 — Broadcast allows multi-SFU media tree; calls do not

**Date:** 2026-09-05  
**Decision:** **Broadcast** may copy sealed realtime frames through a **degree-capped tree** of blind `media_relay` nodes ([MEDIA_TREE.md](MEDIA_TREE.md)). **Group calls** keep the existing non-goal: one subcontracted media hop; circuit multi-hop is reachability only ([MULTI_HOP_CIRCUIT.md](https://github.com/people-post/pp-cpp-mesh/blob/main/docs/projects/media-hop-reachability/MULTI_HOP_CIRCUIT.md)). Hard-lab `N-HARD-MULTI-HOP-MEDIA` stays call-off unless product revisits calls.  
**Rationale:** Seed/first-tier pressure under massive subscribers is a media-capacity problem; circuit brokers do not multiply bytes.  
**Alternatives:** More org seeds only (ops help, no log scaling); CDN off-mesh for all live (deferred / optional overflow later).

---

## B003 — Keep encrypt-once AEAD for broadcast

**Date:** 2026-09-05  
**Updated:** 2026-09-05 — all hops **must** carry opaque blobs; cleartext escape removed.  
**Decision:** Keep app-layer **encrypt-once AEAD** under a **session broadcast key**; hops remain blind and copy ciphertext (same seal family as [V004](../p2p-av-calls/DECISIONS.md#v004--shared-call-media-key-not-group-n-ciphertext)). Encryption is **mandatory**. Every `media_relay` hop (root, intermediate, leaf) **must** forward opaque sealed frames without inspecting or requiring plaintext. Do **not** introduce a cleartext media path.  
**Rationale:** AEAD cost is negligible vs egress; blindness enables PreferLocal / contact / `help_media` relays; cleartext does not reduce seed N× bitrate. Opaque-blob transport is a hop capability requirement, not an optional fallback.  
**Alternatives:** Cleartext media (rejected); per-viewer encrypt (rejected — kills tree copy).

---

## B004 — Stable session key + join ticket (not rotate-on-viewer-leave)

**Date:** 2026-09-05  
**Decision:** Broadcast uses a **stable session key** (or long epoch) for the show. Key distribution via **publisher-signed join ticket** (wrap or key id + grant). **Do not** rotate on every viewer leave. Rotate on end, revoke, or kick/ban epoch; tip may carry epoch bump (heartbeat floor bypass once).  
**Rationale:** Call leave-rotate ([V003](../p2p-av-calls/DECISIONS.md#v003--rotate-media-key-on-every-leave-overlapping-epochs)) does not scale to large audiences; ticket join matches tip discovery and late join.  
**Alternatives:** Pairwise wrap to every viewer (rejected at scale); MLS sender keys (deferred).

---

## B005 — Viewers settle at capacity leaves; relays are `help_media` Nodes

**Date:** 2026-09-05  
**Updated:** 2026-09-05 — discovery is recursive ladder ([B007](#b007--recursive-whitelist-ladder-discovery-admit-or-redirect)); not a central leaf directory.  
**Decision:** Audience **settles** on a hop with free viewer capacity (typically a leaf), not preferentially on the seed/root. Tree relays are durable Nodes with explicit **`help_media`** for that publisher/program, scoped per [RELAY_SCOPE.md](../p2p-mesh/RELAY_SCOPE.md). PreferLocal publisher Node may be root. How viewers **find** that hop is [B007](#b007--recursive-whitelist-ladder-discovery-admit-or-redirect).  
**Rationale:** Moves egress off seed/first tier; reuses helper whitelist mental model from [DESIGN.md](DESIGN.md#shared-helper-whitelist-product).  
**Alternatives:** All viewers on org seed (rejected for scale); open unauthenticated relay market in v1 (rejected).

---

## B006 — Spine F sequencing after C (tree after single-hop live)

**Date:** 2026-09-05  
**Decision:** Program order stays A→B→C→D→E for announce helpers and CAS; **Spine F (media tree)** starts after Spine C single-hop live is dogfoodable. B0 (ticket + stable key on one hop) may complete inside C; **B1 (2-tier media + ladder discovery)** is the first Spine F exit. Do not block D (`help_announce`) on F, but **`help_media` tree roles** feed F.  
**Rationale:** Prove tip→watch on one hop before investing in relay-of-relay, redirect, and slot-win demotion.  
**Alternatives:** Tree before tip+live (rejected — no product vertical); tree only as ops multi-seed (insufficient alone).

---

## B007 — Recursive whitelist ladder discovery (admit-or-redirect)

**Date:** 2026-09-05  
**Decision:** Multi-level audience placement uses a **recursive ladder**, not a coordinator leaf map and not SoftMigrate.

1. **Tip / heartbeat** lists only the publisher’s **immediate** `help_media` whitelist ∩ **online** PeerIds (L1 hints), plus `join_handle` / program ids. Tips do **not** carry the full tree.
2. **Publisher mints** the join ticket (stable media key grant, viewer-bound). Ticket is valid at any hop for that program/media epoch; publisher is **not** responsible for placing every viewer on a leaf.
3. **Every hop** (publisher-facing L1 and deeper relays) runs the **same** policy toward a viewer presenting a valid ticket:
   - free **viewer slot** → admit and attach as subscriber;
   - else → **redirect** to one or more of *that hop’s* whitelist ∩ online children (capacity-weighted + jitter + [RELAY_SCOPE](../p2p-mesh/RELAY_SCOPE.md) affinity);
   - redirect carries a budget / path stamp to prevent loops.
4. **Root overflow is discouraged** — fullness at L1 should deepen the tree, not pin N viewers on the publisher hop.
5. **Slot win + ladder demotion (relay join):** when a new whitelist relay attaches as a **relay-child** and the parent is at degree/slot pressure, the parent **may prefer the relay** over existing **viewer** (or lower-priority) occupants. Demoted parties receive a **redirect one rung down** (ideally onto the new relay) with a short grace window — not a hard kick off the program. Rate-limit slot wins so flapping relays cannot churn the audience.
6. **Whitelist model (v1):** each hop maintains its own `help_media` allowlist for children it will parent; optional publisher-signed “may relay program P until T” grant may be required in addition (hybrid). Open stranger relay market stays out of v1 ([B005](#b005--viewers-settle-at-capacity-leaves-relays-are-help_media-nodes)).

**Rationale:** Matches contact/`help_media` mental model; keeps announce tips small; scales placement without a central leaf directory; demotion turns new relay capacity into immediate seed/first-tier relief.  
**Alternatives:** Coordinator assigns primary+alternate leaves on every ticket (rejected as default — control-plane hotspot, weak PreferLocal); pure viewer-chosen open leaf ads (rejected in v1 — herd/stale/abuse); SoftMigrate mass roster (rejected — [B001](#b001--broadcast-is-not-a-large-group-call)).  
**Spec detail:** [MEDIA_TREE.md § Recursive ladder discovery](MEDIA_TREE.md#recursive-ladder-discovery-b007).

---

## B008 — Broadcast client code leaves the call stack

**Date:** 2026-09-26
**Status:** Amended 2026-12-01 by [live-sessions LS001](../live-sessions/DECISIONS.md#ls001--one-live-session-engine-in-live-by-composition-policy-stays-per-product): broadcast shares live's engine, not only neutral layers.
**Decision:** The broadcaster and viewer become a sibling feature (`feature/broadcast`) sharing only feature-neutral layers with calls (reach, `media_relay` attach, capture / playback pipelines, device leases). The viewer path stops riding the group-joiner topology path; `BroadcastSessionCoordinator` and the call-side broadcast hooks are removed once the viewer workflow lands.
**Rationale / plan:** [media-client-layers L001–L007](../media-client-layers/DECISIONS.md); phases l1–l6 in [media-client-layers PHASES](../media-client-layers/PHASES.md).

## B009 — Video levels: opaque ordered integers, negotiated per relay at attach

**Date:** 2026-09-30
**Decision:**
- **Levels.** Video carries a quality level: an opaque ordered integer (1–15; higher = more bits). Only the order is shared; what a level means (size, fps, bitrate) is the client's. In practice at most two are used. Audio has no level. The track kind and level ride in the media `channel_id` ([MEDIA_CHANNELS.md](../../docs/contracts/MEDIA_CHANNELS.md)).
- **One target, negotiated levels.** A publisher publishes to one relay the user chose. At attach it **offers** the levels it can produce (a phone: one; a desktop: more) and how many it can send at once; the relay **answers** with the levels it will carry, from its operator policy (levels it serves, how many it carries, strict or not). The publisher encodes exactly the answer.
- **Fallback over refusal.** When none of the offered levels is one the relay serves, the relay carries the offered level closest to what it serves (a high-level relay still carries a phone's low level) — unless its operator marked it strict, which refuses.
- **The relay enforces its answer.** A relay drops, at ingest, video frames of levels it did not agree to carry for that participant: an operator sizes relays by the levels they carry.
- **The tip names what is published.** The Live tip lists the levels actually published (the answer), not the relay's capability: a viewer only ever sees levels that exist. The viewer prefers a level and takes the nearest published one (below first).
- **No compatibility shims.** Not yet released: the quote carries the offer / answer, and today's single video channel becomes video level 1.

**Rationale:** Relays that carry only some levels stay simple (no per-viewer layer switching) and let operators provision high-level relays separately; the one-target publisher and the automatic answer keep the user's choice to "which relay", never "which levels". Phases: [PHASES § V — Video levels](PHASES.md#v--video-levels-b009).

---

## B010 — Relay-loss recovery: only End ends a show; a viewer stops after 30 s without media

**Date:** 2026-12-02
**Status:** Accepted (Hongwei, 2026-12-02).
**Context:** Both workflows (`BroadcasterWorkflow`, `BroadcastViewerWorkflow` in `capabilities/broadcast/src/feature/broadcast/`)
allowed 3 consecutive losses and backed off 500 ms × n, but set the count back to 0 the moment the show was Live (the
watch Listening) again, so a show whose relay dropped it right after each re-attach was retried every 500 ms forever;
and a recovery pass that no hop accepted (the broadcaster's `AttachNext` past its last hop, the viewer's ladder giving
up) failed the show at once: a few seconds of outage ended it. The live-sessions S2 traces and pins (#906, #908)
showed both.
**Decision:** The same recovery for the broadcaster (a pass: re-attach over its hops, same hop first) and the viewer (a
pass: a re-admission through the ladder):
1. **The broadcaster never ends a show on its own because of relay loss.** It stays Recovering and retries its pass
   for as long as it takes; only its own End ends the show. Its other failures stay as they were: capture failing, the
   first Live tip not published, the relay client held by a call.
2. **Back-off:** the waits before successive passes are 0.5, 1, 2, 4 s, then 5 s each. A pass that fails on every hop
   and a loss shortly after a successful pass both take the next step.
3. **Flapping:** the steps start over (0.5 s) only once the show has been Live (the watch Listening) for **30 s** since
   its last recovery; a loss inside that window continues from the current step, so a relay that keeps dropping the
   show is retried ever more slowly. The workflow arms a timer on its owner's clock when it is back after a recovery;
   a loss cancels it. No clock read: the simulator and the tests run it on their manual clocks.
4. **The viewer** recovers the same way and gives up after **30 s without media** since the loss (armed at the loss,
   cancelled once listening again) — calls' reconnect window, after which calls take a participant as gone
   ([V067](../p2p-av-calls/DECISIONS.md#v067--every-participant-sends-every-40-ms-each-device-watches-each-participant),
   `kParticipantGoneMs` = `kCallMediaReconnectWindowMs`, K008). It fails as before (Failed, `Status::error`), with
   "stream interrupted: no media for 30 s": what an app shows as "Stream interrupted" with Retry (watching the tip
   again). Other viewer failures stay as they were.
5. Going live and the first admission are not retried: they fail at once as before.

The constants are named once, in `lib/broadcast/BroadcastRecovery.h`: `kBroadcastRecoveryBackoffSteps` (0.5, 1, 2,
4 s), `kBroadcastRecoveryBackoffCap` (5 s), `kBroadcastRecoveryStableWindow` (30 s), `kBroadcastViewerGiveUp` (30 s,
calls' `kCallMediaReconnectWindowMs`).
**Rationale:** Ending a show is the broadcaster's decision, not a timer's: a broadcaster whose network is gone for a
minute wants the show back when it returns, and viewers have their own give-up. The two failure kinds are kept apart:
a relay that is unstable (drops the show again and again) is retried ever more slowly by the steps and the 30 s window,
an outage (no hop at all) by the same capped retries without a budget. A viewer cannot wait forever on a publisher
that may have gone, so it takes the window calls already use for "gone". This is broadcast's policy:
[L009](../media-client-layers/DECISIONS.md#l009--relay-attach-is-a-stateless-capability-recovery-stays-with-each-feature)
kept recovery with each feature, and [live-sessions LS001](../live-sessions/DECISIONS.md#ls001--one-live-session-engine-in-live-by-composition-policy-stays-per-product)
moves the *mechanism* into live while the *choices* (how many tries, how long to wait, whether to move) stay the
product's; when S6 moves broadcast onto live's engine, broadcast's `ILivePolicy` answers with this rule. Placement
after a loss stays [B007](#b007--recursive-whitelist-ladder-discovery-admit-or-redirect)'s ladder, and a show still
never migrates ([B001](#b001--broadcast-is-not-a-large-group-call)).
**Alternatives:** A shared budget of 3 losses and failed passes in a row, 500 ms × n, reset after 30 s Live (the first
version of this entry, rejected by Hongwei 2026-12-02): a 3 s outage ended the show, and it mixed "the relay is
unstable" with "the network is gone". Reset on reaching Live (as built) — retries a flapping relay every 500 ms forever.
Give the broadcaster a give-up too — a timer would end a show its broadcaster still wants.
**Pins:** `BroadcastRecoveryTest` (on the simulator, `broadcast_live_traces_test.cpp`) and `TheLossBudgetIsPinned` in
both workflow tests; the two broadcast golden traces changed with it.

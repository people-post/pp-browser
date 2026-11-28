# Hard lab — current state

**Last updated:** 2026-09-28

## Direction

Forced-hop / discovery / impairment lab. **Wave 1–3 (partial) scaffold complete**. Wave 5 CGNAT + HL004 dirty-book / product-stack control plane landed. **Success-first** routing mode map in [HARD_LAB.md](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/HARD_LAB.md#routing-mode-coverage-success-oracles).

## Landed

| Area | State |
|------|-------|
| HL004 E2E closeness | Accepted — CallStack+Amp on netns (not GUI); dirty-book first-class |
| `--suite hard-w5` default `--phase all` | circuit + **stack** + **cold** + **cold-dirty** + **cold-await** + upgrade + punch + flip + mobile + **group** + **broadcast** (product / dirty retired) |
| **B-HARD-GROUP-CALL-NAT** (`--phase group`) | Three product stacks behind three symmetric NATs (`peer-c` / `gw-c`); A invites B+C over `/share`, C joins 8 s later → initiator SoftMigrates onto the hop's `media_relay`; per-publisher RX gate on every side, guest leave keeps A↔B audio; 7/7 green 2026-09-28. In-process twin **B-GROUP-CALL** (`call_group_stack_compose_test`) |
| **B-HARD-GROUP-ADJUST-NAT** / **-MOVE-NAT** (`--phase group-adjust` / `group-move`) | Second hop `hop2` + per-probe gateway blocks (`pp_hard_cgnat_block_probe_to`). V050 gt4 one adjustment and gt5 later-join move across three NATs, 4-way RX; both green 4/4 plus full-suite runs 2026-09-28. Found two product bugs on the way (invitee quote probe before the hop endpoint registered; a CallRoster racing ahead of the CallAccept migrated without the hop report) — both fixed with cheaper regressions |
| FLIP race fixed | Seen once in 7 FLIP runs (2026-09-28): the call was bound on a punched link the answerer's hello opened while the offerer's reach loop settled over the circuit; `CallMediaBridge::MediaPathKind()` then said "circuit", so the relay standby was cancelled at fire time and a pointless direct upgrade ran — the flip had no standby (K003). A bound direct link now never reads as relayed; Bridge gtest `DirectBoundCallReachedOverTheRelayStillGetsAStandby` |
| CGNAT public net 198.18.117.0/24 ([HL006](DECISIONS.md)) | Was 10.117.0.0/24 — RFC1918, so the product saw the hop as private and group guests refused its `CallSfuAttach`; all 12 hard-w5 phases green after the move |
| **B-HARD-BCAST-NAT** (`--phase broadcast`) | Broadcaster → hop `media_relay` → 2 viewers under dual SNAT, product `BroadcastHub`; ticket via circuit to the NATed publisher; 3/3 green 2026-09-26 |
| B-HARD-CALL-NAT-COLD / -DIRTY / -AWAIT | Product stack with `--signal-dir` (call control via `/share` files, no Amp-chat pre-path) — media reach starts cold. Gates: offerer `PeerReachCoordinator` cold `mode=reach`; dirty adds H010 skip-private; await (offerer uplink delay) adds answerer cold `mode=await`; ≥ 100 rx frames on both sides. Closes the gap where Phase-4 only hit the reuse shortcut (its Amp-chat signaling pre-builds the circuit) |
| B-HARD-CALL-NAT-DIRTY | **Retired** — superseded by COLD-DIRTY (product reach + forced dial miss, no probe re-warm); see HL004 update |
| B-HARD-CALL-NAT-STACK | `pp-call-probe --product-stack`: **CallStack+CallUiBackend** StartCall/Accept/Leave over Amp chat; MeshHost `AttachAmpStack` + `OnMeshServicesStarted` (real AmpCircuitHopReach; no BindTestMediaPath) |
| CallMediaPlane test seam | `BindTestMediaPath` remains **gtest-only**; hard-lab stack uses production Wire |
| Bridge Ensure account→PeerId | Bridge resolves `account:` via `MeshPeerIdForAccount` before `PeerReachCoordinator` circuit/punch (gtest `EnsureReachResolvesAccountToMeshPeerId`) |
| Dial-backoff gtest | `amp_circuit_hop_reach_test` + `call_media_bridge_answerer_start_test` |
| Ensure→circuit heal | Bridge ClearDialBackoff on EnsureAssociation miss (Abort only while dial still in flight — finished callback must not double-drop) |
| ConnectFailed stops media | gtest `CircuitHopMissStopsMediaOnConnectFailed` — not a hard-lab fail gate |
| AmpCircuitHopReach taxonomy | per-relay info logs + last-fail error string; tunnel miss logs `preferred_ma=` |
| Circuit hop dial-book gate | `CircuitHopDialBookAllowsRegister` — CollectDialable / WarmBootstrap skip private hop MAs (dogfood sendto poison); gtest `PrivateHopMaDoesNotPoisonPublicPreferred` |
| PeerLinkManager::ClearDialBackoff / AbortInflightDial | Abort no longer DropLink mid-handshake; FinishDial suppress-backoff; cold-evict uses DropLink |
| CircuitTunnelCoordinator | `ScheduleWhenChannelOpen` looks up PeerLink by key (no raw pointer across Io posts) |

## Gaps

| Area | State |
|------|-------|
| Nested-circuit dial timeout after a forced dial miss | Seen once in COLD-DIRTY (`EnsureViaCircuit nested miss … dial timeout`, 2026-09-26); not reproduced in 25 runs since. Suspect: the aborted dial's link entry under the target PeerId (Amp k1 "LinkTable::Insert on an occupied dial key"). Watch nightly |
| N-HARD-DIR / DHT / N-ADMIT-HARD | Blocked on product hooks |
| Wave 4+ multi-hop | Blocked on L3.5 |
| GUI / phones | Manual dogfood only |

## Next

1. Keep hard-w5 `all` green in nightly (success oracles); stack fail → Bridge/reach fix + gtest promote
2. ~~Retire Phase-2 / Phase-3 probe reach copies~~ — done (COLD phases)
3. N-HARD-DIR / DHT when hooks exist

## Replan gates (from docs/ops/TEST_STRATEGY.md)

Later work is intentionally underspecified until evidence exists:

| Gate | When | Decide |
|------|------|--------|
| **A** | After this inventory signed off | Phase 1 (Tier B glue) vs Phase 2 (`N-FANOUT`) order — **done:** Phase 1 then N-FANOUT |
| **B** | After `N-FANOUT` green | `N-ADMIT` vs `N-CAP-*` vs browser `B-CALL-HOP` — **done:** soft N-CAP-MEDIA next |
| **C** | Before browser multi-process E2E | Thin client (preferred) vs full GUI — **done:** Option A thin client |
| **D** | After first N-CAP curve | First local sweep (`--suite cap`, 2026-08-17): N=4/8 **100%**; N=12 **66.7%**; N=16 **50%** (hop `session participant limit` at 8). **N₀ = 8** (100% required); 12/16 stay informational. Circuit M=4/8 **100%**; **M₀ = 4** required, M=8 informational until more runs. Hop RSS ~5–8 MiB across the sweep. |
| **E** | After first hop-call green | Initially **stop**; continued: B-CONFLICT + B-MSG+CALL scaffolds landed (thin client + loopback gtests). Product `CallMediaBridge` glue and GUI remain deferred. |
| **F** | Hard lab design signed off | Wave order + sparse set — **done (design):** [HARD_LAB.md](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/HARD_LAB.md); carry out [projects/hard-lab/PHASES.md](../../projects/hard-lab/PHASES.md) h1+ |

## Test delivery sequence (from docs/ops/TEST_STRATEGY.md)

1. **Phase 0** — this doc + IMAGE_SMOKE cross-link.
2. **Phase 1** — cheapest Tier B gaps (core compose listed above; media-key Put/Load; K-cycle teardown).
3. **Phase 2** — IMAGE_SMOKE L2 = **`N-FANOUT`** (`pp-node-probe --mode media-fanout`).
4. **Phase 3** — **`N-CAP-MEDIA` sweep** (`--suite cap`); N-CAP-CIRCUIT; N-SOAK / N-CHAOS scaffolds (`--suite soak` / `--suite chaos`).
5. **Phase 4** — thin-client **`B-CALL-DIRECT`** then **`B-CALL-HOP`** (`--suite call-hop`). Then **B-CONFLICT** / **B-MSG+CALL** scaffolds (`--suite conflict` / `--suite msg-call` / `--suite msg-call-hop`). Then interference + same-session mix (`--suite mix`).
6. **Phase 5 (hard lab)** — [HARD_LAB.md](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/HARD_LAB.md); Wave 1 `--suite hard`; Wave 2 `--suite hard-w2`; Wave 3 STALE/SEED `--suite hard-w3`; Wave 5 CGNAT `--suite hard-w5`; remaining waves per [projects/hard-lab/PHASES.md](../../projects/hard-lab/PHASES.md).

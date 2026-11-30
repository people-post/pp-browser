# Capability repos — design

**Goal:** pp-browser's capabilities — identity, the backend client, content, delivery, the conversation, messaging,
calls and broadcast, posts, node — get boundaries clean enough that another app (pp-node on its own, a VPN
client, the ledger apps) can **pick** them, as apps already pick
[pp-cpp-amp](https://github.com/people-post/pp-cpp-amp) and [pp-cpp-mesh](https://github.com/people-post/pp-cpp-mesh).
pp-browser stays the client and integrator: UI, AI, app composition, and the version set it ships.

**How:** boundaries in the tree first, enforced by a gate (P0–P3). A capability leaves only when a second
app needs it (CR005), and then into **a few layered repos**, each created on demand and cut along the capability
order: a capability lives in the lowest repo its users already pin, and a repo splits where its users stop overlapping
(CR027, superseding CR006's one repo). Inside the tree the capabilities follow **two axes**: audience layers and planes
below thin products (CR029, P5).

**Non-goals:** one engine target every app links whole; a repo per capability; splitting on a schedule.

## Where we are

Today: [CURRENT_STATE.md](CURRENT_STATE.md); ordering and PRs: [PHASES.md](PHASES.md). Measured 2026-10-30 (`develop`
at `0d77a6a35`): no app used a pp-browser capability, and the gate found 11 edges / 67 include sites against the
order. Since 2026-11-28 two apps do, both through pp-cpp-core: pp-node (its own repo) and pp-ledger-apps' operator app.

## Target

The code holds the order: the gate's `GROUPS` and `ALLOWED` (`scripts/check/check_capability_edges.py`) and the
standalone build's table (`cmake/PpBrowserCapabilities.cmake`), which the gate holds equal. These tables follow them.

### Repos (CR027)

| Repo | Holds | Used by |
|------|-------|---------|
| pp-cpp-common, -crypto, -amp, -mesh | mechanisms, crypto, the Amp links, the mesh (the runtime core is pp-cpp-common's, § Runtime core) | the repos below |
| **pp-cpp-core** | base, product (the apps' shared product base, CR028), people, net, node | pp-browser, pp-node, pp-ledger-apps' operator app (base, people, net) |
| **pp-node** | the pp-node app (both builds, its packaging and release), the add-on `relay`, the `ledger` role | its own two builds |
| **pp-browser** | content, social, delivery, pricing, account, conversation, media, live, messaging, calls, broadcast; the app | itself, until a second app needs some of it (CR005) |

A capability leaves pp-browser when a second app needs it, into the lowest repo its users already pin. No product
leaves before the layers it needs are below it; then the cut follows either axis — a realtime repo (live plane, calls,
broadcast) or conversations and publications repos — and the second app that needs one decides which (CR029).

### Layers (CR029)

```
            app — the UI, AI and composition; the profile's session (ProductStack) composes the rest
  messaging          calls                 posts (social)        broadcast           products: never on each other
  └──── conversation ─────┘                └──── publication (move 6) ────┘          audience layers
  records plane: delivery, content         live plane: media; live (the media session, move 4)
  account (above people, net, delivery)    pricing (above delivery, below the conversation)
                         people · net · node · base (pp-cpp-core)
```

- **Records plane:** `delivery` (sessions, envelopes, the control lane, the outbox, the relay's message client, the
  records it carries, and its runtime in `feature/delivery`) and `content` (the file reference, the content store,
  relay files; move 1).
- **Live plane:** `media` (devices, hardware codecs, `MediaEngine`) and `live` (the media session calls and broadcast
  share: one vocabulary and seat, each product's workflow on top; move 4, from 4a: the leg's health and wire names,
  the relay stream id, the media sessions' owner, the media key wrap; from 4b: the media legs on the mesh; from 4c: the
  pure session logic — the seat, the path policy, the planners' decisions, the hop's key ring; from 4d: the roles,
  publisher and subscriber, and the seat they ask a media relay for).
- **Audience layers:** `conversation` (threads and their ports, membership, thread-bound keys, admission; move 3) and,
  later, `publication` (the author feed, announcements, audience replies; move 6).
- **Products:** messaging, calls, posts, broadcast — each on one audience layer and one plane; broadcast no longer
  links calls (move 4a).
- **Account:** our own account, the people we know and the account's registrations with providers, above people, net
  and delivery (move 2c); only pp-browser uses it.
- **The session:** the app's `ProductStack` hosts the profile — its stores, runtimes, lifecycle and mesh — with
  messaging, calls and broadcast as its participants (move 2).

### Capabilities in the tree

Each in `capabilities/<name>/src/` (CR022), its paths mirroring `src/`; pp-cpp-core's five in that repo.

| Capability | Where | May include (besides itself) | Notes |
|------------|-------|------------------------------|-------|
| base | pp-cpp-core | — | mechanisms every capability uses (rule 1) |
| product | pp-cpp-core | base | the apps' shared product base; only apps include it (CR015, CR028) |
| people | pp-cpp-core | base | identity: keys, cards, contacts, devices, the locker format (CR008) |
| net | pp-cpp-core | base, people | the backend client: registration, directory, blobs, push — deployment-specific (CR008) |
| node | pp-cpp-core | base, people, net | node services and roles; reaches messaging and calls only through ports the app wires |
| content | `capabilities/content` | base, people, net | records plane: the file reference, the content store, the attachment cipher, relay files (CR029 move 1) |
| social | `capabilities/social` | base, people | posts (CR009, amended by CR029); never above messaging |
| delivery | `capabilities/delivery` | base, people, net, content | sessions, envelopes and codecs, the control lane, the outbox, the relay's message client, the records they carry and the narrow ports it keeps them through (CR020; the threads are the conversation's, CR029 move 3) |
| pricing | `capabilities/pricing` | base, people, net, content, delivery | initiation pricing and payment promises, for messages and calls (CR020) |
| account | `capabilities/account` | base, people, net, content, delivery | our own account, the people we know, registrations with providers (CR029 move 2c) |
| conversation | `capabilities/conversation` | base, people, net, content, delivery, pricing | the threads and their store ports, membership, thread-bound keys, admission (CR029 move 3); next the receive pipeline's steps (3d) and calls' resolution (3e) |
| media | `capabilities/media` | base | devices, hardware codecs, the media engine (CR023 step 2) |
| live | `capabilities/live` | base, people, net, media | the media session calls and broadcast share (CR029 move 4): the leg's health and wire names, the relay stream id, the media sessions' owner (`common/media`), the media key wrap, the direct leg's logic and codec and the pure session logic — seat, path policy, planners' decisions, the hop's key ring (`lib/live`, 4b, 4c), the roles and their relay seat (`LiveSession`, 4d), the media legs on the mesh (`domain/call_media`, 4b); never the conversation; uses only the base and media so far (and the mesh and Amp) |
| messaging | `capabilities/messaging` | base, people, net, content, delivery, pricing, conversation, account, media | chat: the stores' ports, inbox, a group's chat, attachments' policy, history, the conversations hub, voice messages |
| calls | `capabilities/calls` | base, people, net, content, delivery, pricing, conversation, media, live | delivery carries call signaling; call history reaches the threads through the conversation's ports (CR020, CR029 move 3) |
| broadcast | `capabilities/broadcast` | base, people, net, content, delivery, media, live | on the live session, not on calls (move 4a); calls never names broadcast |
| relay | pp-node | base, people, net | the message relay, an add-on only pp-node-plus links (node-relay NR001) |
| ledger | pp-node | base | pp-node's ledger role (CR027) |
| app | `src/` | anything | pp-browser's shell, GUI, AI (CR007), storage (CR024), the session and composition (CR014) |

Every directory under `src/lib`, `src/domain` and `src/feature` must be in the gate's map; the gate fails on one that
is not.

### Edges against the order

The gate started on 2026-10-30 from 11 edges / 67 include sites against the order; P1 cut them to none and P2 the
product's base's 68 include / 14 link sites, both by 2026-11-01. The allowlist (`scripts/check/capability_edges_allowlist.txt`)
is empty: a new edge against the order, by include or by link (CR016), fails the gate.

### Superseded

The target as drawn on 2026-10-30 — one capabilities repo (CR006, superseded by CR027), social as posts + content and
messaging holding the threads and pricing (amended by CR009, CR020 and CR029), pp-node's `app/node` inside the node
capability (CR017; pp-node's own repo since 2026-11-28) — is in git; DECISIONS keeps why each changed.

## Rules

1. **The base stays thin.** Shared code holds mechanisms, not product: no config file formats, data paths,
   platform hooks, branding or user-facing text. Capabilities take what they need from the app as values
   and ports (paths, settings, network monitor), and report errors as codes. The app turns codes into text
   (`i18n` stays in apps).
2. **No edge against the order, checked.** `check_capability_edges.py` runs in CI's lint job: a new edge,
   or one that grows, fails; the allowlist only shrinks.
3. **Layers inside, capabilities across** (CR011). The layer rules of
   [SRC_LAYOUT](../../docs/architecture/SRC_LAYOUT.md) hold inside every capability; a capability's DTOs under
   `common/<capability>/` belong to it. Lib peers include each other only down the capability order (CR013).
4. **The app owns the version set.** A capability repo pins dependencies only for its own CI; each app keeps
   one pin list that wins (as pp-cpp-mesh: "a consumer that already has the targets keeps its own").
5. **A capability owns its contracts and tests.** Wire, disk and HTTP contracts, unit and in-process tests move
   with it. Cross-capability tests (the app lab, the hard lab) stay with the apps that integrate them. Formats
   with more than one implementation keep specs and vectors in a contracts repo both sides pin (CR010).
6. **Move only on demand** (CR005), and only a boundary that has held.

## Runtime core → pp-cpp-common

Moved in pp-cpp-common **v1.3.0** (`common/runtime/`, namespace `pp`, with its tests): `AppRuntime`,
`CoordinatorThread`, `OwnerThread` / `OwnerTasks` / `OwnerOutbox` / `OwnerSteps`, `RuntimeOwnerExecutor`,
`ThreadRuntime`, `WorkerDispatch`, and `QueueOwnerExecutor` for tests. pp-browser bridges the names into `pbr`
(the base's `common/PbrCompat.h`).

- **Owners are registered, not named by the runtime:** `AppRuntimeConfig::owners` lists id + thread name (ids
  below `kMaxOwnerThreads`); a drain passes through each registered owner. A capability names the owner it
  runs on (calls and broadcast: live's `common/media/MediaSessionsOwner.h`, `kMediaSessionsOwner`, `pp-media-sess`); the app registers
  them (`feature/product/ProductOwners.h`, `ProductRuntimeConfig()`, `ManualOwnerRuntimeConfig()`) (CR023 step 3).
- **No product version in the shared runtime or the base:** the version and the product's name are the
  product's (`foundation/product`, `pp_foundation_product`); the app hands the base and capabilities values
  (`CrashIdentity`, the text layer's `{product}` / `product.name`).
- `AppLifecycle`, `BackgroundSyncScheduler`, `FramePacing` stay in the base (pp-cpp-core's since CR027); `AppVersion`
  is the product's (pp-cpp-core's `product`), `ProductBranding` pp-browser's (`src/foundation/product`).

## Before anything moves (CR012)

- **Pins:** one pin list per app and a local mode that builds sibling checkouts together
  (pp-ledger-apps' `PpFetchPin.cmake` as the start), so a capability + UI change stays one local build. Done in
  pp-browser: `cmake/PpPins.cmake` and `-DPP_SIBLINGS_DIR=..` ([BUILD § Pins and sibling builds](../../docs/ops/BUILD.md#pins-and-sibling-builds)).
- **Vendored third-party code** (curl, BoringSSL, SQLite, …) stays committed, in one shared home rather than a
  copy per repo. In pp-browser that is `third_party/` with its manifest; across repos, pp-cpp-core holds what both
  apps build (curl, zlib, googletest; § Open questions 3).
- **Visibility:** public under people-post, like the pp-cpp-* repos.

## Costs

- After a move, a change spanning a capability and the UI becomes a release plus a pin, as amp → mesh →
  pp-browser is today. Moving only on demand, into a few repos cut where changes rarely cross (CR027), keeps that rare.
- Mobile builds fetch one more dependency (already the pattern for amp / mesh / ui).
- The app lab drives capabilities through pp-browser's presenters (`pp-app-probe`), so it stays in
  pp-browser and tests a pinned set.

## Open questions

1. **Namespaces and include paths.** Today everything is `pbr::` (through `PbrCompat.h`) and
   `#include "lib/messaging/…"`. A moved capability needs its own (mesh uses `mesh::` and `mesh/…`). Proposal:
   settle the scheme during P3 while renames are in-repo, so a move is mechanical. **Deferred, still open:** CR023
   put namespaces and an `include/` split off until an actual repo split; pp-cpp-core (2026-11-28) kept `pbr::` and the
   mirrored include paths.
2. **The contracts repo** (CR010): its name, layout (spec + vectors per format) and how TS services pin it.
   Answered by CR025: pp-specs, a spec and its vectors per format, tagged and pinned; created after release 1
   (2026-11-27).
3. **The shared home for vendored deps** (CR012): pp-cpp-common, or a repo of its own. Answered with P4's plan
   (2026-11-27, CR012's notes): pp-cpp-core holds the vendored code both apps build.

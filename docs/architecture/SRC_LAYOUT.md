# Source layout

**Tier:** architecture

`src/` is organized in **product layers** (folders). Dependencies flow downward only. See [independence rules](#independence-inside-a-layer) before adding includes.

**North Star sentence:** `common` names the shared language; `foundation` implements the shared kernel; `lib` implements independent product capabilities; `domain` combines them into capabilities features share; `feature` composes those into what the user does; **`gui` presents** them; `app` constructs the graph.

> **Paths:** Top-level folders are `common/` and `foundation/` (the base's in `capabilities/base/src/`, the product's `foundation/{data,platform,i18n,product}` and the app's `common/ui` in `src/`), `src/lib/`, `src/domain/`, `src/feature/`, `src/gui/`, `src/app/`. Foundation bands use `#include "foundation/…"`, `pp_foundation_*`. Lib peers use `#include "lib/…"`, `pp_lib_*` (aggregate `pp_lib` in [`lib/CMakeLists.txt`](../../src/lib/CMakeLists.txt)). Domain modules use `#include "domain/…"`, `pp_domain_*` (aggregate `pp_domain` in [`domain/CMakeLists.txt`](../../src/domain/CMakeLists.txt)). GUI uses `#include "gui/…"`, `pp_gui`. Convenience `pp_base` (foundation + Amp + `pp_lib`) lives in [`src/CMakeLists.txt`](../../src/CMakeLists.txt). A capability moved out of `src/` keeps the same paths under [`capabilities/<name>/src/`](#capability-folders) (`capabilities/people/src/lib/people/…`); every path in this file reads the same there.

## Layers

| Layer | Target path | Role |
|-------|-------------|------|
| Common (external) | FetchContent [`pp-cpp-common`](https://github.com/people-post/pp-cpp-common) | App-independent utilities (logger, `ResultOrError`, `Module`, `WorkerPool`, serialize) — namespace `pp` |
| **Common (in-tree)** | [`capabilities/base/src/common/`](https://github.com/people-post/pp-cpp-core/tree/main/capabilities/base/src/common/) | pp-browser **helpers + contracts**: tiny utilities and shared vocabulary/seams any peer may use without linking another peer (`pp_pbr_common`) |
| Crypto (external) | FetchContent [`pp-cpp-crypto`](https://github.com/people-post/pp-cpp-crypto) | libsodium + ML-KEM-768 / ML-DSA-65 natives + thin `pp::` wrappers; product wire helpers stay in foundation/lib crypto |
| UI (external) | FetchContent / sibling [`pp-cpp-ui`](https://github.com/people-post/pp-cpp-ui) | Hard-forked RmlUi + FreeType / HarfBuzz / LunaSVG + SDL3/GL3; product host/overlays stay in browser |
| **Foundation** | [`src/foundation/`](../../src/foundation/) | Shared **kernel implementations** every lib peer may use (runtime, platform, data, error/i18n, crypto, identity/PeerId) |
| **Lib** | [`src/lib/`](../../src/lib/) | Heavy **peer libs** (people, messaging, net, mesh, media, ai, ui) — single-purpose engines/stores/clients |
| **Domain** | [`src/domain/`](../../src/domain/) | **Shared capabilities** composed from libs: registration, node services, call media, peers, attachments — no hub / session lifecycle, Rml-free |
| Feature | [`src/feature/`](../../src/feature/) | **Top-level features**: hubs, sessions, presenters' decisions; **wires** common contracts to concrete lib / domain types (Rml-free at module edge) |
| **GUI** | [`src/gui/`](../../src/gui/) | Product Rml/SDL presenters + shell ([F008](../../projects/feature-layer-reorg/DECISIONS.md#f008--gui-layer-above-feature)); name **gui** avoids clash with `lib/ui` |
| App | [`src/app/`](../../src/app/) | Composition root: `main`, `Application`, `Bootstrap` |

## Dependency rule

```
app → gui → feature → domain → lib → foundation → common → pp_common (FetchContent)
          gui     → feature / domain / lib / foundation / common
          feature → domain / lib / foundation / common     (no gui)
          domain  → lib / foundation / common               (no feature)
          lib     → foundation / common
```

Convenience link aggregate (not a folder layer):

```
pp_base INTERFACE = pp_foundation + pp_amp_{l1,l2,l3,link} + pp_lib
```

Foundation uses `pp_foundation_*` and `#include "foundation/…"`. Lib uses `pp_lib_*` and `#include "lib/…"`. Domain uses `pp_domain_*` and `#include "domain/…"`; each module names what it links (`pp_browser_add_domain_library`, no `pp_base`). Amp uses FetchContent targets `pp_amp_*`.

```
app → gui → feature → (pp_base, pp_domain) → domain → lib / foundation / amp → pp_pbr_common → pp_common
```

`common` may use `third_party`. No upward `#include` across layers.

**Lifetimes** (who may destroy whom) are separate from include layers — see [OWNERSHIP.md](OWNERSHIP.md).

## Independence inside a layer

Folders **are** layers. Default: modules **inside** a layer do not depend on each other.

| Layer | Inside-layer rule |
|-------|-------------------|
| **common** | Fully independent units (headers / small TUs). No cycles. Depend only on `pp_common` (+ `pp_crypto` for wire Base64) and other common headers. |
| **foundation** | **Exception:** small **ordered bands** (not peer-independent). Config/paths/crypto naturally stack. Documented below. |
| **lib** | **Peers only down the capability order** ([CR013](../../projects/capability-repos/DECISIONS.md#cr013--lib-peers-follow-the-capability-order)). A peer may `#include` and `PUBLIC_LIBS`-link a peer of a lower capability (`lib/messaging` → `lib/people`); two peers of one capability (`lib/calls` / `lib/call_audio`, `lib/messaging` / `lib/voice`), or an edge against the order, may not — share through a contract/DTO in `common`, or wire in `feature` (or `app` for lifetimes). `check_base_includes.sh` / `check_base_public_libs.sh` take the allowed pairs from `check_capability_edges.py --lib-edges`. |
| **domain** | **Ordered**, acyclic: a module uses only the ones before it in [`src/domain/CMakeLists.txt`](../../src/domain/CMakeLists.txt) (`check_domain_includes.sh` holds the order). |
| **feature** | Acyclic module order (see [`src/feature/README.md`](../../src/feature/README.md)). Prefer ports over reverse edges. Must not include `gui/`. |
| **gui** | May use feature/lib/foundation; must not include `app/`. Bands share `pp_gui` for now. |
| **app** | Single composition root. |

### Litmus tests

- **Common (FetchContent):** reusable in another project; no pp-browser product types.
- **Common (in-tree):** shared language or seam; **no ownership** of durable state / I/O engines. “Could two lib peers need this name without owning the lifecycle?”
- **Foundation:** owned kernel every lib peer may use. Opens paths, holds config/session, crypto primitives, process runtime — **not** messaging policy or HTTP product clients.
- **Lib:** owns a store, client, codec, or engine; **heavy** product coding. Single purpose.
- **Domain:** combines two or more libs into a capability, or is used by two or more features — and owns **no user-facing lifecycle** (no hub, session, screen). "Would a second feature want this without the first one's hub?" Yes → domain. It owns a hub / session / screen → feature.
- **Feature:** a top-level thing the user does (conversations, a call, a broadcast, the agent, settings): its hub / session and its screen's decisions, composed from domain and lib.
- **App:** exists only to run and wire the product.

## Capabilities (across layers)

Layers order code horizontally; **capabilities** cut vertically through them, so that another app can pick
one ([capability-repos](../../projects/capability-repos/DESIGN.md)). Both hold: the layer rules apply inside
every capability, and a capability's DTOs under `common/<capability>/` belong to it.

```
base (common, foundation) ─► people ─┬─► net ─────┬─► delivery ─► pricing ─► conversation ─┬─► messaging (+ social, media)
                                     └─► social ──┘     │                                 └─► calls (+ live)
                                                        └─► broadcast (+ live)
base ─► media (devices, codecs, the engine) ─► live (the media session calls and broadcast share; + people, net)
                             people, net ─► node, relay     app (shell, GUI, AI): anything
product (foundation/data, platform, i18n) ─► apps only     node_app (pp-node): people, net, node, product
                                                            (and the node services: ledger;
                                                             pp-node-plus also the add-ons)
```

| Capability | Paths |
|------------|-------|
| people | `lib/people`, `domain/peers`, `common/directory` |
| net | `lib/net`, `domain/registration` |
| content | `lib/content`, `common/content` — the file reference (`ContentRef`), the content store, the attachment cipher and the relay-file transfer, on the records plane below delivery (CR029) |
| social | `lib/posts` |
| delivery | `lib/delivery`, `common/chat`, `domain/delivery`, `feature/delivery` — sessions (device pairs included), envelopes, codecs, the control lane, the outbox, the records they carry (the message row, a direct chat's target, the tiers) and the narrow ports it keeps them through (`IMessageRows`, `IChatTargets`; CR020); our relays, the sends and our relay inboxes (CR029 move 2b) |
| pricing | `lib/pricing` |
| conversation | `common/thread`, `lib/conversation`, `feature/conversation` — the thread model and its store ports (`Thread`, `IThreadCatalog`, `IThreadTranscript`, `IThreadMemory`, `IThreadSync`, `IThreadStore`; the SQLite ones the app's) and its store in memory; the groups' membership (rosters, invites, links, roles, the member check) and its workflows; the thread-bound keys (a chat's PSK, a public chat's device lock, the epoch bump; `IThreadKeyState`) and admission (who gets a relay grant, the stranger hold); the receive's thread steps (a direct or group copy taken into its thread: `ThreadReceivePipeline`, with the app's row steps through `IInboundRowSteps`); a live session's conversation (its thread, a group's members and standing: the port `ILiveSessionConversation`, which calls take, and `LiveSessionConversation`); a peer-direct request's chat (`PeerDirectRequestChat`: the signer's thread, the attachments we sent in it); above delivery and pricing, below messaging and calls (CR029 move 3) |
| account | `lib/account`, `feature/account` — the identity and account workflows over people's data that need net and delivery: the account locker, contact refresh, card exchange, profile icons, people search, the account-card locator; below messaging (CR029 move 2c) |
| media | `lib/media`, `common/media_engine` — devices (`MediaDeviceArbiter`), hardware codecs, the media engine (`MediaEngine`) every realtime feature runs on (CR023 step 2); its headless session port (`IMediaSessionEngine`, the packet `MediaPacket`; adapted by `MediaEngineAdapter`) for live's engine (live-sessions S3) |
| live | `common/live`, `lib/live`, `domain/transport`, `feature/live` — the live plane's media session calls and broadcast share, one vocabulary and seat with each product's workflow on top (no base class, media-client-layers L001): the leg's health and wire names (`LiveHealth`, `LiveProtocol`), a publisher's relay stream (`PublisherStreamIdForIdentity`), the media sessions' owner (`MediaSessionsOwner`), a media key wrapped for one peer (`MediaKeyWrap`), the media legs on the mesh (`domain/transport`, with the direct leg's logic and control codec in `lib/live`), the pure session logic in `lib/live` (the media seat `LiveMediaClaim`, mobility and the path policy, the adaptation policy `LiveAdaptation`, the direct and hop planners' decisions, the leg's errors and their words, the hop's epoch key ring `LiveKeyRing`), the roles (publisher, subscriber, both: `LiveRole`) and the seat they ask a media relay for (`LiveSession`; the mesh's request of it, `LiveRelayAttach`, in `domain/transport`); its feature level `feature/live`, the live-session engine calls and broadcast compose (live-sessions S3, LS001: passive parts, LS006; so far `LiveSession` — the engine, one key ring per session, the participants' liveness — and its engine handle `LiveEngineHandle`, over media's session port); the participants' liveness clocks and a frame's freshness (`ParticipantLiveness`, V067; the windows are the product's) above media, below calls and broadcast, never the conversation (CR029 move 4) |
| messaging | `lib/messaging`, `lib/voice`, `domain/attachments`, `feature/conversations` — chat: stores, inbox, a group's chat (its copies, mentions), attachments, history, the hub; voice messages |
| calls | `lib/calls`, `lib/call_audio`, `feature/calls` |
| broadcast | `lib/broadcast`, `feature/broadcast` — on the live session, not on calls (CR029 move 4) |
| node | `domain/node` |
| relay | `domain/relay` — the message relay, an add-on only pp-node-plus links (node-relay NR001) |
| ledger | `domain/ledger` — pp-node's ledger role, a node service both pp-node presets link (CR027) |
| node_app | `app/node` — pp-node, an app (CR017), and pp-node-plus (pp-node with the add-ons); in its own folder, `apps/node/src/` (CR028) |
| product | `foundation/data`, `foundation/platform`, `foundation/i18n`, `foundation/product` — config, paths, platform hooks, text (CR015); its headless part both apps use is `capabilities/product` (CR028) |
| app | `app`, `gui`, `feature/product`, `feature/presenters`, `feature/settings`, `lib/ui`, `lib/ai`, `lib/storage`, `lib/scan`, `feature/ai`, `common/ui` |

A capability includes and links only those before it in the order (tests included: they move with it). The
product's base is the apps' to read; capabilities take values and ports from them, and ask for user-facing text by key
through `common/Localized.h` (the app's catalogs answer). Convenience bundles
(`pp_foundation`, `pp_lib`, `pp_base`) are the app's. `scripts/check/check_capability_edges.py` (CI lint) holds
the map and the order and checks includes and CMake links (CR016); edges still to cut are in
`capability_edges_allowlist.txt`, which may only shrink. A new directory under `lib/`, `domain/` or
`feature/` must be added to the map.

### Capability folders

A capability moves out of `src/` into its own folder, `capabilities/<name>/`, before any repo split
([CR022](../../projects/capability-repos/DECISIONS.md#cr022--capabilities-move-into-capabilitiesname-before-any-repo-split)).
Every capability has its folder (the paths in the table above, under `capabilities/<name>/src/`), and so does the base:
`capabilities/base/src/` holds `common` and foundation's runtime, TLS, errors, diagnostics, crypto and identity
(CR023 step 3). pp-node has a folder of its own outside `src/`, `apps/node/` (its include root `apps/node/src/`, never
`src/`; it also configures on its own, CR028). The headless product base both apps use is `capabilities/product/src/` (`foundation/product`,
`platform`, `data`: the build's identity, backends, paths, profiles; CR028). `src/` keeps the desktop's own product
base (`foundation/data`, `platform`, `i18n`, `product` — its config, platform hooks, catalogs, the product's name) and the app (`app`, `gui`, `common/ui`, `lib/ui`, `lib/ai`,
`lib/storage`, `lib/scan`, the app's `feature/` modules). The
`common/` parts of people, delivery, the conversation and live build as `pp_people_common`, `pp_delivery_common`,
`pp_conversation_common` and `pp_live_common`,
media's (headers only) as `pp_media_common`; `lib/media` links SDL3 and Opus itself, so a split of media carries those.

- `capabilities/<name>/src/` mirrors `src/`, so include paths do not change. The folder's `CMakeLists.txt`
  calls `pp_browser_capability(<name>)` (`cmake/PpBrowserCapability.cmake`): the lib / domain / feature helpers
  then add that `src/` — and only that, never the app's `src/` (`pp_browser_own_include_root`) — as an include root of
  their targets, and its tests get the label. Its targets link only what
  they name: a feature module there gets no `pp_base` and its tests no `pp_feature`, so the gate, which reads named
  links, sees every link a folder has. It builds its `common/`
  part, if any (`pp_<name>_common`), and adds its lib and domain folders; `src/CMakeLists.txt` adds the folders in
  the capability order, after the base.
- The gate and the include checks read every folder as they read `src/` (`scripts/check/source_trees.sh`); the
  gate fails when a folder holds another capability's path.
- A target sees the include roots of what it links, so a capability's code cannot even include a capability above
  it or beside it, the product's base or the app: the compiler holds the order too (the gate checks it first).
- Its tests carry the CTest label `capability:<name>`. A PR skips them (`ctest -LE`) when neither the folder nor
  anything below it changed (CI's changes filter: one filter per folder, the one below it plus the folder); pushes
  to main run all.
- `capabilities/CMakeLists.txt` configures chosen folders on their own, without the app (`cmake -S capabilities
  -DPP_CAPABILITIES=calls`: calls and everything below it, with the pin list's libraries and `third_party/`; CR023
  step 4); a link to a target it does not define — one above — fails that configure. Its table of what each
  capability builds on is the gate's order (the gate checks it). CI's **capabilities** job builds and tests calls so.
  A capability reaches its host only through values and ports: calls' host contract is in
  [capabilities/calls/README.md](../../capabilities/calls/README.md).
- A later split into a capability repo (capability-repos CR027: pp-cpp-core, pp-node, each on demand) is a `git subtree split` of the folder.
- A capability ships ideas, not a database ([CR024](../../projects/capability-repos/DECISIONS.md#cr024--capabilities-own-ideas-the-app-owns-the-database)):
  its records, its logic, the ports that keep them, and in-memory stores for tests (the conversation's
  `lib/conversation/testing/InMemoryConversationStore`: threads and peer sessions over shared rows, and
  `InMemoryGroupStores`: rosters and invite links; delivery's
  `lib/delivery/testing/InMemoryDeliveryStores`). The app owns the database file, every schema and migration, at-rest
  encryption and the SQLite implementations, in one storage module, [`src/lib/storage`](../../src/lib/storage/)
  (the profile database, the thread store, rosters, prefs, mentions, peer sessions, the control lane's seen ids,
  people's cards, social's posts), opened by the profile session `ProductStack` (`ProfileData::Open` in messaging's
  `feature/conversations/ProfileData.h`, the ports in `lib/messaging/ProfileStores.h`) and lent to the hub; content's
  index (the session builds the profile's one `CasStore` on it, the hub lends it out); and the call stores to `CallStack` by `CallsParticipant`
  (`lib/calls/CallStores.h`). An in-memory store and its SQLite one pass the same contract test
  (`lib/storage/tests/*_contract_test`).

## What `capabilities/base/src/common` provides

Two buckets only:

| Bucket | Examples | Not here |
|--------|----------|----------|
| **Basics** | `LengthPrefixedCodec`, `ByteRateLimiter`, `EmojiKey`, `PbrCompat` (pp-cpp-common's `ValueJson`, `SettledWait`, `CodedFailure`, `AtomicFileWrite`, `MetricsRegistry` in `pbr`), `ArgsText`, `AttachmentDownloadPolicy`, startup timing | SQLite, curl, SDL, RmlUi, Amp |
| **Domain contracts** | Ports (`IThreadStore`-shaped APIs, blob/relay interfaces), shared ids/enums, narrow DTOs two+ peers must name | Full codecs, stores, hubs, UI ports |

Guardrails:

1. Common may include only `pp_common` / `pp_crypto` (Base64) / STL / other `common/` headers — **never** `foundation/*`, `lib/*`, `feature/*`.
2. Prefer pure headers for contracts (virtual iface + POD/DTO). No orchestration `.cpp`.
3. Promote a type to common only when a **second lib peer** must compile against it without linking the owner. Otherwise keep it in the owning foundation/lib module.

See [`capabilities/base/src/common/README.md`](https://github.com/people-post/pp-cpp-core/blob/main/capabilities/base/src/common/README.md).

## Foundation vs lib

### Foundation (ordered bands)

Downward only within foundation:

```
runtime, platform(_core)
  ↑
error, i18n
  ↑
data
  ↑
crypto
  (+ identity / PeerId as kernel)
```

| Path | Contents |
|------|----------|
| `foundation/runtime/` | The product's side of the process runtime: its owner threads (`ProductOwners`: `kMediaSessionsOwner`, `ProductRuntimeConfig`), lifecycle, branding/version. `AppRuntime`, the coordinator, owner threads and `RuntimeOwnerExecutor` are pp-cpp-common's (`common/runtime/`, bridged into `pbr` by `PbrCompat.h`) |
| `foundation/platform/` | OS adapters: paths, assets, credentials, notifications; `platform/ui/` = window host + RmlUi Backend + overlays. See [PLATFORM_CODE.md](PLATFORM_CODE.md) |
| `foundation/error/` | App error categories on top of common |
| `foundation/i18n/` | Localization catalogs |
| `foundation/data/` | Config, session, profiles, schema (`BootstrapTypes.h`) |
| `foundation/crypto/` | E2E/at-rest crypto primitives, vault, KEM helpers (not messaging policy) |
| `foundation/identity/` | The mesh PeerId link target (`pp_foundation_identity`: pp-cpp-crypto; reading one out of a multiaddr is `common/MultiaddrPeerId.h`); the derivation is pp-cpp-crypto's (`crypto/PeerId.h`) |

### Lib (peers, down the capability order)

| Path | Contents |
|------|----------|
| `lib/people/` | Identity and contacts stores; presentation DTOs; registration classify (`RegistrationStatus`); linking a device (`LinkDeviceCoordinator`, `LinkDeviceExchange`: the account from its recovery seed, for a link and a restore alike; `LinkOffer`: the new device's one-time key); account recovery — the encrypted account locker and the account state it keeps (`AccountLocker`, `AccountStateCodec`, the contacts' sync register `ContactClock`), the retired Keychain item's cleanup (`RetiredKeychainBackup`, over the `ISecureBlobStore` port in `common/` the app hands in); account cards and what is known of peers' keys (`AccountCard`, `AccountCardRequest`, `PeerCards` over the `IPeerCardStore` port, `PeerSigningKeyStore`, `PeerKemKeyStore`); a device's PeerId from its key (`DevicePeerIdFromKey`) |
| `lib/delivery/` | Secure delivery (CR020): pairwise and public E2E sessions (`IPeerSessionStore`, `E2ePublicSessionLogic`, the PSK, rotate and bundle codecs; the thread-bound key state on them is `lib/conversation`'s), envelopes and their signing (`EnvelopeSigner`, `RelayWirePayload`, `E2eRelayPayloadCodec`), the record payload codecs (`ChatPayloadCodec`, `ChatPayloadValidator`), the control lane's envelopes, the outbound row (`OutboundMessage`), a received envelope's sender check and copy (`InboundSender`, `InboundCopy`: the receive pipeline's first steps, step 3d), the relay's mailbox client over a transport and its ports (`RelayMailboxClient` on `IRelayTransport`: `HttpRelayTransport`, with `HttpRelayClient` the two together; `RelayClients`, mocks in `testing/`), the local keys (`LocalKeys`) |
| `lib/messaging/` | Chat: SQLite/JSON stores, a group copy's codec (`GroupE2ePayloadCodec`); the inbound receive engine (`RelayReceivePipeline`: the router — the copy this device reads (`lib/delivery`'s `InboundCopy`), a direct or group copy to `lib/conversation`'s `ThreadReceivePipeline` (the thread, the sender check, the read, `ThreadTimelineIngest`, `InboundMembership`; its outcome extends `ThreadReceiveOutcome`), with messaging's row steps (`MessageRowSteps`: retracts, edits, the reaction cap) and group copy reader (`GroupE2eCopyReader`); the control lane, a sibling's sent copies and a newer app's envelopes stay its own; the local keys through a `LocalKeys` port, filled from people by `LocalKeysFromIdentity`); messaging over people: a peer's Brief route (`PeerBriefRoute`, `ContactRelayRoute`), the name a thread or sender shows (`PeerDisplayResolver`; the directory cache and group titles through `feature/conversations/PeerDisplaySources`), a direct thread's target from a contact (`DirectChatTargetFromContact`), what the AI model is told about people and threads (`ModelFacingJson`); the ports to the relay and to peers (`RelayClients`: `IRelayClient`, peer-direct history and chat blobs) and the relay's mailbox calls (`RelayMailboxClient` over HTTPS or Amp, signing with `RelayMessageSignPayload`; mocks in `lib/delivery/testing`); the control lane (`ControlLaneEnvelope`, `SqliteControlLaneSeenStore`); what a send of ours writes and puts on the wire (`OutboundMessage`: the row, the sealed payload, the envelope); what a transcript shows (`TranscriptAssembly`; the GUI draws it); attachment prepare; chat attachment policy (views, posters, suppression, the RAM plaintext cache) — features wire it to `lib/content` |
| `lib/calls/` | Call vocabulary (`CallTypes`, `CallLifecycleTypes`), control codec and its system-control family (`CallControlFamily`), session and media-key stores and what a call's rows say (`CallSessionQueries`: who is in it, a peer's roster applied), the media key exchange (`CallMediaKeyExchange`, its control-lane sends through a port), the calls on this device and what they show (`LiveCalls`: call state, media Status, path gates), the call's pure hop / migration logic (`CallHopAttachLogic`, `CallHopJoinLogic`, `CallHopPlan`, `SoftMigrateLogic`, `PeerCapsLogic`, `CallMediaStatusLogic`); the seat, the path policy, the planners' decisions and the adaptation policy are live's (`lib/live`, CR029 move 4c). No messaging include: messaging carries call control as a system-control family |
| `lib/broadcast/` | Live broadcast: join tickets, viewer ladders, relay media, broadcast RPC codec; the signed peer-announce feed (`PeerAnnounce*`, `Announce*`) |
| `lib/conversation/` | The conversation capability's lib (`pp_lib_conversation`, CR029 move 3): the groups' membership (step 3b) — the group's model and store ports (`GroupTypes`, `IGroupRosterStore`, `IGroupInviteLinkStore`; the SQLite ones the app's), the owner-signed roster and the signed changes on it (`GroupRosterStatement`, `GroupChange`, `GroupRosterRules`, G012, G018), the member check (`GroupRosterSync`, its codec and control family, G013), roles and presets (`GroupPermissions`, G017), the invite gate (`GroupInviteGate`; the inviter's standing through a port, filled from people by `GroupInviteStanding`), invite links and joins by link (`GroupInviteLink`, `GroupLinkJoin`, G021), the membership controls and their lines (`GroupMembershipCodec`, `GroupMembershipApply`, `GroupChangeLines`), the groups we are in (`LiveGroups`); a peer's DM (`PeerThreadLogic`); the thread-bound keys (step 3c) — a private chat's PSK (`PskSessionCoordinator`, E011, E020), a public 1:1 chat's device lock and auto-rekey (`PublicPskLockCoordinator`, E027), the epoch bump and pause (`EpochBumpCoordinator`, D014, D038), on delivery's sessions through `IThreadKeyState`; the receive pipeline's conversation steps (step 3d): the ingest classifier (`E2eIngestClassifier`, D013, a received message's place in its thread's numbering, over `ReplayWindow`) and the membership step (`InboundMembership`: a received membership control applied to the roster and the group's lines, what it leaves to send in `MembershipOutcome`, the groups a copy's sender shares with us) and the timeline step (`ThreadTimelineIngest`: a chat copy's sync state, its replay window and the classifier's run, then its commit — stored, a refused seq consumed, a private chat latched compromised, a newer app's seq closed; the tail's rule `AdvanceContiguous`, which messaging's chat sync uses too) and the direct and group bodies (`ThreadReceivePipeline`: a chat copy taken into its thread — found or opened, its sender admitted and checked, read under the pair's session, the timeline step in its turn, membership and a family's apply, the row stored with the app's steps on each side of its append through `IInboundRowSteps` (`common/thread`); a group copy opened through `IGroupCopyReader`; what it sets in `ThreadReceiveOutcome`); a live session's conversation reads (step 3e: `LiveSessionConversation` — the thread it lands in, `ResolveSessionThread`; a group's members now, `GroupMembersNow`; an account's standing in the group's session, `GroupStandingOf`; the port's implementation, `LiveSessionConversation`, over the catalog, people's contacts and the roster store); a peer-direct (Amp) request's chat (`PeerDirectRequestChat`: a blob request verified and its chat found from who signed it, `AuthorizeBlobRequest`; the signer's direct thread with us, end-to-end only, `RequesterDirectThread`, which history sync uses too; an attachment we sent in it, `SentAttachmentInThread`; serving stays messaging's `ChatBlobResponder`); and its stores in memory for tests (`InMemoryConversationStore`: threads and peer sessions over shared rows, as the app's SQLite stores; `InMemoryGroupStores`: rosters and invite links; `FakeLiveSessionConversation`: a live session's conversation; `pp_lib_conversation_testing`); the thread model and its ports are its `common/thread` (`pp_conversation_common`) |
| `lib/account/` | The account capability's lib (CR029 move 2c): the account-card locator (`ContactLocator`: the QR code and invite link carrying an Account ID, a nickname and the devices; [ACCOUNT_CARD § Locator](../contracts/ACCOUNT_CARD.md#locator-qr-code-invite-link)) |
| `lib/pricing/` | Initiation billing and payment promises: codecs, stores, lifecycle, and their system-control families (`PricingControlFamilies`) |
| `lib/posts/` | Public posts ([social-posts](../../projects/social-posts/DESIGN.md)): entries and head statements (`PostEntry`: canonical bytes, hash, sign / verify, chain, fork), kind bodies and protocol limits (`PostBodies`, `PostTypes`), the post store's port (`IPostStore`: entries with forks and stubs, heads, the device's own lane; SQLite in `lib/storage`), the device's writer (`PostAuthor`). Keys come from callers; no lib peers |
| `lib/content/` | The profile's content store ([C012](../../projects/content-cas/DECISIONS.md#c012--module-home-stay-in-messaging-until-public-cas-has-a-second-owner)): content-addressed private and public realms (`CasStore` over the `IObjectIndex` port, `CasTypes`; the SQLite index is `lib/storage`'s), the library (`CasLibrary`), private content by hash (`PrivateContent`); its functions take the profile's `CasStore`, which the profile session opens (`ProfileData`) and the conversations hub lends out. Messaging's lib never includes it: features wire attachments to it (`domain/attachments/AttachmentContent`, `ChatBlobContentSource`) |
| `lib/net/` | HTTP client and the Brief backend's own clients: registration, directory, blobs, the locker, push devices, client compat; the relay API's signed header (`RelayApiSignPayload`). No messaging types: the relay's message client is delivery's |
| `lib/media/` | The media capability: devices (`MediaDeviceArbiter`: a device thread per family, budgets, the SDL3 backend; the OS audio session `AudioSession` with its tone holds), hardware codecs (`IVideoCodec`, the platform's, behind `GuardedVideoCodec`), the media engine (`MediaEngine`: capture, encode, send / receive, decode, play; per-session, L016). It applies `MediaTargets` and reports `MediaEngineHealth` (`common/media_engine`); the policies are the features'. Behind the headless session port in `common/media_engine` (`IMediaSessionEngine`, `MediaPacket`) through `MediaEngineAdapter` (live-sessions S3) |
| `lib/call_audio/` | Calls' sounds: the ringtone and the caller's ringback (`CallRingtone`, `Ringback`), on a media speaker lease |
| `lib/voice/` | Voice messages (messaging): record and play a clip as Ogg Opus (`VoiceRecorder`, `VoicePlayer`, `OggOpus`, `VoiceFile`), the touch-and-hold gesture, their audio session (`VoiceAudioSession`) |
| `lib/scan/` | QR scanning (the app's): one camera scan at a time and the decoder (`QrScanner`, `QrDecode`), for `gui/scan` |
| `lib/ai/` | LLM client, turn types, parsers, payload plan builder; turn planning and the Brief turn runner (`TurnPlanner`, `BriefTurnRunner`); tool permissions and their prompt (`ToolPermissionPolicy`, `ToolPermissionPrompt`, `ParkedApproval`); `conversation/`, `mcp/` and `tools/` (web search, MCP tool adapters, the registry built from them) sublibs |
| `lib/ui/` | Product shell: theme, catalogs, input, context menu, `ShellLayout`, `ShellInterruption`, `ShellGestureAxis`, calendar/form helpers, `UiEditSession`, chat widget config builders |

Window host / Backend / overlays: `foundation/platform/ui/` (not a lib peer).

Module maps: [`src/foundation/README.md`](../../src/foundation/README.md), [`src/lib/README.md`](../../src/lib/README.md).

**Lib rule:** `net` must not link `people`/`messaging`; `ai` must not link concrete messaging stores; cross-peer needs go through `common` contracts and `feature` wiring.

Amp L1–L3 + link are FetchContent [`pp-cpp-amp`](https://github.com/people-post/pp-cpp-amp) targets (`pp_amp_l1` … `pp_amp_link`). The mesh on top of it — host, ports, reachability, L4 protocols — is FetchContent [`pp-cpp-mesh`](https://github.com/people-post/pp-cpp-mesh) (`pp_mesh`, namespace `pp::mesh`, `#include "mesh/…"`), composed by `feature/` and `app/`. App code spells it `mesh::X` (`common/MeshAlias.h`); `common/` / `foundation/` / `lib/` may include only its vocabulary, `mesh/types/` (`pp_mesh_types`, via `pp_pbr_common`). See [MESH.md](MESH.md).

## Forks and their glue

RmlUi is a hard fork in [`pp-cpp-ui`](https://github.com/people-post/pp-cpp-ui) (`rmlui/`); Amp L1–L3 + link are [`pp-cpp-amp`](https://github.com/people-post/pp-cpp-amp) (both FetchContent). Their product glue:

| Path | Role |
|--------------|------|
| `foundation/platform/ui/gl/` | Mobile GL lifecycle helpers |
| `foundation/platform/ui/renderer/` | Product overlays (loupe, call video tiles) |
| `foundation/platform/ui/host/` | `BrowserHost` product `Backend::*` bootstrap |

Product UI composition (`ShellHost`, `DocumentLoader`, `RmlMount`) lives under `src/gui/shell/` ([F008](../../projects/feature-layer-reorg/DECISIONS.md#f008--gui-layer-above-feature)).

## Domain subfolders

Module map and rules: [`src/domain/README.md`](../../src/domain/README.md). Order (a module uses only the ones above it):

| Path | Contents |
|------|----------|
| `domain/registration/` | Registration finish / renew / nickname (`pp_domain_registration`) — **headless**, linked by pp-node |
| `domain/node/` | Node-role mesh services (`pp_domain_node`): hosting from capabilities, DHT / directory config, self row, org-seed admission — **headless**, shared by pp-node and desktop `MeshRole::Node` |
| `domain/transport/` | pp-browser's realtime protocol on the mesh (`pp_domain_transport`): the pair transport (`LiveAmpTransport`), the link coordinator, the pair's frame crypto — a client of the mesh, not part of it; live's (CR029 move 4b); headless, as all of live (calls and pp-call-probe link it) |
| `domain/peers/` | Who a peer is (`pp_domain_peers`): directory nicknames for strangers, signing / KEM keys from kept cards and the directory (mesh's `IDirectoryClient`, no backend client), the account-card policy, this account's own cards. Profile icons over HTTP and the blob store are `lib/net` (`ProfileIconFetch`, `ProfileIconClient`) |
| `domain/attachments/` | Chat attachments (`pp_domain_attachments`): blob request + mesh transport, CDN upload / fetch, background fetch + decrypt, content-store binding |
| `domain/delivery/` | Delivery (`pp_domain_delivery`, CR020): the mesh transport for direct chat, account cards over the mesh, the send path (routes, outbox and retries, the control lane). The runtime over it (the peer links, the dial book, warm links) is `feature/delivery`'s `PeerAccess`; chat history and chat blobs (`PeerTransports`) are `feature/conversations`' |

The **headless** ones build in `PP_BROWSER_HEADLESS` configures; pp-node's link closure is an allowlist ([BUILD.md § Headless mesh node](../ops/BUILD.md#headless-mesh-node-pp-node)). `apps/node/` stays thin (main, bootstrap, env overlay, status HTTP); the node's lab tools (`pp-node-probe`, `pp-node-load`) live in `apps/node/src/app/node/tools/`, the app's probes (`pp-app-probe`, `pp-call-probe`) in `src/app/probes/`.

## Feature subfolders

Module map, dependency rules, and test placement: [`src/feature/README.md`](../../src/feature/README.md).

| Path | Contents |
|------|----------|
| `feature/settings/` | Settings apply logic (no conversations/gui deps) |
| `feature/delivery/` | Delivery's feature level (`pp_feature_delivery`, CR029 move 2b): `RelayAccess` — the backend's clients, My relays (`MyRelaysWorkflow`), the relays' identity pins, the push bindings (`PushDeviceCoordinator`); relays only: it asks the account's registrations through `AccountRegistrations` (CR029 2c); the profile session (`ProductStack`, in messaging's `SessionRuntimes`) owns it, the conversations hub borrows it and fills its ports. `DeliveryHost` — the outbox, the control lane, relay grants, recipients' relays, our relay inboxes' polls and the preferred relay's health; messaging's `MeshDeliveryOrchestrator` owns it and fills its ports (the transports, the receive pipeline, a send's outcome on its row). `PeerAccess` — reaching peers directly: the peer links behind the address-disclosure gate, direct chat and the account cards over them, the dial book (contacts, directory nodes, seeds, DHT answers, ranked for this device), the warm marks (`PeerWarmMarks`); the orchestrator owns it and fills its ports (an inbound envelope, an account's devices), and the hub decides whose endpoints go to it (CR018). `LinkStatus` — the status line's state from the OS network and our relay's polls; the session owns it, the hub borrows it and tells it |
| `feature/account/` | The account capability's workflows (`pp_feature_account`, CR029 move 2c): our own account (`OwnAccount`: our card, devices and linking, the locker and a restore, our profile — multi-device M021, M023, M027), the account locker (`AccountLockerWorkflow`), our profile icon (`OwnProfileIconSync`), the people we know (`KnownPeople`, which does not reach `OwnAccount`: contacts and the peers whose cards we hold, kept fresh — profiles from the directory, the contact page's Refresh, their photos, contact cards, the directory's lookup cards, where cards are asked) and its workflows (`ContactRefreshWorkflow`, `ContactCardExchange`, `ContactProfileRefresh`), the directory search (`PeopleSearch`, over `PeopleSearchSources`), the account's registrations with providers (`ProviderRegistrations`, profile-model PM014: today at our relays — the preferred relay's and our other relays' — answering delivery's `AccountRegistrations`); the profile session (`ProductStack`, in messaging's `SessionRuntimes`) owns them, the conversations hub borrows them and fills their ports |
| `feature/conversation/` | The conversation's feature level (`pp_feature_conversation`, CR029 move 3, step 3b): the groups' membership workflows — a group's membership (`GroupMembershipWorkflow`), invite links (`GroupInviteLinkWorkflow`, G021), a batch of invites (`GroupInviteBatch`); what they send and the inbox's notice go to messaging through `IGroupMembershipMessaging`, which the conversations hub fills (`HubGroupMembershipMessaging`, over the delivery orchestrator); the hub owns them. Admission (step 3c): who gets a relay grant (`RelayGrantPeers`, MR005; the grants are delivery's `RelayGrantCoordinator`) and the stranger hold (`StrangerHold`, B236). After a received membership control (step 3d): what the hub has the workflow send (`FollowUpMembershipAfterIngest`) |
| `feature/conversations/` | Conversations hub, chat on delivery (chat history and chat blobs over the mesh, `PeerTransports`, on delivery's `PeerAccess` links); what the app's profile session (`ProductStack`) owns and the hub borrows: the profile's stores and data objects (`ProfileData`) and the runtimes on each profile (`SessionRuntimes`); never includes calls / broadcast / call_media, and names none in its API (a participant's *live session*, a *wake for a participant*, CR029 move 2d) — the hub reports its lifecycle to its one listener (`HubLifecycleListener`: the session), which runs them, and brings the mesh up and down (the hub keeps attaching its own transports) |
| `feature/presenters/` | The app's headless presenters (`pp_feature_presenters`, CR019): `ChatPresenter`, `CallPresenter` and their text (`SessionListText`, `SessionMenu`, `GroupEventText`); only app/ and gui/ include them |
| `feature/product/` | `ProductStack` (`pp_feature_product`): the profile session (CR029 move 2a) — owns the profile's stores and data objects (`ProfileData`) and the runtimes that run on each profile (`SessionRuntimes`: our relays, the status line, the account's registrations, our own account, the people we know, the system-control registry, people's key stores and, per profile, the key resolver and the directory nicknames), which the hub borrows; owns the mesh (`ProductMesh`, built for the profile's role over `domain/node`, its mechanics, read by the hub as its `HubMeshOwner`), the session's mesh part (`SessionMesh`, step 2a-4: when the mesh comes up and goes down, the decisions on it, what calls borrow, the foreground's UDP socket check) with the mesh's glue only the app uses (`MeshConnectivityWiring`: the reach inputs, the hop policy and its feed; `MeshNetworkReaction`: the mesh's side of a network change; move 2d), the Brief LLM token's renewal (`BriefLlmTokenRenewal`, move 2d: the app's AI credential, renewed while messaging runs) and the hub (its messaging part), and runs the lifecycle (step 2a-3): the hub reports its points to the session (`HubLifecycleListener`), which runs its participants (`SessionParticipant`: calls, `CallsParticipant`, then broadcast, `BroadcastParticipant`) at each, in reverse on the way down; where messaging meets AI (`MessagingTools`) and the people picker (`MessagingPeoplePickerPorts`); only app/ and gui/ include it |
| `feature/live/` | Live's feature level (`pp_feature_live`, live-sessions S3, LS001): the live-session engine calls and broadcast compose — so far the session (`LiveSession`: the engine's start and stop, its one key ring, the participants' liveness clocks; calls' `CallMedia` holds one) and its handle on the media engine (`LiveEngineHandle`) over media's session port; a relay seat's data plane (`LiveFrameChannel`, on published views and closable send ports) and the seat itself (`LiveRelaySeat`: the attach, the frame reader, the subscriptions, the loss watch); a session's two paths (LS003 3), each asking the product's `ILivePolicy`: the pair path (`LivePairPath`: the connect sequence, its Diag lines `LiveConnectDiag`, the receive side, the key wait, the upgrade's, the standby's and the re-anchor's schedules, the TX-only escalation's once) and the relay path (`LiveRelayPath`: the migrate flight and its generation, the attach wait, the seat taken and kept and its recovery loop, the announce, the seat's streams, the participants' liveness step); this device's side of every session (`LiveDevice`: the media seat, the pair doorway `LiveDoorway`, the relay view; built by `ProductStack`, lent to calls); every part passive (LS006: no runner; the products' runners host the sessions they create), headless (LS005), naming no product; its test library `pp_live_testing` (`testing/`: the deterministic fake-network simulator, live-sessions S2) for live's, calls' and broadcast's tests |
| `feature/calls/` | Call session (`pp_feature_calls`); delivery via ports |
| `feature/broadcast/` | Live broadcast (`pp_feature_broadcast`): `BroadcastHub`, viewer / broadcaster workflows; `BroadcastServices` (the announce feed, publisher, notifications and ticket server on the mesh — `AmpPeerAnnounceTransport`, `AmpBroadcastTransport`); never includes calls / conversations (sibling, [media-client-layers L001](../../projects/media-client-layers/DECISIONS.md)) |
| `feature/ai/` | AgentSessions (one AgentSession per conversation) and AiTurnPool (threads for AI turns), AgentSession (the agent's runner), TurnExecutor (runs a plan's tools, people included), UI ports |

Feature module libraries stay acyclic. Conversations invoke AI through `AgentInboundPorts` (app-filled); `pp_feature_conversations` does not link `pp_feature_ai`. Calls invoke delivery through `CallDeliveryPorts` (hub-filled) and reach the conversation a call belongs to through its `ILiveSessionConversation` (CR029 move 5); `pp_feature_calls` does not include conversations:

```
settings
ai/tools → ai
calls
conversations → calls
```

Feature modules use domain modules directly (`conversations → domain/registration`; `product → domain/node`, for the mesh it builds for the profile's role; `calls → domain/transport`).

## GUI subfolders

Module map: [`src/gui/README.md`](../../src/gui/README.md).

| Path | Contents |
|------|----------|
| `gui/` | Shared presenters (settings, call, pin, emoji, badges, flow, …) |
| `gui/shell/` | ShellHost, mount, shell ports |
| `gui/contacts/` | Contacts + people-picker |
| `gui/chat/` | ChatController, its parts (AgentTurnController, ChatMenus, ChatPeerSheet) + screen helpers |

`pp_gui` links `pp_feature_*` (and lib/foundation as needed). Feature must not link or include `gui/`.

**The view library.** `pp_gui_view` holds the `src/gui/` sources whose include closure stays inside `gui/` and `lib/ui/` (gestures, layout, data models, pure rules) and links only the UI engine and the base; `pp_gui` links it. The sources are `PP_GUI_VIEW_SOURCES` in `src/gui/CMakeLists.txt`; the files stay where they are and keep their `gui/…` includes. Their tests live in `src/gui/tests/view/` and build as `pp_browser_gui_view_test`, without the feature layer: `cmake --build build --target pp_browser_gui_view_test`. Two checks keep the list honest: `pp_gui_view_closure_check` (links the whole archive with only its own libraries, so a source that needs `pp_gui` or a feature fails on every platform) and the `gui_view_includes` ctest (`scripts/check/check_gui_view_includes.py`; no include chain into `lib/`, `domain/`, `feature/`). A view file that now needs those layers moves back to `pp_gui`, and its view tests back to `src/gui/tests/`.

Cross-controller wiring (tool registration, tab ticks) lives in `src/app/`. Settings uses only `SettingsCommands` (declared in `feature/settings/`, bound on `SettingsController` from app) — no `BindMessaging`. Contacts/people-picker chat navigation uses injected `ChatSessionPorts` (filled from `ChatController` in app) without reversing the link graph.

## CMake targets

| Target | Layer |
|--------|-------|
| `pp_common` | common (FetchContent) |
| `pp_pbr_common` | common (in-tree) |
| `pp_foundation_*` | foundation modules under `src/foundation/` |
| `pp_foundation` | foundation aggregate (`INTERFACE`) |
| `pp_lib_*` | lib peers under `src/lib/` (or a capability folder's `src/lib/`) |
| `pp_<capability>_common` | a capability folder's `common/` sources (`pp_people_common`, `pp_delivery_common`, `pp_live_common`) |
| `pp_lib` | lib aggregate (`INTERFACE` in [`lib/CMakeLists.txt`](../../src/lib/CMakeLists.txt); peers for this build) |
| `pp_amp_l1` / `pp_amp_l2` / `pp_amp_l3` / `pp_amp_link` | Amp (FetchContent pp-cpp-amp) |
| `pp_base` | convenience product stack (`INTERFACE` = foundation + Amp + `pp_lib`) |
| `pp_feature_*` | feature — one static library per module folder |
| `pp_feature` | feature aggregate (`INTERFACE`) |
| `pp_gui` | gui layer aggregate (presenters + shell) |
| `pp-dude` | app executable (defined in [`src/app/CMakeLists.txt`](../../src/app/CMakeLists.txt)) |

Foundation/lib module tests compile to one executable per folder (e.g. `pp_browser_people_test`). Feature module tests use a `pp_browser_feature_<module>_test` prefix.

Fork product profiles: pp-cpp-ui `PpCppUi.cmake`. Shared `third_party` wiring: `cmake/dependencies.cmake` (this tree's), after pp-cpp-core's `cmake/PpCoreDependencies.cmake` (curl, zlib).

## Test placement

- Fork-level RmlUi tests live in pp-cpp-ui `rmlui/Tests/` and run in that repo’s CI (`PP_UI_BUILD_TESTS`), not under pp-browser ctest.
- Mesh tests live in pp-cpp-mesh (`tests/`, its CI); pp-browser's tests that drive the mesh use its harnesses (`pp_mesh_testing`, `mesh/testing/…`).
- Keep integration and environment-heavy **pp-browser** tests outside the fork when they span app layers; colocate module unit tests under the owning module’s `tests/` and `src/feature/.../tests/`.
- Place a test with the **highest layer it includes or links** (foundation/lib tests must not depend on `pp_feature`).
- Module `CMakeLists.txt` files add `tests/` subdirectories when `PP_BROWSER_BUILD_TESTS` is on.
- Tests in a capability folder are labelled `capability:<name>` (`ctest -L capability:people`), set by the folder.

## Includes

Include roots: `${CMAKE_SOURCE_DIR}/src`, and each capability folder's `src/` (public on its targets). Use
layer-prefixed paths, the same in either root:

```cpp
#include "common/ValueJson.h"
#include "foundation/data/Config.h"
#include "lib/people/ContactsStore.h"
#include "gui/chat/ChatController.h"
#include "app/Application.h"
```

Fork public APIs use their upstream include style (`<RmlUi/...>`, `<amp/...>`), with include roots from platform ui / Amp PUBLIC dirs; sibling libraries use their prefix (`"common/…"`, `"crypto/…"`, `"amp/…"`, `"mesh/…"`).

### Prefer include over forward declaration

When a type lives in a **legal dependency** (same layer / lower layer / allowed feature-module edge), **`#include` its header** rather than forward-declaring it. Forward declarations are for cycle-breaking and illegal upward edges — not the default for every pointer or reference member.

| Prefer `#include` when… | Prefer forward declare when… |
|-------------------------|------------------------------|
| The type is in a lower layer (`feature` → `lib`/`foundation`/`common`, `app` → …) | Including would create an **upward** or **cyclic** edge |
| The type is on an **allowed** same-layer / intra-feature edge | Incomplete type is enough **and** the include would force a forbidden module edge |
| You need the full definition for members, nested types, or `sizeof` | Breaking a temporary compile cycle while a ports/DTO extraction is planned |

Examples: feature/app headers that hold `SessionStore*` should `#include "foundation/data/SessionStore.h"`, not `class SessionStore;`. Do **not** forward-declare lower-layer types just to keep a header “lean.”

Still keep headers focused: avoid pulling unrelated heavy trees when a small `*Types.h` / ports header already exists (e.g. `SettingsCommands`, `ChatSessionPorts`).

### L4 protocols: `serve/` and `client/`

An Amp L4 protocol folder in pp-cpp-mesh (`l4/<protocol>/`, `dht/`, `discovery/`, `reachability/dial_back/`, `reachability/punch/`) keeps **shared wire types and pure decisions at its root** and splits the two ends of the protocol into sub-folders, so node-side code is easy to tell from the attaching side:

| Folder | Holds | Naming |
|--------|-------|--------|
| `<protocol>/` | Wire types, frame codecs, pure decision logic both ends use | `<Protocol>Types.h`, `<Protocol>Logic.*` |
| `<protocol>/serve/` | The side that answers inbound requests (what a node hosts) | `<Protocol>Server` (+ its state machines) |
| `<protocol>/client/` | The side that dials out and uses the service | `<Protocol>Client` (request / response), `<Protocol>ClientCoordinator` (session state), `I<Protocol>Client` / `Amp<Protocol>Client` (port + adapter) |
| `<protocol>/Amp<Protocol>` | Only when both ends share state — DHT record store, directory config, punch candidate addresses: a thin owner that composes the server and client | `AmpDhtProtocol`, `AmpDirectoryProtocol`, `AmpPunchCoordinator` |

Say **serve / server** for the answering side — not "host" (MeshHost, host sessions and `host_*` flags already mean other things). A client may use a co-located server directly (e.g. the media_relay local hop); the server never reaches into the client. Otherwise `MeshHost` owns the two ends directly (media_relay, circuit, dial-back). `call_media` is not split: both ends of a 1:1 media leg are peers running the same session.

### Free-function module names

Prefer a **topic / capability** filename (`AttachmentFetch`, `ShellLayout`, `ChatAttachmentPrepare`) over `*Util` / `*Helper` grab-bags. Keep `*Codec` / `*Json` / `*Cache` when that is the job. Rare `*Util` is OK for small pure shared bags (`CryptoUtil`). Place by layer ownership; merge only within one capability, never “one Utilities.cpp per folder.”

## Open layout work

Remaining moves and their history: [`projects/feature-layer-reorg/`](../../projects/feature-layer-reorg/) ([CURRENT_STATE](../../projects/feature-layer-reorg/CURRENT_STATE.md)).

## Related

- [TESTING.md](TESTING.md) — tiers mapped to these layers; push-down seams; where suite ledgers live
- [TEST_STRATEGY.md](../ops/TEST_STRATEGY.md) — purpose IDs, CI ladder, inventory
- [HARD_LAB.md](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/HARD_LAB.md) — Tier C forced-hop / impairment ladder (design)

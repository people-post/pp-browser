# Capability repos — decisions

Living ADRs. Promote durable layout rules into [SRC_LAYOUT.md](../../docs/architecture/SRC_LAYOUT.md) when they
ship; mark superseded here.

---

## CR001 — Capability repos apps pick, not one engine repo

**Date:** 2026-10-29  
**Status:** accepted; amended by CR005 (move only for a second app) and CR006 (one capabilities repo, a target
per capability, not a repo each), which CR027 supersedes (layered repos, each born on demand); its list amended by CR007 (AI stays in the app) and CR008 / CR009

**Context:** Messaging, calls and broadcast are about 83k of pp-browser's 179k source lines. One "engine" repo
for everything below the GUI would also carry most of `foundation`, `common`, `lib/people` and `lib/net`
(~900 include sites from the moved code), and every capability change would touch it.

**Decision:** Separate capability repos (identity, messaging, realtime, AI, node) on a thin shared base;
pp-browser and other apps pick the capabilities they need.

**Consequences:** A capability + UI change becomes a release plus a pin. Accepted, and contained by splitting
in-repo first (CR004).

## CR002 — Runtime core goes to pp-cpp-common

**Date:** 2026-10-29  
**Status:** accepted; done in pp-cpp-common v1.3.0 (2026-10-30) — DESIGN § Runtime core

**Context:** Every capability depends on the threading model (`AppRuntime`, owner threads, `OwnerOutbox`).
The core (~2.2k lines) already builds only on pp-cpp-common's executors, logger and metrics.

**Decision:** Move the runtime core into pp-cpp-common; app lifecycle, versions, branding and frame pacing
stay in apps. Owner threads become registered by apps and capabilities instead of a pp-browser enum.

## CR003 — Calls and broadcast are one repo ("realtime")

**Date:** 2026-10-29  
**Status:** accepted; amended by CR006 — "realtime" is the calls and broadcast targets of the one capabilities
repo, still with no cycle between them — and, with CR006 superseded, by CR027: realtime is one repo again when it
leaves; amended by CR020 (realtime rides delivery, not messaging)

**Context:** They share `lib/media`, have a cycle between them (broadcast → calls 7 include sites, calls → broadcast 2),
and broadcast alone is 5.6k lines.

**Decision:** One realtime repo. Revisit if broadcast grows a life of its own.

## CR004 — In-repo boundaries before repo moves; the app owns the version set

**Date:** 2026-10-29  
**Status:** accepted; amended by CR005 (a boundary that has held moves only when a second app needs it)

**Context:** A repo split is cheap to do and costly to live with when the boundary still moves. With many
repos, two capabilities can pin two versions of a third.

**Decision:** Each capability first becomes its own target set inside pp-browser behind a gated boundary
(no new upward edges); it moves only once that has held. Capability repos pin dependencies for their own
CI only; each app keeps one version list that wins.

## CR005 — Move a capability only when a second app needs it

**Date:** 2026-10-30  
**Status:** accepted

**Context:** On 2026-10-30 no other app uses any pp-browser capability: the ledger apps pick pp-cpp-common,
-crypto and -ui, pp-ledger picks pp-cpp-amp, and the VPN client does not exist yet. A repo move makes every
later change that crosses it a release plus a pin.

**Decision:** The in-repo work (P0–P3: the gate, the cuts, a thin base, a target set per capability) goes
ahead now. A capability leaves pp-browser only when a second app needs it. pp-node is the first such app: it
already ships on its own.

**Consequences:** P4 is demand-driven, not a schedule. Until then the targets and the gate give the same
boundaries at no release cost.

## CR006 — One capabilities repo, a target per capability

**Date:** 2026-10-30  
**Status:** superseded by [CR027](#cr027--layered-repos-each-born-on-demand-instead-of-one-capabilities-repo)
(layered repos, each born on demand); it superseded the repo-per-capability shape of CR001

**Context:** CR001 rejected one engine *target* that every app links whole. Separate repos per capability
fix that but cost one pin each, and two capabilities can pin two versions of a third.

**Decision:** Capabilities that leave pp-browser go to one repo, with a CMake target set per capability (and
options so a consumer builds only what it picks). An app fetches it once and links the targets it needs.

**Consequences:** One pin per app instead of five, and no version skew between capabilities. A consumer
fetches source it does not build. The capability order (DESIGN § Target) is enforced inside that repo by the
same gate.

## CR007 — AI stays in the app

**Date:** 2026-10-30  
**Status:** accepted

**Context:** The planner, prompts and RML generation (`lib/ai`, `feature/ai`) are bound to the shell's own UI
rules (`PromptBuilder`, the RML and RCSS profiles). Another app would not want them.

**Decision:** AI is part of the app, not a capability. Capabilities that need AI (messaging tools, structured
text) declare ports the app implements. Only generic tool / MCP plumbing may leave later, if an app asks.

## CR008 — Identity is people; the backend client is net; pricing is part of messaging

**Date:** 2026-10-30  
**Status:** accepted; amends DESIGN's identity (people + net + pricing); its "pricing is part of messaging" amended by CR020 (pricing and delivery sit below messaging and calls)

**Context:** The planned identity repo held three different things. People (keys, cards, contacts, devices,
the locker format) is identity. Net is the Brief backend client (registration, directory, blobs, push):
deployment-specific product code, against rule 1. Pricing is policy used by messaging (16 include sites)
and calls (5), and it needs messaging's thread and control types.

**Decision:** Identity = people (with `common/directory`). Net is its own capability above people. Pricing is
part of messaging.

## CR009 — Posts and content are one capability, below messaging

**Date:** 2026-10-30  
**Status:** accepted; amended by [CR029](#cr029--two-axes-audience-layers-and-planes-below-thin-products) (2026-11-28):
content is the records plane's, a capability of its own (`capabilities/content`) below messaging and posts; social is
posts

**Context:** `lib/posts` depends only on crypto; `lib/content` (the content store) is used by posts and by
messaging's attachments. Neither had a place in the plan.

**Decision:** "Social" = posts + content, above people and below messaging. Posts never depends on messaging
(social-posts S029 keeps notices off the messaging path).

## CR010 — Wire contracts and vectors in their own repo

**Date:** 2026-10-30  
**Status:** accepted; how and when in [CR025](#cr025--documentation-lives-with-what-it-describes-pp-specs-public-holds-shared-contracts-vectors-and-cross-repo-programs): the repo is pp-specs, created after release 1 (step 2)

**Context:** Formats now have a C++ and a TypeScript implementation each (posts in app-posts, the locker and
the KEM binding in app-static-api), and vectors are copied by hand ("copy the file again when pp-browser
regenerates it").

**Decision:** Specs and golden vectors for formats implemented in more than one language move to their own
repo, which both sides pin and test against. Independent of capability moves.

## CR011 — Layers inside, capabilities across; the gate covers tests

**Date:** 2026-10-30  
**Status:** accepted

**Decision:** Both axes hold. Layers ([SRC_LAYOUT](../../docs/architecture/SRC_LAYOUT.md)) still order code
inside every capability, and a capability's contract DTOs under `common/<capability>/` belong to it
(`common/chat`, `common/thread` → messaging; `common/directory` → people). Across capabilities the order of
DESIGN § Target holds, checked by `scripts/check/check_capability_edges.py`, tests included: a capability's
tests move with it.

## CR012 — Before any repo moves: pins, vendored deps, visibility

**Date:** 2026-10-30  
**Status:** accepted; the pin list, sibling mode and the vendored-deps manifest done in pp-browser (2026-11-23, notes
below); the shared home across repos waits for a second repo that builds the same code

**Decision:**
- **Pin tooling first:** one pin list per app and a local mode that builds sibling checkouts together exist
  before the capabilities repo does (pp-ledger-apps' `PpFetchPin.cmake` is the starting point).
- **One home for vendored third-party code:** it stays committed (never fetched at configure), in one shared
  place rather than a copy per repo.
- **Public under people-post**, like the pp-cpp-* repos.
- The runtime core can go to pp-cpp-common any time (P2); the hard lab and pp-node packaging go with node.

**Notes (done in pp-browser, 2026-11-23):**
- **One pin list:** [`cmake/PpPins.cmake`](../../cmake/PpPins.cmake), one `pp_pin(<repo> TAG <tag>)` per library (pp-cpp-common,
  -crypto, -amp, -mesh, -ui, pp-ledger), read once by the root `CMakeLists.txt`; pp-browser and pp-node, built from one
  tree, share it (a column says which needs which). `cmake/Pp<Lib>.cmake` keep each library's options and checks and
  hold no tag. The mechanism ([`cmake/PpFetchPin.cmake`](../../cmake/PpFetchPin.cmake): `pp_pin`,
  `pp_pin_make_available`, `pp_pin_source_dir`, and `pp_fetch_git_tag` as before) is what a repo with its own list —
  a capabilities repo, pp-ledger-apps' operator app — copies beside its own `PpPins.cmake`. Cache names are unchanged
  (`PP_CPP_MESH_GIT_TAG`, `…_SOURCE_DIR`, `…_GIT_REPOSITORY`), so existing build trees and overrides keep working; every
  pin has a `…_SOURCE_DIR` now (pp-cpp-crypto had none), and a missing one falls back to the tag with a warning for all.
- **Sibling mode:** `-DPP_SIBLINGS_DIR=..` builds every pin from `<dir>/<repo>` (a pin with none there is fetched, warned);
  a packaged build refuses it (PB-001). Any local checkout, sibling or `…_SOURCE_DIR`, is checked at configure: CMake
  warns when its HEAD is not the pinned tag, saying whether it is past the pin or lacks it. pp-cpp-ui's implicit
  `../pp-cpp-ui` (the only library picked up unasked) is gone: one switch for all; configure says so once when the
  checkout is there (a default taken, see CURRENT_STATE).
- **Vendored deps:** pp-browser has one home already, `third_party/`; [`UPSTREAM.json`](../../third_party/UPSTREAM.json)
  is now its manifest (path, version, licence, upstream, import for every entry — quirc, zlib, Asio and googletest were
  missing), and the import scripts keep the manifest's fields. No capability folder holds vendored code. Outside
  `third_party/`, SDL's Java glue (`android/…/org/libsdl/app/`, edited) stays where Gradle compiles it and is in the
  manifest; fonts are assets. What pp-browser uses straight from a library's vendored tree (pp-cpp-crypto's libsodium
  and BoringSSL, pp-cpp-ui's SDL3 and HarfBuzz headers) is listed in [`third_party/README.md`](../../third_party/README.md).
  Nothing moved, so the build is the same (a configure's compile commands and targets are identical to main's).
- **Not yet:** the shared home across repos (DESIGN § Open questions 3: pp-cpp-common or a repo of its own) — needed
  when a second repo builds the same vendored code, i.e. with the capabilities repo; its entries take this manifest's
  shape.

## CR013 — Lib peers follow the capability order

**Date:** 2026-10-31  
**Status:** accepted; amends [SRC_LAYOUT § lib](../../docs/architecture/SRC_LAYOUT.md) ("strict independence")

**Context:** `SRC_LAYOUT` banned every `lib/` → `lib/` include and link, from before the capability order
existed. With the order gated (CR011), that ban also forbade the dependencies the order describes: account
cards and the peer key stores are identity (CR008), but `lib/messaging` uses them, so they could not live in
`lib/people`. The only homes left were `common/` (blocked by their `foundation/crypto` use) or a people
folder in `foundation/` (against rule 1), and helpers that compose people with messaging types had to bend
their APIs to stay out of both.

**Decision:** A lib peer may include and link a peer of a **lower capability** (messaging → people,
net → people, calls → messaging…). Two peers of **one** capability (`lib/calls` / `lib/media`,
`lib/messaging` / `lib/pricing`) and edges against the order stay banned. The layer checks
(`check_base_includes.sh`, `check_base_public_libs.sh`) take the allowed pairs from
`check_capability_edges.py --lib-edges`, so the order has one home.

**Rationale:** The capability gate already gives every cross-capability include a direction and fails on the
wrong one; the lib-peer ban added nothing on those edges but forced code into the wrong capability. Within a
capability the ban still keeps engines single-purpose.

**First use:** people → messaging cut from 21 sites to 0 — cards, key stores and `DevicePeerIdFromKey` into
`lib/people`; the people + thread compositions (`PeerBriefRoute`, `PeerDisplayResolver`,
`DirectChatTargetFromContact`, `ModelFacingJson`, `LocalKeysFromIdentity`, `GroupInviteStanding`) into
`lib/messaging`; `PeerDisplaySources` into `feature/conversations`, `PeopleDiscoveryContactAdapt` into
`feature/ai`.


## CR014 — The composition layer: capabilities declare, `feature/product` composes

**Date:** 2026-11-01  
**Status:** draft; describes the pattern P1's cuts used (PR #443)

**Context:** Three of P1's hardest cuts ended in `feature/product`: the people picker's ports
(`MessagingPeoplePickerPorts`), messaging's AI tools (`MessagingTools`) and the mesh (`ProductMesh`, lent to
the conversations hub through `HubMeshOwner`). The smaller ones followed the same shape: `ChatPresenter`
takes the preview line's prose from its binder instead of naming AI's parser. The design names the
capabilities and the order but not the place where they meet.

**Decision:** Rule 7: a capability declares what it needs from a peer as a port or an owner interface, in its
own vocabulary (V048); the composition layer (`feature/product`, then `app/` and `gui/`) builds the peers and
wires them. A capability never constructs another capability's root (a hub, a mesh, a stack).

**Consequences:** `feature/product` is the app's composition root below the GUI, and in the capability map
it is the app's. A second app writes its own composition; it does not reuse `feature/product`.

## CR015 — P2 is gated like P1: the product's base is the apps'

**Date:** 2026-11-01  
**Status:** draft; implementation started

**Context:** P1 worked because the gate counted sites and the allowlist only shrank. P2 ("capabilities stop
reading `Config`, `UserPreferences`, `MeshRole`, platform hooks, `Tr()`") was a checklist with no count.
Mapped as a group, the product's base starts at 7 edges / 85 sites: messaging 52, calls 20, people 5,
base 3, node 2, net 2, broadcast 1. Seventeen of them are pricing DTOs that only sit in `foundation/data`.

**Decision:** `foundation/data`, `foundation/platform` and `foundation/i18n` form the gate group **product**
(rule 1: config and its format, data paths, platform hooks, user-facing text). It may include the base; only
the apps (`app`, `node_app`) may include it. Today's sites go in the allowlist, which only shrinks.

**Consequences:** P2 has a number. Misplaced DTOs leave first; the rest is ports and values the app passes in
(CR014). Platform mechanisms a capability truly needs (time, secure storage) move to the base with a narrow
interface rather than staying behind the product's.

**First mechanism moved (2026-11-01, Hongwei):** the per-OS TLS trust for curl leaves `foundation/platform` for
its own base module, `foundation/tls` (`pp_foundation_tls`).

**The hub and calls take values (2026-11-01):** the conversations hub takes `HubSettings` (the mesh slice, the
endpoints, the initiation floor, the app's data directory, the profile's policies) instead of `AppConfig`, the
session store and the preferences file; `feature/product/HubSettingsProjection` projects them. The phone rule is
a value (`ConversationsHub::Host`, `EffectiveMeshConfig` / `MeshRoleOf` in `common/MeshConfig.h`): the hub
publishes the mesh config as it applies on the device, and calls read that. The seed merge
(`EffectiveBootstrapPeers`) is pure on the normalized config the app hands over. The Brief LLM key rotation takes
the service's URL from the app.

**Platform mechanisms (2026-11-01):** pure or POSIX mechanisms into the base (`common/ImageMetadata`,
`foundation/diagnostics/OsPeakRss`); the push registrar's interface and registry into `common/` (the platform
implements it); the attachment cache's quarantine mark and video posters behind `lib/messaging/AttachmentPlatform`,
which `ProductStack` installs; the profile icon is prepared by the app and uploaded by the hub; the ring sound's path
is handed to `CallRingtone`; broadcast takes the phone flag as a value; `CallSystemUiBridge` is a presenter
(`feature/presenters`, CR019).

**Text (2026-11-01):** capabilities and the base ask for user-facing text by catalog key through a port in the base
(`common/Localized.h`: `Localized(key, args)`); the app's `LocalizationService` registers as its translator once
its catalogs load, and aliases the shared platform-tip key to its platform's. The catalogs and the text stay the
app's. Still a step short of the plan's "error codes, text in the app": capabilities name keys and some strings
(call statuses, thread previews, call rows) are rendered at write time. Turning those into codes the app renders is
per-surface follow-up work. The config-secrets store moved to `foundation/data` (the app's config). With these,
the gate's product edges are all cut.

**Codes where they pay (2026-11-01):** call history rows are codes now (`CallSummaryRow::Outcome` and the
duration; the GUI says the words). Kept on keys, on purpose: thread previews (stored as text when written — a
code would change what the store holds, and old rows are text), and call statuses / errors (strings through
`SetMediaActivity` / `SetLastMediaError` and `CallMediaErrorText`'s mapping of raw errors; codes there are a
redesign of the call error path). With no capability depending on the app's i18n, the port is the boundary.

## CR016 — The gate covers links, not only includes

**Date:** 2026-11-01  
**Status:** draft; implementation started

**Context:** The include gate missed stale links: `pp_feature_conversations` linked `pp_lib_calls` and
`pp_lib_media` with no include left, and `pp_domain_peers` linked `pp_lib_messaging` until PR #443. A repo
split follows the link graph, so a link against the order is the same defect as an include.

**Decision:** `check_capability_edges.py` also reads the libraries the CMake files declare
(`pp_browser_add_*_library(... PUBLIC_LIBS ...)` and `target_link_libraries`), maps each target to its
folder's capability, and fails on a link against the order the same way it fails on an include.

## CR017 — pp-node is an app; the node capability is `domain/node`

**Date:** 2026-11-01  
**Status:** draft; implementation started

**Context:** The map put `app/node` (pp-node's main, bootstrap, status HTTP) in the node capability, so node
counted the config reads an app is meant to make: 9 of node's files read `Config`, most of them pp-node's.

**Decision:** `app/node` is its own group, **node_app**: an app that may include the product's base and the
capabilities it picks (people, net, node), and nothing above them. The node capability is `domain/node`.

## CR018 — The hub's shell thins before messaging can move

**Date:** 2026-11-01  
**Status:** draft; implementation started

**Context:** With every edge cut, the unit a second app would reuse is still `ConversationsHub`: ~3.5k
lines tied to `AppConfig`. It builds its own backend clients from URLs and runs mesh glue no messaging needs:
LAN mDNS, the OS network monitor, the address-disclosure policy, seed-reservation renewal, the mesh
directory cache.

**Decision:** The hub keeps messaging (stores, workflows, delivery, participants). The mesh glue joins the
mesh's owner (`ProductMesh`), which tells the hub what it needs through `HubMeshOwner`; the backend clients are
built by the composition (net's factory) and handed to the hub. Step by step, one concern per change.

**Step 1 (2026-11-01):** the OS network monitor is the mesh owner's: `HubMeshOwner::WatchNetwork` /
`StopWatchingNetwork`, called where the hub started and stopped its monitor (timing unchanged); the network's
value types (`NetworkTransport`, `NetworkState`, `NetworkChange`) are the base's (`common/NetworkChange.h`), so
the hub, `HubParticipant` and the calls stack no longer include the platform's monitor.

**Step 2 (2026-11-01):** LAN mDNS is the mesh owner's: `StartLanDiscovery` / `AdvertiseOnLan` /
`StopLanDiscovery`. The hub keeps the decisions — which discovered peers are contacts (their endpoints go to
delivery), and whether to announce at all (the node role, or a call on a phone).

**Step 3 (2026-11-01):** the mesh directory cache is the mesh owner's (`StartDirectoryCache` with the hub's
directory client and the config; its disk path from the app's data directory). The hub reads the nodes and is told
when they change. A fetch with no directory configured now fails and keeps the last nodes instead of clearing
them. The seed-reservation renewal stays with the hub's `MeshConnectivity` (the neutral mesh object participants
borrow) and moves when that does.

**Step 5 (2026-11-01):** the neutral mesh objects — `MeshConnectivity`, `MeshMediaRelay`, the hop policy feed —
and the seed-reservation renewal are the mesh owner's. The hub tells it where the mesh is in its life
(`SetMeshInputs`, `WireMeshObjects`, `DetachMeshObjects`, `BeginMeshStop` / `DropMediaRelayClient` /
`EndMeshStop`, `RefreshMeshView`, `StayReachable`, `ClearMeshObjects`), in the order it used to run them itself, and
reaches peers through `Connectivity()`. Calls and broadcast get the objects from `ProductMesh`, not the hub; the
hub names no media relay.

**Step 4 (2026-11-01):** the backend's clients are a delivery-level set (`lib/delivery/BackendClientSet`: the
relay's message and push-device clients, client compat, the directory, registration, blobs, the locker), built
from the config's endpoints, kept while an endpoint is unchanged, signing with the profile's identity. The
platform's default endpoints are the app's: `ProductStack` hands them to the hub (`SetBackendDefaults`).

**Step 6 (2026-11-30, CR029 move 2a step 2a-4):** the rest of the mesh's glue left the hub. Its mechanics are
`ProductMesh`'s (the published config and the address-disclosure gate, the relays' admission, reachability with its probe
and banner, the LAN announcement, the io lane's link count and turn guards, the mesh's side of a network change); the
sequencing is the profile session's (`SessionMesh`: the bring-up, the stop — the calls + mesh stop order — the capability
refresh, the participants' mesh hooks), in the hub's old order; the decisions sit with their data (who may learn our
address and which LAN peers are contacts: the session's profile; whether to announce or keep a phone's listen: the role
and the participants). The hub says where messaging is (`HubLifecycleListener`), attaches and detaches its transports,
and reads the mesh through `HubMeshOwner`. With this the hub's shell holds no mesh glue.

**Step 7 (2026-11-30, CR029 move 2d):** what step 6 left: the foreground's UDP socket check (the session's mesh part, at
the hub's foreground point) and the reach and network-change helpers (`MeshConnectivityWiring`, `MeshNetworkReaction`,
now `feature/product`'s; the hub's include of the first was unused since step 6).

## CR019 — Presenters are the app's

**Date:** 2026-11-01  
**Status:** accepted (Hongwei, 2026-11-01); implementation started

**Context:** `ChatPresenter` (the chats list's order, unread, pin, mute, archive and its buttons) and parts of
`InboxController` sit in messaging. They are UI decisions shaped like `CallPresenter`; they are why messaging
had to take the preview line's prose from its binder. Another app would bring its own list.

**Decision:** Presenters move to the app side (`gui/` or a presenter folder the app owns);
messaging exposes the facade they read. Calls' presenter follows the same rule.

**Done (2026-11-01):** `feature/presenters` (`pp_feature_presenters`, mapped to the app) holds `ChatPresenter`,
`CallPresenter` and the chats list's text (`SessionListText`, `SessionMenu`, `GroupEventText`) with their tests; no
feature module includes it (`check_feature_includes.sh`). `GroupMentions` stays messaging's (the facade uses it).

## CR020 — Secure delivery below messaging and realtime

**Date:** 2026-11-01  
**Status:** accepted (Hongwei, 2026-11-01); amends CR003 / CR008's split; implementation started; amended by
[CR029](#cr029--two-axes-audience-layers-and-planes-below-thin-products) move 3 (2026-11-30): the threads and their store
ports (and, in its later steps, membership, thread-bound keys and admission) are the conversation's, above delivery;
the pairwise sessions, device pairs included, and the records delivery carries stay delivery's

**Context:** Calls include messaging at 26 sites and broadcast at 8, all narrow: thread record types and the
store port (call history), `SendRelayOptions`, the pairwise PSK session store, pairwise fanout, system
controls, the E2E public session logic, `IDirectMessageClient`. What realtime rides is sessions, envelopes, the
control lane and the outbox — not chat threads, groups or the inbox.

**Decision:** A **delivery** capability under both messaging and realtime: pairwise sessions,
envelopes and their signing, the control lane, the outbox, the relay and Amp transports. Chat (threads,
groups, inbox, attachments, pricing) stays messaging. Call history reaches the thread store through a port.

**Consequences:** An app could take secure delivery without chat (a VPN client's control channel, pp-node
services). Costs a re-map and a few seams; worth settling before anything moves, since it changes what the
first capabilities repo holds.

**First cut (2026-11-01):** the gate maps **delivery** (`lib/delivery`, `common/chat`, `common/thread`,
`domain/delivery`) and **pricing** (`lib/pricing`, its own capability, since calls bill too) below messaging
and calls; calls and broadcast may no longer include messaging, and include it nowhere. Moved into
`lib/delivery`: the PSK and E2E-public session logic and stores, envelope signing and the wire / payload
codecs, the control lane's envelopes, `OutboundMessage`, `DeliveryNotice`, `PeerRequestAuth`,
`PeerBriefRoute`, `DirectChatTargetFromContact`, `TextSpans`, `ReactionTypes`, the relay's message client and
ports with their mocks, `LocalKeys`. Up into messaging: `PeerTransports` and the chat history transport
(`feature/conversations`), `AttachmentDownloadPolicy`; `PeopleDiscoveryBlocks` to `common/directory`.
`ControlLane` takes the direct-chat client as a getter, `PeerRouteBook` the sender's verification as a bool.
Tests that round-trip through messaging's SQLite store stay messaging's.

## CR021 — pp-browser's crypto formats are delivery's; pp-cpp-crypto takes only generic pieces

**Date:** 2026-11-01  
**Status:** accepted (Hongwei, 2026-11-01); amends P2's "crypto additions into pp-cpp-crypto"

**Context:** P2 planned to move "the crypto capabilities add" — message and attachment ciphers, the PSK session
store — into pp-cpp-crypto. Most of it is pp-browser's wire format (payload encoding, AAD, HKDF info strings, PSK
bundles, the KEM binding domain, `account:` IDs); pp-cpp-crypto's own rule keeps product wire formats in the apps,
and the ledger apps share it. Since CR020 those message formats are what the delivery capability defines.

**Decision:** pp-cpp-crypto takes the generic pieces only: base64url, BLAKE2b-256 and `ReplayWindow` (v1.1.0);
`foundation/crypto/CryptoUtil.h` names pp-cpp-crypto's helpers. The message formats move to `lib/delivery`
(`SessionKeyDeriver`, `CanonicalAad`, `PskBundleCodec`, `PskFingerprint`, `AutoKeyEstablishment`, `IPskSessionStore`,
`AttachmentContentCipher`) and `MediaKeyWrap` to `lib/calls`. The AEAD blob both messages and the at-rest store use
(`MessageCipher`, `EncryptedPayload`) stays in the base, with the identity formats people uses (`HybridKem`,
`KemKeyBinding`, `MlDsa`'s `account:` ID, recovery) and the profile's at-rest crypto (vault, PIN, `FileCipher`).


## CR022 — Capabilities move into `capabilities/<name>/` before any repo split

**Date:** 2026-11-01  
**Status:** accepted (Hongwei, 2026-11-01); implemented 2026-11-01 — all nine folders; current state in
[SRC_LAYOUT § Capability folders](../../docs/architecture/SRC_LAYOUT.md#capability-folders)

**Context:** P0–P2 made the capabilities clean in place, but they are still paths scattered under `src/`, held apart
by a script. Moving one into a repo (CR005 / CR006) would be a large change in one step, and pp-browser's CI runs
every capability's unit tests on every PR whatever it touched. `third_party/` was considered and rejected: it means
external code nobody edits, which the checks, formatting and lint skip.

**Decision:**
- Each capability gets a top-level folder, `capabilities/<name>/`, whose `src/` mirrors the tree it came from
  (`capabilities/people/src/lib/people/…`), so include paths do not change. Its `CMakeLists.txt` adds that `src/`
  as an include root of its own targets and is added from `src/CMakeLists.txt` before the libs that use it.
- The capability gate reads every capability folder too, and fails when a folder holds another capability's paths.
  Once every capability has moved out of `src/`, a capability's targets see only the include roots below it, and the
  compiler enforces the order as well.
- A capability's tests carry the CTest label `capability:<name>` (set once by the folder). CI's changes filter has an
  output per moved capability that is true when the folder or anything below it changes (the base, `cmake/`,
  `third_party/`); a PR whose filter is false skips those tests (`ctest -LE`). Pushes to develop and main run every
  test.
- A later split of a capability into the capabilities repo is a `git subtree split capabilities/<name>`.

**Order:** people, net, social, delivery, pricing, messaging, calls, broadcast, node — one change each, as in P1.

**Notes (implementation):**
- Feature modules linked the app's bundles (`pp_base`; their tests `pp_feature`) through the feature helper, which the
  gate, reading named links, did not see. In a capability folder they link only what they name (Hongwei chose this
  over moving them as they were). It surfaced one hidden edge, the hub's `SDL_GetTicks`, now `steady_clock`.
- `src/` stays an include root of every target, so an app path still compiles in a capability; the gate stops it.
  Capability roots come only through links, so the compiler stops a capability including one above or beside it.

## CR023 — Calls becomes repo-ready first

**Date:** 2026-11-02  
**Status:** accepted (Hongwei, 2026-11-02); done (steps 4–5 on 2026-11-23, below). Step 2 amended (2026-11-02, below): voice messages go to messaging's `lib/voice`, the engine is renamed `MediaEngine`

**Context:** Every capability has its folder (CR022), but none yet behaves like a repo of its own: building,
testing and documenting itself with only what is below it. Calls is the first to try (measured 2026-11-02):
its includes are clean (people, delivery, pricing, the base, pp-cpp-*), but 18 of its composed tests lived in
the app's `feature/product/tests`, `lib/media` mixed four owners (devices, the call engine, voice messages, QR
scanning), it reached three app concepts in `foundation/runtime` (branding, lifecycle, `ProductOwners`), it
called the app's Android activity by method name, and `src/` (the app) stays an include root of its targets.

**Decision:** calls is made repo-ready in steps, one PR each:
1. Calls owns its tests: the call tests move into the calls folder, with delivery's in-memory stores in place
   of messaging's SQLite ones (CR024); tests that check the app's wording stay with the app.
2. `lib/media` splits by owner: devices and codecs into a `media` capability below calls (broadcast and voice
   messages use it too), voice messages to the app's messaging side, QR scanning to the app's scan feature.
3. The base gets its own folder, so `src/` stops being an include root of capabilities; calls takes branding,
   lifecycle and owners as values or ports.
4. A standalone build of calls with what is below it, and a CI job that builds and tests only that.
5. A host contract (audio route, call system UI, the Android hooks) as ports the app fills; calls gets a README
   and `docs/` (CALLS.md and its wire schemas).

Namespaces and an `include/` split wait for an actual repo split (CR022).

**Step 2, as done (2026-11-02):**
- **`media`** (`capabilities/media`, on the base only): devices (`MediaDeviceArbiter`, the SDL3 backend, the OS
  audio session), hardware codecs (`GuardedVideoCodec` over the platform's), and the engine — renamed
  `CallMediaEngine` → **`MediaEngine`**, since broadcast runs on it too (Hongwei). Its `common/media_engine` holds
  what the engine reports and is told (`MediaEngineHealth`, `MediaTargets`), headers only (`pp_media_common`).
- Three calls concepts the engine reached are cut: it applies neutral **`MediaTargets`** (calls' `CallMediaAdaptation`,
  now in `lib/calls`, turns its V024 decision into them and answers "may the camera go on" from the engine's path
  pressure and uplink quote); the ringback's hold on the phone's audio session is a **tone hold** in
  `CallAudioSession` that the engine waits for; its health type is media's.
- **Voice messages → messaging's `lib/voice`** (`pp_lib_voice`), not the app (amends the decision; Hongwei): they
  are a messaging idea, and messaging may sit on media.
- **QR scanning → the app's `lib/scan`** (`pp_lib_scan`); **the call's sounds → calls' `lib/call_audio`**
  (`pp_lib_call_audio`), so `pp_lib_calls` stays pure logic without SDL.
- The gate's map, CI's path filters (`media`, and calls / broadcast / messaging on it) and the test labels follow.

**Step 3, as done (2026-11-02):**
- **The base has its folder:** `capabilities/base/src/` (`common/` except the app's `common/ui`; foundation's
  runtime, TLS, error, diagnostics, crypto, identity), with its own label and CI filter. `src/foundation/` keeps
  the product's base (`data`, `platform`, `i18n` and the new `product`).
- **`src/` is no include root of a capability:** the helpers give a capability's targets its own `src/` only
  (`pp_browser_own_include_root`); everything else comes by link. All capability sources compile so: the compiler
  now holds what the gate checks.
- **App concepts became values:** calls names its owner thread (`common/media/MediaSessionsOwner.h`) and the app
  registers it (`feature/product/ProductOwners`); the product's name and version are the product's
  (`foundation/product`): the crash dump takes a `CrashIdentity`, text gets `product.name` / `{product}` from the
  app's translator, net's upgrade fallback is passed in. `AppLifecycle`, background activity / sync and diagnostics
  stay base mechanisms.

**Steps 4–5, as done (2026-11-23):**
- **Standalone build:** `capabilities/CMakeLists.txt` is a root of its own (what the capabilities repo's root will be,
  CR006): `-DPP_CAPABILITIES=calls` adds calls and the folders below it (base, people, net, delivery, pricing, media)
  with the pin list's libraries (CR012) and `third_party/`, no app. Its table of what each capability builds on is
  the gate's `ALLOWED` (`check_capability_edges.py` fails when they differ); a target that links a `pp_*` name the
  configure does not define — one above — fails configure; `pp_capability_<name>_tests` builds one capability's tests.
  The cmake helpers find the repo from their own place (`PP_BROWSER_ROOT`), not `CMAKE_SOURCE_DIR`. Every capability
  file compiles with the same command as in the app's configure, so the app's compiler cache serves it — which needed
  net to stop handing the product's version to everything above it (unused there; the app's `AppVersion.h` takes it
  from `pp_foundation_product` only, as its guard intends).
- **CI:** `build.yml`'s `capabilities` job (Linux, Release, the build job's ccache restored) builds calls' tests
  standalone and runs `capability:calls`, on pushes and on every PR whose `calls_standalone` filter (calls' filter plus
  the standalone root) matched; `required` waits for it.
- **Host contract:** [capabilities/calls/README.md](../../capabilities/calls/README.md) — the ports an app fills: the
  stores, `CallStackDeps` (threads, contacts, account, billing, delivery, the mesh objects), the owner thread, text by
  key, the UI backend and the ring's ports, and the platform through media. Of the three CR023 named: the **call system
  UI** (CallKit, the Android call notification) was already the app's (`foundation/platform`, the presenters), telling
  media's session who owns the audio; the **audio route** is media's session, driven by the app's speaker button; the
  **Android hooks** — media called five of the app's activity methods by name and defined two JNI callbacks named after
  its class — are now `MediaHost` (`lib/media/MediaHost.h`) and `AudioSession::NotifyHostCallAudioFocus` /
  `NotifyHostResumed`, which the app fills and calls from `src/app/MediaHost_Android.cpp` (installed in `main`). Media
  still reaches the OS through SDL's activity (permissions, display rotation), but no app code.
- **Docs:** calls' `docs/README.md` indexes CALLS.md and its wire schemas where they are: CR025 (later than this
  decision) keeps a capability's docs in place until it leaves, and the shared schemas go to pp-specs.

## CR024 — Capabilities own ideas; the app owns the database

**Date:** 2026-11-02  
**Status:** accepted (Hongwei, 2026-11-02); done (stages 1–4) — the rule is in [SRC_LAYOUT § Capability folders](../../docs/architecture/SRC_LAYOUT.md#capability-folders)

**Context:** Moving calls' tests out of the app (CR023 step 1) showed delivery's PSK store writing into
`chat_targets`, a table only messaging's schema creates: delivery could not keep a session key without
messaging's store having opened the database first. The gate does not see it — it is a table name in SQL, not
an include. Each capability also carried at-rest encryption (the profile DEK) inside its SQLite stores.

**Decision:**
- A capability ships its records, its logic and the ports it needs to keep them, and an in-memory implementation
  for tests — no SQL. The app owns the database file, every schema and migration, at-rest encryption, and the
  SQLite implementations of the capabilities' ports, in one storage module (`src/lib/storage`).
- Logic stays in the capability above a thin port: delivery's `IPeerSessionStore` keeps `Load` / `List` / `Save`
  / `AllocateSenderSeq` (atomic) as the port, and resolving an epoch's key, verifying, exporting and importing a
  key bundle on top of them, in delivery.
- Delivery's session idea is renamed for what it is: `ChatTargetKey` / `PskSessionRecord` / `IPskSessionStore`
  become `PeerSessionKey` / `PeerSessionRecord` / `IPeerSessionStore` (the key moves from `foundation/crypto` into
  delivery). The SQL table keeps its name, `chat_targets`: a stored name, which a rename would only migrate (Hongwei,
  2026-11-02; a rename shipped briefly in stage 2b and was undone before it left the branch).

**Stages:**
1. Delivery's ideas: the rename; the thin port with delivery's logic on top; a port for the control lane's seen
   ids; one in-memory store for delivery's ports (`InMemoryDeliveryStore`: the threads and the peer sessions over
   shared rows, as in SQLite) and in-memory seen ids. Calls takes the ports, and its tests run in memory.
2. Storage, in two commits. (a) Messaging's stores become ports in place — `IGroupRosterStore`,
   `IThreadLocalPrefsStore`, `IThreadMentionsStore` — with in-memory implementations (`lib/messaging/testing`; the
   roster shares each group's send target with `InMemoryDeliveryStore`, as SQLite's roster and thread store share
   `group_targets`) and a contract test that runs every case on both. (b) `src/lib/storage` takes the SQLite side
   together — the profile database and its schema, the thread store, rosters, thread prefs, mentions, the
   peer-session and control-lane stores (they share rows, so they move as one) — handed to the hub by the app.
   Messaging's SQLite tests go with them; its logic tests run in memory.
3. Calls: `CallSessionStore` and `CallMediaKeyStore` become ports with in-memory implementations; the SQLite ones
   move to storage (calls drops its at-rest crypto includes).
4. People and social: `PeerCardStore`, `PostStore` and `ObjectIndex` the same way.

**Notes (stage 4, content):** `CasStore` was opened by path wherever it was used (about ten places, each reopening
the index). It is now one per profile, built by the hub on an `IObjectIndex` from the app
(`ConversationsHub::SetContentStorage`, not `ProfileStores`: messaging's lib stays off content, C012) and lent as a
`shared_ptr` to the attachment workflow, the blob transport and Me → Storage. The blocks and their encryption stay
content's: they are the format, not a database. The blob port lost `SetProfileId`; the transport now gets the store
from `PeerTransports`, which keeps it across a re-attach (the id was lost on one before).

**Notes (stage 1):** the hub's two accessors for the session store became one, `PeerSessions()` (the port).

## CR025 — Documentation lives with what it describes; pp-specs (public) holds shared contracts, vectors and cross-repo programs

**Date:** 2026-11-23  
**Status:** accepted (Hongwei, 2026-11-23); step 1 done; step 2 after release 1; step 3 when a second app needs a
capability. Gives CR010 its how and when. Amended by [CR026](#cr026--pp-cpp-amp-takes-the-stacks-design-and-the-contracts-it-alone-implements) (pp-cpp-amp and pp-cpp-mesh take the contracts only
they implement, and adp's library half, ahead of step 2). The map: [docs/README.md § Where docs live](../../docs/README.md#where-docs-live)

**Context:** pp-browser holds most of the organisation's documentation, not only the app's: the design history of
libraries that left with their code (pp-cpp-amp, pp-cpp-mesh) but whose projects stayed here, contracts the relay
and other repos implement too, programs that span the app, the relay and its deployment, and the vector files other
repos copy byte for byte (the relay keeps nine copies). Other repos link here by path (pp-relay-apis alone, in over 70 files).
CR010 (2026-10-30) put contracts and vectors in a repo of their own, but said neither how nor when.

**Decision:**

*Rules:*
1. A doc lives with what it describes: the repo of the code, or of the contract.
2. Anything that spans repos has exactly one neutral home; everything else links there.
3. Decision ids never change: RC020 stays RC020 wherever its file lives. Code cites ids, not paths.

*Homes:*
- **pp-specs** (new, public; created after release 1, not now): contracts implemented by more than one repo; every
  `*_vectors.json`, tagged, which the implementations pin instead of keeping copies; and the cross-repo programs
  (release-compatibility, multi-relay, support-chat, push-notifications, relay-blob-upload, capability-repos).
- **Each code repo** keeps its own architecture, ops, API and design history. pp-cpp-mesh and pp-cpp-amp take their
  library projects; pp-relay-apis keeps its server designs; the infrastructure repositories take node monitoring's
  and the programs' infrastructure halves. pp-browser keeps the app's architecture, ops and UI, its app-local
  contracts (DATA_LAYOUT, AT_REST_ENCRYPTION) and its app-only projects.
- **pp-plan** (private, tied to the organisation's project board #3): roadmap, priorities and to-dos only, nothing
  technical. Whatever code relies on stays public.
- **Each `capabilities/<name>/`** gets a `docs/`, so its docs move with its code when it leaves (CR005, CR006).
- **Finished projects** go to [`projects/_archive/`](../_archive/README.md), kept because their ids are cited.

*Public and private:* specs and designs are public; plans and infrastructure details are private, as #720 drew the
line for the relay's deployment ([AGENTS.md § Documentation authority](../../AGENTS.md#documentation-authority),
`scripts/check/check_private_infra.sh`).

*Steps:*
1. **Now:** this decision and the map; finished projects into `projects/_archive/`; library projects copied into
   their library with a one-line stub per moved file here (stubs keep every old link working; inside one repo links
   are fixed instead); a `docs/README.md` in every capability folder. No contract, vector file or cross-repo
   program moves.
2. **After release 1:** create pp-specs; move the shared contracts, the vector files and the cross-repo programs
   there, with stubs; pp-browser and pp-relay-apis pin a pp-specs tag instead of copying vectors. Not earlier:
   release 1 freezes pins and paths ([release-compatibility](../release-compatibility/)).
3. **When a second app needs a capability** (CR005): its `capabilities/<name>/docs/` moves with its code.

**Consequences:** CR010's open questions ([DESIGN § Open questions](DESIGN.md#open-questions) 2) are answered: the
repo is pp-specs, a spec and its vectors per format, tagged and pinned; it is created in step 2. A link across repos
is an absolute URL to `main`; a moved file leaves a stub that names its new home.

**Notes (step 1, 2026-11-23):**
- Archived: at-rest-crypto, libp2p-pq-transport, liquid-glass, node-monitoring, thread-ownership. relay-blob-upload is
  finished too but is a cross-repo program: it moves in step 2.
- **media-hop-reachability → pp-cpp-mesh** (`docs/projects/media-hop-reachability/`): the in-stack dialability
  program (address book, punch, circuit, rendezvous); the app side is consume notes.
- **Left here, spanning the app and the libraries:** adp (the Amp stack's design, but also the app's cutover to it,
  D5–D10, and app composition and L4 decisions: A020, A021, A023, A028) and p2p-mesh (the product's mesh policy:
  roles, capabilities, relay pricing and scope, pp-node packaging). libp2p-pq-transport described the retired libp2p
  fork and the app's identity, so it has no library home and was archived here.
- **adp's library half → pp-cpp-amp, and MESH_DIRECTORY_AMP → pp-cpp-mesh** (2026-11-23, [CR026](#cr026--pp-cpp-amp-takes-the-stacks-design-and-the-contracts-it-alone-implements)).

## CR026 — pp-cpp-amp takes the stack's design and the contracts it alone implements

**Date:** 2026-11-23  
**Status:** accepted (Hongwei, 2026-11-23); done. Amends [CR025](#cr025--documentation-lives-with-what-it-describes-pp-specs-public-holds-shared-contracts-vectors-and-cross-repo-programs)
(step 1 moved no contract; its notes left adp here whole)

**Context:** After step 1 a reader of pp-cpp-amp alone could not learn its protocol, why it is so, or how it is tested:
the wire, session and channel contracts, the stack's big picture, its design decisions and its test matrices were all
in pp-browser (`docs/contracts/`, `projects/adp/`), though the library is their only implementer.

**Decision:** A contract one library alone implements moves to that library now (rule 1), not in step 2; so does a
project's library half when the project spans the app and the library. Same mechanics as step 1: a header line in each
copy, a one-line stub here per moved file, ids and headings unchanged.
- **To pp-cpp-amp:** ADP, AMP-SESSION and AMP-CHANNEL's L3 sections (`docs/contracts/`); adp's STACK (merged into
  amp's `docs/STACK.md`), DESIGN, the test matrices (`docs/testing/`), the transport's decisions (A001–A005, A007,
  A012–A016, A018, A019, A024–A027, A029, in `docs/DECISIONS.md`) and the library's open items (`docs/STATUS.md`).
- **To pp-cpp-mesh:** MESH_DIRECTORY_AMP (`docs/contracts/`).
- **Stay here:** adp's app half (the cutover, CALL_MEDIA_CIRCUIT, EXTRACTION_READINESS, and the decisions on the app's
  use of the stack: A006, A008–A011, A017, A020–A023, A028); in [AMP-CHANNEL](../../docs/contracts/AMP-CHANNEL.md) the
  protocols that run on channels (the `protocol_id` map, the call-media bundle, pp-cpp-mesh's circuit tunnel
  requests), beside L4_PROTOCOL_KINDS and MEDIA_CHANNELS; AMP-LINK-ERRORS, which pp-cpp-mesh mirrors
  (`IChatPeerLinks::Err`), so two repos implement it (step 2); CODED_FAILURE (step 2).

A moved decision keeps its heading in [adp DECISIONS](../adp/DECISIONS.md), with one line pointing at its new place,
so `#a0xx-…` anchors still resolve; a moved AMP-CHANNEL section does the same at the end of that file.

## CR027 — Layered repos, each born on demand, instead of one capabilities repo

**Date:** 2026-11-27  
**Status:** accepted (Hongwei, 2026-11-27: one capabilities repo would grow too big; the names pp-cpp-core and,
for the node, pp-node); supersedes CR006

**Context:** CR006 put every capability that leaves pp-browser into one repo, to avoid a pin per capability and two
capabilities pinning two versions of a third. Over time that repo would hold everything below the GUI: pp-browser
again under another name. Version skew is solved another way since: the app's pin list owns every version (CR004,
CR012; pp-browser builds pp-cpp-mesh against its own pp-cpp-common pin, not the mesh's). What is left of the cost of
more repos is a pin each and a release whenever a change crosses one.

**Decision:** Capabilities that leave pp-browser go into a few repos cut along the capability order, the way the
pp-cpp-* libraries already are, each created only when a second app needs what it holds (CR005). Two rules keep each
small:

1. **A capability lives in the lowest repo all its users already pin**, never in a repo its users do not otherwise
   need.
2. **A repo splits where its capabilities' users stop overlapping:** two groups used by different apps become two
   repos.

Cut where changes rarely cross: what changes rarely sits low, what changes often stays with its app. The first two:

| Repo | Holds | Used by |
|------|-------|---------|
| **pp-cpp-core** | base, the apps' shared product base (CR028), people, net, node | pp-browser, pp-node (the repo), pp-ledger-apps' operator app (base, people, net) |
| **pp-node** (the repo) | the pp-node app (both builds, its packaging and release) and the add-on services only pp-node-plus links (relay; files later) | its own two builds |

`node` goes low because the desktop app runs node services too (its mesh as a node); the add-ons go with their only
user, and so does the ledger role (2026-11-27, Hongwei): its own capability, `ledger`, in the pp-node repo, so
pp-cpp-core needs no pp-ledger. Everything else (social, delivery, pricing, media, messaging, calls, broadcast, the GUI) stays in pp-browser
until a second app needs some of it; realtime (calls and broadcast) then leaves as one repo (CR003).

**Consequences:** pp-browser and the pp-node repo each pin pp-cpp-core, one pin more than one repo would cost; a change
spanning pp-cpp-core and an app is a release and a pin. The gate, the standalone build (`capabilities/CMakeLists.txt`,
CR023) and the capability order hold inside each repo as they do here. Each repo pins what it builds on only for its
own CI (DESIGN rule 4).

## CR028 — pp-node becomes repo-ready in place

**Date:** 2026-11-27  
**Status:** accepted (Hongwei, 2026-11-27: "The idea looks good"); the shared product base in pp-cpp-core is a default
taken (CURRENT_STATE)

**Context:** The capabilities pp-node links (base, people, net, node, relay) include nothing from the product's base.
All of pp-node's ties to pp-browser were in its folder (`src/app/node/` then, `apps/node/` since), measured 2026-11-27:

- **Config:** it loads the desktop app's whole `AppConfig` (theme, LLM, MCP, search, …) and reads only `mesh`,
  `registration`, `data_dir`, `relay.content_sha256` and `node`.
- **The product's base** (gate group `product`, CR015): profiles and paths (`ProfileRegistry`, `ProfileManifest`,
  `AppPaths`, `MeshRole`), deployment and platform (`DeploymentProfile` and its backend table, `Platform`,
  `PlatformLogDefaults`, a few `os/` helpers including the data-folder lock), and the build's identity (`AppVersion`,
  `BuildInfo`, `DevTools`).
- **Tools:** `pp-node-probe` and `pp-node-load` are the node's; `pp-app-probe` and `pp-call-probe` run the app's
  product stack and stay with pp-browser.

**Decision:** Before any repo moves (calls' path, CR023):

1. **pp-node gets its own config type**, read from the same file keys, so every deployed `config.json` and `PP_NODE_*`
   variable keeps working; it no longer loads `AppConfig`.
2. **The headless part of the product's base becomes a capability both apps use** (`capabilities/product`: profiles,
   paths, deployment, platform core, the build's identity). Both apps need it identical (one data layout, one profile
   model, the same backends). Rule 1 still holds: the base takes none of it, and only apps include `product` (CR015).
   The desktop's `AppConfig`, i18n and the GUI platform stay with pp-browser.
3. **A standalone build of pp-node**: one configure builds pp-node, pp-node-plus and their tests from `capabilities/`
   and the node folder alone, without `src/`, with a CI job keeping it so (as the `capabilities` job does for calls).

Then P4, in this order: pp-cpp-core (its first new user the operator app), then the pp-node repo, which takes the app, the
add-ons, `packaging/pp-node`, `release-pp-node.yml` (already its own release train), the `node-editions` job, the
N-* smokes and the hard lab, `pp_node_closure.sh`, and their docs (BUILD and CONFIGURATION's node sections,
NODE_METRICS, projects p2p-mesh and node-relay). The move waits for node-relay's mailbox (NR3); steps 1–3 move
nothing and can go now.

**Consequences:** The split becomes a `git subtree split` of folders that already build alone. pp-browser keeps
building pp-node until the move (its desktop tree builds `pp-node` as an extra target today).

## CR029 — Two axes: audience layers and planes below thin products

**Date:** 2026-11-28  
**Status:** accepted (Hongwei, 2026-11-28: "I like your explanation, and agree with your suggestions"); a model, not
yet mapped onto the code; amends how CR003 (realtime) and CR020 (delivery) are read

**Context:** The next split after pp-node looked like calls, but it was not clear how calls relates to messaging,
broadcast and social posts. The answer is taken from what the products are, not from today's code.

**Decision:** Each product is one cell of two independent axes:

| | **Known members** (conversation) | **Open audience** (publication) |
|---|---|---|
| **Records** (stored and forwarded: durable, reliable, ordered, synced) | messaging | social posts |
| **Live** (a realtime media session: latency-bound, lossy, ends) | calls | broadcast |

Calls shares the *conversation* with messaging and the *live plane* with broadcast, and nothing with posts; broadcast
shares the *publication* with posts. So the axes are layers and the products are thin:

```
                       app — composition and UI only
  messaging     calls         posts         broadcast       products: never depend on each other
  └── conversation ──┘        └── publication ──┘           audience layers
  records plane (delivery, outbox, sync, content)   live plane (devices and codecs, sessions, relays)
                 identity · reachability · network
```

1. **A product depends on one audience layer and one plane** (and identity), never on another product. A product may
   *use* the other plane for its own needs without becoming part of it: a call's invite and ringing are records
   (offline devices, push); "live now" is a record; a voice message captures with the live plane's devices and travels
   as a record.
2. **Cross-product features live in a shared layer or the app:**
   - **The conversation owns the timeline** (Hongwei agreed): typed entries from several writers — messages, call
     summaries, membership changes. Messaging is its main writer, not its owner; calls writes there, never into
     messaging.
   - **Every call belongs to a conversation** (agreed; worded 2026-11-29 to the call decisions): the pair, a group,
     or — a 1:1 call grown by mid-call invites — the call's own roster while it lasts. A call is never a thread
     ([p2p-av-calls V005](../p2p-av-calls/DECISIONS.md#v005--call-session-separate-from-chat-thread-invite-only-join));
     its own handle is its `call_id` and roster, a group's call names its `origin_group_id`, a grown call lasts while
     anyone is in it (V053), and "Make a group…" makes a new, separate group (group-chat G022). Each device resolves
     where its call lands from that, as [CALLS.md § The call's thread](../../docs/architecture/CALLS.md) says: the
     group's thread, else its direct chat with the caller — the private one when there is one (chat tiers D089 /
     E021).
   - **One live-session type with roles** (agreed): a group call is everyone publishing, a broadcast one publisher and
     many viewers; calls does not own fan-out, and broadcast does not depend on calls.
   - **Audience replies are the publication's** (agreed): comments on a post and live chat on a broadcast are one idea,
     gated by the author; "new from me" announcements are the publication's too, for posts and broadcast alike.
   - Chat during a call is messaging in the same conversation, shown beside the call by the app.

**Consequences:** No product leaves before the layers it needs are below it: calls needs the conversation layer and
both planes; broadcast the publication layer and both planes. After that the cut can follow either axis — a realtime
repo (live plane, calls, broadcast; the audience layers lower) or conversations and publications repos (both planes
lower) — and by CR027 the second app that needs one of these products decides which, and when.

**Audience replies, settled (Hongwei, 2026-11-28):** *replier-authored, author-curated.* A reply is always signed by
whoever wrote it; what shows in the author's space is the author's choice — an endorsement (live chat's publisher-signed
tips today) or a hide list (a post's thread). Posts' replies (a post in the replier's own lane) and broadcast's live chat
are the two uses of it.

**Today's code against the model (2026-11-28; accepted, with the order below):**

| Layer | In place | Out of place |
|---|---|---|
| Identity / network | people, net, node (pp-cpp-core) | messaging's hub refreshes contacts, exchanges cards, searches people |
| Records plane | delivery: envelopes, relay clients, outbox, control lane, transports | the content store (social `lib/content`); attachment transfer (messaging `domain/attachments`); push, mesh delivery, relay registration and grants (messaging's hub) |
| Live plane | media: devices, codecs, engine | the session machinery broadcast shares, in calls: hop and path planning, migration, bundles, SFU keys, media key wrap and exchange, frame crypto, the media legs (`lib/calls`, `domain/call_media`, `feature/calls`); broadcast links `pp_lib_calls` for it |
| Conversation | the thread store and transcript sit below messaging (delivery `common/thread`); calls writes its summaries through a port | no home: threads and pairwise keys in delivery; groups (roster, membership, invites, permissions, standing), key epochs and stranger hold in messaging; pricing (admission) its own capability |
| Publication | — | two feeds: broadcast's per-PeerId announce plane and posts' per-account lanes and heads |
| Products | chat; calls' invites, lifecycle, guests, summaries, billing, ring; broadcast's programs and viewer ladder; post bodies | — |

The moves, in this order (each in pp-browser, CR004):

1. **Content on the records plane:** social's content store, messaging's attachment transfer and delivery's attachment
   cipher become a `content` capability; messaging stops depending on social, posts' media uses it.
2. **The hub:** messaging's `ConversationsHub` hosts calls and broadcast as its participants and owns the stores, the
   mesh wiring, push and relays. Its non-chat parts go to the records plane or people, the participants' lifecycle to
   the app.
3. **A `conversation` capability:** threads and the timeline (typed entries), membership (1:1 and groups), conversation
   keys, admission. Messaging keeps mentions, AI, quotes, edits and the chat bodies; calls reads members and standing
   from it, not through ports the app fills from messaging.
4. **A live-sessions layer:** one session type with publishers and subscribers by role, out of calls; broadcast stops
   linking calls.
5. **Calls resolve their conversation through the conversation layer** (today `resolve_call_thread`, a port the app
   fills). No wire change (amended 2026-11-29): the wire already names it — the pair in the inviter and invitee, a
   group's call its `origin_group_id`, a grown call its `call_id` and roster — and invites carry no thread id on
   purpose, a thread being local to each device (CALLS.md).
6. **A `publication` capability:** the author feed (signed chain, heads), announcements scoped to the account, audience
   replies; posts and broadcast on it. When posts need announcements.

Calls can leave once 2–5 are done.

**Move 2, as agreed (Hongwei, 2026-11-29):** the profile's session host is the app's (feature/product's
`ProductStack`), so messaging becomes a participant like calls and broadcast rather than their host; the identity and
account workflows (contact refresh, card exchange, the account locker, device linking, people search) become a
pp-browser `account` capability above people, net and delivery (only pp-browser uses them; CR027's rule); and delivery
gets a feature level for its runtime (`feature/delivery`). In the order 2b (delivery's runtime: `RelayAccess`,
`DeliveryHost`, then the peer transports and the system controls) → 2c (account) → 2a (the session) → 2d (what is
left), so the session composes separate objects instead of moving the hub's lifecycle twice.

**2c, as agreed (Hongwei, 2026-11-29):** `account` holds two feature objects that do not reach each other — our own
account (our card, devices and linking, the locker and restore, our profile) and other people (contact refresh, card
exchange, icons, people search, card readers) — and **the account's registrations with providers**
([profile-model PM014](../profile-model/DECISIONS.md#pm014--providers-run-services-an-account-registers-once-per-provider):
one per provider, shared by its services). `RelayAccess` becomes relays only and asks the account whether it is
registered with a relay's provider; the backend's services that are not relays leave its client set. The account
card service stays delivery's (multi-device M025: a lane record waits for its sender's card); account gives it our card.
Contact actions, sharing a contact into a chat and peer labels stay messaging's.

**Move 2 done (2026-11-30):** 2b (#845, #847, #849), 2c (#852, #857, #861, #863), 2a (#864, #867, #870, #871) and 2d
(what was left, one PR): the Brief LLM token's renewal is the session's (`BriefLlmTokenRenewal`: the app's AI
credential, CR007, on the session's relays and the profile's identity); the mesh helpers only the app uses
(`MeshConnectivityWiring`, `MeshNetworkReaction`) and the foreground's UDP socket check are `feature/product`'s; the
session binds the profile's secrets (the DEK registrations stay at messaging's points: their order is load-bearing);
messaging's API names no calls (a participant's *live session*, a *wake for a participant*; wire names, stored data and
texts unchanged); a dead endpoint call and an unused link gone; the reachability callback's race fixed.

**Move 3, as agreed (Hongwei, 2026-11-30):** a `conversation` capability **above delivery and pricing, below messaging and
calls** (broadcast through calls). The device-pair sessions stay delivery's (multi-device
[M024](../multi-device-account/DECISIONS.md#m024--the-control-lane-goes-per-device-a-calls-media-key-rides-the-copy):
the control lane uses them); the conversation owns the threads and the timeline, thread-bound key state, membership
(groups), admission, the receive pipeline's conversation steps, calls' thread resolution and peer-direct blob
authorization. History sync (chat storage D058, D060) stays messaging's for now. In steps: 3a the capability, with
the thread model and its ports, delivery reaching the threads through narrow ports of its own; 3b membership; 3c
thread-bound keys and admission; 3d the receive pipeline's split; 3e calls' resolution and blob authorization.

**Move 3 started (2026-11-30):** 3a — `capabilities/conversation` holds `common/thread` (`Thread`, `ThreadKind`, the
catalog, transcript, memory and sync ports, `IThreadStore`, Thread's JSON) and its store in memory
(`InMemoryConversationStore`, formerly delivery's `InMemoryDeliveryStore`: threads and peer sessions over shared rows,
CR024). Delivery keeps the records it carries in `common/chat` (`ThreadMessage`, `MessageDelivery`, `MessageTransport`,
`DirectChatTarget`, `ThreadChannel`, the peer-direct history and blob requests, the receive watermarks) and reaches
the threads through two ports of its own the conversation's extend — `IMessageRows` (a send's row, its outcome's
mark, the reaction cap) and `IChatTargets` (a thread's peer and channel, a send's numbering, the session epoch kept
in step with the key); the app's SQLite store fills them through `IThreadStore` (no schema change). Delivery's tests
keep sessions and rows in delivery's own stores in memory. No behaviour or wire change.

**Move 3, step 3b done (2026-11-30):** the groups' membership is the conversation's. Its lib (`lib/conversation`,
`pp_lib_conversation`, from messaging's `lib/messaging`): the group's model and store ports (`GroupTypes`,
`IGroupRosterStore`, `IGroupInviteLinkStore`; the app's SQLite stores implement them), the owner-signed roster and the
signed changes on it (`GroupRosterStatement`, `GroupChange`, `GroupRosterRules`), the member check (`GroupRosterSync`,
its codec and family), `GroupPermissions`, `GroupInviteGate`, `GroupInviteStanding`, invite links and joins
(`GroupInviteLink`, `GroupLinkJoin`, its family), `GroupMembershipCodec`, `GroupMembershipApply`, `GroupChangeLines`,
`LiveGroups`, `PeerThreadLogic`, and the group stores in memory; `GroupCopyState` (what a group copy says of its
sender's roster) left messaging's copy codec, which stays messaging's. Its workflows (`feature/conversation`,
`pp_feature_conversation`, from `feature/conversations`): `GroupMembershipWorkflow`, `GroupInviteLinkWorkflow`,
`GroupInviteBatch`; they send through the conversation's `IGroupMembershipMessaging` (direct messages, control-lane
sends, our cards, the inbox's notice of a group ended elsewhere), which the hub fills over the delivery orchestrator.
Messaging keeps a group's chat — its copies (`GroupE2ePayloadCodec`), mentions, the receive pipeline's membership step
(3d) — and the hub. No behaviour, wire or stored-data change.

**Move 3, step 3c done (2026-11-30):** the thread-bound key state and admission are the conversation's. Its lib
(`lib/conversation`): `PskSessionCoordinator` (a private chat's PSK generated, imported, verified, rotated and its
bundle exported; E011, E020) and `PublicPskLockCoordinator` (a public 1:1 chat's device lock and auto-rekey; E027), from
delivery, and `EpochBumpCoordinator` (Start new secure chat's epoch bump, the compromised chat's pause; D014, D038),
from messaging. They work on a thread through a conversation port, `IThreadKeyState` (`common/thread`: the session the
thread is under, its epoch cancelled, adopted or bumped with the key), which extends delivery's `IChatTargets`;
`IChatTargets` keeps only a send's numbering (`AllocateSenderSeq`, `GetChatTargetSessionEpoch`) and lost
`GetThreadChatTarget`, `CancelOldEpochPending`, `AdoptChatTargetEpoch` and `ThreadChatTarget`, which no delivery code
used after the move; `IThreadSync` extends the new port, and the app's thread store fills it as before. The pairwise
sessions and what the control lane and the payload codec use stay delivery's (`IPeerSessionStore`, `PeerSessionKey`,
the PSK, rotate and bundle codecs, `SessionKeyDeriver`, `CanonicalAad`, `AutoKeyEstablishment`, the E2E public session
logic, keys and codec). Admission (`feature/conversation`): `RelayGrantPeers` (who gets a relay grant, MR005; the grants
stay delivery's `RelayGrantCoordinator`) and `StrangerHold` (B236), from messaging. `HubPolicyPrefs` stays messaging's
with all its users (the hub, its settings and lifecycle listener, the app's session); initiation pricing and payment
promises stay pricing's. The delivery orchestrator keeps its key actions as forwards (it sends them); the receive
pipeline's split is 3d. No behaviour, wire or stored-data change.

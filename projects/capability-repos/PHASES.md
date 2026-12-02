# Capability repos — phases

Ordering only; status lives in [CURRENT_STATE.md](CURRENT_STATE.md). Design: [DESIGN.md](DESIGN.md).

## P0 — Measure and gate

- [x] `scripts/check/check_capability_edges.py`: groups `src/` by capability ([DESIGN § Capabilities in the
      tree](DESIGN.md#capabilities-in-the-tree)), counts `#include` edges between groups (tests included), and
      fails on any edge against the order unless `capability_edges_allowlist.txt` holds it with exactly that
      count; fails on a directory under `lib/`, `domain/` or `feature/` no capability owns.
- [x] In CI's lint job beside the other `scripts/check/` guards.

## P1 — Cut the back edges (in-repo)

One PR per edge, lowering its allowlist line ([DESIGN § Edges against the order](DESIGN.md#edges-against-the-order)):

- [x] Misplaced tests first: calls logic tests under `feature/conversations/tests` → `lib/calls/tests`;
      `common/chat` and `common/ui` tests under `common/tests` → `common/chat/tests`, `common/ui/tests` (14 sites).
- [x] people → messaging (21): lib peers follow the capability order (CR013); cards and key stores down
      into `lib/people`, people + thread compositions up into messaging
- [x] net → messaging (10): the relay's message client and the relay / peer ports are messaging's
      (`lib/messaging/RelayClients.h`, `HttpRelayClient`, `RelayMessageSignPayload`, mocks in
      `lib/messaging/testing`); net keeps the relay API header and its own clients
- [x] base → messaging (2): the relay poll's cadences into `BackgroundSyncScheduler.h`; `ContextBudget` (a
      `Config` section) to the common root
- [x] people → net (5): `DirectoryShadowCache` on mesh's `IDirectoryClient`; profile icons (`ProfileIconFetch`,
      `ProfileIconClient`) into `lib/net`; the peers tests on fake directories
- [x] messaging → app (5): messaging's AI tools (`MessagingTools`) and their tests into `feature/product`;
      the chats list's preview prose a `ChatPresenter` port the GUI fills with AI's parser (CR007);
      `kGroupMemberLimit` into `MessagingLimits.h`; an unused `lib/ui` include dropped
- [x] node → messaging, node → calls, messaging → calls, calls → broadcast: the product's L4 protocol ids and
      `ProductMeshProtocols()` into the base (`common/ProtocolIds.h`); the people-picker ports into
      `feature/product`; an unused broadcast include out of calls
- [x] messaging → node (3): the mesh leaves the conversations hub — `ProductMesh` (`feature/product`) owns
      the `MeshHost` and gives it the role (`domain/node`); the hub borrows it through `HubMeshOwner`.
      `MeshExecutors` into pp-cpp-mesh's `mesh/types/` (v3.0.0), so `AppRuntimeMeshExecutors` is
      `foundation/runtime`'s

## P2 — Thin the base (in-repo, then pp-cpp-common / pp-cpp-crypto)

- [x] Gated (CR015 – CR017): `foundation/data`, `foundation/platform`, `foundation/i18n` are the group
      **product**, only the apps (`app`, `node_app`) may use it; the gate counts CMake links too. Baseline
      68 include / 14 link sites (`capability_edges_allowlist.txt`). Pricing DTOs into `lib/pricing` (17 sites);
      stale links dropped (conversations → calls / media, calls → broadcast, delivery tests → node,
      content → data).
- [x] Capabilities stop reading `foundation/data` (`Config`, `UserPreferences`, `MeshRole`) and
      `foundation/platform`: the app passes values and ports in (`HubSettings`, `HubMeshOwner`,
      `AttachmentPlatform`, the push registrar port, `MeshRoleOf`). People and node done (the config slices
      `MeshConfig` and `ServiceEndpoints`, `SchemaVersion`, `DialWorthyMultiaddrs` and the secure-blob port into
      `common/`; the OS store in `foundation/platform`, handed in by the app); net has `CurlSsl` left.
- [x] The hub's shell thins (CR018): mesh glue, the neutral mesh objects and the seed reservation into
      `ProductMesh`; backend clients a delivery-level set handed in.
- [x] Delivery below messaging and realtime (CR020): the gate maps delivery and pricing; calls and broadcast
      no longer include or link messaging.
- [x] `Tr()` out of capability code: text by key through `common/Localized.h`, the app's catalogs answer.
- [x] Codes where they pay: call history rows (`CallSummaryRow::Outcome`). Stored previews and call statuses stay on
      keys through the port (CR015's note).
- [x] Runtime core into pp-cpp-common v1.3.0 ([DESIGN § Runtime](DESIGN.md#runtime-core--pp-cpp-common)):
      registered owners instead of `OwnerThreadId::MediaSessions`, no product version defines.
- [x] The crypto pp-browser adds: generic pieces into pp-cpp-crypto v1.1.0 (base64url, BLAKE2b-256, `ReplayWindow`;
      `CryptoUtil` now names pp-cpp-crypto's); pp-browser's message formats into delivery (`lib/delivery`:
      session keys, AAD, PSK bundles / fingerprints, `key_init`, the PSK store port, the attachment cipher;
      `MediaKeyWrap` into `lib/calls`). pp-cpp-crypto keeps its rule: no product wire formats.

## P3 — Capability targets (in-repo)

- [x] Each capability builds as its own CMake target set and links only what is below it — its folder's targets
      (CR022), whose link closures hold nothing above them.
- [ ] The namespace and include-path scheme for capabilities ([DESIGN § Open questions](DESIGN.md#open-questions)),
      renamed in-repo. **Deferred, still open:** CR023 put namespaces and an `include/` split off until an actual repo
      split, and the first one, pp-cpp-core (2026-11-28), kept `pbr::` and the include paths the folders mirror (CR022).
- [x] Capability folders (CR022), one change each, in the order: people, net, social, delivery,
      pricing, messaging, calls, broadcast, node. Each: `git mv` into `capabilities/<name>/src/`,
      its `CMakeLists.txt` with the CTest label, a changes-filter output and its `-LE` skip in `build.yml`.

- [x] Calls repo-ready (CR023): [x] owns its tests, [x] `media` split, [x] base folder, [x] standalone build + CI
      (`capabilities/CMakeLists.txt`, the `capabilities` job), [x] host contract + README (`capabilities/calls/README.md`,
      media's `MediaHost`).
- [x] Ideas in capabilities, the database in the app (CR024): [x] delivery's ports and in-memory stores,
      [x] messaging's store ports and in-memory stores (contract-tested against SQLite),
      [x] `src/lib/storage` with the SQLite stores and the profile database, [x] calls' stores,
      [x] people's and social's stores (peer cards, posts, content's object index).

## Contracts repo (CR010; after release 1, CR025 step 2)

- [x] Decided where docs live (CR025) and did step 1: the map, `projects/_archive/`, library projects in their
      libraries, a `docs/` per capability folder.
- [x] Create pp-specs (public, 2026-11-27) with every `*_vectors.json`, imported byte for byte with a sha256 manifest and
      tagged (`v1.0.0`); pp-browser reads them at that pin and its copies are gone. pp-cpp-core, pp-cpp-common, -crypto,
      -mesh and pp-ledger-apps read them at a pin too; the relay keeps its copies held to a pp-specs tag.
- [ ] Move the shared contracts and the cross-repo programs (this project included) to pp-specs, with stubs. Open;
      new cross-repo work starts there (node-relay's relay protocol, the node-services program).
- [ ] Specs and golden vectors for formats with more than one implementation (posts, the account locker, the
      KEM binding) in their own repo; pp-browser and the TS services (app-posts, app-static-api) pin it and
      test against it instead of copied vectors. **Partly:** the vectors are in pp-specs (`post_vectors.json`,
      `account_locker_vectors.json`, `kem_binding_vectors.json`); the specs move with the item above; app-posts does
      not pin pp-specs yet.

## P4 — The capability repos (when a second app needs them, CR005 / CR027)

On demand, not on a schedule. Before it (CR012):

- [x] One pin list per app (`cmake/PpPins.cmake`) and a sibling-build mode (`-DPP_SIBLINGS_DIR=..`, HEAD checked against
      the pin).
- [x] One home for vendored deps in pp-browser: `third_party/` with its manifest (`UPSTREAM.json`).
- [x] The shared home across repos, when a second repo builds the same vendored code: pp-cpp-core holds what both apps
      build (curl, zlib, googletest; P4's plan, 2026-11-27); pp-browser's `third_party/` keeps what only it builds.

- [x] pp-node repo-ready in place (CR028): its own config type (`NodeConfig`, #809); `capabilities/product` (the headless
      product base both apps use), pp-node's own loader and its folder `apps/node/`, a standalone pp-node build with its
      CI job (#811).
- [x] The ledger role leaves `node` for its own capability, `ledger` (#812), so pp-cpp-core needs no pp-ledger; Asio gone
      for plain sockets in the base (#814).
- [x] **pp-cpp-core** (people-post, public, 2026-11-28): base, the shared product base, people, net, node, with their
      history, gate, contracts and tests; reviewers as pp-browser's (Hongwei, Kenneth, Leo). pp-browser pins it
      (`cmake/PpCore.cmake`) and dropped its copies, their cmake helpers and the vendored curl, zlib and googletest (#813,
      #818; v0.1.3 in #822); its own capabilities' table for the standalone builds is `cmake/PpBrowserCapabilities.cmake`.
- [x] The second app: pp-ledger-apps' operator app takes the relay certificate code (net's, with `RelayId` from base) from
      pp-cpp-core v0.1.3, read against pp-specs' vectors (its op1, OP008; pp-ledger-apps #31, #32). Not pp-cpp-crypto,
      which keeps product wire formats in the apps (CR021).
- [x] The **pp-node** repo (2026-11-28, before NR3's second half, which is built there now): pp-node as its own app, with
      both its builds (`pp-node` and [node-relay](../node-relay/README.md)'s `pp-node-plus`) and the add-ons, `relay`
      first, pinning pp-cpp-core for people, net and node; with `packaging/pp-node`, `release-pp-node.yml`, the N-* smokes,
      the hard lab and `pp_node_closure.sh`. pp-browser builds pp-node from its pin (#831), its labs use the pinned
      packaging and node scripts (#832), pp-node's docs are its own (#835). Its versions are plain `vX.Y.Z`, continuing
      pp-browser's `pp-node/v10` line, on `release/X.Y`; pp-browser pins `vX.Y.Z-dev.N` tags on its main.
- [ ] pp-node's first release (`v10.1.0-rc.1` on `release/10.1`), after its release settings.

## P5 — Layers (CR029)

The two-axis model ([CR029](DECISIONS.md#cr029--two-axes-audience-layers-and-planes-below-thin-products); #837, #838,
2026-11-28) mapped onto the code, one move at a time, each in pp-browser (CR004). What each capability holds now: its
`capabilities/<name>/docs/README.md`.

- [x] **Move 1, content on the records plane:** a `content` capability below delivery, messaging and posts; messaging
      no longer depends on social. Posts' media is not on it yet (social builds on the base and people only).
  - [x] 1a: the content store and the attachment cipher (#840).
  - [x] 1b: the file reference, sealing and relay-file transfer (#843).
- [x] **Move 2, the profile's session host is the app's** (done 2026-11-30), in the order 2b → 2c → 2a → 2d:
  - [x] 2b, delivery's runtime (`feature/delivery`): our relays out of the hub (#845), renamed `RelayAccess` (#848); the
        outbox, control lane, grants and relay inboxes in `DeliveryHost` (#847); reaching peers directly, `PeerAccess`,
        and the link state, `LinkStatus` (#849).
  - [x] 2c, the `account` capability: the account and contact workflows (#852); the account's registrations,
        `ProviderRegistrations`, with `RelayAccess` relays only (#857); our own account, `OwnAccount` (#861); the people
        we know, `KnownPeople` (#863).
  - [x] 2a, the session (`ProductStack`): the profile's stores (#864; `Shutdown` runs once, #865); the runtimes (#867);
        the lifecycle, messaging a participant (#870, which replaced #869); the mesh glue (#871, CR018 step 6).
  - [x] 2d, what was left (#874): the Brief LLM token's renewal is the session's (`BriefLlmTokenRenewal`); the mesh
        helpers only the app uses and the foreground's UDP socket check to `feature/product` (CR018 step 7); the session
        binds the profile's secrets (the DEK registrations stay at messaging's points: their order is load-bearing);
        messaging's API names no calls (wire names, stored data and texts unchanged); the reachability callback's race
        fixed.
- [x] **Move 3, the `conversation` capability** (above delivery and pricing, below messaging and calls). Its steps so
      far change no behaviour, wire or stored data.
  - [x] 3a, the thread model and its ports (`common/thread`; `InMemoryConversationStore`); delivery reaches the threads
        through its own `IMessageRows` and `IChatTargets` (#878).
  - [x] 3b, membership: the groups' lib (`lib/conversation`) and workflows (`feature/conversation`), sending through
        `IGroupMembershipMessaging`, which the hub fills (#881).
  - [x] 3c, thread-bound keys on `IThreadKeyState` and admission (`RelayGrantPeers`, `StrangerHold`) (#885, in review).
  - [x] 3d, the receive pipeline's split: its conversation steps (messaging's `RelayReceivePipeline`, the ingest
        classifier, the membership step). 3d-1: the ingest classifier (`E2eIngestClassifier`) moved from delivery. 3d-2:
        the steps the control lane and the chats share went down to delivery (`InboundSender`, `InboundCopy`). 3d-3:
        the membership step (`InboundMembership`, `MembershipOutcome`) and its follow-up
        (`FollowUpMembershipAfterIngest`) moved from messaging. 3d-4: the timeline step (`ThreadTimelineIngest`: the
        sync state, the replay windows, the classifier's run and the commits; the tail's rule `AdvanceContiguous` from
        messaging's chat sync) moved from messaging. 3d-5: the direct and group bodies (`ThreadReceivePipeline`, its
        outcome `ThreadReceiveOutcome`) moved from messaging, whose `RelayReceivePipeline` routes to it; messaging fills
        its two ports (`IInboundRowSteps`: `MessageRowSteps`; `IGroupCopyReader`: `GroupE2eCopyReader`).
  - [x] 3e, calls' thread resolution and peer-direct blob authorization; move 5 joined it. 3e-1: a live session's
        conversation reads (`LiveSessionConversation`: the thread it lands in, a group's members now and an account's
        standing in its session) moved from the app's call ports to the conversation. 3e-2: calls take their
        conversation through the conversation's port (`ILiveSessionConversation`), which the app fills with
        `LiveSessionConversation`; `CallDeliveryPorts` no longer resolves threads or reads groups; delivery's grant
        names a session; a group's session finds its thread as the group's messages do (`FindGroupThread`). 3e-3: a
        peer-direct request's chat (`PeerDirectRequestChat`: the blob request verified and the signer's thread found,
        the attachments we sent in it) moved from messaging's `ChatBlobResponder`, whose serving stays messaging's;
        history sync finds the requester's thread through it.
  - [x] Found in move 3's mapping: a peer-direct blob is served from our chat, not one the requester names (#876);
        a peer-direct request's sender is the account that signed it (the push gate's budget, history's addressing);
        a blob request no longer carries our local thread id (sent empty; dropped at the next auth version, Hongwei
        2026-11-30); a group member's device without the roster yet can add to a group call (V062 had read "no roster"
        as "a guest's device", against 51b358328).
  - [ ] Follow-ups: peer-direct blob serving reads only a chat's latest 10000 messages (`SentAttachmentInThread`, and
        `ChatBlobResponder`'s pending-blob keep list), so an older attachment is never served peer-direct (the
        requester falls back to the server) — it needs a lookup by content hash; the in-memory store's
        `FindGroupThread` scans the threads instead of taking the group's target first, as SQLite's does (tests only).
- [x] **Move 4, a live-sessions layer:** one session type with publishers and subscribers by role, out of calls;
      broadcast stops linking calls. As agreed (Hongwei, 2026-11-30; CR029 "Move 4, as agreed"): a `live` capability
      above media, below calls and broadcast, no conversation; one shared vocabulary and seat, each product's workflow
      on top (L001: no class hierarchy). No wire or stored-data change.
  - [x] 4a, the capability: the media session's shared parts from calls — `common/media` (`pp_live_common`: the
        leg's health and wire names, the relay stream id, the media sessions' owner) and `MediaKeyWrap`
        (`pp_lib_live`); broadcast links live, not calls (its edges to calls, the conversation and pricing: 0); the
        wire values pinned by tests (the relay stream id, the key wrap's AAD, the call frames' seal contexts).
  - [x] 4b, the media legs: `domain/call_media` (`pp_domain_call_media`: the Amp transport, the leg coordinator, the
        frames' seal contexts) and the direct leg's vocabulary, decisions and control codec (`CallMediaSessionTypes`,
        `CallMediaSessionLogic`, `CallMediaBundleLogic`, `CallMediaControlCodec`, to `lib/live`); the media legs link
        `pp_lib_live`, not `pp_lib_calls`, and build headless as the rest of live does (they named `pp_lib_calls`,
        which a headless configure does not define).
  - [x] 4c, the pure session logic to `lib/live`: the seat (`CallMediaSeat`), mobility and the path policy
        (`CallMobility`, `CallPathPolicy`, `CallPathMobility`), adaptation (`CallMediaAdaptation`), the planners'
        decisions (`CallDirectPlannerLogic`, `CallDirectPathLogic`, `CallHopPlannerLogic`, `CallMediaPlannerSelectLogic`,
        `CallTxOnlyEscalateLogic`, `SeedParkOutcome`), the leg's errors and their words (`CallMediaError`,
        `CallMediaErrorText`; keys unchanged) and the hop's epoch key ring (`SfuKeyRing`, from `feature/calls`), with
        their tests; none of it used calls' vocabulary.
  - [x] 4d, the session's roles and its attach helper, one way: `LiveRole` (publisher, subscriber, both) and the
        seat a role asks a media relay for (`lib/live/LiveSession`: `MakeLiveRelaySeatRequest`; session id = auth,
        the product's rates unchanged, 0 in the direction the role does not use), made the mesh's request at a hop by
        `domain/call_media`'s `ToMediaRelayAttachRequest` (lib/ may not include the mesh). Calls' group attach is a
        publisher and subscriber, a broadcaster a publisher, a viewer a subscriber; the workflow tests pin every field
        of each request, before and after (broadcast's feature links `pp_domain_call_media`).
  - [ ] Follow-ups: the split of calls' hop and direct data paths (`CallHopPath`, `CallDirectPath`, about 8000 lines)
        behind new ports — its own design, not part of move 4: [live-sessions](../live-sessions/README.md) (one
        live-session engine in live; accepted 2026-12-01, in progress there).
- [x] **Move 5, calls resolve their conversation through the conversation layer** (no wire change): with 3e
      (`ILiveSessionConversation`, `CallStackDeps::conversation`).
- [ ] **Move 6, a `publication` capability:** the author feed, announcements scoped to the account, audience replies;
      posts and broadcast on it. When posts need announcements.

Calls can leave once moves 2–5 are done.

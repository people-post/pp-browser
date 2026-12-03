# Agent guide for pp-dude

This document orients coding agents working in this repository.

## Documentation authority

| Kind | Where | Rule |
|------|--------|------|
| What the system **is** (normative) | [`docs/`](docs/README.md) — architecture, contracts, ui, ops | Edit here for shipped behavior; prefer one canonical file per concern |
| What we are **changing** | [`projects/<name>/`](projects/README.md) | DESIGN / PHASES / DECISIONS; phase status only in that project’s **CURRENT_STATE.md** |
| Code | `src/`, `assets/` | Wins if docs disagree |

- **Do not** put phase checklists or “what’s next” lines in this file — they drift. Link the project folder; read **CURRENT_STATE.md** for status.
- When wire/disk/HTTP ships, **promote** into `docs/contracts/` (or the right docs tier) in the same PR; mark ADRs **superseded by** the stable doc; do not leave a second editable normative copy under `projects/`.
- **Decisions are history, `docs/` is now.** A `projects/*/DECISIONS.md` entry records what was decided then and why; later entries amend or supersede it, and code sometimes moved on before an entry did. Before acting on one, read its **Status** line and look for later entries naming it — the matching `docs/` file states what holds now and wins when they disagree. When you amend or supersede a decision, update the old entry's Status and the `docs/` statement in the same change, so there is never a second current version.
- **This repository is public; the relay's deployment is not.** pp-relay-apis and its infrastructure repositories are private. Write contracts here (formats, endpoints, vectors, what a client does) and say "the relay's deployment" for the rest: secret names, cloud permissions, which function reads what, infrastructure repositories, and who holds which operator key or where an escrow copy is, belong in pp-relay-apis. `scripts/check/check_private_infra.sh` (lint job) fails on them; its allowlist is empty.
- Index of active vs done projects: [`projects/README.md`](projects/README.md). Doc map: [`docs/README.md`](docs/README.md).
- **Which repo holds which doc:** [docs/README.md § Where docs live](docs/README.md#where-docs-live) ([CR025](projects/capability-repos/DECISIONS.md#cr025--documentation-lives-with-what-it-describes-pp-specs-public-holds-shared-contracts-vectors-and-cross-repo-programs)) — every repo of the organisation, where the shared contracts, vectors and cross-repo programs are now and where they go after release 1. A doc lives with what it describes; decision ids never change; finished projects are in [`projects/_archive/`](projects/_archive/README.md); a capability's docs are in `capabilities/<name>/docs/`.

## Architecture

pp-dude is a native AI-oriented UI shell:

- **SDL3 + OpenGL3** — product window host in `src/foundation/platform/ui/`; reusable Platform_SDL / Renderer_GL3 in [`pp-cpp-ui`](https://github.com/people-post/pp-cpp-ui)
- **First-party UI engine** — layout via FetchContent / sibling [`pp-cpp-ui`](https://github.com/people-post/pp-cpp-ui) (`ui::` / `#include <ui/…>`; RmlUi-derived)
- **PeerId** — derived by [`pp-cpp-crypto`](https://github.com/people-post/pp-cpp-crypto) (`crypto/PeerId.h`: ML-DSA key wire / multihash / base58); the mesh underlay is Amp
- **Third-party libs** — curl and shared deps in [`third_party/`](third_party/); JSON via [`pp-cpp-common`](https://github.com/people-post/pp-cpp-common) (`Value`/`Object`); libsodium + PQ via [`pp-cpp-crypto`](https://github.com/people-post/pp-cpp-crypto); RmlUi + FreeType / HarfBuzz / LunaSVG + SDL3 / SDL3_image via pp-cpp-ui
- **Layered source tree** — FetchContent `pp-cpp-common` + `pp-cpp-crypto` + `pp-cpp-amp` + `pp-cpp-mesh` + `pp-cpp-ui` + `capabilities/base/src/` (the base: `common/`, foundation's runtime / crypto / errors / diagnostics), `src/foundation/` (the product's base), `src/lib/`, `src/feature/`, `src/gui/`, `src/app/`, and capabilities moved into `capabilities/<name>/src/` (same paths below it, [CR022](projects/capability-repos/DECISIONS.md#cr022--capabilities-move-into-capabilitiesname-before-any-repo-split)) — North Star: `app → feature → domain → lib → foundation → common` in [docs/architecture/SRC_LAYOUT.md](docs/architecture/SRC_LAYOUT.md)

See [docs/architecture/ARCHITECTURE.md](docs/architecture/ARCHITECTURE.md) for the full picture. **Components:** [docs/architecture/COMPONENTS.md](docs/architecture/COMPONENTS.md) (a component is what it owns: one state, one thread, one reason to change, a narrow surface, testable alone). **UI ↔ functional boundary:** [docs/architecture/UI_FUNCTIONAL_BOUNDARY.md](docs/architecture/UI_FUNCTIONAL_BOUNDARY.md) (state / config / actions / events; app-owned presenters). **Logging:** [docs/architecture/LOGGING.md](docs/architecture/LOGGING.md) (Module `redirectLogger` / static `InitLogging` / free-fn `Logger&`). **Networking:** [docs/architecture/NETWORKING.md](docs/architecture/NETWORKING.md) (HTTP + Amp mesh); L4 kinds gate [docs/contracts/L4_PROTOCOL_KINDS.md](docs/contracts/L4_PROTOCOL_KINDS.md). Compatibility: [docs/contracts/COMPATIBILITY.md](docs/contracts/COMPATIBILITY.md).

## UI engine is maintained in pp-cpp-ui

We **own and modify** the engine in sibling [`pp-cpp-ui`](https://github.com/people-post/pp-cpp-ui) (`include/ui/`, `src/`). Consume it at its pin (`cmake/PpPins.cmake`), or a local checkout when asked (`-DPP_SIBLINGS_DIR=..`, `-DPP_CPP_UI_SOURCE_DIR=…`; [BUILD § Pins and sibling builds](docs/ops/BUILD.md#pins-and-sibling-builds)).

- Edit the engine in **pp-cpp-ui** when app-level workarounds are insufficient (layout, text selection, new properties, etc.).
- Document integration notes in [docs/architecture/RMLUI_UPSTREAM.md](docs/architecture/RMLUI_UPSTREAM.md).
- App-specific host/overlays stay in [`src/foundation/platform/ui/`](src/foundation/platform/ui/); product shell (theme/catalogs) in [`src/lib/ui/`](src/lib/ui/); reusable SDL/GL backend lives in pp-cpp-ui `src/platform` + `src/render`.

### Fork features (pp-dude)

| Feature | Location (in pp-cpp-ui) | Usage |
|---------|----------|--------|
| Text selection in static content | `include/ui/dom/SelectionController.h`, `SelectionTypes.h` | RML attribute `selectable="text"`; participation API on `Element`; Ctrl+C copies selection |
| User-agent baseline styles | `src/dom/UserAgentStyleSheet.*` | Auto-merged into every document; author RCSS overrides |

## Mesh identity (PeerId)

PeerId derivation lives in pp-cpp-crypto (`pp::PeerIdFromMlDsaPublicKey`) — spec and golden vectors in [docs/architecture/MESH_IDENTITY.md](docs/architecture/MESH_IDENTITY.md). Dial / mux / links live in [**pp-cpp-amp**](https://github.com/people-post/pp-cpp-amp) (FetchContent; `#include "amp/..."`); the mesh on top — host, reachability, DHT, directory, relays — in [**pp-cpp-mesh**](https://github.com/people-post/pp-cpp-mesh) (FetchContent; `#include "mesh/..."`, spelled `mesh::X` in app code; lower layers may include only `mesh/types/`) — [docs/architecture/MESH.md](docs/architecture/MESH.md). There is no libp2p fork in the tree.

- curl, zlib and googletest are pp-cpp-core's, vendored there with base, people, net and node (CR027) and built from its pin (`cmake/PpCore.cmake`); BoringSSL (curl's TLS and the link AEAD) is pp-cpp-crypto's. A change to those five capabilities, their cmake helpers or that vendored code is a pp-cpp-core PR, a release and a pin bump here; `-DPP_CPP_CORE_SOURCE_DIR=<checkout>` (or `-DPP_SIBLINGS_DIR=..`) builds a local core with this tree first.

## UI generation constraints

AI-generated UI and chat output must follow:

- [docs/ui/UI_DESIGN_SYSTEM.md](docs/ui/UI_DESIGN_SYSTEM.md) — theming, spacing, copy rules (e.g. confirm-leading actions end with `…`)
- [docs/ui/RML_PROFILE.md](docs/ui/RML_PROFILE.md) — allowed RML elements, structured JSON chat blocks
- [docs/ui/RCSS_PROFILE.md](docs/ui/RCSS_PROFILE.md) — supported RCSS properties

Prompt text for LLMs is built in [`src/lib/ai/PromptBuilder.cpp`](src/lib/ai/PromptBuilder.cpp).

## Common tasks

Paths and stable docs only. For in-flight feature status, open the project’s **CURRENT_STATE.md** (see [projects/README.md](projects/README.md)).

| Task | Where to look |
|------|----------------|
| A format change (wire, signed bytes, HTTP, the relay's data); the release-1 freeze | [docs/contracts/COMPATIBILITY.md](docs/contracts/COMPATIBILITY.md), [projects/release-compatibility/](projects/release-compatibility/) (its CURRENT_STATE lists the questions open for Kenneth and Leo) |
| Default chat UI | `assets/samples/window_shell.rml`, `assets/views/home.rml`, `assets/views/chat.rml`, `src/gui/chat/ChatController.cpp` |
| Window shell / layout | `src/gui/shell/ShellHost.*`, [docs/ui/WINDOW_SHELL.md](docs/ui/WINDOW_SHELL.md) |
| Working set panel | [docs/ui/WORKING_SET_PANEL.md](docs/ui/WORKING_SET_PANEL.md) |
| Theme / layout | `assets/themes/base.rcss`, [docs/ui/UI_DESIGN_SYSTEM.md](docs/ui/UI_DESIGN_SYSTEM.md) |
| App entry / chat bootstrap | `src/app/Application.cpp`, `src/app/main.cpp`, `src/gui/chat/ChatController.cpp` |
| Structured AI replies | `src/lib/ai/StructuredTextParser.cpp` |
| Turn planning pipeline | `src/lib/ai/TurnPlan.*`, `src/lib/ai/PayloadTurnPlanBuilder.*`, `TurnPlanner.*`, `TurnExecutor.*`, `AgentSession.cpp` |
| AI-centric intent / agency | [projects/ai-centric-interface/](projects/ai-centric-interface/), [docs/ui/AGENT_CONVERSATION.md](docs/ui/AGENT_CONVERSATION.md) |
| AI friend search / selected-result add | `capabilities/account/src/feature/account/PeopleSearch.cpp`, `ContactActionDispatcher.cpp`, `src/feature/product/MessagingTools.cpp`, `capabilities/people/src/common/directory/PeopleDiscoveryBlocks.*`; planner rules in `src/lib/ai/PromptBuilder.cpp` |
| QR scan / friend locator | `src/gui/scan/`, `src/lib/scan/QrScanner.*`, `QrDecode.*`; contacts owns locator confirmation; [docs/ui/SCANNING.md](docs/ui/SCANNING.md) |
| P2P messaging | `capabilities/messaging/src/feature/conversations/`, [docs/architecture/P2P_MESSAGING.md](docs/architecture/P2P_MESSAGING.md), [docs/contracts/WIRE_SCHEMAS.md](docs/contracts/WIRE_SCHEMAS.md) |
| Chat storage / SQLite | `src/lib/storage/SqliteThreadStore.*` (the app's storage; ports and in-memory stores in the capabilities — [CR024](projects/capability-repos/DECISIONS.md#cr024--capabilities-own-ideas-the-app-owns-the-database)), `ChatPayloadCodec.*`, [projects/chat-storage-and-memory/](projects/chat-storage-and-memory/) |
| Mesh channel framing / hangs | [docs/architecture/NETWORKING.md](docs/architecture/NETWORKING.md), pp-cpp-amp `docs/STACK.md` (channels, sessions), pp-cpp-mesh (`host/`, `l4/`) |
| P2P mesh / Amp | [docs/architecture/MESH.md](docs/architecture/MESH.md), [docs/architecture/NETWORKING.md](docs/architecture/NETWORKING.md), [projects/p2p-mesh/](projects/p2p-mesh/), [projects/adp/](projects/adp/); the stack itself: [pp-cpp-amp's docs](https://github.com/people-post/pp-cpp-amp/blob/main/README.md#docs) |
| P2P A/V calls | [docs/architecture/CALLS.md](docs/architecture/CALLS.md), [projects/p2p-av-calls/](projects/p2p-av-calls/) |
| Reach / relay attach / media pipelines shared by calls + broadcast | [projects/media-client-layers/](projects/media-client-layers/) — `PeerReachCoordinator`, `CallMediaConnectCoordinator`, `MediaDeviceArbiter`, `MeshConnectivity` (dial / reach / parking) + `MeshMediaRelay` (relay client), owned by the app's mesh (`ProductMesh`) and lent to the hub and the features; broadcast is a sibling feature, not a call |
| Live broadcast viewer | `capabilities/broadcast/src/feature/broadcast/` (`BroadcastHub`, `BroadcastViewerWorkflow`, `AmpBroadcastRpcClient`); facade `WatchLiveAnnounce`; [media-client-layers L013](projects/media-client-layers/DECISIONS.md) |
| Media hop reachability | pp-cpp-mesh [`docs/projects/media-hop-reachability/`](https://github.com/people-post/pp-cpp-mesh/tree/main/docs/projects/media-hop-reachability) |
| Call path migration / link events / mobility | [projects/call-path-resilience/](projects/call-path-resilience/) |
| Network status chrome | [projects/network-status-chrome/](projects/network-status-chrome/) |
| Contacts UI / store | `src/gui/contacts/ContactsController.*`, `capabilities/people/src/lib/people/ContactsStore.*`, `assets/views/contacts.rml`, `contact_detail.rml` |
| Profile icons / chat attachments | [docs/contracts/SERVICE_ENDPOINTS.md](docs/contracts/SERVICE_ENDPOINTS.md), [projects/relay-blob-upload/](projects/relay-blob-upload/) |
| E2E message crypto | `capabilities/base/src/foundation/crypto/`, [docs/contracts/MESSAGE_ENCRYPTION.md](docs/contracts/MESSAGE_ENCRYPTION.md), [projects/e2e-message-crypto/](projects/e2e-message-crypto/) |
| At-rest encryption (PIN vault) | `ProfileSecretsEngine`, `DataKeyVault`, `IDekConsumer`, `PinGateController`, [docs/contracts/AT_REST_ENCRYPTION.md](docs/contracts/AT_REST_ENCRYPTION.md), [projects/_archive/at-rest-crypto/](projects/_archive/at-rest-crypto/) |
| Multi-device / Account ID | [projects/multi-device-account/](projects/multi-device-account/) |
| User privacy (IP disclosure, metadata, presence) | [projects/privacy/](projects/privacy/) |
| PIN chooser / Change PIN | `PinGateController`, `SecuritySettingsSection`, Me → Security — [at-rest A007](projects/_archive/at-rest-crypto/DECISIONS.md) |
| pp-node / node role | `apps/node/` (thin: main, bootstrap, status HTTP), `capabilities/node/src/domain/node/NodeMeshServices.*` (shared with desktop `MeshRole::Node`), probes in `apps/node/src/app/node/tools/`; `pp-node-plus` (the same plus the add-on capabilities, `capabilities/relay/` first; node-relay NR001); link allowlist, symbol and size checks + `scripts/dev/pp_node_closure.sh` — [docs/ops/BUILD.md](docs/ops/BUILD.md#headless-mesh-node-pp-node) |
| Config / data / profiles | `src/app/Bootstrap.*`, `src/foundation/data/`, `capabilities/base/src/foundation/runtime/`, `src/foundation/platform/`, [docs/contracts/DATA_LAYOUT.md](docs/contracts/DATA_LAYOUT.md), [docs/ops/CONFIGURATION.md](docs/ops/CONFIGURATION.md), [docs/contracts/COMPATIBILITY.md](docs/contracts/COMPATIBILITY.md) |
| Metrics / diagnostics a user can send | `common/ShareableLine.h`, `common/Diag.h`, `common/Metrics.h` — no free text leaves the device; [docs/contracts/DIAGNOSTICS.md](docs/contracts/DIAGNOSTICS.md) |
| Doc map / contracts | [docs/README.md](docs/README.md) |
| In-app settings (Me tab) | `src/gui/SettingsController.*`, `assets/views/settings.rml` |
| Threading / async | [docs/architecture/THREADING.md](docs/architecture/THREADING.md) — `AppRuntime`, coordinator, worker pool |
| Build | [docs/ops/BUILD.md](docs/ops/BUILD.md) |
| Testing doctrine / tiers | [docs/architecture/TESTING.md](docs/architecture/TESTING.md) — **design as oracle**, cheapest tier, push-down seams, **promote failures downward**, skip taxonomy, doc homes |
| Writing unit tests | [docs/ops/TEST_STRATEGY.md](docs/ops/TEST_STRATEGY.md#unit-test-conventions) — temp SQLite dirs, Windows file locks, gtest fixtures, [deterministic tests](docs/ops/TEST_STRATEGY.md#deterministic-tests) (no timing guesses, one drain is one hop, lifetimes, parallel runs, three platforms, proof before done); purposes/inventory in same file |
| Hard lab (forced hop / NAT) | [packaging/pp-node/HARD_LAB.md](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/HARD_LAB.md) — design; delivery [projects/hard-lab/](projects/hard-lab/); driver `./scripts/test/pp_local_test.sh run --suite hard` |
| Scripts (layout map) | [`scripts/README.md`](scripts/README.md) — `check/` `platform/` `vendor/` `test/` `dev/` |
| macOS signing / notarization | [docs/ops/MACOS_SIGNING.md](docs/ops/MACOS_SIGNING.md) |
| Source layers | [docs/architecture/SRC_LAYOUT.md](docs/architecture/SRC_LAYOUT.md), [projects/feature-layer-reorg/](projects/feature-layer-reorg/) |
| UI vs functional decoupling | [docs/architecture/UI_FUNCTIONAL_BOUNDARY.md](docs/architecture/UI_FUNCTIONAL_BOUNDARY.md), [RUNTIME_COMPOSITION.md](docs/architecture/RUNTIME_COMPOSITION.md) |

## Conventions

- Prefer extending existing patterns (`ChatController`, `DataModelHost`, `SettingsCommands` ports) over new frameworks.
- Do **not** add new `::Instance()` coupling between UI controllers or functional → `ShellHost::State()` writes — see [UI_FUNCTIONAL_BOUNDARY.md](docs/architecture/UI_FUNCTIONAL_BOUNDARY.md).
- Avoid unsupported RCSS (see RCSS profile); RmlUi will log parse errors at runtime.
- For chat bubbles, use `selectable="text"` and `focus: none` so the draft textarea keeps focus. Suggestion buttons render inline inside assistant bubbles.
- Keep fork diffs focused; note them in `RMLUI_UPSTREAM.md` when adding capabilities.
- Respect layer dependencies: `app → feature → domain → lib → foundation → common` (see [SRC_LAYOUT.md](docs/architecture/SRC_LAYOUT.md)). A lib peer includes another only **down the capability order** (`lib/messaging` → `lib/people`; [CR013](projects/capability-repos/DECISIONS.md#cr013--lib-peers-follow-the-capability-order)); within one capability or against the order, put shared seams in `capabilities/base/src/common/` and wire in `feature/`.
- Respect the **capability order** across layers (people → net / social → delivery → pricing → messaging; calls → broadcast ride delivery and pricing, not messaging; media — devices, codecs, the engine — sits on the base under calls, broadcast and voice messages; node on people + net; AI is app-side) — [SRC_LAYOUT § Capabilities](docs/architecture/SRC_LAYOUT.md#capabilities-across-layers). `scripts/check/check_capability_edges.py` fails on a new edge against it; when you cut one, lower its line in `capability_edges_allowlist.txt`.
- **Design as oracle:** tests guard documented intent / purpose IDs, not today’s call graph or harness heals — [TESTING.md § Design as oracle](docs/architecture/TESTING.md#design-as-oracle). Older suites may still drift; when you hit a mismatch in work you are already doing, tighten that case in the same change (no courtesy freeze, no repo-wide rewrite).
- **Promote test failures downward:** if smoke/hard-lab finds a policy bug that loopback/gtest can reproduce, fix **and** add the cheaper regression — see [TESTING.md § When a higher tier finds a bug](docs/architecture/TESTING.md#when-a-higher-tier-finds-a-bug).
- **Parent-only destroy:** only the owner may destroy a child; callbacks request close — [OWNERSHIP.md](docs/architecture/OWNERSHIP.md) (mesh: [A027](https://github.com/people-post/pp-cpp-amp/blob/main/docs/DECISIONS.md#a027--parent-only-destroy-l3l4-ownership-hierarchy)).
- **Composition vocabulary:** lower peers must not embed higher peers’ concepts (ports speak consumer needs; roots project upward) — [COMPOSITION_VOCABULARY.md](docs/architecture/COMPOSITION_VOCABULARY.md) ([V048](projects/p2p-av-calls/DECISIONS.md#v048--composition-vocabulary-no-upward-concepts)).
- **The relay contract has two sides:** the relay is [pp-relay-apis](https://github.com/people-post/pp-relay-apis), and its `SPECS.md` + `openapi/relay.yaml` say what each route does; [SERVICE_ENDPOINTS.md](docs/contracts/SERVICE_ENDPOINTS.md) and `capabilities/net/src/lib/net/` say what the app relies on. Before relying on relay behaviour (a route's input, output, matching or errors), read its `SPECS.md` entry, not only our doc. A change to what the app expects from the relay gets Leo (`@leofreiheit`) as reviewer; a mismatch found between the two gets a pp-relay-apis issue. In release mode every in-range app version must keep working against the relay ([release-compatibility](projects/release-compatibility/)). (2026-11-17: the home "Find someone" sent an empty search the relay refuses, and the doc promised nickname matches the relay never had.)
- Prefer `#include` over forward declarations when the type is already a legal dependency (lower layer or allowed feature edge). Use forward decls to break cycles / upward edges, not to “lean” headers past `base`/`common` types — details in [SRC_LAYOUT.md](docs/architecture/SRC_LAYOUT.md#prefer-include-over-forward-declaration).
- **Formatting:** the whole tree is clang-formatted with the root [`.clang-format`](.clang-format) by exactly **clang-format 23.1.5** (`pip install clang-format==23.1.5`; other versions format differently). Run `./scripts/check/check_format.sh --fix` before committing C/C++/Objective-C++; CI's lint job fails on any unformatted first-party file (vendored trees are excluded). The same config and check are in every pp-cpp-* library.
- **Keep function complexity low:** prefer shallow methods with one job. As a rule of thumb, avoid growing a single function past ~80–100 lines or nesting deep branching/lambdas when a named helper would clarify the steps. Orchestrators (`Wire`, `Build*`, phase hooks) should call helpers — do not re-inline multi-step setup into one mega-function. Extract when you touch the area; do not open a repo-wide rewrite.
- **Do not split one class across `.cpp` files for size:** prefer named helpers in the **same** translation unit, or a **new type** with a clear role (`*Ports`, `*Coordinator`, logic in `lib/`). Do **not** add another `.cpp` that only implements more methods of an existing class to shrink a file (inbound call-control arms live in `CallSessionManager.cpp`).
- **Deterministic tests:** wait for the outcome with a bound, never a sleep or a single drain for a multi-hop click; own every lifetime; assume `ctest -j` on three platforms; prove a new test with `--repeat until-fail:50` — [TEST_STRATEGY § Deterministic tests](docs/ops/TEST_STRATEGY.md#deterministic-tests).
- **Temp SQLite dirs in tests:** never call `std::filesystem::remove_all` while `SqliteThreadStore` (or any object holding an open `sqlite3*`) is still alive — Windows CI fails with *file in use*. Use a gtest fixture; hold stores in `std::unique_ptr`; `reset()` them in `TearDown()` before cleanup. See [TEST_STRATEGY.md § Unit test conventions](docs/ops/TEST_STRATEGY.md#unit-test-conventions).

### Naming drift (reorg / renames)

Layer moves and renames leave stale names in chat memory, summaries, and project docs. **Headers on disk win.**

- Before writing call sites, `rg` or read the owning `.h` for exact symbol names. Do not trust prior turns, PR text, or phase docs for APIs.
- When you hit doc↔code or comment↔code drift in files you are already editing, fix that local drift in the same change (or a tiny adjacent doc tweak). Do **not** open a rename campaign.
- Layer dual names can be intentional (e.g. domain `CasLibraryRow` vs settings port `CasLibraryItemView`) — match the vocabulary of the layer you are in; do not invent aliases.
- Prefer documenting **paths** (`CasLibrary.h`, `CasLibraryCommands.*`) over restating full signatures that rot.
- Keep app wiring thin (readiness + deps only); put orchestration in `feature/` / `lib/` so renames stay localized.

### Role naming (avoid overloaded `*Service`)

Prefer a role suffix that matches the type’s job. Do **not** add a new `*Service` unless it is a long-lived kernel capability with no better word (`LocalizationService` is an existing exception).

| Role | Suffix / name | Examples / home |
|------|----------------|-----------------|
| App/domain capability | `*Engine` | `ProfileSecretsEngine` (foundation) |
| Platform bootstrap hooks | `*Hooks` | `PlatformHooks` |
| Product assembler | `*Hub` | `ConversationsHub` |
| UI-safe surface | `*Facade` | `ConversationsFacade` |
| Durable state | `*Store` | thread/CAS/contacts stores |
| Outbound I/O port | `*Client` | `IRelayClient`, blob/history clients |
| Org HTTP client bag | `OrgBackendClients` | `lib/net` (`OrgBackendClients.h`, `CreateOrgBackendClients`); the relay's mailbox client is delivery's (`lib/delivery/RelayMailboxClient` over a transport; `HttpRelayClient` over HTTPS) |
| Mesh L4 protocol | `*Protocol` | `AmpDhtProtocol`, `AmpDirectoryProtocol`, `AmpDialBackProtocol` |
| L4 protocol ends | `serve/*Server`, `client/*ClientCoordinator` | `MediaRelayServer` / `MediaRelayClientCoordinator`, `CircuitRelayServer` / `CircuitClientCoordinator`, `DhtServer` / `DhtClient` — [SRC_LAYOUT § L4 protocols](docs/architecture/SRC_LAYOUT.md#l4-protocols-serve-and-client) |
| Reachability engine | `*Engine` | `ReachabilityEngine` |
| Feature Amp adapter | `*Transport` | `AmpDirectChatTransport`, `AmpChatBlobTransport`, … |
| Delivery plane | `*Orchestrator` | `MeshDeliveryOrchestrator` |
| Multi-step product flow | `*Workflow` | `ChatSyncWorkflow`, `AttachmentFetchWorkflow`, `GroupMembershipWorkflow` |
| Session state machine | `*Coordinator` / `*Manager` | calls stack (prefer these over `*Service`) |
| UI→functional edge | `*Ports` / `*Commands` | settings/CAS commands |

**Free-function modules:** name the **capability** (`AttachmentFetch`, `ChatBlobRequest`, `RegistrationClient`, `BlobQuota`), not `*Util` / `*Utilities`. Reserve `*Util` only for tiny cross-cutting pure bags (`CryptoUtil`, `PeerIdUtil`). Prefer one file ≈ one capability; do not merge into per-folder mega-utils. Nest helpers under an owner type only when that type is the sole caller.

**Agent one-liner:** Hub owns, Facade exposes, Store persists, Client speaks I/O, Protocol/Transport speaks Amp, Workflow orchestrates product steps, Engine is app/domain capability.

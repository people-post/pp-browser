# Runtime composition

**Tier:** architecture  
**Related:** [ARCHITECTURE.md](ARCHITECTURE.md) (system overview), [SRC_LAYOUT.md](SRC_LAYOUT.md) (layers / includes), [OWNERSHIP.md](OWNERSHIP.md) (parent-only destroy), [COMPOSITION_VOCABULARY.md](COMPOSITION_VOCABULARY.md) (no upward concepts through ports), [UI_FUNCTIONAL_BOUNDARY.md](UI_FUNCTIONAL_BOUNDARY.md) (UI vs functional contracts), [ops/CONFIGURATION.md](../ops/CONFIGURATION.md) (disk DTOs → service slices).

How **Application** relates to the main service modules at runtime: ownership, feature-link order, settings hot-reload, and **threading** (UI / IO / libp2p / media). Lifetime edges follow [OWNERSHIP.md](OWNERSHIP.md) (composition root owns services; children request stop).

For **what UI may call** (state / config / actions / events, facades vs ports), see [UI_FUNCTIONAL_BOUNDARY.md](UI_FUNCTIONAL_BOUNDARY.md). UI ↔ functional decoupling is **complete** (Phase 8, 2026-08): all presenters and `ShellHost` are app-owned; cross-presenter calls use notify ports or `Application` wiring.

## Layers (link / include direction)

```
app → feature → base → common
```

Feature libraries stay acyclic: settings / ai / messaging do not form a CMake chain; conversations invoke AI through `AgentInboundPorts`. Cross-controller wiring and SessionStore fan-out live in `src/app/` ([`ConfigApplyBridge`](../../src/app/ConfigApplyBridge.h)).

```mermaid
flowchart TB
  subgraph app_layer["app/"]
    Application["Application<br/><small>app/Application</small>"]
    ConfigApplyBridge["ConfigApplyBridge<br/><small>app/ConfigApplyBridge</small>"]
    Bootstrap["Bootstrap<br/><small>app/Bootstrap</small>"]
  end

  subgraph feature_layer["feature/"]
    SettingsLogic["SettingsLogic<br/><small>feature/settings/</small>"]
    AgentSession["AgentSession<br/><small>feature/ai/</small>"]
    ConversationsHub["ConversationsHub<br/><small>feature/conversations/</small>"]
    CallStack["CallStack<br/><small>feature/conversations/ — call media/CSM/lifecycle</small>"]
    ConversationsFacade["ConversationsFacade<br/><small>feature/conversations/</small>"]
    ShellHost["ShellHost<br/><small>feature/ui/</small>"]
    SettingsController["SettingsController<br/><small>feature/ui/</small>"]
    ChatController["ChatController<br/><small>gui/chat/</small>"]
  end

  subgraph base_layer["base/"]
    SessionStore["SessionStore<br/><small>base/data/</small>"]
    LocalizationService["LocalizationService<br/><small>base/i18n/</small>"]
    Theme["Theme<br/><small>lib/ui/</small>"]
    IdentityStore["IdentityStore<br/><small>base/people/</small>"]
    ThreadStore["SqliteThreadStore<br/><small>lib/messaging/</small>"]
    LlmClient["LlmClient<br/><small>lib/ai/</small>"]
    MediaEngine["MediaEngine<br/><small>base/media/</small>"]
  end

  subgraph libs["lib + base glue"]
    RmlUi["RmlUi Context<br/><small>lib/rmlui + base/render</small>"]
    Libp2p["Libp2pHost<br/><small>lib/libp2p + base/p2p</small>"]
  end

  Application --> ConfigApplyBridge
  Application --> ChatController
  Application --> ShellHost
  Application --> ConversationsHub
  Application -->|owns ConversationsFacade| ConversationsFacade
  ConversationsFacade --> ConversationsHub
  ConfigApplyBridge --> ConversationsHub
  ConfigApplyBridge --> ShellHost
  ConfigApplyBridge --> LocalizationService
  ConfigApplyBridge --> Theme
  ConfigApplyBridge --> SessionStore

  ChatController --> ShellHost
  ChatController --> ConversationsFacade
  ChatController --> AgentSession
  ShellHost --> ConversationsHub
  SettingsController --> SettingsLogic
  ConversationsHub --> AgentSession
  ConversationsHub --> Libp2p
  ConversationsHub --> IdentityStore
  ConversationsHub --> ThreadStore
  ProductStack -->|owns| ConversationsHub
  ProductStack -->|owns, runs as SessionParticipant| CallStack
  ProductStack -->|owns, runs as SessionParticipant| BroadcastHub
  ConversationsHub -->|reports its lifecycle to| ProductStack
  CallStack --> MediaEngine
  ShellHost --> RmlUi
  ChatController --> RmlUi
  SettingsLogic --> SessionStore
  AgentSession --> LlmClient
  LocalizationService --> SessionStore
```

## Runtime composition (who owns whom)

Solid arrows = ownership / wiring from the composition root. Dashed = coordination bridges (lifecycle or command hooks), not data ownership.

```mermaid
flowchart LR
  subgraph composition["Composition root"]
    App["Application<br/><small>app/</small>"]
    Bridge["ConfigApplyBridge<br/><small>app/</small>"]
    Store["SessionStore<br/><small>base/data/</small>"]
  end

  subgraph surfaces["UI surfaces"]
    Shell["ShellHost<br/><small>feature/ui/</small>"]
    Settings["SettingsController<br/><small>feature/ui/</small>"]
    Chat["ChatController<br/><small>gui/chat/</small>"]
    Contacts["ContactsController<br/><small>feature/ui/</small>"]
    PeoplePicker["PeoplePickerController<br/><small>feature/ui/</small>"]
    Pin["PinGateController<br/><small>gui/ — presentation</small>"]
    UnlockGate["ProfileUnlockGate<br/><small>base/crypto/</small>"]
  end

  subgraph services["Core services"]
    Hub["ConversationsHub<br/><small>feature/conversations/</small>"]
    Mesh["MeshHost<br/><small>pp-cpp-mesh — shared w/ pp-node</small>"]
    Agent["AgentSession<br/><small>feature/ai/</small>"]
    Locale["LocalizationService<br/><small>base/i18n/</small>"]
    ThemeNode["Theme<br/><small>lib/ui/</small>"]
    ClientCompat["ClientCompatController<br/><small>feature/ui/</small>"]
    Badges["BadgeAggregator<br/><small>feature/ui/</small>"]
    Input["InputCoordinator<br/><small>lib/ui/</small>"]
    Flow["FlowCoordinator<br/><small>feature/ui/</small>"]
    Call["CallController<br/><small>feature/ui/</small>"]
  end

  App --> Bridge
  App --> Hub
  Hub -->|owns MeshHost| Mesh
  Mesh -.->|same start path| Node["pp-node<br/><small>app/node/NodeBootstrap</small>"]
  App --> Shell
  App --> Chat
  App --> Settings
  App --> Contacts
  App --> PeoplePicker
  App --> UnlockGate
  App --> Pin
  App --> ClientCompat
  App --> Badges
  App --> Input
  App --> Flow
  App --> Call

  Bridge --> Store
  Bridge -->|Project + Apply| Hub
  Bridge -->|ChromePrefs| Shell
  Bridge -->|AgentConfig| Chat
  Bridge -->|Prefs| Locale
  Bridge -->|theme / appearance| ThemeNode

  Settings -->|flush disk DTOs only| Store
  Chat -->|AddConfigListener LLM| Store
  Chat -->|ConversationsFacade| Hub
  App --> Agent
  App -->|BindAgentPorts| Chat
  App -->|BindAgentInbound| Hub
  Chat -->|BindInputCoordinator| Input
  App -->|BindBadgeNotify BadgeNotifyPorts| Chat
  App -->|BindCallActions CallActionsPorts| Chat
  App -->|BindCallActions CallActionsPorts| Shell
  App -->|BindCallActions CallActionsPorts| PeoplePicker
  App -->|BindSource| Badges
  App -->|BindPorts| UnlockGate
  UnlockGate -->|UI ports| Pin

  App -->|WireShellPresentationEvents| Shell
  App -->|BindCommands SettingsCommands| Settings
  App -->|BindChatPorts / ContactsNotifyPorts| Contacts
  App -->|BindChatPorts| PeoplePicker
  App -->|BindPeoplePickerNotify| Chat
  App -->|BindPeoplePickerNotify| Call
  App -->|BindPinGateActions PinGateActionPorts| Shell
  App -->|BindFlowCoordinator FlowCoordinatorPorts| Shell
  App -->|BindFlowCoordinator FlowCoordinatorPorts| PeoplePicker
  App -->|BindUnlockEnsure UnlockEnsurePorts| Chat
  App -->|BindUnlockEnsure UnlockEnsurePorts| Settings
  App -->|BindUnlockEnsure UnlockEnsurePorts| Contacts
  App -->|BindUnlockEnsure UnlockEnsurePorts| PeoplePicker
  App -->|deferred startup| ClientCompat
  App -->|deferred startup| UnlockGate
  UnlockGate -.->|unlock gate| Settings
  Contacts -->|MessagingContactsPorts| Hub
  PeoplePicker -->|MessagingContactsPorts / MessagingPeoplePickerPorts| Hub
  Shell -->|MessagingShellPorts mesh reads via MeshHost| Hub
  Call -->|CallFunctionalPorts / CallUiBackend → CallStack| Hub
  App -->|owns ProductStack; CallUiBackend bound to its CallStack| Call
  Settings -->|ShellNavigationPorts / ShellFeedbackPorts| Shell
  Chat -->|ShellNavigationPorts / ShellFeedbackPorts| Shell
  Contacts -->|ShellNavigationPorts / ShellFeedbackPorts| Shell
  PeoplePicker -->|ShellNavigationPorts / ShellFeedbackPorts| Shell
```

## Settings / prefs hot-reload

Disk DTOs stay in `SessionStore`. Services expose **nested** slice types (`ConversationsHub::NetworkConfig`, `ShellHost::ChromePrefs`, …). [`ConfigApplyBridge`](../../src/app/ConfigApplyBridge.h) projects and applies only when a slice changes. Field-level howto: [CONFIGURATION.md](../ops/CONFIGURATION.md).

```mermaid
flowchart TB
  UI["SettingsController<br/><small>gui/ — section Flush</small>"]
  Disk["AppConfig · ProfilePreferences<br/><small>disk DTOs via SessionStore</small>"]
  Store["SessionStore<br/><small>base/data/ — notify</small>"]
  Bridge["ConfigApplyBridge<br/><small>app/ — Project* + last-slice gate</small>"]

  UI -->|SaveConfig / SaveProfilePrefs| Disk
  Disk --> Store
  Store --> Bridge

  Bridge --> N["ConversationsHub::NetworkConfig<br/><small>from AppConfig</small>"]
  Bridge --> P["ConversationsHub::PolicyPrefs<br/><small>from ProfilePreferences</small>"]
  Bridge --> Push["ConversationsHub::NotificationPrefs<br/><small>from ProfilePreferences</small>"]
  Bridge --> C["ShellHost::ChromePrefs<br/><small>from ProfilePreferences</small>"]
  Bridge --> L["LocalizationService::Prefs<br/><small>from ProfilePreferences</small>"]
  Bridge --> A["ChatController::AgentConfig<br/><small>from AppConfig</small>"]

  N --> HubA["ConversationsHub::Apply"]
  P --> HubA
  Push --> HubA
  C --> ShellA["Theme + ShellHost::Apply"]
  L --> LocA["LocalizationService::Apply"]
  A --> ChatA["ChatController::Apply"]
```

## Allowed edges (hot-reload / settings)

| From | To | Allowed? |
|------|-----|----------|
| Settings section flush | `SessionStore` SaveConfig / SaveProfilePrefs | Yes |
| Settings UI | `ConversationsHub::Apply*` / mesh / invite policy | **No** — go through SessionStore → bridge |
| Settings UI | register / rotate / UPnP / clear undelivered / reset profile / appearance / locales / reachability / PIN status | Via `SettingsCommands` (narrow args + views; app-filled); UI syncs state after — **no** `BindMessaging` / `Hub()` |
| `ConfigApplyBridge` | nested `Apply` on services | Yes |
| ChatController | full `AppConfig` listener | **No** — agent slice via bridge |
| ChatController | `SetOnMessagingReady / SetOnMeshReady ([SERVICE_CAPABILITIES.md](SERVICE_CAPABILITIES.md))` / reachability | **No** — Application owns |
| Application Run loop | `ConversationsHub::TickMesh` | **Removed** — hub policy on coordinator timer (t4) |
| UI presenter | Another controller `::Instance()` | **No** — coordinator or ports ([UI_FUNCTIONAL_BOUNDARY.md](UI_FUNCTIONAL_BOUNDARY.md)) |
| Functional system | `ShellHost::State()` mutation | **No** — UI ports / events |

## Threading

**Canonical doc:** [THREADING.md](THREADING.md) — hybrid ownership: coordinator + Amp MeshPump + owner threads + general worker pool.

UI on main thread; blocking HTTP/LLM on **worker pool** via `AppRuntime::PostWorker`; **coordinator** owns timer-driven policy (~1s hub / relay wake). Amp UDP drain is **MeshHost-owned** (MeshPump); mesh waits are completions, and L4 inbound CPU / disk work runs on the worker pool. Call media runs its own loops.

```mermaid
flowchart TB
  subgraph main["Main / UI thread"]
    SDL["Application::Run<br/><small>SDL event loop</small>"]
    UIQ["AppRuntime UI mailbox<br/><small>SequencedTaskRunner — RunUITasks</small>"]
    ShellTick["ShellHost · ChatController<br/><small>feature/ui/shell · feature/ui/chat</small>"]
    SDL --> UIQ
    SDL --> ShellTick
  end

  subgraph coord["Coordinator thread"]
    Coord["CoordinatorThread<br/><small>mailbox + timer wheel</small>"]
    RelayPoll["BackgroundSyncScheduler<br/><small>relay poll 2s fg; bg push only</small>"]
    HubPolicy["ConversationsHub policy<br/><small>peer sweep · mDNS · reachability</small>"]
    Coord --> RelayPoll
    Coord --> HubPolicy
  end

  subgraph pool["Worker pool 2–4"]
    Pool["WorkerPool<br/><small>Critical · Normal · Background</small>"]
    Http["HttpClient<br/><small>libcurl</small>"]
    P2pWork["MeshDeliveryOrchestrator · ConversationsHub<br/><small>relay sync / send</small>"]
    Pool --> Http
    Pool --> P2pWork
  end

  subgraph mesh_host["MeshHost-owned"]
    Pump["MeshPumpThread<br/><small>Drive on datagram / deadline</small>"]
    Amp["AmpStack / MeshRuntime"]
    Pump --> Amp
  end

  subgraph media_stack["Call media"]
    Cap["MediaEngine capture_thread"]
    Vid["MediaEngine video_thread"]
    Ring["CallRingtone thread_"]
  end

  UIQ -->|"PostWorker"| Pool
  Pool -->|"PostUI replies"| UIQ
  Coord -->|"PostWorker blocking HTTP"| Pool
  HubPolicy -.->|"mesh policy"| Amp
```

### Thread inventory

| Thread / queue | Owner class | Location | Role |
|----------------|-------------|----------|------|
| **Main / UI** | `Application` + `AppRuntime` UI mailbox | `app/` · pp-cpp-common `common/runtime/` | SDL loop, RmlUi, shell/chat; drained by `RunUITasks()` |
| **Coordinator** | `CoordinatorThread` | pp-cpp-common `common/runtime/` | Mailbox + timer wheel; relay poll + hub policy |
| **Worker pool** | `WorkerPool` via `AppRuntime` | pp-cpp-common `common/` · `common/runtime/` | HTTP, relay sync/send |
| **AI turn pool** | `AiTurnPool` (owned by `AgentSessions`) | `feature/ai/` | AI turns (LLM / tools); a streamed turn holds its thread, so they stay off the worker pool |
| **Amp MeshPump** | `MeshHost` | pp-cpp-mesh `host/` | `MeshRuntime::Drive` as datagrams arrive and when its next deadline comes (no libp2p `io_context`) |
| **Media capture / video** | `MediaEngine` | `lib/media/` | Dedicated capture + video encode loops |
| **Media devices** | `MediaDeviceArbiter` | `lib/media/` | Device thread: every audio / camera open / close / reopen; per-kind leases (mic + camera exclusive, speaker shared) |
| **Ringtone** | `CallRingtone` | `lib/media/` | Playback loop thread (speaker lease) |
| **Notification watch** | `ILocalNotifier` (Linux) | `foundation/platform/desktop/` | D-Bus watcher; joined in `Shutdown` |

### Cross-thread rules of thumb

- **UI** owns RmlUi and controller mutations. `AppRuntime::PostUI` from pool/coordinator.
- **Worker pool** runs blocking HTTP, LLM, relay orchestration. `PostTaskAndReply` is pool → UI.
- **Coordinator** runs fast policy only; posts blocking steps to pool (not Amp UDP).
- **MeshHost** owns the Amp pump; L4 work leaves the IO strand through the executors it is built with (`MeshExecutors`: `AppRuntimeMeshExecutors` maps them onto the worker pool); nothing waits on the mesh on a thread.
- **Pause/resume:** `AppRuntime::PauseBackgroundWork` / `ResumeBackgroundWork` pauses coordinator + general pool only (mesh/media follow their own lifetime).

Full model: [THREADING.md](THREADING.md).

## Notable modules

| Class | Location | Role |
|-------|----------|------|
| **Application** | `app/` | Owns the `ProductStack` (the profile session: the hub + participants; the app's quit and reset go through it), `ProfileSecretsEngine`, shell, all presenters (`SettingsController`, `ContactsController`, `PeoplePickerController`, `ChatController`, `ShellHost`), `AgentSession`, ClientCompat / BadgeAggregator / InputCoordinator / FlowCoordinator / CallController / ProfileUnlockGate / PinGate UI; binds ports; installs `ConfigApplyBridge` |
| **SessionStore** | `foundation/data/` | Live disk DTOs; notifies on save/reload |
| **ConfigApplyBridge** | `app/` | Projects nested service slices; fans out `Apply` |
| **ProductStack** | `feature/product/` | The profile session and the app's feature-level composition: owns the profile, the runtimes, the mesh, `ConversationsHub` (its messaging part, whose lifecycle points it hears as the hub's one `HubLifecycleListener`) and the features riding the profile as `SessionParticipant`s it runs at those points — `CallsParticipant` (owns `CallStack`) and `BroadcastParticipant` (owns `BroadcastHub`); the only feature module that sees conversations, calls and broadcast |
| **ConversationsHub** (`ConversationsCore`) | `feature/conversations/` | App-only messaging assembler: stores, HTTP Brief clients, inbox/P2P/groups/router, LAN mDNS, policy timers; owns `MeshHost` and the neutral mesh objects; reports its lifecycle to its one listener (the session, `HubLifecycleListener`) without naming what rides it; nested network/policy slices |
| **MeshHost** | pp-cpp-mesh `mesh/` | Shared mesh composition root (`NodeRuntime` + dial-back + circuit/media relay + reachability). App Hub and headless `pp-node` (`NodeBootstrap`) both own one — not a second libp2p stack |
| **CallStack** | `feature/calls/` | App-only call plane: media engine, CSM (with the calls' projection), mesh media bridge, CallMediaDirect, dial/hop helpers; owned by `CallsParticipant` |
| **ConversationsFacade** | `feature/conversations/` | Non-owning wrapper over `ConversationsHub&`; app-owned; chat / chat sub-presenters / messaging tools / settings+badge wiring call its methods (no direct hub peeks) |
| **ClientCompatController** | `gui/` | Relay client-compat check; app-owned; deferred startup |
| **BadgeAggregator** | `gui/` | Nav unread badges; app-owned; `BindSource` via `ConversationsFacade`; chat via `BadgeNotifyPorts` |
| **BadgeNotifyPorts** | `gui/` | Badge refresh / sessions unread for chat; app-filled from `BadgeAggregator` |
| **InputCoordinator** | `lib/ui/` | Key bindings; app-owned; chat registers Enter-to-send |
| **FlowCoordinator** | `gui/` | Modal overlay dismiss/step-back; app-owned; Shell + PeoplePicker via `FlowCoordinatorPorts` |
| **FlowCoordinatorPorts** | `gui/` | Modal begin/end/dismiss; app-filled from `FlowCoordinator` |
| **CallController** | `gui/` | Call ring / in-call chrome; app-owned; Shell binds for Rml chrome; chat starts/wakes |
| **PinGateController** | `gui/` | PIN overlay presentation; UI ports for ProfileUnlockGate; shell via `PinGateActionPorts` |
| **PinGateActionPorts** | `gui/` | PIN overlay submit/cancel/chooser; app-filled from `PinGateController` |
| **ProfileSecretsEngine** | `foundation/crypto/` | Profile PIN vault + DEK fan-out; **app-owned** (`unique_ptr` on `Application`; node owns its own in `NodeBootstrap`) — not a singleton; injected into `ProductStack::BindSecrets` (the session binds its messaging part, `ConversationsHub::BindSecrets`), `ProfileUnlockGate::BindSecrets`, `Bootstrap::Run` |
| **ProfileUnlockGate** | `foundation/crypto/` | Vault unlock policy + caller queue; messaging/UI via ports; presenters via `UnlockEnsurePorts`; secrets via `BindSecrets` |
| **UnlockEnsurePorts** | `gui/` | Ensure unlocked / unlock-in-progress; app-filled from `ProfileUnlockGate` |
| **ShellHost** | `gui/` | Window shell panes/nav; nested `ChromePrefs` |
| **LocalizationService** | `foundation/i18n/` | Locale catalogs; nested `Prefs` |
| **SettingsController** | `gui/` | Me-tab UI + flush via `session_store` port; holds injected `SettingsCommands` only (no messaging bind) |
| **SettingsCommands** | `feature/settings/` | Ports for session, identity, locale, appearance, reachability, PIN status, **Change PIN** (`change_pin` → app-owned vault), imperative ops; app binds implementations |
| **ChatSessionPorts** | `gui/` | Chat nav ports for contacts/people-picker; app-filled from `ChatController` |
| **ContactsNotifyPorts** | `gui/` | Contacts refresh/select for chat; app-filled from `ContactsController` |
| **PeoplePickerNotifyPorts** | `gui/` | Open-picker hooks for chat/call; app-filled from `PeoplePickerController` |
| **CallActionsPorts** | `gui/` | Call chrome/actions for chat, shell, people-picker; app-filled from `CallController` |
| **ProfileIdentityView** | `lib/people/` | Presentation projection of local identity |
| **ChatController** | `gui/chat/` | Chat UI + agent; nested `AgentConfig` |
| **AgentSessions / AgentSession** | `feature/ai/` | `AgentSessions` (held by `Application`) owns one `AgentSession` per conversation and the `AiTurnPool`; a session does turn plan/execute; GUI via `AgentUiPorts`; conversations via `AgentInboundPorts` (app-filled) |
| **AppRuntime** | pp-cpp-common `common/runtime/` (owners registered by the app, `feature/product/ProductOwners.h`; calls and broadcast name theirs, live's `common/media/MediaSessionsOwner.h`) | UI mailbox + worker pool + coordinator + owner threads |
| **Libp2pHost** | pp-cpp-mesh `mesh/` | Vendored host + asio IO thread |
| **MediaEngine** | `lib/media/` | A/V capture threads; encode/decode → libp2p direct or SFU send fn |
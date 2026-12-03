# Architecture

**Tier:** architecture

pp-browser is a native AI-oriented UI shell:

- **SDL3 + OpenGL3** — windowing and GPU presentation
- **Hard-forked RmlUi** — RML/RCSS layout and widgets ([`pp-cpp-ui`](https://github.com/people-post/pp-cpp-ui))
- **Amp mesh** — peer links in [`pp-cpp-amp`](https://github.com/people-post/pp-cpp-amp), the mesh on top in [`pp-cpp-mesh`](https://github.com/people-post/pp-cpp-mesh) ([MESH.md](MESH.md))
- **Agent** — `AgentSessions` keeps one `AgentSession` for the Home composer and one per conversation ([AGENT_CONVERSATION.md](../ui/AGENT_CONVERSATION.md#sessions-one-per-conversation)); an `AgentSession` plans a turn, `TurnExecutor` runs its tools (built-in or MCP)

Source code follows a four-layer layout — see [SRC_LAYOUT.md](SRC_LAYOUT.md). Runtime ownership and settings fan-out among app / messaging / shell / chat: [RUNTIME_COMPOSITION.md](RUNTIME_COMPOSITION.md). **Parent-only destroy** (lifetimes): [OWNERSHIP.md](OWNERSHIP.md). **What a component is** (one state, one thread, one reason to change, a narrow surface, testable alone; the component card): [COMPONENTS.md](COMPONENTS.md). **UI ↔ functional boundary** (state, config, actions, events): [UI_FUNCTIONAL_BOUNDARY.md](UI_FUNCTIONAL_BOUNDARY.md). **Networking:** [NETWORKING.md](NETWORKING.md) (HTTP + Amp mesh). Voice/video call planes: [CALLS.md](CALLS.md).

```
Application → Backend (SDL_GL3) → RmlUi Context
           → DocumentLoader / Theme / DataModelHost
           → AgentSessions → AgentSession → TurnExecutor → tools / McpClient
```

Presentation (RML/RCSS) is separate from behavior (C++ controllers, the agent and its tools).

## Chat agent

Multi-turn chat uses a shared [`Conversation`](../../src/base/ai/conversation/Conversation.h) transcript for UI and LLM context. See [AGENT_CONVERSATION.md](../ui/AGENT_CONVERSATION.md).

## Dynamic RML (`RmlMount`)

Runtime UI updates use [`src/gui/shell/RmlMount.cpp`](../../src/gui/shell/RmlMount.cpp):

- `MountInner` — browser-like inner markup mount (`SetInnerRML`) with optional validation, focus, and scroll preservation (`data-mount-id`)
- `InjectRcss` — merge dynamic RCSS into the active document (re-inject by `source_tag` replaces prior rules)
- `DocumentLoader::MountFragment` — mount into a live container without closing the active document

## Window Shell

Chat uses the role-based shell in [`src/gui/shell/ShellHost.*`](../../src/gui/shell/ShellHost.cpp):

- **ShellLayout** (`lib/ui/ShellLayout`) — Compact/Expanded modes (768dp breakpoint)
- **ShellHost** — Primary/Secondary/Auxiliary panes, overlays, Safari-style compact toolbar
- **ShellInterruption** — Escape dismiss ordering
- **ShellFeedback** — Banner, toast, alert/confirm dialog

See [WINDOW_SHELL.md](../ui/WINDOW_SHELL.md).

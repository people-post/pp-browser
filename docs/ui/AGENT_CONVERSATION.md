# Agent conversation model

**Tier:** product / UI

pp-browser chat uses a **conversation-first** design: one shared transcript drives both the UI and LLM context. The goal is natural follow-up chat without the model forgetting prior turns.

## Principles

| User expectation | Design response |
|------------------|-----------------|
| Follow-ups work | Durable transcript fed into every LLM call |
| New chat = fresh start | A new chat is a new AI thread (`CreateNewAiThread`) with its own `AgentSession` and transcript |
| Long threads stay usable | Sliding-window context policy trims oldest turns |
| Tool noise stays invisible | Tool-call messages live in ephemeral turn buffer only |
| UI and model stay aligned | One `Conversation` object, dual render fields per turn |

## Three layers

```
Transcript (Conversation)     — user_text + assistant_raw, cross-turn
Context view (IContextPolicy) — system + trimmed history + current user, rebuilt each turn
Turn execution (turn_scratch) — tool calls / search injections, current turn only
```

## Core types

[`src/lib/ai/conversation/`](../../src/lib/ai/conversation/)

- **`TranscriptEntry`** — one user message and optional assistant reply
  - `user_text`, optional `user_payload` (LLM-only structured JSON fence), `assistant_raw` (LLM context)
  - `assistant_rml`, `chat_actions` (click handlers for chips; UI, filled after parsing)
- **`Conversation`** — in-memory transcript + optional `ConversationSummary`
- **`IContextPolicy`** — builds LLM message list from transcript
- **`SlidingWindowContextPolicy`** — v1 policy: recent turn pairs + char/token budgets
- **`TurnCoordinator`** — `BeginTurn` / `CompleteTurn` orchestration

## Sessions: one per conversation

[`AgentSessions`](../../src/feature/ai/AgentSessions.h) (held by `Application`) owns the turns. The Home composer has one fixed `AgentSession` (Conversation mode, no thread); every thread (AI thread, or a person chat for `@ai`) gets its own `AgentSession` the first time it asks, so a thread's permission card, a question the app asked back and its events stay with it. One spare session is kept configured, so a thread's first question does not wait for a configure; a new thread takes it and the next spare starts configuring. A configure connects to no MCP server (B210): the first turn that needs MCP tools (a payload plan such as a feed chip, or any turn of a non-brief preset; never a streamed brief question or an app action) starts the connect on `SharedMcpTools`' own thread, after its question is stored; every turn that needs it waits for that one connect in a wait a stop ends at once (the connect then finishes in the background for the next turn), and every session reuses it until the configuration changes. A server that did not answer at all (offline) is not dialed again for 45 s: turns meanwhile go without MCP tools at once, and a feed turn skips its re-list wait. Any other incomplete connection is not kept, so the next such turn connects again. Destroying the sessions never waits for a connect. Settings (configuration, tool hook, permissions, thread store) reach every live session and every later one; the events of all sessions come out of one queue, each carrying its thread (except Error events, which carry none today), and the brief_AI role that answered a chat last is kept across sessions.

- **Cap.** Up to `kMaxConcurrentTurns` (3) thread turns run at once for a brief_AI key from the account's registered slot (`brief_llm_api_key`; by the slot, never the key's text: `LlmConfig::brief_key_registered`, release-compatibility RC018 item 2), `kMaxConcurrentGuestTurns` (1) for a guest key (the guest slot; the gateway allows a guest 10 requests a minute and a turn may take two) or no key yet (it is minted after launch): `MaxConcurrentTurnsFor(config)`. Another provider's own key keeps 3. The Home composer's turn does not count, nor does a Home permission card; resuming a thread's card counts from the tap. Only the client limits this today; a per-user limit at the gateway (`user_concurrency`) is requested from its owner.
- **`SubmitOutcome`.** `Submit*` answer `Started` (it runs, or starts once that session has configured), `Full` (the cap is reached: nothing was taken, the UI queues it), `BusyHere` (this thread's turn runs) or `Ignored` (empty text, a button tool outside the whitelist). `CanStart(thread)` asks the same without submitting; the messaging router asks it per thread before it stores or relays anything. A question is never dropped silently.
- **Closing.** A thread's session closes after 10 minutes with nothing open (no turn, no configure, no card waiting, no unexpired question asked back); the next question rebuilds it. Above 6 live sessions (Home and the spare included) the least recently used idle one closes at once; if none can, one more opens anyway.
- **Stop.** The stop key stops the open thread's turn only; the other chats go on answering. Pausing or quitting the app stops all.
- **Threads.** Turns run on `AiTurnPool` (`kTurnPoolThreads` = 3 + Home + 2 for a turn's next step and stopped turns still leaving; owned only by `AgentSessions`, sessions hold it weakly), not on the app's worker pool: a streamed answer holds its thread to the end. When no turn thread is free `CanStart` answers `Full`. The pool is outside the runtime's teardown gate, so `AgentSessions` stops and joins its turns itself (destructor; `StopTurnsAndWait` before a profile or chat reset: cancel, wait for configures, then for the turn threads).
- **App actions.** Tools run on the turn's thread. `ToolMeta::app_state` tools (they read or change chats, contacts, settings) run one at a time across all sessions (`ToolRegistry::Execute`); `ToolMeta::ui_thread` tools (`open_conversation`, `start_conversation`, every settings tool but `probe_reachability`: the SessionStore has no lock and lives on the UI thread) run on the UI thread while the turn waits at most 5 s (then it fails and never runs late). Network-only tools (`search_people`, `register_user`, `update_profile_nickname`, `probe_reachability`, MCP, web search) are neither. Every wait gives up at once when the turn is stopped or the app is quitting; on the UI thread itself a tool runs without the lock.

**The chat screen.** Every chat whose turn runs shows "thinking", its stop key and its own step label; streamed answers are kept per chat. An AI send goes out when the sessions can start it (`can_start`), queues when they are `Full`, and is held in the composer while its own chat answers. The queued question shows as a dimmed bubble with the note "同时最多答 3 个，排队中" / "Up to 3 chats answer at once — queued" (`chat.ai_queue.pending_cap`, the cap from the sessions; a guest, one at a time, sees `chat.ai_queue.pending`); one Escape cancels it. When a turn ends, queued questions start in order for as long as the sessions can take them. A send made while the assistant is still connecting is held per chat (`HeldAgentSend`).

**A busy brief_AI** (contract section 8). HTTP 429 with `code: "server_busy"`, or an `error` event with that code before any token, means brief_AI as a whole is busy: `BriefTurnRunner` waits 3 s and asks once more within the same turn (the chat keeps "thinking"; a stop ends the wait; a step label the first attempt showed is not shown again). Text already shown is never retried. `user_concurrency` and `rate_limited` (the gateway's per-user limits) and a 429 without a `code` (read as `rate_limited`) are not retried and keep their existing words. Worst case with brief_AI's 8 s model-slot wait: about 19 s of "thinking" before the error. The fake server `DEV/tools/fake_brief_ai.py --mode busy429|busy-event [--busy-count N]` reproduces both.

**Going back to one answer at a time:** set `kMaxConcurrentTurns` (and, if wanted, `kMaxConcurrentGuestTurns`) in `src/feature/ai/AgentSessions.h` to 1. Nothing else changes: the screen follows the sessions' `can_start`, and the queue note falls back to "Queued · waits for the answer in another chat".

## Turn flow

1. User sends → transcript append (conversation or thread store)
2. Context policy builds messages → `AgentSession::turn_scratch`
3. **Plan** — `PayloadTurnPlanBuilder` for known UI payloads, else `TurnPlanner` (LLM)
4. **Execute** — `TurnExecutor` runs planned tools into `turn_scratch`
5. **Synthesize** — synthesis LLM produces blocks JSON (skipped when `render_mode: people_list`)
6. **Validate** — `StructuredTextParser`; one output repair retry on parse failure
7. Final assistant text → transcript / thread store → UI parses → `SetAssistantDisplay`

Natural-language turns add one planner LLM call. Structured UI actions (form submit, article chips, pagination) skip the planner via the payload fast path. One typed sentence takes that path too: a short request for the Brief feed ("给我今天最新的简报", "latest briefs") in an AI thread or the Home composer gets the same payload as the Home "Latest briefs" chip (`ChatController::SendUserText`, `gui/chat/BriefFeedIntent.h`), so the app shows the feed without a model call. The match is an allowlist: besides 简报 / briefs / briefing only request and time fillers may appear, so a question about a brief already on screen, a briefing to write, or any other sentence goes to the AI. The sentence's language picks the feed (Chinese → cn, English → en).

### Streamed answers (brief preset)

With `llm.preset = "brief"`, a natural-language turn in the assistant panel or an AI thread does not run steps 3–6. After step 2, `AgentSession::StreamBriefTurn` sends the message plus the thread's own user/assistant history (last 6) and the `ConversationSummary` to the brief_AI stream endpoint (`BriefAiClient`, contract: brief_AI `docs/contracts/pp-client.md`) and relays events: `AssistantDelta` (accumulated Markdown text), `ToolActivity` for `status`, then `AssistantReady` with `RenderMode::Markdown` and the `sources` list. Whether the message is an app action is judged on the device first: before streaming, `AppActionClassifier` (`lib/ai`, wordlist `AppActionWords.h`, Chinese and English, no model) checks the text against the messaging/settings tools; a hit goes straight to step 3 and nothing is sent to brief_AI. A miss streams, the same tool names are sent as `client.capabilities`, and the backend's own judgement stays as a fallback: on `handoff` the turn continues at step 3 with `turn_scratch` already built. A turn with an image is never judged or handed back. Metric `ai.handoff` carries `src=local|server` and `tools` (0 = probably mis-judged). `Cancel()` drops the connection; a partial answer is persisted with `finish_reason` `cancelled` / `error`. UI payloads (buttons, forms) always take the local path. In-chat `@ai` (`ScopedAssist`) in its local mode also streams through brief_AI, so the answer has the current date, retrieval and sources; it is not judged as an app action, sends no capabilities (never handed back), and the answer is stored on this device only (`relay_visible = false`). The shared modes `@ai+` / `@ai++` stream the same way (since #394 — the brief gateway has no completions route); the chat UI then relays the answer to the other side and stores it once, as the relayed message. **In-chat `@ai` sends only the question** on either path: no history and no summary go out (`BuildAssistContext` on the local path, an empty history on the stream), so the other person's messages never leave the device for it; `@ai+` / `@ai++` only decide who sees the answer. In an AI thread an `@ai` prefix is stripped before the message reaches the agent. `PP_BROWSER_BRIEF_STREAM_URL` points the stream at a local fake server for development.

**The ask-AI panel asks nothing about the open chat.** The panel (`AskAiPanel`: the phone's half-screen sheet, the wide layout's side panel, [WINDOW_SHELL.md](WINDOW_SHELL.md)) sends what was typed into it to the panel's own AI conversation and nothing else: no message, title or participant of the chat it sits beside. Which conversation (the rule: every entry that calls the panel up from somewhere else starts a new conversation; inside the AI's own page it continues): the phone chat's "More → Ask AI" (`ChatMenu`, one person only), the floating dot's panel (`Dot`) and the wide layout's side panel (`Side`) share the `fresh_` rule and code and start a NEW AI conversation each time they are opened (made by the first question, so opening and closing without asking leaves no empty chat; follow-ups while open continue it; closing and reopening starts another); a Home chip on the AI home (`HomeChip`) asks at once in the shared conversation (the AI chat used last); a setting's "?" is the PP 客服 chat; a message's own "Ask AI" quotes that message into the composer with `@ai ` and opens no panel. The chat-bound AI is `@ai` / `@ai+` / `@ai++` typed in the composer. A message's own "Ask AI" (menu, long press / right click) is the separate path that quotes that one message into the composer with `@ai `. The thread menu's "Ask AI" (phones) is offered in a chat with one person only, not in a group or an AI chat. Long press / right click on one bubble of the panel offers "Copy" for that bubble's plain text (there is no select-all).

**Image questions.** In an AI thread (and the Home composer) with the brief preset, the attach icon picks one image (`PrepareAiImageFromFile`: re-encoded, at most 1.5 MB, metadata dropped) that goes with the next question as `BriefAiRequest::image` (`AgentSession::SubmitToThread(..., AgentImageTurn)`). Such a turn always takes the streamed path, sends no capabilities and is never handed back; with any other preset the turn fails with an error. Follow-up questions do not resend the image. The thread stores the question as text `"[Image] <question>"`, so later history reads that marker; the bytes never go into the thread. The image itself is kept like a received chat attachment: private CAS under the profile DEK (`AttachmentFetchWorkflow::StoreLocalImage`) plus the thread's `blobs_view/` file for display, and the message carries `ThreadMessage::ai_image_json` (`AiImageRef`: content hash, mime, pixel size) inside its encrypted envelope. The bubble materializes the view from the CAS when it is missing (restart, view wipe), so the thumbnail survives restarts; only while locked, or when the store failed, does the localized marker alone remain. The store runs on a worker and the question is submitted from its reply. Deleting the thread, clearing its history or deleting the question ("delete for me") deletes the AI image from the CAS (`DeleteThreadMedia` / `DeleteMessageMedia`; it has no copy elsewhere). The composer's pre-send preview is a session file under `threads/ai-images/blobs_view/`, removed on send or discard, and the directory is cleared when messaging comes up. An empty question sends the localized default ("Describe this image."). Metrics: `ai.turn` carries `image` and an `image_kb` bucket only.

### App actions on the device (brief preset, B99)

A sentence the word table classifies as "operate the app" ("搜索用户 ken", "关掉通知", "打开和 Tom 的聊天",
"看一下我的设置") never reaches a model:

1. `ClassifyAppActionMatch` (`lib/ai/AppActionClassifier`) names the tool and the matched spans.
2. `BuildLocalTurnPlan` (`lib/ai/LocalActionPlanner`, rules in `DEV/PLAN-local-app-actions.md` §A) reads the
   parameters from the sentence: the text after the hit up to the first stop word for search queries and
   nicknames, word tables for booleans and enums, the local contact list (remark first, then nickname) for
   conversations. Anything unclear — no value, both on and off, a negation, a compound sentence for a
   nickname, several matching contacts — becomes a question (`LocalAsk`) or a people list (`LocalAmbiguous`);
   a "how / why" question is handed to the stream instead; `@ai+` / `@ai++` with an app action answer
   "not shareable". Nicknames and registration always go through the permission prompt, even when the tool is
   set to "always allow".
3. The plan runs through the existing `ExecutePlan` (permissions, parking, resume) with `TurnPlan::local`;
   `ContinueAfterExecution` renders the result with the templates in `lib/ai/LocalActionRender` (settings
   cards, "done" sentences, people lists) — no synthesis or repair call.
4. A question asked back is remembered for two minutes (`pending_local_action`); the next message in the same
   thread is read first for the missing parameter (cancel words end it; a how/why question or a new full
   command replaces it; a second unclear answer gives up).
5. People-list rows and the "search the directory" / "add a remark" buttons carry a direct-action payload
   (`{"type":"local_action","tool":…}`) that `AgentSession::SubmitLocalAction` runs with a whitelist
   (`open_conversation`, `start_conversation`, `search_people`; `edit_remark` opens the contact page).
6. A brief_AI handoff carries `capability`; the device runs the same planner for that tool and never hands
   the turn back to the stream (a question becomes the tool's own ask).

Every message these steps produce is stored with `generation = "local_action"` (or
`TranscriptEntry::local_action` in the home composer) and is skipped by the stream history, the model
context, the sliding window and compaction: a contact's remark can appear on screen but never in a request.
Other presets keep the planner / synthesis pipeline unchanged. Metric: `ai.local_action` (tool, outcome).

### Tool permissions (mutating tools)

Before executing a planned tool with risk `write` / `destructive` (or `mutating`), `TurnExecutor` consults `ToolPermissionPolicy` against profile `tool_permissions`:

An MCP tool's risk comes from `SchemaAdapter::RiskClass` (name floor, then the server's `destructiveHint` / `readOnlyHint`). The server's `readOnlyHint` is trusted only for the promoted server; a custom server's tool is at least `write`, so it asks the first time and the user may choose Always allow (PB-055).

| Verdict | Behavior |
|---------|----------|
| Allow | Execute |
| Deny | Fail the turn with a clear error |
| Ask | Stop the turn, emit an in-chat `choice` (Allow once / Always allow / Deny), **park** the plan |

At most **one** `ParkedApproval` is active per session. Resume payload:

```json
{ "type": "tool_permission", "approval_id": "…", "decision": "allow_once|allow_always|deny" }
```

Handled in `ChatController::HandleLocalAction` → `AgentSession::ResumeToolPermission` (strict `approval_id` validation). New user messages cancel the park. Always allow / Never persist under Me → Security → Assistant tool permissions. See [I005](../../projects/ai-centric-interface/DECISIONS.md#i005--in-chat-tool-permissions-parked-approval).

### Settings / Govern tools

`SettingsToolProvider` (`feature/settings/SettingsTools.*`) registers Me-tab capabilities (prefs, reachability, mesh flags, LLM/integrations **status**) into `lib/ai/ToolRegistry` (no `feature/ai` link). Wired from `Application` alongside `RegisterMessagingTools`. Mutating settings tools use the same Ask park as other write tools. Identity register/nickname stay on messaging tools — not duplicated.

## Turn planning

Each agent turn produces a [`TurnPlan`](../../src/lib/ai/TurnPlan.h):

| Field | Purpose |
|-------|---------|
| `source` | `payload` (deterministic) or `planner` (LLM) |
| `response_goal` | `display_feed`, `summarize`, `answer_question`, `headlines`, `people_discovery`, `general` |
| `tools` | Ordered tool calls the runtime executes before synthesis |
| `render_mode` | `blocks` (default) or `people_list` (deterministic long_list, skips synthesis) |
| `synthesis_hints` | Per-turn guidance for the synthesizer |

**Payload fast path** — [`PayloadTurnPlanBuilder`](../../src/lib/ai/PayloadTurnPlanBuilder.cpp) maps known `user_payload` shapes (article actions, `blog_articles` pagination, form submissions, chip tool payloads) without an LLM call.

**NL path** — [`TurnPlanner`](../../src/lib/ai/TurnPlanner.cpp) emits a JSON plan; one repair retry on invalid output.

[`AgentSession`](../../src/feature/ai/AgentSession.cpp) runs plan → execute → synthesize → validate. The synthesis LLM may request additional tools (refinement loop) when planned results are insufficient. Per-turn metrics are logged via [`TurnTrace`](../../src/lib/ai/TurnTrace.h).

| Goal | Typical source | Expected reply shape |
|------|----------------|----------------------|
| `display_feed` | Article list / pagination payloads | `long_list` + short intro |
| `summarize` | Article action payloads | Heading + concise paragraph/card |
| `answer_question` | Planner (NL) | Answer paragraph first; sources as support |
| `headlines` | Planner (NL) | `list` of real headlines |
| `people_discovery` | Planner or people chip payloads | `long_list` in working set (identity-first rows; Add/Message by contact state) |
| `general` | Fallback | Blocks that best serve the ask |

**Finding or adding a friend:** a request containing a person's ID, name, or nickname uses
`search_people` and shows the existing people list. Full `account:…` IDs use exact
directory lookup; names and nicknames use directory search. People-only discovery plans (including
those with a default `general` goal) render as `people_list`; explicit question/summary plans keep
their synthesis. A real result offers **Add contact**; an existing contact offers **Message/View**;
an empty result says no people were found. The user selects the row's Add action to save the person
through `ContactActionDispatcher`; the native AI tool catalog does not expose `add_contact`.
Questions specifically about saved contacts use `list_contacts`. Raw mesh PeerId addition is deferred.

## Dual-channel user messages (`user_payload`)

Some UI actions (notably **form submit**) send two representations of the same user turn:

| Channel | Field | Audience |
|---------|-------|----------|
| Display | `user_text` | Chat bubbles (human-readable) |
| Structured | `user_payload` | LLM context only (JSON string) |

`SlidingWindowContextPolicy` formats user messages for the model via `FormatUserContentForLlm()`: when `user_payload` is set, the LLM sees `user_text` plus a hint that `user_text` is primary and a fenced ` ```json ` block for the structured payload. The UI continues to render `user_text` only.

`Conversation::AppendUser(text, payload)` and `AgentSession::Submit(text, payload)` accept the optional payload.

## In-chat forms (single active form)

Chat forms are inline RML inside assistant bubbles (see `ChatFormHelper`, `ChatController`):

| Rule | Behavior |
|------|----------|
| Single active form | Only the latest unsubmitted form on the current assistant turn is editable |
| Expire on progression | Sending any user message or submitting a form disables older forms |
| Re-offer | The model may emit a new form in a later assistant reply; that becomes the new active form |
| Submit | `submit_form(entry_id, form_id)` reads DOM values, sends `user_text` from `data-submit-template`, and `user_payload` as `{"type":"form_submission",...}` |

### Chat actions (indexed dispatcher)

Suggestion chips use `send_chat_action(entry_id, index)` instead of embedding message text in RML. The transcript stores `chat_actions[]` on each assistant turn (`label`, `message`, optional `payload`). `__ENTRY__` in parser output is replaced with the real entry id at display hydration.

Legacy inline `send_suggestion('...')` in stored RML still works for older turns.

Mock chat: type `form` (without LLM configured) to exercise the booking form sample.

## Configuration

Optional `context` section in `config.json`:

```json
{
  "context": {
    "max_turn_pairs": 6,
    "max_recent_chars": 6000,
    "max_input_tokens": 8000,
    "token_estimate_margin": 0.85,
    "max_summary_chars": 2000
  }
}
```

Defaults apply when omitted (see `DefaultContextBudget()` in `ConversationTypes.h`).

## Relation to user-ai

Inspired by user-ai turn-pair windowing and prepare/complete turn split. Simplified for local 1:1 chat:

- **Kept:** sliding window, char budgets, turn index, session id
- **Deferred:** curation, retractions, digest consolidation, retrieval — add via new `IContextPolicy` or `ICompactionService` when needed

## Compaction (v3 — D039/D040)

Long AI threads persist a **`ConversationSummary`** in the thread store (`GetThreadMemory` / `SetThreadMemory`). After **`kCompactionTurnThreshold` (20)** text turns since the last summary, `ThreadCompactionService` runs an async compaction job and stores a trimmed summary (max **`kMaxSummaryBytes`**, 8 KiB).

**Context assembly:** `GetMessagesForContext` returns messages after `compacted_through_display_order`, keeping at least **`kCompactionMinTurnsKept` (6)** recent turn pairs. `ThreadContextPolicy` filters to `content_type=text` (+ selected `system`) for LLM input — rich P2P payload types do not enter agent context unless summarized as text.

**Forget memory:** clearing the summary key leaves the transcript intact (`ClearMessages` with `forget_memory`).

## Extension roadmap

| Phase | Work |
|-------|------|
| v1 | Conversation + sliding context + New chat |
| v2 | `IConversationStore` for disk persistence |
| v2 | Multi-session sidebar switching |
| v3 | `ICompactionService` → `ConversationSummary` for very long threads | **Done** — see [Compaction](#compaction-v3--d039d040) |
| v3 | Transcript edit / "forget that" APIs |
| v4 | Retrieval-augmented `IContextPolicy` |

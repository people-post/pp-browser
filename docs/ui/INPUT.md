# Input handling architecture

**Tier:** product / UI

pp-browser routes user input through four layers. Each layer has a single responsibility; feature logic does not belong in SDL glue or scattered `Context` forks.

## Layers

```
SDL events
  → integration/platform/RmlSDL::InputEventHandler  (translate only)
  → Rml::Context::Process*                    (focus, hover, click, keyboard, touch gestures)
  → SelectionController (selectable="text")   (static text selection)
  → lib/ui/ContextMenuHost                   (right-click / long-press edit menu)
  → lib/ui/InputCoordinator                  (global keyboard shortcuts)
```

| Layer | Location | Responsibility |
|-------|----------|----------------|
| Platform | `src/foundation/platform/ui/` host + pp-cpp-ui `backend/` | SDL → `Context::Process*`; HiDPI; mouse position sync before button events |
| RmlUi core | `pp-cpp-ui rmlui/Source/Core/Context.cpp`, `ClickRouting.cpp` | Focus/hover/click; iOS-aligned touch deferral for static text; long-press callback |
| Fork selection | `SelectionController`, `ElementSelectableText` | Document-wide selection; desktop drag-select; touch word select via long-press / double-tap |
| Editor widgets | `WidgetTextInput` | Focused `input`/`textarea` selection, cursor, IME, cut/paste |
| Context menu | `src/lib/ui/ContextMenuHost.*` | Extensible Copy / Select All / Paste panel; desktop right-click; mobile long-press |
| Base UI | `src/lib/ui/InputCoordinator.*` | Shortcuts not declared in RML (Escape quit, Enter-to-send) |

**Selection interaction** is split: read-only bubbles use `SelectionController` (drag without stealing focus from the composer); editors use `WidgetTextInput` when focused. **Selection rendering** is shared: `SelectionHighlight` resolves colors from RCSS `selection` rules and builds highlight quads; static text paints per `ElementText`, editors paint during `FormatElement`.

`pp-cpp-ui rmlui/reference/backends/` backs RmlUi unit-test shell. The running app uses pp-cpp-ui `backend/` plus product `BrowserHost` in `src/foundation/platform/ui/host/`. Edit product host for app runtime behavior; edit pp-cpp-ui `backend/` for shared Platform_SDL / Renderer_GL3.

## Event flow (keyboard)

1. `Backend::ProcessEvents` receives `SDL_EVENT_KEY_DOWN`.
2. **Priority phase:** `InputCoordinator::ProcessKeyDown(..., priority=true)` — Escape, Enter-send when draft is focused.
3. **RmlUi:** `Context::ProcessKeyDown` — `SelectionController` Ctrl+C, then focus `keydown`.
4. **Fallback phase:** `InputCoordinator::ProcessKeyDown(..., priority=false)` — reserved for lower-priority shortcuts.

Returning `false` from a binding or callback means the event is consumed.

**Return / Enter in a message box** (`src/gui/chat/ComposerReturnKey.h`): decided by the input method, not by the layout or the OS. The chat / Home box (`draft-input`) and the send-preview text (`ps-text`, wide layout) send on Enter only when no on-screen keyboard is up (`SoftKeyboardShowing()`: iOS from the part of the keyboard frame that lies on the screen, a hardware keyboard's shortcut bar is too short to count; a floating or split iPad keyboard is **unverified** (it counts only if iPadOS reports a non-empty on-screen frame; the `ScreenKeyboard` INFO line "soft keyboard up/down" shows what it reports); Android from the height the safe-area publisher measured, at least 120 dp so an IME's thin toolbar strip over a hardware keyboard does not count; false on desktops). With the on-screen keyboard up, Return is a line break and the send button sends. Shift+Enter is always a line break. An Enter that confirms an IME candidate (`ImeIsComposing`) is neither: the binding lets it go and the engine's own guard keeps it from the field. The ask-AI panel's box (`ask-ai-input`) has no Enter binding: Return is a line break there on every keyboard.

## Event flow (pointer)

1. SDL mouse events → `InputEventHandler` → `Context::ProcessMouse*`.
2. `ProcessMouseButtonDown` refreshes hover, stores the deepest hit as `active` (press target), updates focus, starts selection via `SelectionController::OnPointerDown`, dispatches `mousedown`.
3. `ProcessMouseMove` calls `SelectionController::OnPointerMove` while dragging.
4. `ProcessMouseButtonUp` calls `SelectionController::OnPointerUp`, then resolves and dispatches `click` via `ClickRouting::ResolveClickTarget(active, hover, …)`:
   - **Tier 1:** press and release on the same element or ancestor/descendant chain → click goes to the release hover (e.g. `<option>` inside `<select>`).
   - **Tier 2:** same interactive ancestor (`button`, `data-event-click`, form control) and pointer still inside → click goes to that control (layout drift, sibling children under a chip).
   - **Tier 3:** non-interactive press with focus or geometry fallback.

## Event flow (touch)

On touch devices (`SDL_HINT_TOUCH_MOUSE_EVENTS=0`), finger events map to `Context::ProcessTouch*`.

**Scroll feel (overflow containers):**

- Finger-down tracking is 1:1, with rubber-band resistance past the top/bottom (or left/right) edges.
- Axes with `overflow: auto` and no overflow range do not move (no sideways wiggle on full-width lists).
- On lift, fling velocity is estimated from recent touch samples (~100ms window) and applied as inertial coast (hard-clamped until edge contact, then a gentle spring settle).
- Fling/settle lock to the dominant axis and never write non-scrollable axes (fixes diagonal X coast after lift).
- Overscroll settle uses a stretch-scaled spring: farther past the edge → faster snap-back.
- Releasing while overscrolled (or flinging into an edge) spring-settles back into range with a light bounce.
- Touching again interrupts coast / settle immediately.
- Account sheet pull-to-dismiss blocks top-edge rubber-band and pins list scroll at top so dismiss owns the gesture.

**Read-only chat bubbles (iOS Messages / Safari):**

- Finger down does **not** start selection.
- Vertical drag scrolls; selection is not armed.
- Long press (~500ms) selects the word under the finger and opens `ContextMenuHost`.
- Double-tap selects the word without opening the menu.
- Drag after long-press / double-tap extends the selection.
- Quick tap outside an existing selection clears it.

**Composer textarea (iOS UITextView):**

- Tap places the caret via `WidgetTextInput` (touch still synthesizes mouse down).
- Long press opens the edit menu (Copy / Paste / Select All).
- Double-tap on an **empty** field opens the same edit menu (see [Context menu](#context-menu)); with text in it the double-tap selects a word. On touch a double tap is two taps on the **same empty field** within 0.5 s, matched by field, not by point, so it also works when the first tap brought the keyboard up and moved the field (the engine's own double click needs the second touch within 3 dp of the first).

**Compact chat overlay / drill-down:**

- Swipe-back starts only from the left edge (~20dp) or overlay chrome, not from bubble content.
- Settings detail (Me sheet) uses the same edge swipe-back; vertical dismiss-from-anywhere on the sheet remains available — axis lock picks the winner after the drag deadzone.

## Selection handles

When a non-empty text range is selected, iOS-style **lollipop handles** appear at the visual start and end of the range (static chat bubbles and composer textarea).

- **Static bubbles:** `SelectionController` renders handles via `ElementSelectableText` after child text (overlay pass).
- **Composer:** `WidgetTextInput` renders handles in `OnRenderOverlays` after the internal text elements.
- **Drag start handle** moves only the range start; **drag end handle** moves only the range end.
- **Touch:** handle hits are tested before scroll slop and before content selection; handle drag sets `selection_armed` and blocks scroll.
- **Desktop:** same handle hit-test runs in `ProcessMouseButtonDown` before `OnPointerDown`.

Handles are hidden during active content drag-select; they appear after release (or immediately after long-press / double-tap word select once dragging ends).

Static handles render in `Context::Render` after the document tree, with clip masks disabled so rounded bubble corners do not stencil them away.

### Debug markers (optional)

Pass `-DRMLUI_DEBUG_SELECTION_HANDLES=ON` at configure time to draw **magenta squares with yellow crossbars** at the computed start/end anchor positions (useful if handle rendering regresses). Default is off.

## Simulated touch (desktop dev)

Build with `-DRMLUI_BACKEND_SIMULATE_TOUCH=ON` to route mouse input through the touch path (`SDL_HINT_MOUSE_TOUCH_EVENTS`) and draw a semi-transparent red contact dot instead of the OS cursor.

```bash
cmake -B build -S . -DRMLUI_BACKEND_SIMULATE_TOUCH=ON
cmake --build build -j
./build/src/app/pp-dude
```

Implementation: [`TouchSimOverlay`](src/foundation/platform/ui/host/TouchSimOverlay.cpp) in `pp_foundation_platform` (compiled only when the CMake option is set). Each frame it polls `SDL_GetMouseState`, maps window coordinates to pixel space the same way as synthetic finger events (`x / window_w * pixel_w`), and draws the dot at the current pointer position while the window has mouse focus — not only during press. The overlay sets its own GL viewport from live `SDL_GetWindowSizeInPixels` so it stays aligned after window resize. Real mobile builds are unchanged.

## Context menu

- Desktop: right-click → `SdlAppEvents` → `ContextMenuHost::OnContextPointer`.
- Mobile: `Context::SetTouchLongPressCallback` → `ContextMenuHost::OnLongPress`.
- Double click / double tap on an **empty** text field (desktop and phone): the same menu as right-click (desktop) / long press (phone). `ContextMenuHost::Install` listens for `dblclick` on the context's root element (capture): the root is every document's parent, so documents loaded after `Install()` (which can run before any is loaded) are covered too; a real one carries `click_count=2` (the menu's own Select sends one without it, and is also ignored while it runs). The field must be a `textarea` or a text `input`, empty by its own value (a single space counts as text), and not `type="password"`, `disabled`, `readonly` or `:composing` (IME) — those keep only long press / right-click. With text in the field nothing changes: the engine selects a word. The menu does not open inside the double click's dispatch: the request waits until the press is released (touch: `Context::HasActiveTouch()` false; mouse: the primary button's `mouseup` on the root (the engine sends one per button, with its index in `button`), heard by a separate listener object so the empty-long-press release guard cannot remove it) and opens from `ContextMenuHost::Update()`, after the gesture's `click`. It is dropped if the field is gone, no longer qualifies, has lost the focus, is covered by another layer, another menu is up, or no release comes within 1 s. A third click right after lands on the open menu's scrim and closes it, like any tap outside; it opens no second menu. Touch also has `ContextMenuHost`'s own double tap, matched by field. A tap is decided from the press, not from where the release lands: a finger press on the field (a touch while `Context::HasActiveTouch()` is true; by the release the touch has already ended) whose release (the primary `mouseup`, on whatever element is under the finger then: the field may have slid away under a still finger while the keyboard rises, and the engine may send no `click`) comes within 0.5 s (`TOUCH_LONG_PRESS_TIME`), with the finger moved no more than 10 dp on the screen (`TOUCH_SCROLL_SLOP`), while the field is still in the document. Every press on a text field is followed, whatever its state at that moment (the IME may set `:composing` right after the focus, a binding may flip `disabled`); a second press on the same field within 0.5 s (`DOUBLE_CLICK_TIME`) of the first's makes the pair. At the second release a field with text, a password or a non-text input asks for nothing (on text the engine selects a word); otherwise eligibility is decided when the menu would open. Two such taps ask for the menu through the same pending request, wherever on screen they were. A press on another element or outside a field, a mouse press, a second press too late, a scroll or a long press (first or second press, also expired in `Update()` while still held) breaks the pair. A touch request's cover check hit-tests the centre of the part of the field visible at open time (its box cut by the window, the keyboard inset from `SetBottomInsetDp` and clipping boxes; nothing left = dropped as "field not visible"), not the tap's point; a mouse request hit-tests its click's point. When the taps were close enough for the engine's `dblclick` too, that request stands and the taps add nothing: one menu. A touch request, from either path, opens only if its second touch ended as such a tap (otherwise it is dropped as "second touch was no tap"). The listeners for presses, releases and clicks are one separate object on the root, never the host itself, so the release guard cannot remove them. Logging (`ContextMenuHost` logger; tag, id and flags only, never the field's text): DEBUG for each double click heard, each first tap and each recognised double tap; INFO `dblclick menu opened: touch=<0|1> via=<engine|taps>` and INFO `dblclick menu dropped: <reason> touch=… via=…` (a complete double tap or double click that did not open), so a device log at INFO shows each one; a half pair given up before it became a request is DEBUG `dblclick tap ignored: <reason>` (everyday: one field then another, a slow second tap). The engine's touch cancel arrives as a plain release; the host cannot tell it from a lift.
- Dismiss: scrim tap, action chosen, Escape / system back (via `ShellHost::HandleDismiss`).
- Menu actions run on **mousedown** (capture phase) so child `#text` nodes do not block item hits.
- Copy uses text **snapshotted when the menu opens**, because the subsequent menu-item mousedown would otherwise clear selection before the action runs.
- After Copy / Select All / Paste, `SelectionController::FinalizeSelection()` and `OnPointerUp()` clear any lingering static-text drag state.
- Editor Select All refocuses the control and calls `SetSelectionRange(0, INT_MAX)` directly (bypasses focus guard in `Select()`). Unfocused `SetSelectionRange` updates the caret index without activating the OSK.

Register extra actions with `ContextMenuHost::RegisterProvider`.

**Chat reactions:** long-press / right-click a message row (`message-id` attribute) adds **React…**, which opens a preset emoji strip (plus **More…**). **More…** and the composer ☺ button open the in-app emoji picker (`emoji_picker`: category rail + sticky section labels + scroll-spy). On mobile/compact **Insert** uses shell **bottom chrome**: a sheet a third of the window high (`BottomChromeSpec.height_share`) with a grabber, the title "表情 / Emoji" and an X, the composer right above it, OSK dismissed, no dimming scrim, remount-only into `#shell-emoji-keyboard-mount`. Its X, a drag down on its top, ☺ again or a tap in the message field close it and focus the field (the keyboard comes up); a tap on the transcript, Back or Escape only close it. Expanded desktop **Insert** and all **React** picks use a `PushLayer` overlay; on phones **React** (the message sheet's "+") is a page sheet that opens at `SheetDetent::Small` (about a third of the screen, `PaneSpec.sheet_detent`). On mobile/compact (**bottom chrome**), **Insert** stays open for multi-tap and advances the caret without focusing the composer (OSK stays dismissed). Expanded overlay **Insert** closes on pick; `PaneSpec.return_focus_id` restores `#draft-input`, and the caret is placed after the glyph. **React** picks are single-shot and close on pick. Recently used glyphs persist in profile prefs. OS paste / OSK remains available for rare glyphs not in the curated catalog. Tapping a reaction chip calls `toggle_reaction(message_id, emoji)`. Composer Left/Right/Backspace move by grapheme cluster so OSK multi-codepoint emoji edit correctly.

**Editing a sent message** (chat-storage D106, `DEV/PLAN-message-edit.md`): the message menu offers **Edit** right under **Copy** while `CanEditMessage` holds (our own delivered text, at most 15 minutes old; not an AI question, not in an AI conversation). It puts the message's words in the composer (only the reply part of a quote reply; the quote goes back under it unchanged), caret at the end, and turns the reply bar into an **Edit message** bar (pencil, × cancels); a reply being written is ended first, and Reply does nothing while editing. The edit state is per chat (`ChatEdits` in `ChatPresenter`): leaving the chat does not end it — its half-edited words stay with that chat's draft and the draft from before is kept; only × drops typed words (the draft from before comes back). Send with unchanged words just ends the edit; past the 15 minutes a pill says so and the edit stays with its words; otherwise the edit is sent and the earlier draft comes back. If the message is deleted meanwhile (on another device) the edit ends with a pill; the typed words stay when there was no earlier draft. While editing, the plus, camera and microphone are greyed (`attach_disabled`, `.prompt-entry-off`) and refuse taps; an empty draft has no Send key. Nothing is written to the system clipboard. Edited bubbles say "Edited" before their time (in the bubble and on the desktop meta line); an edit still being sent, or that failed, shows the message's clock / red mark, and a tap on the red mark sends the edit again.

**Group mentions** (group-chat G015): in a group chat, typing `@` at the start of the draft, after whitespace or after non-ASCII text (not inside an ASCII word, so an e-mail address does not) opens the `@` picker ([`ChatMentionPicker`](../../src/gui/chat/ChatMentionPicker.h), on the textarea's `change` event): a `ContextMenuHost::ShowActionsAbove` list of the group's other members by **public** nickname (account card, else directory — never the private remark). For the owner the roster names, the first line is the everyone line, in the user's language: `@everyone` in English, `@所有人` in zh-Hans (`chat.mention.everyone_word` is what is inserted, `chat.mention.everyone` the line's label); it is found by a prefix of that word or by "every". The group's lines are read on a worker when its chat opens (`MentionCandidatePreload`; the worker holds the facade by value, the reply is dropped by `pp::Lifetime` when the chat changes), reloaded when `GroupRosterVersion` shows a membership event was applied and, in the background, at the next `@` once they are 30 s old, so `@` and each keystroke only filter in memory; a first `@` before the load is done waits for it without blocking. A pick of someone who left is dropped at send (read against the roster then). Members who share a name (ASCII case ignored) show ` · <short id>` after it; the inserted text stays the name. The query runs from the `@` to the **caret** (the textarea counts code points, converted to UTF-8 bytes), so an `@` typed in front of a word leaves that word alone and choosing replaces only the `@` and what was typed after it. Typing on filters the list (ASCII case ignored); whitespace after the `@`, a tap beside it or Escape closes it; Enter / Tab choose the first line. Choosing puts `@<name> ` in the draft and records the mention (picks whose token was deleted are forgotten on each draft change); at send each pick takes the first unclaimed occurrence of its token, whatever order the picks were made in ([`GroupMentions.h`](../../capabilities/messaging/src/feature/conversations/GroupMentions.h)), so a token edited away is just text. A text that starts `@ai` is the agent's: its spans are dropped. In the transcript an eligible mention (a current member; the everyone span from the owner) is a `.chat-mention` chip (indigo in a peer's bubble, translucent white in ours); tapping a member's opens their contact page. A peer's message that mentions this account (an eligible everyone span included) gets `row.mentions_me`: the whole row is tinted amber with a bar on its left (`.message-row-mentions-me`) and its bubble has no background of its own; our own messages never get it.

## Textarea selection

- **Triple-click** selects the paragraph around the caret using blank-line (`\n\n`) boundaries.
- **Drag-select** across lines uses `EventId::Drag`; static-text drag is cleared on editor mousedown so textarea drag is not blocked.
- While drag-selecting, the pointer within ~12dp of the top/bottom edge auto-scrolls the textarea and extends the selection into off-screen lines.

## Authoring rules (chat UI)

- Mark static content containers with `selectable="text"`.
- Set `focus: none` on message bubbles and suggestion chips so `#draft-input` keeps focus.
- Suggestion buttons render inline inside assistant bubbles; they block text selection but remain clickable.

See [RML_PROFILE.md](RML_PROFILE.md) for allowed elements.

## InputCoordinator

Keyboard shortcuts registered from C++ (global quit, etc.). RML clicks reach their controller's own handlers; there is no generic RML-action → tool router.

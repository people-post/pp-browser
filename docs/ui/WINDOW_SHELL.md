# Window Shell

**Tier:** product / UI

The Window Shell replaces the old split-panel layout with a role-based, responsive container for the chat UI.

## Subsystems

| Subsystem | Module | Role |
|-----------|--------|------|
| Layout | [`ShellLayout`](../../src/lib/ui/ShellLayout.h) | Pure width/mode/visibility math |
| Navigation | `ShellHost`, `ViewCatalog`, `FlowCoordinator` | Pane registry, overlays, multi-step flows, DOM sync |
| Interruption | `ShellInterruption` | Escape/back/scrim dismiss ordering |
| Feedback | `ShellFeedback` | Toast, banner, alert/confirm dialog |

Shared state lives in `ShellState` (`ShellTypes.h`). Demos call shell APIs; they do not mount shell DOM directly.

## Pane roles

Each nav-rail tab is an independent **tab context**. Layout left-to-right:

```
Nav rail → Secondary (index/list) → Primary (drill-down) → Auxiliary → Transient
```

| Role | Position | Purpose | Expanded | Compact |
|------|----------|---------|----------|---------|
| Nav rail | Left / bottom | Tab switcher | Left column | Bottom bar |
| Secondary | First content column | Tab index / list (sessions, contacts) | Beside nav rail (Home tab omits this) | Full page above nav rail |
| Primary | Next column right | Tab drill-down content (home landing, chat, contact detail) | Center column when set; Home tab shows landing | Home: inline landing in nav page; Sessions: overlay on thread select |
| Auxiliary | Next column right | Further content in this tab (working set) | Right column when open | Sheet |
| Transient | Overlay | Deeper drill-down in this tab | Over primary | Over primary |

**Tab switch** (`SelectNavTab`) calls `ClearTabContext()`: primary pane cleared, auxiliary closed, transient stack cleared, compact overlay closed. Controllers mount tab-specific content into secondary and primary via `SetPrimaryPane(key)`. One exception on phones: a compact chat overlay stays open (with its primary pane) when the app moves to a hidden tab, between hidden tabs, and back to the tab it was opened on (see *Phone tabs* below).

### Phone tabs (compact; DEV/PLAN-minimal-nav.md A)

The phone bar shows **two text tabs** (`nav.home` "AI", `nav.sessions` "Chats"; no icons, 48dp, 16dp words, the chosen one bold in the label colour, the Chats unread count at the word's top right). **Me and Contacts are hidden tabs** (`ShellLayout::IsHiddenTabOnCompact`): still real `NavTab`s (their controllers keep their tab logic), but they have no button in the bar. Me is entered from an avatar (`open_settings_from_avatar()`) or the AI's "open settings"; Contacts from an invite link or a scanned code (`ContactsController::OfferInvite`). Expanded keeps the four-tab rail.

| Tab | In the phone bar | Tab bar shown | Entered by | Back from its root page |
|-----|------------------|---------------|------------|-------------------------|
| Home (AI) | yes | yes (hidden while the keyboard / emoji panel is up: `tab_bar_hidden`) | the bar | the platform's (minimise) |
| Sessions (Chats) | yes | yes | the bar | the platform's (minimise) |
| Me (Settings) | no (hidden tab) | no | avatar, `select_nav_tab(Me)` from code | the tab it was entered from |
| Contacts | no (hidden tab) | no | invite link, `select_nav_tab(Contacts)` from code | the tab it was entered from |

- `ShellLayout::CompactTabBarDp` is 0 on a hidden tab and under the compact chat overlay; 48 on the Home and Sessions pages, also under a pushed (transient) page, which covers it (so its swipe-back shows the bar underneath) and under the AI drawer's scrim. The shell emits `#shell-bottom-chrome` only when it is not 0.
- Moving from a tab in the bar to a hidden tab by any path, in either layout, records `tab_before_hidden_` (moving hidden → hidden keeps it); `hidden_tab_back()` returns there (Sessions when nothing is recorded). A hidden tab's root page has a 44dp round back (`.shell-circle-btn`) left of its always-shown centred title and no large title.
- A compact chat overlay open when the app enters a hidden tab stays open (`compact_chat_open`, primary pane) and is drawn again on the way back; meanwhile the hidden tab's page is drawn instead of it (`WhichPanesVisible`, `ShellInterruption::Top` and the chrome snapshot treat the overlay as not on screen). On the way back `SetOnCompactChatShownAgain` fires: `ChatController::OnCompactChatShownAgain` reads the chat (what arrived meanwhile was counted unread), refreshes it and scrolls to its newest message.
- A second tap on AI while the AI page shows with nothing over it opens the AI drawer (below).

### AI drawer (compact; DEV/PLAN-minimal-nav.md B / C)

The phone's AI conversation list is a drawer that slides in from the left over the AI page (Home): 86% wide, full height, a scrim over the rest (the tab bar stays at 48dp under it, not tappable), a soft shadow on its right edge. `ShellLayoutRml::AiDrawer()` draws its layer into `#shell-ai-drawer-host` (z 28: above the tab bar and the chat overlay, under pushed pages, the call bar and dialogs); `ShellHost::MountAiDrawer` mounts `views/ai_drawer.rml` (key `ai_drawer`) into `#shell-ai-drawer-mount`. Opening and closing remount only that host, on the next UI turn (`RemountAiDrawer`); a full `SyncLayout` draws it again while it is open. The view: ✕ and the title `ai_drawer.title`, the AI rows of `home.rml` in `#ai-drawer-sessions` (same swipe actions and archived entry; its own id because the AI page's inline `#home-ai-sessions` list, now the desktop's, stays in the DOM under `data-if`), and a bottom row with your avatar and name → `open_settings_from_avatar()`.

| | |
|---|---|
| **Open** | the ☰ round button in the AI page's bar (`open_ai_drawer()`, minimal and 动态 page alike); a second tap on AI on the bare AI page; a rightward drag across the AI page's minimal block (`#home-landing`, `ShellDrawerOpenGesture`): more than 60dp right and more sideways than up or down, not from the composer, the chips or a field, only while the AI page shows with nothing over it. Opening first lets go of the composer (focus, keyboard and emoji panel down, the keyboard's inset dropped). Never on the desktop. |
| **Close** | ✕, a tap on the scrim, a picked conversation (`select_thread` → the chat overlay opens over the AI page, which closes the drawer), the system back. No drag-to-close (it would fight the rows' swipes). |
| **Reset** (`ai_drawer_open` → false) | any `SelectNavTab` (`ClearTabContext` too), the layout becoming Expanded, a ring or the call screen (not the minimised chip), `OpenCompactChat`, any `PushTransient` / `PushLayer`. |
| **Row swipes** | `SessionSwipeGesture` attached to `#ai-drawer-sessions` once per mount (`drawer_session_swipe_`, apart from the nav page's `session_swipe_`); released at once when the drawer closes (inside the click that closed it), its DOM on the next UI turn. |
| **Back key** | Android back / Escape: a menu, popover, dialog or the PIN gate over the drawer close first; then the drawer, and nothing else; then the rest of the order below. |

The AI conversation's own bar (compact chat overlay, an AI thread: `thread_is_ai` in the chat model) has a ✎ round button on the right → `new_chat()`.

Primary is **tab-scoped drill-down content**, not always chat. Examples:

| Tab | Secondary | Primary (when selected) |
|-----|-----------|-------------------------|
| Home (default) | (none) | Home landing (`home.rml`: brand, centered composer, suggestion chips) |
| Sessions | Session list | Chat + composer |
| Contacts | Contact list | Contact detail |
| Me | Settings list + profile card | Section detail (`settings_detail.rml`) |

**Me / account settings** is a normal tab in both layouts. There is no account sheet.

| Layout | Entry | Presentation |
|--------|--------|----------------|
| **Expanded** | Nav rail Me tab (`select_nav_tab('me')`) | Secondary list → primary section detail (same pattern as Contacts) |
| **Compact** | A hidden tab (no bar button): an avatar (`open_settings_from_avatar()`) | Me tab with the same list → detail; settings detail opens inline in the Me pane (local back, slides in from the right, swipe back from anywhere); the list's own back returns to the tab it was entered from |

**Scan QR code** is a direct action on the expanded rail: Scan sits immediately above the Me tab.
It is desktop-rail only for now; compact does not offer it. It opens a transient scan surface without switching tabs; [SCANNING.md](SCANNING.md) owns
the decoded-contact behavior.

The auxiliary pane is evolving from a reply mirror into a **working set** for browsable/actionable AI output (lists, forms, tables). See [WORKING_SET_PANEL.md](WORKING_SET_PANEL.md) for the implementation plan.

### Resizable / collapsible panes (expanded only)

In expanded layout a splitter (`#shell-pane-splitter`, 6dp hit area straddling the secondary pane's border) sits between the secondary and primary panes. Compact layout never emits it and ignores the stored values; the nav rail is not collapsible.

- **Resize:** drag the splitter (`ShellSplitterDrag`: mousedown on the handle plus document-level mousemove/mouseup). During the drag only the pane's inline `flex` is set (`0 1 <N>dp`; the pane may shrink to its 200dp `min-width` so the primary pane keeps room in a narrow window), with no shell remount. Width is `start width + Δmouse_x / dp ratio`, clamped to 200–480 dp (`ShellLayout::ClampSidebarWidthDp`). On mouseup `ShellState::sidebar_width_dp` is updated and persisted. `SerializeExpandedBase` emits the same inline `flex`, so re-serialization keeps the width.
- **Collapse:** a chevron button at the bottom of the nav rail (`toggle_sidebar()`, shown in expanded layout on tabs with a secondary pane) flips `sidebar_collapsed` and remounts; the pane stays in the DOM with `display: none` (pane bodies keep mounted) and no splitter is emitted. The same button, now pointing right, expands it; so does a nav-rail click on any tab that has a secondary pane, including the active tab (`ShellLayout::SidebarCollapsedAfterNavSelect`). Programmatic `SelectNavTab` does not change the flag. Home has no secondary pane and is unaffected.
- **Persistence:** `ProfilePreferences::sidebar_width_dp` (default 240) and `sidebar_collapsed` (default false) in `preferences.json`; `Application` wires `ShellHost::SetSidebarPrefs` / `SetOnSidebarChanged`. See [contracts/DATA_LAYOUT.md](../contracts/DATA_LAYOUT.md).

- **Auxiliary pane resize:** while the auxiliary pane is open a second splitter (`#shell-aux-splitter`, same 6dp straddling trick) sits on the pane's LEFT edge. It uses the same `ShellSplitterDrag` with `Edge::Left` (dragging left widens: width is `start width - Δmouse_x / dp ratio`) and its own clamp, 280–640 dp (`ShellLayout::ClampAuxiliaryWidthDp`); the pane may shrink to its 280dp `min-width`. `SerializeExpandedBase` emits the splitter before the pane and the pane with inline `flex: 0 1 <N>dp`. No collapse (the pane has a close button). Compact layout shows the auxiliary pane as a sheet and gets neither splitter nor inline style. Persisted as `ProfilePreferences::auxiliary_width_dp` (default 320) via `ShellHost::SetAuxiliaryWidthPref` / `SetOnAuxiliaryWidthChanged`.

### Ask-AI side panel (expanded only, step 3 of `DEV/DESIGN-desktop-ui.md`)

The wide layout's top bar of an open chat with people has an **Ask AI** button (`chat_wide.rml`, between search and More; `show_ask_ai_side` / `ask_ai_side_open` in the chat model; the phone's `chat.rml` has none, its ask-AI stays in "More"). It toggles the one `AskAiPanel` (`views/ask_ai.rml`, entry `AskAiEntry::Side`) in a slot to the RIGHT of the conversation: `#shell-ask-side` (drawn by `ShellLayoutRml::AskSideSlot` whenever the primary pane is `chat`, hidden until `ask_side_open`), 340dp wide, the view mounted into `#shell-ask-side-mount` while open. `ChatController::AskAiPushSheet` routes the panel's `ask_ai_side` spec to `ShellHost::OpenAskSide` (not a layer).

- **Beside or drawer:** the panel sits beside the conversation while the conversation would keep **420dp** (`ShellLayout::AskSideIsDrawer`; the room is the row less the nav rail and any auxiliary pane, less the list column's 280dp floor, less 340), so with the list at its floor the boundary window is 1104dp. Otherwise it is a drawer over the CONVERSATION column only: its right edge is the conversation's right edge (an open contact-detail pane stays uncovered), it starts below the 64dp header strip (so the Ask AI button stays reachable) and ends at the top of the composer strip (so Send stays clear); `ShellHost::ApplyAskSideDrawerEdges` measures both and sets the drawer's inline `right` / `bottom` each frame. The conversation is not squeezed and closing restores it. `ShellHost::ApplyAskSideFit` decides once per frame (`NotifyFrameEnd`) from the row's laid-out width, which the choice itself never changes, and switches by **class only** (`shell-ask-side--drawer`): no remount. Opening decides at the boundary itself; once shown, a drawer goes beside only 8dp past the boundary (`kAskSideHysteresisDp`), so ±1dp of jitter never flaps it.
- **Escape** closes it after a dialog, a layer or a pushed page and before the rest (`HandleDismiss`). Opening focuses its input; closing returns the focus to the chat composer only when the USER closed it (its X, Escape, the top bar button) while a chat shows (`CloseAskSide(by_user)`); a layout switch, moving into an AI chat and "Open in AI chat" leave focus alone. Switching chats keeps it open (it is the general assistant, the desktop counterpart of the phone's floating dot: each open starts a NEW AI conversation, made by the first question; it is independent of the open chat); an AI chat has no button and closes it; leaving the chat pane (Home, Contacts, Settings) closes it too (`CloseAskSideWhenNoChat`; it is not restored when a chat shows again) and its owner hears it closed, so its conversation's answers raise their unread mark again; the narrow layout closes it (the phone has its sheet). The top bar button is in every chat with people, a group included; the phone's group "More" menu has no Ask AI.
- **Privacy:** a request from the panel carries only what was typed into it, in the panel's own AI conversation. Nothing of the open chat (messages, title, participants) can reach it; the message menu's "Ask AI" (which quotes one message) keeps the phone's composer path and never opens the panel. Tests: `ask_ai_panel_test.cpp` (`AskAiSidePanelTest`), `ask_ai_side_layout_test.cpp`.

Layout mode switches at **768dp** width (`ShellConfig::compact_breakpoint_dp`); on iPad at **900dp** (`ShellLayout::kTabletExpandedBreakpointDp`), with the window never smaller than 375x500 pt.

**Team UI review mock:** open [`shell_layout_review.html`](shell_layout_review.html) in a browser for side-by-side expanded vs compact page compositions (static HTML facsimile of the RML shell — not a live render).

## Interruption priority (high → low)

1. Dialog (alert/confirm)
2. Overlay layer (`push_layer`)
3. Transient stack
4. Auxiliary sheet (compact)
5. Compact chat overlay (compact)
6. Base panes

Compact z-index must match this order so sheets are not painted under the chat overlay: chat `25`, auxiliary scrim/sheet `26`/`27`, transient `30` (see `assets/themes/components.rcss`).

Escape (priority 110) calls `ShellHost::HandleDismiss()` before app quit (priority 100). Toasts and banners are informational and not in the dismiss stack.

## Presentation taxonomy

Choose the lightest primitive that fits the user task:

| Style | API | Use when | Examples |
|-------|-----|----------|----------|
| **Pane navigation** | `SetPrimaryPane`, `PushTransient` / `PopTransient` | User stays in a tab; back returns within that tab | Sessions→chat, Contacts→detail (compact uses transient) |
| **Bottom chrome** | `SetBottomChrome` / `ClearBottomChrome` | IME-replacement bottom panel: remount-only, no scrim, latched IME height or a share of the window (`height_share`) | Mobile/compact emoji **Insert** (a third of the window) |
| **Modal flow** | `PushLayer` + `FlowCoordinator` | Task blocks the app until finished; may have multiple in-overlay steps | New conversation / group create (`PeoplePickerController`); emoji **React** / expanded Insert overlay |
| **Atomic feedback** | `ShellFeedback` dialog/toast | One-shot confirm/rename/prompt with no surrounding flow | Delete confirm, rename thread |

`PaneSpec.return_focus_id` (optional): when set, `PushLayer` restores that element on close instead of the live focus target (e.g. expanded emoji Insert → `#draft-input`).

Bottom chrome mounts into `#shell-emoji-keyboard-mount` (sibling of `#shell-root`), lifts `#shell-root` by panel height, and dismisses via Back/Escape (`HandleDismiss`) or the composer ☺ toggle — not a dimming scrim. Open/close remounts that mount only (same deferral rule as call chrome); it does not `SyncLayout` the shell tree.

**Do not** stack `ShellFeedback::ShowPrompt` on top of an active `PushLayer` flow. Keep wizard steps in the same overlay (or push a dedicated step view on the overlay stack).

### DOM sync: DirtyWindow vs SyncLayout

`SyncLayout` remounts the shell DOM (`SerializeShellRoot` + pane bodies). Use it only for **structural** changes. Binding updates must not remount. Prefer domain dirty helpers over grab-bag `DirtyWindow()`.

| Need | API |
|------|-----|
| Nav / badges / auxiliary bindings | `DirtyNavChrome()` |
| Banner / toast / dialog bindings | `DirtyFeedback()` |
| PIN gate / unlock_in_progress / startup cover | `DirtyPinGate()` |
| Activity / statusbar / titlebar / fonts | `DirtyStatusChrome()` |
| Full refresh after shell remount | `DirtyWindow()` (calls all domains; used by `SyncLayout`) |
| Shell tree change (nav, panes, overlays, layout mode) | `RequestSyncLayout(reason)` |
| Dialog open / close | `RemountDialogChrome()` (not full `SyncLayout`) |
| PIN gate show / dismiss / mode change | `RemountPinGateChrome()` (not full `SyncLayout`) |
| Call chrome labels / icons / meters (layer already mounted) | `apply_chrome_update(DirtyOnly)` → `DirtyCallChrome()` |
| Call ring / in-call layer appear or disappear | `apply_chrome_update(Remount)` → `RemountCallChrome()` (not full `SyncLayout`) |
| Periodic poll / tick | Reconcile state only; remount **iff** structure changed; dirty only when bindings changed |

Do **not** pair `RequestSyncLayout` with an extra domain dirty — `SyncLayout` already calls `DirtyWindow()`.

### Surface vs shell projection

Presenters push a **surface snapshot** upward (`*SurfaceNotifyPorts`). An **app-owned bridge** (`ContactsShellBridge` / `ChatShellBridge` / `PeoplePickerShellBridge`) knows both the snapshot and `ShellHost`: it projects → classifies → applies `DirtyNav` / `SyncLayout` via `ShellChromeApplyPorts`. Controllers must not call grab-bag nav dirty. Toast/banner use `ShellFeedbackPorts` (already `DirtyFeedback`).

Call chrome stays special-cased (`CallController` + `CallChromeSync`). See [SHELL_CHROME_PROJECTION.md](../architecture/SHELL_CHROME_PROJECTION.md).

Call ring / in-call overlays live in `#shell-call-ring-mount` / `#shell-call-in-progress-mount`. `CallController` classifies changes and notifies ShellHost via `apply_chrome_update` — it does **not** call grab-bag `DirtyWindow`. Show/hide remounts **only those mounts** via `RemountCallChrome` — never remount the full shell tree for call chrome (that destroyed chat panes and broke Accept hit-testing on Samsung). Control *presence* (stage / retry / invite / speaker button / roster), **chrome mode** (the phone's full page / Minimized chip — V031; the wide layout ignores the mode) and the **Immersive spotlight** (who, fill / fit — [V059](../../projects/p2p-av-calls/DECISIONS.md#v059--spotlight-one-person-in-immersive)) also remount. In Immersive a tap on a card spotlights that person: their card fills the call area (`call_in_progress_spotlight_rows`, drawn `fit="fill"`), the others line up in a strip (`call_in_progress_strip_rows`; a tap spotlights them), and a grid button goes back; a 1:1 call opens with the peer spotlit (a double tap toggles `fit`), a group call shows the grid until someone is tapped — it never follows the active speaker ([V069](../../projects/p2p-av-calls/DECISIONS.md)); whoever speaks only gets the lit border (`CallActiveSpeaker`, `row.speaking`, on the phone tiles and the desktop cards). In a **group** call a tap on the spotlit card returns to the grid, as do Escape / system back (`ShellHost::HandleDismiss`: an open dialog first, then the spotlight, then the usual back), and fill / fit is a small corner button beside the card (`call_spotlight_fit()`; a card cannot take both a single and a double tap). On the wide layout the peer tiles (the 1:1 picture, the grid, the spotlit card, the strip) are drawn `fit="auto"` until the user chooses: each frame's shape decides (`CallVideoFitFills`: a portrait frame, or one that covering would crop by more than 15%, is shown whole; otherwise it covers), so a phone turned mid-call switches with nothing rebuilt; the first toggle chooses the opposite of what the tile shows (`ShellHost::CallSpotlightFit` → `spotlight_choose_fill`), later ones toggle. The phone's pages keep `fill` / `fit`. (`ResolveCallSpotlight`) Mute / speaker / camera icon toggles use `DirtyCallChrome` + single SVG `data-attr-src` (and `--on` class) — not remount/bake, and not dual `data-if` SVGs. Meter/pulse/elapsed ticks use `DirtyCallChrome` only. After each in-call remount on the phone, `ShellCallChromeGesture` re-attaches to `#shell-call-chrome-root` (or the minimized chip); the wide layout's card and picture have keys only, no gestures.

**Wide incoming-call card (DEV/PLAN-desktop-call-ui.md B).** In the wide layout a ring is a card, not a centred dialog: `CallRingRml` returns `CallRingCardRml` (fixed height `kCallCardConnectingHeightDp` — the same tall card as the in-call card before connect, so answering moves nothing: our avatar, the path with the phone's travelling dot running from the caller to us (`call-phone-spark-in`), theirs (a group: its picture alone), the name, the line (`call_ring_media` / the conflict hint / the group's inviter line) and the phone ring page's three steps, the current one marked (`call_ring_step1..3`, `_step2_current`, `_step3_done`; the guest notice or the price take the steps' place); no pulsing ring, the phone's ring page has none. One constant markup — every change is a bound value, so `ShellHost::MountRingCard` leaves a card that is already in place alone and a press and its release always land on the same key). It goes into the **call slot** of the current main pane — `#pane-call-slot-<key>`: `chat_wide.rml` carries its own under `.chat-header`, `ShellLayoutRml::PaneSlot` puts one before `pane-body-<key>` for every other main pane, and the empty main pane has `#pane-call-slot-empty` — in the page's flow, so it pushes the page down; the slot has no height while empty (`ShellLayoutRml::CallSlotKey`). While the pane's top is covered (`CallRingCardCovered`: a pushed page is up (`CallPaneCoveredByPage`: on the wide layout the transient layer fills the window at z 30, over the pane and its slot), an overlay layer or a dialog is open, the call picture fills the window — the Immersive layer — or the picture preview is up) the same card is mounted into `#shell-call-ring-mount` instead (`CallRingFloatRml`, z 53, centred at the window's top, no scrim); a ring's start closes the picture preview (z 56). The mounts move with the page / layer / dialog changes (`SyncLayout`, `RemountDialogChromeNow`, `MountOverlayBody`), never with the ring's state. The card takes no keyboard focus (`focus: none`), has no Enter / Esc binding and opens no modal. For `kCallRingTapGuard` (600 ms) after a ring's card first shows the keys are dimmed (`call_ring_locked`) and `ShellHost` ignores their clicks; a page switch or a mount move does not start it again. `CallRingState::thread_id` is the chat the ring belongs to: a call answered on the desktop closes the open layers and pops the pushed pages (`ShellHost::CloseAllLayers` and `PopTransient`, through `ShellCallChromePorts::close_all_layers`) and then calls `open_thread_` (`CallController::OpenChatOfAnswered`; no thread, nothing answered, a decline and the phone layout move nothing). The ring's card sits in the slot's upper mount (`#pane-call-ring-<key>`), above the call going on (`#pane-call-live-<key>`, step C below). Width: from 1100dp of window the path is the phone's 148dp, below it the short 44dp one (as the connecting card). In the slot the cards follow the **main pane's** width, not the window's (review F2; the pane can be 420dp, or 240dp with the side panel open): after each layout `ShellHost::ApplyCallCardFits` (from `NotifyFrameEnd`) measures the pane (`.shell-pane`, whose width never depends on the card) and picks each mount's form with `CallCardFitFor` from the widths `CallRingCardWidths` / `CallLiveSlotWidths` compute (the RCSS's numbers, by key count and card kind), narrower at once and wider only `kCallCardFitHysteresisDp` (8) past the edge, so a width on an edge cannot flap; the form is a set of cumulative classes on `#pane-call-ring-<key>` / `#pane-call-live-<key>` (`call-fit--no-avatars`, `call-fit--icons`, `call-fit--folded`), never a remount, re-applied when a mount is rebuilt. In order: the avatars go (the pair, the caller's, ours); then the keys' words (icon-only keys, 48dp, still 44dp targets; the picture's toggle words too); then the secondary keys (Show video, Speaker, Camera, Add people, More) fold into the overflow key `#…-overflow` — `ShellHost::CallMore` lists the folded keys first, then More's own — a video ring's voice answer becomes a small 44dp key, the margins tighten and the tall cards (a ring, a call connecting) put their words above their keys. Mute and End, Decline and the answer never go. The floating forms (the window's width, up to 800dp) take no fit.

**Wide in-call card and the call's picture (DEV/PLAN-desktop-call-ui.md C).** The wide layout has no call bar, no corner chip and no full-window layer by default any more. The call going on is mounted by `ShellHost::MountLiveSlot` into the current main pane's slot under the ring's card (`#pane-call-live-<key>`, `CallLiveSlotRml`), on every main pane: the call's own chat (under its header), another chat, Contacts, Settings, the AI page and the empty main pane. What goes there (`CallSlotContentFor`): the **in-call card** (`#call-live-card`, the ring card's frame, fixed height `kCallCardHeightDp`; before connect (`story_active`) the taller `call-live-card--connecting`, `kCallCardConnectingHeightDp`: our round avatar and theirs (a group: its picture alone), the name, the line (`call_in_progress_subtitle`) and three rows of the connection story, the current one marked (`CallCardSteps` picks the rows, the current step last once two are behind it; bound `call_in_progress_card_step1..3` / `_step_current`, so a step moving on is a dirty), the fixed height again at connect (the story ending remounts the chrome anyway); connected: round avatar, name, one status line `call_in_progress_card_status` and a plain sentence `call_in_progress_card_note`, both decided by `CallCardLine` and bound; the avatar dims with `call_in_progress_card_dim` on hold / reconnecting; labelled keys Show video (when it applies), Mute, Speaker (with an earpiece), Camera, More (add people / make a group / flip, a context menu; only when one is offered), Try again (a failed call), End — the one red key, always the right-most, Cancel while ringing, Leave in a group); a click on its blank area opens the call's chat (`call_card_open()` → `CallActionsPorts::open_call_chat`, a key's click is the key's alone); a group's offers and guest rows go under the card. Or, in the call's own chat (`ShellHost::InCallChat`: the main pane is `chat` and `SetOpenChatThread` names the call's `CallInProgressState::thread_id`) with video (`CallHasVideo`), the **call's picture** in place of the card (`#call-picture`: their camera, ours small in a corner, their round avatar while their camera is off; a group's equal-tile grid or its spotlight with a strip (below), ours as the small corner window; the name and status top left, the toggles Hide video / Fill chat column (Restore) / Fill window top right, the same keys on a see-through strip). **The keys fade when still** (`CallPictureKeys`, one listener set on the shell document): in two thirds, the filled column and the full window, after `kCallPictureKeysIdle` (3 s; the mockup says only "a few seconds") with no pointer movement over the picture and no key pressed, the picture gets `call-picture--idle` and the RCSS fades the keys and the toggles (hang-up, always the last key, stays: the red line) - a class, never a remount; the shell's frame loop wakes once for the deadline (`SecondsUntilDue`), nothing runs per frame while idle. A move over the picture or any key press brings them back; they do not fade while the pointer is over a key or a toggle, or while a ring, reconnecting, our video paused or a hint to act on is up (`ApplyCallChromeSnapshot` sets the attention). A press on a faded key, or on one a move showed less than `kCallPictureKeysWakeGuard` ago (a touch tap), is swallowed in the capture phase and only brings them back. A remount shows them again, also on a picture it left in place (the same markup): the state and the class have one writer (`CallPictureKeys::SetIdle`), so a key is never invisible while it acts. Its size is the RCSS's: the slot (`shell-pane-call-slot--picture`) takes `66.667%` of the chat column, header included, and gives way so the transcript keeps `kCallPictureReserveDp` (a single-line composer bar with its margin + two message rows; the composer floats over the transcript, so its growing never resizes the picture) — `CallPictureHeightDp` is the arithmetic (776 → 517, 600 → 372). `ShellState::call_picture` (`CallPicture`, back to TwoThirds for each new call): **Collapsed** (the card, with Show video; no frames copied), **TwoThirds**, **FillColumn** (`shell-pane--call-fill`: transcript, banners and composer hidden), **FillWindow** (the picture in `#shell-call-in-progress-mount` as `.shell-layer-call-immersive`, z 45, with its own keys, Restore and Hide chat / Show chat; with the call's chat beside it, mockup "铺满窗口": `ShellHost::ApplyCallStrip` sets `ShellState::call_strip_shown` and the body class `shell-body--call-strip` when the main pane is the call's chat and the strip is not hidden - the icon rail, the list, the splitters and the auxiliary pane fold away (display only, nothing is remounted), the main pane - the one chat view, its transcript and composer keep their focus, text and place - is narrowed to `kCallChatStripWidthDp` (320) on the right and the layer stops at it; only that chat, no list to pick another (leaving the full window is how). The call's chat slot holds nothing then (`CallSlotContentFor` None: the picture is the call). Hide chat (`call_strip_toggle()`, `ShellState::call_strip_hidden`, per call, shown by default) gives the picture the whole window; a call with no chat here has no strip and no toggle. Entering it from another page first opens the call's chat (`open_call_chat`, as the card's click does). With the strip shown the call is not the top interruption (`ShellInterruption::Top`: the chat is usable, files can be dropped on it); hidden, it is.) The open chat changing with nothing else (a chat opened straight through the messaging layer) is seen at the next frame during a wide call (`NotifyFrameEnd` compares `SetOpenChatThread`'s answer with the last one) and remounts the call chrome (posted) when the slot's content or the call-chat flag no longer match. A video call with no chat on this device gets Show video on its card, straight to FillWindow. Where the card has Show video is written into its markup (`CallVideoKeyPlace`); whether the call has video is bound (`call_in_progress_has_video`, set from `CallHasVideo` on every apply and dirtied when it changes), so a camera coming on or going off shows or hides the key and the status line's camera icon with no remount (a guest's card in a group never changes content, so nothing else would redo it). `ShellHost::CallPictureOnScreen` (FillWindow, or the picture in the slot; the phone always) gates `CallController`'s frame copies and uploads (`ShellCallChromePorts::call_picture_on_screen`, `SubmitCallRosterTiles(..., on_screen)`). Escape, one thing at a time: a dialog / a layer → a group spotlight back to the grid → FillWindow / FillColumn back to two thirds → the usual back. The wide call is the top interruption (`ShellInterruption::Top`, `LiveSessionOn`) only while its picture fills the window with nothing open over it: a layer over the card is the top, and the card is under its scrim as the old bar was (z 45 < 50). A ring during FillWindow floats over it (`CallRingCardCovered`). A pushed page (Blocked people, Groups, a contact: z 30, the whole window) covers the pane and its slot, so while one is up the slot holds nothing (`ShellHost::CallSlotContentNow`: no picture under the page, no frames for it) and the in-call card floats at the window's top in `#shell-call-in-progress-mount` (z 45, over the page; `CallInProgressRml`, `CallPaneCoveredByPage`) with its hang-up key, as it does for a pane with no slot; popped, it is back in the slot. That mount's wide markup is left in place when unchanged (a remount never rebuilds a key under a press). A full `SyncLayout` (a layer, the side panel, a page change) does rebuild every pane and so the slot's cards; a press on a call key held across one would lose its click (the engine drops a press whose element is destroyed), so `CallKeyPress` (a listener on the shell document) remembers which call key took the press (a `button` with a `call-` id and a click action), notices it destroyed or taken out of the document before the release, and clicks the rebuilt key with the same id once if the release lands on it within 8dp and 2 s (`Element::Click`: the key's own handler runs, so the ring's tap guard still holds); a release elsewhere is no click, and a key that was not rebuilt is left to the engine.

**The Chats list and the Chats icon during a call (DEV/PLAN-desktop-call-ui.md E).** In the wide layout the row of the chat a ring or a call belongs to says so: `SessionDisplayRow::call_state` (`kSessionCallRinging` / `kSessionCallInCall`, 0 for every row on the phone) and `call_text` ("Incoming · voice call" / "Incoming · video call" / "In call 02:14", `sidebar.call.*`), set by `UpdateSessionCalls` (`gui/chat/SessionCallRows`) from the chat ids of the ring and of the call in progress (a call with no chat on this device, e.g. a guest in a group, marks no row; a ring wins over a call on the same chat). `sidebar.rml` shows a ringing row tinted with a green ring on its avatar, an in-call row with the words in green, both with a green dot on the avatar's corner (`.chat-row-livedot`) and the words in place of the last message. The chat layer does not read the shell's state: `ShellChromeSnapshot` carries `call_ring_thread` / `call_ring_video` / `call_thread` / `call_elapsed` (`ProjectShellChromeSnapshot`), and `ShellHost::SetOnCallRowsChanged` (fired by `RefreshCallIndicators` only when which rows are marked changes — the ring's and the call's chats, the ring turning video, the layout — not for the clock, levels or the ring's animation; on the phone layout only when the layout crosses) is bound to `ChatController::OnCallRowsChanged` in `Application`. Only the rows whose mark differs are rewritten (the old call's and the new one's); the list is dirtied at the same size, so its rows stay as elements and the scroll and selection are untouched. The clock's tick goes to its own callback (`ShellHost::SetOnCallClockChanged` → `ChatController::OnCallClockChanged` → `ApplySessionCallClock`; wide layout, a call in a chat only): it rewrites only the scalar `call_row_text` (the in-call row binds it) and walks no row, never the list. `ApplySessionList` marks fresh rows with the same function.

**Wide group tiles (DEV/PLAN-desktop-call-ui.md D).** In a group call's picture (`#call-picture` / `#call-window-picture`) the people are equal tiles in `#call-picture-grid-area` (`.call-picture-grid`, scrolls inside the picture), the columns by the number of **others** (we are never a tile; our picture is the small corner window `#call-local-tile`): `CallGridShapeFor` — 1 → 1 column, 2 → 2, 3–4 → 2, 5–6 → 3, 7–8 → 4, more → 4 with extra rows. `ShellHost::ApplyCallChromeSnapshot` writes `grid_cols` / `grid_rows_fit` (1 row centred, 2 rows, 3 rows share the height; more scroll) into the bound `call_in_progress_grid_cols` / `call_in_progress_grid_rows_fit`, which the area's classes `call-picture-grid--c1..c4` / `--r1..r3` read; each person is one `.call-grid-cell` (its padding is the gap) holding a `.call-tile` card, the picture and the name under it, or, with no picture (camera off, beyond the decoder's limit: `has_remote_video` false — the limit is the media layer's, not the UI's), the round avatar and the name. The order is the roster's (`call_participants` by identity), so speaking or joining never reorders it; whoever speaks has the lit edge (`shell-call-peer-card--speaking`); a click spotlights that person (`call_spotlight(stream)`), never automatic. The spotlight is one big tile on the left (`.call-picture-spotlight`, with the fill / fit corner button) and a scrolling column of 176×99dp tiles on its right (`.call-picture-strip`, without us); a click on the big tile, the Back to grid key or Escape goes back. **Frames are copied only for tiles in view:** `ShellHost::CallVisiblePeerStreams` lists the peer tiles whose box (cut by each box around it up to the picture) has area — not those scrolled out of the grid or the strip — and `CallController::SubmitRosterTiles` hands it to `SubmitCallRosterTiles(..., visible)`; a tile out of view keeps its last frame and its stream stays live, and is copied for again when it comes back (nothing at all while the picture is not on screen, `on_screen`).

**Minimized chip placement (#166 / #189; the phone layout only).** The chip sits in the top-right corner (`shell-call-minimized-chip--tr`) until dragged. Dropped, it rests on the nearer side at the height it was let go — kept as a share of the band from 12dp below the top to 72dp above the bottom (`CallChipDock::Release` / `Place`), so a resize keeps it in the band — anchored on its own side so a chip that grows grows away from the edge. Thrown at a side edge it becomes a small round handle hanging 12dp past that edge (`--handle`); a tap, or letting it go away from the edge, brings the full chip back. The place (`CallInProgressState::minimized_side` / `minimized_y_permille` / `minimized_tucked`) lasts for the call; a rebuilt chip keeps the top the gesture last put it at ([CALLS.md § CallController / shell](../architecture/CALLS.md#callcontroller--shell)).

`RemountCallChrome` **defers** `MountInner` to the next UI turn (same reason as deferred `SyncLayout`): doing it inside an Rml Leave/Accept click destroys the event target mid-dispatch and can segfault. `SyncLayout` still fills mounts synchronously after the shell remount. `RemountDialogChrome` / `RemountPinGateChrome` use the same deferral.

**Why not always-mounted `data-if` for the Accept layer?** Binding state can be true and the frame loop can Present while Rml `data-if` leaves the overlay at `display:none`. Dialogs already use presence-based mount (`SerializeDialog` empty vs HTML) into `#shell-dialog-mount`. Call chrome and PIN gate follow that pattern on dedicated mounts so chat panes stay intact. Inner `data-if` (conflict copy, video stage/PiP) remains fine for fields *inside* an already-mounted layer.

Dialog open/close remount is owned by `ShellFeedback` (`dialog_open` / `dialog_close` → `RemountDialogChrome`). Callers of `ShowConfirm*` / `ShowAlert` / `ShowPrompt` must not also call `RequestSyncLayout` solely to show the dialog. PIN gate show/dismiss uses `RemountPinGateChrome` via `ShellPinGatePorts::remount_pin_gate`.

**Startup brand cover ([SERVICE_CAPABILITIES.md](../architecture/SERVICE_CAPABILITIES.md): clears with unlock / local messaging_ready, not mesh_ready):** `#shell-startup-cover` in `window_shell.rml` is a full-bleed logo + “Preparing…” layer (`startup_cover_visible`). It is armed from first paint, follows silent `unlock_in_progress` after `SettleStartupCoverArm` (DeferredStartup), and hides when the PIN gate is active or cold-start prepare ends. It does not remount; titlebar stays above (z-index). Mid-session unlock does not re-show it.

Timers (e.g. foreground relay poll) must never remount “just in case.”

### FlowCoordinator

`FlowCoordinator` (`feature/ui/FlowCoordinator.*`) coordinates multi-step modal flows over overlay layers:

- `BeginModal(layer_id, on_step_back, on_cancel)` — register handlers when opening a modal flow
- `HandleDismiss()` — called from `ShellHost::HandleDismiss()` before popping overlays; step-back handler can return to a previous step instead of closing
- `NotifyLayerClosing(id)` — sync controller state when the user closes the layer via scrim/×

Reference implementation: group create in `PeoplePickerController` (select members → name group in one overlay).

### Compact drill-down

Prefer `PushTransient("contact_detail")` over inline `show_detail_` flags in list RML. The shell renders transient chrome (back button wired to `transient_back()`). Controllers should listen with `ShellHost::SetOnTransientPopped()` to clear selection state.

### Dismiss pipeline

Escape, chrome back buttons, and swipe gestures share `ShellHost::RequestDismiss(style, force?)`:

| Input | Typical target |
|-------|----------------|
| Escape / system back | (phone) the AI drawer, else top of local-back stack, else `ShellInterruption::Top`, else (phone) a hidden tab's root page back to its tab (`DismissTarget::HiddenTab`) |
| `transient_back` / compact chat back | Forced transient / chat overlay |
| Horizontal swipe | Same as back for that surface (`ShellSwipeBackGesture`): from anywhere on transient pages and settings detail; edge-only (28dp) in the chat overlay and on a phone hidden tab's root page (back to its tab) |

The horizontal swipe-back gesture is decided by [`ShellGestureAxisLock`](../../src/lib/ui/ShellGestureAxis.h), which commits the dominant axis after the deadzone.

## RML / data model

Root document: `assets/samples/window_shell.rml` with `data-model="window"`.

| Callback | Action |
|----------|--------|
| `select_nav_tab(tab)` | Switch nav tab (`home`, `sessions`, `contacts`, or `me`); clears tab context. The compact bar shows only `home` and `sessions` (Me and Contacts are hidden tabs). A second `home` on the phone's AI page opens the AI drawer. |
| `hidden_tab_back()` | Phone hidden tab (Me, Contacts): back to the tab it was entered from |
| `open_settings_from_avatar()` | Open Settings (the Me tab) |
| `open_ai_drawer()` / `close_ai_drawer()` | Phone: open / close the AI conversation drawer (`ai_drawer_open`; see *AI drawer*) |
| `open_scan_qr()` | Open the transient scanner from the expanded rail (desktop only for now) |
| `compact_chat_back()` | Close compact chat overlay |
| `toggle_auxiliary()` | Open/close preview sheet/panel |
| `open_auxiliary()` | Open preview when available |
| `transient_back()` | Pop transient stack |
| `close_layer(id)` | Close overlay layer |
| `dismiss_banner()` | Hide banner |
| `dialog_ok()` / `dialog_cancel()` | Dialog buttons |
| `titlebar_minimize()` / `titlebar_toggle_maximize()` / `titlebar_close()` | Desktop custom title bar window controls (macOS traffic lights or Win/Linux icon strip) |

Desktop expanded status bar binds `statusbar_visible`, cluster fields (`statusbar_brief_*`, `statusbar_direct_*`, `statusbar_help_visible`, `statusbar_inbound_*`, `statusbar_label*`), and `statusbar_activity` (no click callbacks — display-only). Product work: [network-status-chrome](../../projects/network-status-chrome/).

Nav rail badges bind to `window.nav_badges` (`sessions_unread`, `contacts_unread`, and the wide layout's `sessions_call`: a green dot on the Chats icon, `.shell-nav-call-dot`, while a ring or a call is up and another tab than Chats shows — set only by `ShellHost::RefreshCallIndicators`; `set_nav_badges` keeps it when `BadgeAggregator` sends its copy). `sessions_unread` is aggregate chat unread; `contacts_unread` is reserved for future contacts-tab queues (not chat unread — currently always 0). There is no attention dot on the Me tab or on Settings rows: the network reachability state shows only as text (status bar, Network page), never as a dot (owner decision 2026-11-27). Refreshed by `BadgeAggregator` on messaging events.

Pane bodies live in `assets/views/*.rml` and mount into `#pane-body-{key}`. The nav rail mounts from `assets/views/nav_rail.rml`.

## Home landing

Home is a dedicated primary pane (`home.rml`), not the chat panel:

| Region | Content |
|--------|---------|
| Top left | Brand wordmark (`app.name`) + tagline |
| Optical center | Composer mounted into `#home-composer-mount` |
| Below composer | Soft suggestion chips (`send_suggestion`: find someone, headlines, articles, get started, capabilities) |

Sending from Home mints an AI thread, switches to Sessions, and opens chat (`EnsureHomeOutboundSession`). Compact Home mounts `#pane-body-home` inline in the nav page (no separate bottom composer slot).

## Composer chrome

Primary panes may set `provides_composer = true` on `PaneSpec`. The shell mounts `assets/views/composer.rml` into a dedicated slot instead of embedding the prompt inside pane scroll content. **Exception:** Home mounts the same composer body into `#home-composer-mount` inside the landing view so the prompt can sit centered with chips.

| Layout | Mount target | Structure |
|--------|--------------|-----------|
| Expanded (chat) | `#pane-composer-{key}` | Below `#pane-body-{key}` in the primary column |
| Expanded (home) | `#home-composer-mount` | Inside home landing stage |
| Compact | `#shell-composer-mount` | Sessions overlay only |
| Compact (home) | `#home-composer-mount` | Inside home landing; no bottom dock |

On compact, the composer appears on the Home landing (centered) or inside the Sessions chat overlay after selecting a thread (or after starting a chat from Home). Sessions and Contacts list pages do not show the composer.

## C++ usage

```cpp
// Application owns the one ShellHost (`shell_`); presenters reach it only through shell ports.
shell.RegisterPane({
    .key = "home",
    .rml_path = "views/home.rml",
    .role = PaneRole::Primary,
});
shell.RegisterPane({
    .key = "chat",
    .rml_path = "views/chat.rml",
    .role = PaneRole::Primary,
    .provides_composer = true,
});
shell.SelectNavTab(NavTab::Home);
shell.SetPrimaryPane("home");
shell.SyncLayout();

ShellFeedback::ShowBanner(shell.State(), "Offline");
ShellFeedback::ShowConfirm(shell.State(), "Title", "Message", [](bool ok) { ... });
```

Call `ShellHost::Update(context)` each frame (resize, toast expiry).

## Desktop custom title bar

On desktop (`Platform::IsDesktop()`), the SDL window is created **borderless** and `#shell-titlebar` draws the caption (product name via `i18n:app.name`) plus window controls. Drag and edge-resize use `SDL_SetWindowHitTest` (`DesktopWindowChrome`). Mobile builds keep the native/system chrome and omit the title bar.

Control placement is platform-adaptive:

| Platform | Controls | Placement |
|----------|----------|-----------|
| **macOS** | Drawn traffic lights (close → minimize → zoom) | Leading (left); hit-test excludes left band |
| **Windows / Linux** | Icon strip (minimize / maximize-restore / close) | Trailing (right); hit-test excludes right band |

On macOS only, `DesktopWindowChrome::RefreshAppearance()` shapes the borderless `NSWindow` (`WindowChrome_Darwin.mm`): the content view's layer clips the window to an 18pt continuous corner (`kWindowCornerRadiusPt`, a single constant) and the **same layer** draws the hairline outline (`borderWidth` = one device pixel, 0.5pt on Retina; `borderColor` = the shell's `.shell-body--framed` colour, light or dark, set through `DesktopWindowChrome::SetFrameDark` from `Theme`), so the window edge is one system-drawn curve. Corners and outline go away while maximized/fullscreen. The window shadow is re-invalidated after the first presented frame and, debounced (200 ms of quiet), after a resize, a screen or scale change (SDL window events in `DesktopWindowChrome`); the outline width follows the screen scale in the same step. The window is created with `SDL_WINDOW_TRANSPARENT` and the GL backbuffer clears to alpha 0 so clipped corners composite to the desktop (not opaque black). The shell therefore draws **no** border or radius of its own on the Mac (`.shell-body--framed.shell-body--round { border-width: 0dp }`); do not add `border-radius` to `.shell-body` for it — a second, app-drawn curve at the same radius shows as a jagged double edge. On Windows 11 the same call asks the DWM to round the window itself (`desktop::RequestSystemRoundedCorners`, `WindowCorners_Win32.cpp`: `DWMWA_WINDOW_CORNER_PREFERENCE` = `DWMWCP_ROUND`, dwmapi loaded at run time; Windows 10 refuses and stays square; the DWM squares a maximized window). Only when the system took it (`window_corners_small`) does the 1dp outline get the system's small radius (`.shell-body--framed.shell-body--round-small`, 8dp); the macOS outline is the system layer's (above), 18pt.

Zoom / maximize both call `DesktopWindowChrome::ToggleMaximize()`. RML binds `titlebar_traffic_lights` (true on macOS desktop) to choose the cluster.

`content_top_dp` includes `titlebar_height_dp` (36dp) on desktop so `#shell-root` and banners sit below the bar. The title bar is a **platform** feature (still present when the desktop window is resized under 768dp), not expanded-layout-only.

## Desktop expanded status bar

On **desktop + expanded** layout (`Platform::IsDesktop() && layout_mode == Expanded`), `#shell-statusbar` is a thin (24dp) read-only bar at the bottom of the document (sibling of `#shell-root`). Spec: [network-status-chrome](../../projects/network-status-chrome/).

| Side | Content |
|------|---------|
| Left cluster | **Brief** · **Direct** · divider · **Help** · **Inbound** · **Load** pills (`circuit N` / `media N` when helping and count > 0) · sparse label. Click opens hybrid network-status popover. |
| Right | `statusbar_activity` — ephemeral busy text (Thinking…, tool labels, Preparing…) via `ShellHost::SetActivity` |

Data comes from `MessagingShellPorts::statusbar_cluster` (facts, polled in `ShellHost::RefreshStatusbarCluster`), worded by `BuildStatusbarClusterSnapshot` (`gui/shell/StatusbarText`). Adaptive: Client shows Brief+Direct; Node adds Help+Inbound; Load only when count > 0. Circuit/media aggregates from `RelayRuntimeStats` (`CircuitRelayService` / `MediaRelayService`).

**Click → hybrid popover (s2):** Left cluster is a hit target (`toggle_statusbar_popover`). Opens `#shell-statusbar-popover` above the bar (inspect Brief/Direct/reachability summary, help echo, UPnP when helping, mesh traffic — links, relays parked on (or none, when behind NAT), up / down rate, round trip, resend % — helper load aggregates plus the rate relayed for others, last libp2p error) with **Test again** and **Open Network settings…**. No capability toggles. Escape / scrim dismiss.

`#shell-root` is inset with `bottom = statusbar_height_dp` while visible. Compact layout and mobile/tablet platforms omit the bar.

The top `.shell-activity-strip` (3dp progress pulse) remains for compact/mobile when `activity_visible`; it is hidden while the status bar is showing (`activity_visible && !statusbar_visible`) so busy state is not duplicated.

## Compact chrome

When `layout_mode == compact`:

- **Tab bar** is full width along the bottom: 49dp plus the bottom safe area, four equal tabs (Home, Chats = `sessions`, Contacts, Me).
- **Bottom surfaces** paint down through the home-indicator strip. `ShellLayout::ComputeCompactChromeLayout` takes a `CompactBottomSurface` (`None` / `TabBar` / `Composer` / `Page`). Without a keyboard the document is full-bleed and the surface pads itself by the inset. With a keyboard-sized inset (>= `kImeLatchMinDp`) the previous behaviour applies.
- **Pushed pages** (transient) slide in from the right (0.3s, class `shell-page-enter`) and slide out on back.
- **Root pages** (Chats, Contacts, Me) have a 44dp nav bar and a 52dp large title that collapses on scroll. Shell field `large_title_collapsed` is set by `ShellLargeTitleScroll`: one Scroll listener on `#shell-nav-page` that reacts to `.root-scroll` targets and reports only when the 52dp threshold is crossed.
- **Chat header** (phone) is 56dp (40dp avatar, name, subtitle) and hides on scroll: `ShellNavBarScroll` (one Scroll listener on the shell document) feeds the transcript's distance from its newest end to `NavBarCollapseModel::Bar` (hide 24dp away from where the user turned, show 32dp back or within 8dp of the newest end) and sets `.chat-bar-hidden` on `#shell-chat-overlay` only when the state flips. Hiding is a transform (the bar, its fade and the header row slide up out of the overlay, which clips under the status bar; a call bar or banner moves into its place); the transcript runs under the bar and its inset never changes, so nothing is laid out again. Never while the chat's search is open.
- **Pushed pages** (a settings page and a page pushed over it, the contact / member page, the blocked list): the scroller is marked `nav-bar-scroll`, the page holding bar and scroller `nav-bar-host`. The same model on the distance from the top sets `.nav-bar-hidden` (the bar slides up out of view) and `.nav-bar-scrolled` (content under the bar: its `.nav-bar-bg` material and fade show, frosted only then). Settings pages and the blocked list open with a 28dp large title in the content (`.page-large-title`), which scrolls with it; no page has a small title in its bar. Page sheets keep their centred title row.
- **Safe area** — top is edge-to-edge (body background under the status bar); `#shell-root` / chrome use `content_top_dp`. Bottom still insets the shell document. Values come from SDL safe-area insets and `machine.json` `safe_area` prefs (`ShellHost::RefreshSafeAreaInsets`).
- **Materials** — default opaque `.surface-chrome`; one bar may add `.surface-chrome--frost` (see [UI_DESIGN_SYSTEM.md](UI_DESIGN_SYSTEM.md#compact-floating-chrome-materials)). Reduce transparency (Me → Appearance) applies `.surface-chrome--solid` and disables frost.
- **Interruption order** unchanged — only presentation differs; chat overlay hides bottom nav while open.

Expanded layout keeps flat productivity chrome (no frost tier).

## Batches

- **Batch A:** Layout, navigation, Chat migration, DOM slots for feedback
- **Batch B:** Full interruption, feedback channels, confirm/banner in Chat
- **Batch C:** Activity strip → desktop expanded status bar; focus restore; docs

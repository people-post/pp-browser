# UI Design System

**Tier:** product / UI

Source of truth for pp-browser theming, spacing, and component styling. AI-generated UI must reuse classes documented here rather than inventing raw hex colors.

## Principles

- **Reliable** — loading, pending, failed delivery, and offline states use the same semantic colors everywhere (`semantic-warning`, `semantic-error`, delivery indicators).
- **Responsive** — shell layout switches at 768dp (C++ [`ShellLayout`](../../src/lib/ui/ShellLayout.h)); touch targets stay at least 44dp on compact layout.
- **Hierarchy through space** — importance is expressed with size, weight, spacing, and elevation—not decoration.

## Copy / labels

- **Confirm-leading actions end with `…`** — If a control opens a confirm dialog (or another intermediate step) before the real action runs, the button/menu label must end with an ellipsis (`…`, U+2026 — not three ASCII dots). Examples: `Reset to defaults…`, `Reset this profile…`, `Clear undelivered older than 7 days…`. Immediate actions (`Change PIN`, `Copy ID`, `Save`) omit the ellipsis.
- Prefer the same `…` character in both `en.json` and `zh-Hans.json` for these labels.

## Aesthetic

Productivity-oriented (Notion/Slack): neutral surfaces, one primary blue accent, restrained saturation, clear pane separation.

## Surface inventory

| Surface | RML / module | Themed elements |
|---------|--------------|-----------------|
| Shell chrome | `window_shell.rml`, `ShellHost` | Banner, toast, activity strip, desktop status bar, scrims, toolbar, desktop title bar |
| Navigation | `sidebar.rml`, `nav_rail.rml` | Session rows, unread badges, nav tab badges |
| Home landing | `home.rml` | Brand block, compact profile button, centered composer, suggestion chips |
| Primary chat | `chat.rml` | Header, bubbles, empty state, E2E chrome |
| Composer | `composer.rml` | Prompt card, send button |
| Working set | `preview.rml` | Panel, chips, long-list rows |
| Contacts | `contacts.rml`, `contact_detail.rml` | List rows, editable profile fields, trust badges, `+` add/find menu |
| Settings | `settings.rml` | Profile card, disclosure preference rows, section fields |
| Feedback | `ShellFeedback` | Dialog, confirm, banner |

## Spacing scale (4dp grid)

| Token | Value | Typical use |
|-------|-------|-------------|
| `space-1` | 4dp | Tight inline gaps |
| `space-2` | 8dp | Row gaps, small margins |
| `space-3` | 12dp | Section padding, chat gutters |
| `space-4` | 16dp | Card padding, pane insets |
| `space-6` | 24dp | Panel padding, empty states |
| `space-8` | 32dp | Large section breaks |
| `space-12` | 48dp | Hero spacing |

Utility class: `.gap-sm` = 8dp bottom margin (legacy).

## Typography scale

| Class / token | Size | Use |
|---------------|------|-----|
| `.text-xs` | 12dp | Meta, timestamps, secure badge |
| `.text-sm` / `.btn`, `.field` | 14dp | Toolbar, labels, inputs |
| `body` / `.text-base` | 16dp | Body copy |
| `.text-lg` / `.settings-section-title` / `.chat-header-title` | 18dp | Section titles, chat pane title |
| `.text-xl` | 22dp | Large pane titles |
| `.text-2xl` / `.heading-1` | 28dp | Hero headings |
| `.heading-2` | 20dp | Secondary headings |
| `.heading-3` | 16dp | Tertiary headings |

Font family: `LatoLatin` everywhere.

## Touch targets

Minimum **44dp** height for shared `.btn` / `.btn-icon` (and `.chat-suggestion` / `.chat-working-set-chip`). Prefer those classes over one-off sizes.

Still undersized (follow-up): `.sidebar-new-chat` / `.contacts-find-btn` / `.prompt-send-btn` (32dp); chat header call/more (36dp).

List rows used as primary navigation use a larger **56dp** min-height (finger-friendly on phones and tablets):

- `.sidebar-session`
- `.contacts-row` / `.contacts-thread-row`

## Semantic color tokens

Hex values live in `assets/themes/colors-light.rcss` and `assets/themes/colors-dark.rcss` inside `@media (theme: light|dark)` blocks. RmlUi has no CSS variables; never hardcode hex in RML or AI-generated RCSS.

### Light mode

| Role | Hex | Used for |
|------|-----|----------|
| `surface-app` | `#f8f9fb` | App / pane background |
| `surface-elevated` | `#ffffff` | Cards, composer, dialogs, inputs |
| `surface-muted` | `#f3f4f6` | Assistant bubble, secondary panels |
| `surface-overlay` | `#00000066` | Scrims |
| `text-primary` | `#1a1a1a` | Body text |
| `text-secondary` | `#333333` | Bubble copy, labels |
| `text-muted` | `#6b7280` | Hints, subtitles |
| `text-heading` | `#111111` | Headings |
| `text-inverse` | `#ffffff` | On primary / user bubble |
| `border-subtle` | `#e5e7eb` | Pane dividers, cards |
| `border-strong` | `#d1d5db` | Inputs, form borders |
| `accent-primary` | `#4a6cf7` | Primary buttons, user bubble, activity strip |
| `accent-primary-hover` | `#5a7cff` | Hover states |
| `accent-primary-active` | `#3f5ee0` | Pressed / calendar nav |
| `accent-secure` | `#0d9488` | E2E thread accent (teal) |
| `accent-secure-surface` | `#ecfdf5` | E2E header tint (light) |
| `accent-secure-border` | `#99f6e4` | E2E composer border |
| `semantic-success` | `#15803d` | Success status |
| `semantic-warning-bg` | `#fef3c7` | Banner background |
| `semantic-warning-border` | `#fcd34d` | Banner border |
| `semantic-warning-text` | `#92400e` | Banner copy |
| `semantic-error` | `#dc2626` | Errors |
| `semantic-info-bg` | `#eef2ff` | Info callout |
| `semantic-info-highlight` | `#f5f7ff` | Highlighted card |
| `selection-bg` | `#b4d5fe` | Text selection (default) |
| `selection-user` | `#ffffff55` | Selection in user bubble |
| `toast-bg` | `#1f2937` | Toast background |

### Dark mode

| Role | Hex | Used for |
|------|-----|----------|
| `surface-app` | `#111827` | App / pane background |
| `surface-elevated` | `#1f2937` | Cards, composer, dialogs |
| `surface-muted` | `#374151` | Assistant bubble |
| `surface-overlay` | `#00000099` | Scrims |
| `text-primary` | `#f9fafb` | Body text |
| `text-secondary` | `#e5e7eb` | Bubble copy |
| `text-muted` | `#9ca3af` | Hints |
| `text-heading` | `#ffffff` | Headings |
| `text-inverse` | `#ffffff` | On accents |
| `border-subtle` | `#374151` | Dividers |
| `border-strong` | `#4b5563` | Inputs |
| `accent-primary` | `#6366f1` | Primary actions |
| `accent-primary-hover` | `#818cf8` | Hover |
| `accent-primary-active` | `#4f46e5` | Active |
| `accent-secure` | `#2dd4bf` | E2E accent |
| `accent-secure-surface` | `#134e4a` | E2E header tint |
| `accent-secure-border` | `#0f766e` | E2E composer border |
| `semantic-success` | `#4ade80` | Success |
| `semantic-warning-bg` | `#422006` | Banner |
| `semantic-warning-border` | `#854d0e` | Banner border |
| `semantic-warning-text` | `#fde68a` | Banner text |
| `semantic-error` | `#f87171` | Errors |
| `semantic-info-bg` | `#1e1b4b` | Info callout |
| `semantic-info-highlight` | `#312e81` | Highlight card |
| `selection-bg` | `#3b5998` | Selection |
| `selection-user` | `#ffffff33` | User bubble selection |
| `toast-bg` | `#374151` | Toast |

## Chat types (sidebar + header)

Visual distinction by chat type — icons and accent rails, not plaintext Private/Public badges.

| Type | `session.kind` / flags | Icon | Accent |
|------|------------------------|------|--------|
| AI | `ai` / `thread_is_ai` | `sparkle.svg` | `accent-primary` |
| Private direct | `private` / `thread_is_private` | `lock.svg` | `accent-secure` |
| Public direct | `public` / `thread_is_public` | `message.svg` | muted / neutral |
| Group | `group` / `thread_is_group` | `group.svg` | warm secondary |

**Sidebar:** leading type icon for kind; selection uses a clear filled row + 3dp accent rail (idle rows have no rail). No text tier badge.

**Chat header (compact):** type icon inline with title on one row; muted subtitle + optional peer-path chip on the meta row. Peer path uses tinted SVGs (`status-direct` / `status-hop` / `status-relay`) driven by `ThreadPeerPathKind` (`Direct` · `Via hop` · `Via relay` · short-lived `Connecting…` for dial/handshake/punch · degraded/failed/ready) — not a copy of the desktop status bar. No text kind labels (icon + accent rail carry chat kind). Thread tools live in a `⋯` overflow menu (`.chat-header-more-btn` → `ContextMenuHost`); Details stays visible. Private keeps the secure shell tint (`.chat-shell--e2e` / `.chat-shell--private`).

| Element | Public (`.chat-shell--public`) | Private (`.chat-shell--e2e`) |
|---------|-------------------------------|------------------------------|
| Header | Neutral 3dp left border | Secure surface tint + teal 3dp left border |
| Title row | Message icon + peer/thread name | Lock icon + peer/thread name |
| Meta row | Path chip (when direct) + subtitle (“Encrypted · easy start”) | Path chip + “Verified private · E2E” |
| Composer | `border-subtle` | Stronger secure border |

Data binding: `thread_is_ai` / `thread_is_private` / `thread_is_public` / `thread_is_group` on chat model; `session.kind` on shell sessions.

## Notification badges

Three tiers reuse the same badge components; do not confuse them with semantic label badges (trust, transport, chat type).

| Tier | Location | Kind | Data |
|------|----------|------|------|
| Nav rail | `nav_rail.rml` | `.badge-count--nav` or `.badge-dot--nav` | `window.nav_badges` |
| List row | Sessions sidebar, contacts list | `.badge-count` | Per-row `unread_count` / `unread_display` |
| Nested row | Contact detail → Conversations | `.badge-count` | Per-thread unread |

| Class | Use |
|-------|-----|
| `.badge-count` | Numeric pill (`1`, `12`, `99+`) for message unread |
| `.badge-dot` | Non-count attention (future security prompts; unused today — the reachability dot was removed 2026-11-27) |
| `.sidebar-unread` | Alias layout on session rows (extends `.badge-count`) |
| `.contacts-trust-badge` | **Not** a notification badge — trust label only |

Counts cap at **99+** in C++ ([`FormatBadgeCount`](../../src/lib/ui/NavBadgeFormat.h)). Home stays badge-free. **Sessions** shows aggregate P2P chat unread via `BadgeAggregator`. **Contacts** nav badge stays at 0 for now (Contacts is a people directory, not an inbox); later wire it only to contacts-tab action queues (e.g. intro/contact requests, pending invites Accept/Decline), never to chat unread. Per-row unread on the contacts list remains a secondary affordance.

## Component classes (reuse before adding rules)

### Layout

`.stack`, `.row`, `.gap-sm`, `.card`

### Typography

`.text`, `.heading-1`, `.heading-2`, `.heading-3`, `.muted`, `.error`, `.text-xs`

### Controls

`.btn`, `.btn-primary`, `.btn-secondary`, `.btn-danger`, `.btn-danger-soft`, `.btn-ghost`, `.btn-icon`, `.field`

Shared `.btn` geometry is **capsule** (`border-radius: 999dp`) at **44dp** min-height. Dialog / PIN / call-ring / contact / profile actions use this ladder (`btn btn-primary` / `btn btn-secondary`; Accept adds `shell-call-accept` for pulse only; trust toggles keep `contacts-trust-btn` only for active color). `.btn-icon` is a layout modifier (icon + label). Icon-circle chrome (`.prompt-send-btn`, `.sidebar-new-chat`, `.contacts-find-btn`) and chips (`.chat-suggestion`) keep their own geometry but share primary/secondary **colors** from the theme sheets. Do not reintroduce `.shell-dialog-ok` / `.shell-dialog-cancel`. Leave list rows, context menus, titlebar, and nav tabs non-capsule.

**Icons:** Asset SVGs under `assets/icons/` are **white monochrome** sources. Tint with RCSS `image-color` (RmlUi does not inherit this property — set it on the `svg` element). Theme defaults live on the `svg` type selector in `colors-light.rcss` / `colors-dark.rcss`; override per control (nav active, primary buttons, danger menu items, muted chevrons). Do not bake theme grays into SVG stroke/fill.

### Chat

`.chat-panel`, `.chat-header`, `.chat-header-title-row`, `.chat-header-title`, `.chat-header-meta-row`, `.chat-header-subtitle`, `.chat-peer-path`, `.chat-header-actions`, `.chat-header-more-btn`, `.chat-shell--ai`, `.chat-shell--private`, `.chat-shell--public`, `.chat-shell--group`, `.chat-shell--e2e`, `.bubble-user`, `.bubble-assistant`, `.bubble-peer`, `.prompt-composer`, `.chat-suggestion`, `.chat-form`, `.chat-callout`, `.chat-callout-warning`, `.chat-working-set-chip`, `.chat-mention` / `.chat-mention--everyone` (a highlighted group mention: accent, bold; inverse in `.bubble-user`)

### Home landing

`.home-panel`, `.home-header`, `.home-brand`, `.home-brand-name`, `.home-brand-tagline`, `.home-landing`, `.home-landing-inner`, `.home-composer-mount`, `.home-suggestions`

### Shell

`.shell-pane`, `.shell-toolbar`, `.shell-banner`, `.shell-toast`, `.shell-dialog`, `.shell-nav-tab-icon-wrap`, `.badge-count`, `.badge-count--nav`, `.badge-dot`, `.badge-dot--nav`, `.context-menu-panel`, `.context-menu-sheet`, `.context-menu-sheet-list`, `.context-menu-sheet-cancel`, `.context-menu-item`, `.context-menu-item--danger`

**Desktop title bar** (desktop only — see [WINDOW_SHELL.md](WINDOW_SHELL.md#desktop-custom-title-bar)): `.shell-titlebar`, `.shell-titlebar-drag`, `.shell-titlebar-title`, `.shell-titlebar-controls`, `.shell-titlebar-btn`, `.shell-titlebar-btn--close`

**Desktop expanded status bar** (desktop + expanded — see [WINDOW_SHELL.md](WINDOW_SHELL.md#desktop-expanded-status-bar)): `.shell-statusbar`, `.shell-statusbar-cluster`, `.shell-statusbar-group`, `.shell-statusbar-divider`, `.shell-statusbar-brief`, `.shell-statusbar-direct`, `.shell-statusbar-help`, `.shell-statusbar-inbound`, `.shell-statusbar-load`, `.shell-statusbar-label`, `.shell-statusbar-activity`, `.shell-statusbar-popover`, `.shell-statusbar-popover-scrim`, `.shell-statusbar-popover-row`, `.shell-statusbar-popover-key`, `.shell-statusbar-popover-actions`; icons `status-brief.svg`, `status-direct.svg`, `status-help.svg`, `status-inbound.svg`. Condition colors (muted ambient tints): green good / yellow degraded / red fail; Help stays teal. Load pills (`circuit N` / `media N`) when helping under load. Cluster click opens hybrid inspect popover; popover rows repeat the matching bar icons so users can learn them (Retest + Open Network settings…).

**Compact floating chrome** (theme-only — see [Materials](#compact-floating-chrome-materials)): `.surface-chrome`, `.surface-chrome--frost`, `.surface-chrome--solid`, `.shell-bottom-chrome--frost`

**Context menus:** `ShowAt` (long-press / right-click) always uses a viewport-clamped float near the pointer. `ShowActions` (chrome overflow such as `⋯`) uses the same float on expanded layout, and a bottom action sheet (`.context-menu-layer--sheet`) on compact layout. Float menus use a transparent `.context-menu-scrim` (click-outside dismiss only, no dim); compact sheets keep a light scrim. Sheet frame geometry is set in `ContextMenuHost::LayoutActionSheet` from the viewport; RCSS only styles the shell and stretched children. Confirmations stay in `.shell-dialog`.

## Compact floating chrome (materials)

Compact layout (`<768dp`) uses **Floating Chrome**: inset floating nav pills, opaque elevated bars, and **at most one** backdrop-frost surface per frame on the topmost visible chrome bar.

| Class | Use |
|-------|-----|
| `.surface-chrome` | Default compact chrome fill (~94% opaque); no blur |
| `.surface-chrome--frost` | Single-surface `backdrop-filter: blur(12px)` tier |
| `.surface-chrome--solid` | Accessibility / reduce-transparency — disables frost |
| `.shell-bottom-chrome--frost` | Frost on bottom nav pills when base chrome is top |

Frost targets are chosen in C++ from the interruption stack (`ShellInterruption::ResolveFrost` returns a `CompactChromeFrost {top, bottom}`: at most one frosted surface per bar position, so two blurs per frame at most). A page declares what it frosts: a tab page its nav bar + tab bar (`BottomNav`), the phone chat view only its header (`ChatOverlayHeader`; its composer is a floating pill on a clear bar, TODO #202), anything else only its top bar. Modals (dialog, overlay, pin gate) never use frost, and a page pushed over the chat takes the frost from it. The blur sits on a `.bar-material` child of the bar (the engine draws none on a bar that has a z-index and children itself); `ShellLayoutRml::BarMaterial` emits it with `--frost` on the frosted surface. New chat and Add contact are titled pushed pages (`nav-bar-host`, `nav-bar-scroll` on the list): the list scrolls under the bar, which is frosted once content is under it and slides away on scroll.

**Preference:** Me → Appearance → **Transparency** (on by default) is `ProfilePreferences.reduce_transparency` inverted: off forces opaque bars, no blur (the bars still fade instead of a hairline). The AI assistant's `set_reduce_transparency` and profile JSON set the same pref. Phone bars since 2026-11-04: on a tab page the nav bar (once the large title scrolls away) and the tab bar are both frosted, content scrolling under them; a pushed page's bar and the chat header likewise; the chat composer is frosted too since 2026-11-09 (TODO #188). **Frost tier** defaults on (`compact_chrome_frost`); disable via profile JSON for dogfood.

Token values live in `colors-light.rcss` / `colors-dark.rcss` (`chrome-fill`, `chrome-fill-frost`, `chrome-border-highlight`). Do not use these utilities in AI-generated RML.

See [WINDOW_SHELL.md](WINDOW_SHELL.md) for layout geometry (content scrolls under floating nav).

### Sidebar

`.sidebar-panel`, `.sidebar-session`, `.sidebar-session-active`, `.sidebar-session--ai`, `.sidebar-session--private`, `.sidebar-session--public`, `.sidebar-session--group`, `.sidebar-unread`, `.badge-count`, `.sidebar-session-mention` ("You were mentioned" ahead of the preview: accent, bold, never cut), wide layout during a call: `.sidebar-session--ringing` / `.sidebar-session--in-call`, `.sidebar-session-call` (the call's words in place of the preview), `.chat-row-livedot` (green dot on the avatar's corner); `.shell-nav-call-dot` (the Chats icon)

### Contacts

`.contacts-panel`, `.contacts-row`, `.contacts-row--active`, `.contacts-find-btn`, `.contact-profile-card`, `.contacts-edit-field`, `.contacts-multiaddrs-field`, `.contacts-trust-badge`, `.contacts-unread`, `.contacts-thread-row`, `.contacts-actions-hint`

### Settings / Me

`.settings-panel`, `.me-profile-card`, `.me-identity-header` (compact index row: avatar | nickname + registration | icon actions), `.settings-list`, `.settings-list--pinned` (content-sized rows such as Support — not `flex: 1`), `.settings-row` (disclosure `button` with trailing chevron), `.settings-row-text`, `.settings-row-title`, `.settings-row-subtitle`, `.settings-row-chevron`, `.settings-row--active`, `.settings-back-btn`, `.settings-section`, `.settings-toggle-row`, `.settings-toggle-label`, `.settings-switch`, `.settings-switch--on`, `.settings-switch-knob`, `.settings-choice-row`, `.settings-choice-value`, `.settings-choice-value-text`, `.settings-help`

Preference rows use a disclosure **card** pattern: full-width button with elevated surface, `border-subtle`, and 10dp radius; title/subtitle on the left, `chevron-right.svg` on the right; active row uses the same indigo tint as contacts selection (no accent rail). Binary on/off prefs use an iOS-style switch (`.settings-switch` with sliding `.settings-switch-knob`; on state via `data-class-settings-switch--on`). Limited-choice prefs (Theme, Language, Group invites) use `.settings-choice-row`: label left, muted current value + chevron right; tap opens `ContextMenuHost` (float on expanded, action sheet on compact). Preference labels use `.settings-toggle-label` (15dp); helper copy under rows uses `.settings-help` (12dp muted). Expanded Me uses secondary list + primary detail; compact Me uses the account bottom sheet (nested detail + swipe dismiss). The Me index keeps identity + Support content-sized (target ≲⅓ of pane height); photo/nickname/register live in **Profile** detail; only the Preferences list grows and scrolls.

**Desktop Settings follow the phone** (owner, 2026-12-03). The wide layout lists the same rows in the same order as the phone (`settings_wide.rml` is the phone page's card and three groups in the left column; the chosen section opens in the right pane, `settings_detail.rml`). Every section view is one file for both layouts; what differs is only the classes `settings-phone-only` (hidden in the wide layout, `wide.rcss`, unless `settings-wide-too` is beside it) and `settings-desktop-only` (hidden on the phone), and group headings are hidden in both. The accepted differences are the AI preset (a native `<select>` with the mouse, a chooser row on the phone), the warning banner's look, and pickers (a float menu on the wide layout, a page on the phone: `SettingsController::ShowChoice`). **The pane has two levels**: a row that pushes a page on the phone (PIN, Link a new device, the recovery phrase, Service custom addresses, My relays, the custom AI endpoint, integrations, a pick-one page) opens the same page in the right pane in place of the section, under a bar with a back arrow. One markup, `settings_subpages.rml`, is included by `settings.rml` (the phone's page over the section) and by `settings_detail.rml`; `security_page` selects the page, `SettingsController::OpenSecurityPage` pushes the local back `settings_subpage` (the arrow and Escape pop it), picking another section resets it, and the section stays mounted (hidden) under the page. When a chat (opened from a notification) replaces the pane on the Me tab, the page and its back entry go as with a section pick (`ResetSecurityPage`; the section shows again on return). Whenever the page that would show the recovery words leaves the screen (that, the tab left, a section pick, the layout turning, a call screen) a reveal still on the PIN gate is void (`CloseRecoveryPhraseOrVoidReveal`, or `ResetSecurityPage`). The recovery words are bound only in that page, never on the Security section. `ShowsSecuritySection` (the secret-page protection) is true only while that section or one of its pages is in the pane on the Me tab. Do not add a row, caption or "?" to one layout only: `SettingsLayoutParityTest` (`src/gui/tests/view/settings_layout_parity_test.cpp`) compares what each layout shows per view and lists the accepted differences with their reason; the phone's rows are pinned in `src/gui/tests/data/settings_phone_rows.txt` and `settings_subpages_phone_rows.txt`; `SettingsPushedPagesTest` drives the pages on both layouts.

### My devices

Me → **My devices** (`settings_section_devices.rml`; presenter `OwnDevicesViewFor`, rendered by
`SettingsOwnDevices`): the account's devices, the main one first ([ACCOUNT_CARD § Main device](../contracts/ACCOUNT_CARD.md)).
While this device holds no list of its account it shows no list and no link hero: "Getting your device list…" (muted)
while our relays are asked, and — when they answered and none keeps it — "Your device list wasn't found on your
relays…" with **Start a new device list…** (secondary button; its confirm, in the danger style, says this device becomes
the main device and every other device is signed out). The page reads the list again whenever it, or that state,
changes.

### My relays

Me → **My relays** (`settings_section_relays.rml`, page `relays`, Home group 3, after Advanced when it is listed, above Help; multi-relay R3,
[SERVICE_ENDPOINTS § My relays](../contracts/SERVICE_ENDPOINTS.md#my-relays)). The presenter (`MyRelaysViewFor`)
decides, `SettingsMyRelays` renders. One card per relay, preferred first: the host (`relay.example.org`), a
**Preferred** badge on the first, its registration (`Registered until <date>` / `Registering…` / `Couldn't register`
and why in words — `the relay didn't answer`, `the relay said no`, `the relay's ID couldn't be checked`, never an
error's text / `Needs a newer version of the app` (the relay answered 426 `client_upgrade_required`, to a registration
or any other call there: nothing else is blocked; the org's relay saying so shows the update screen instead,
[SERVICE_ENDPOINTS § Client compatibility](../contracts/SERVICE_ENDPOINTS.md#client-compatibility-discovery)) / `Registration ended <date>` / on the preferred relay when the account holds no registration there `Not
registered. Set up your account in My profile to get mail here.`, the others then `Registers after your preferred
relay`; failures, an ended registration and the preferred relay's missing one in the error colour) and its last poll (`Reachable` / `Couldn't reach it`, the
latter in the error colour; nothing before the first poll). On the main device the other relays have **Make preferred**
(immediate) and **Remove…** (a destructive confirm naming the relay); phones show them as rows under the relay
(Remove in the danger row), desktops as secondary buttons, each shown by its own flag. Every relay with a relay link
(MR008: its address with its ID, `origin#PeerId`) has **Copy link** on every device (immediate; "Relay link copied").
**Add relay…** (while there are fewer than 4) opens a **Relay link** field (placeholder `https://relay.example.org#Qm…`,
hint "Paste the relay's link. Its operator publishes it; the part after # is the relay's ID.") with **Add**, **Scan QR
code** (where the in-app scan is bound: the code's text goes into the field and is added as a pasted link) and
**Cancel**; Add checks the relay (`Checking the relay…`), and a refusal is worded under the field
(`MyRelaysFailureText`: not https, a path, no relay ID, already listed, did not answer, …). User text calls the PeerId
the relay's **ID** and the link the relay's **link** — never "PeerId", "fragment" or "identity key". A linked device
shows the list with "Only your main device can change your relays." Before messaging is up the page says the relays
show once connected.

**Relay identity states** (multi-relay MR007, MR008, [SERVICE_ENDPOINTS § Pins](../contracts/SERVICE_ENDPOINTS.md#pins)):

- A relay whose identity answer names another ID than its link reads **Not used: this relay's ID doesn't match its
  link** in the error colour (no registration, poll or link line: it is not polled, registered on or sent to, and left
  off the card) and cannot be made preferred; on the main device Remove… stays (it revokes nothing there). There is
  nothing to accept: a relay with a new ID is a new relay, added by its new link.
- The org's origin, when it is not on the list and does not match the ID this app ships for it: one error line,
  "Brief's server at {host} doesn't match the ID this app knows for it. Your account copy and the assistant are
  paused." (one string, the host in its place), on any device; no action (a new build brings a new ID).
- Add's refusals about the relay's ID, under the field: "This link has no relay ID. Paste the relay's whole link, with
  the part after #." (a release build takes no bare address), "This link's relay ID isn't right. Paste the relay's
  whole link again.", "This relay's ID doesn't match its link. It wasn't added.", "This server doesn't say which relay
  it is.", "This link names a relay already on your list as {host}.", "This link names a relay you already use at
  {host}." (the org's).
- The contact page's relay line reads **Not used: it doesn't match this contact's card** when the PeerId the contact's
  card names for its preferred relay disagrees with our pins, or a send found it refused
  (`ContactRelayView::Reach::IdentityMismatch`). A card that lists no relay reads **None listed. Mail goes through
  your relay.** (our sends to it go through our preferred relay).

## RCSS file layout

```
assets/themes/
  base.rcss           # Documents entry; RML links split files directly
  foundation.rcss     # Spacing, typography structure (no theme colors)
  components.rcss     # Component layout (no theme colors)
  wide.rcss           # Wide screens only (desktop, wide iPad): every selector under .shell-body--wide, no colours
  colors-light.rcss   # @media (theme: light) { ... }
  colors-dark.rcss    # @media (theme: dark) { ... }
```

**Wide-screen rules** (desktop refresh, `DEV/DESIGN-desktop-ui-split-rules.md`): `window_shell.rml` sets `shell-body--wide` while `layout_mode == 'expanded'` (and `shell-body--compact` otherwise; RCSS has no `:not()`). Every rule in `wide.rcss` starts with `.shell-body--wide` (`wide_stylesheet_test` checks it and that the phone root renders identically with and without the file). Colours of wide-only rules go in `colors.rcss.tmpl` / `theme_tokens.tsv` under the same root. Scale classes: `w-gap-*`, `w-pad-*` (4/8/12/16/24/32), `w-type-*` (24/17/16/15/14/12), `w-target` (min 32dp). Columns: icon rail 64, list 280-480 (default 320), conversation >= 420.

Runtime: `Theme::ApplyAppearance` activates `light` or `dark` on the RmlUi context. Default user preference: **System** (follows `SDL_GetSystemTheme`).

## AI generation rules

- Use classes from this document; do not emit `#hex` in generated RCSS.
- Do not use `@media` in AI-generated stylesheets.
- Prefer `.card`, `.row`, `.stack`, `.btn-primary` over bespoke rules.

See also [RCSS_PROFILE.md](RCSS_PROFILE.md) and [RML_PROFILE.md](RML_PROFILE.md).

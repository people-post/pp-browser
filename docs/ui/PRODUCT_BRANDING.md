# Product branding — PP

**Tier:** product / UI  
**Status:** adopted

User-visible product identity for the AI-centric browsing shell.

## Naming rule (normative)

| Layer | Name | Examples |
|-------|------|----------|
| **User-visible** | **PP** | Window title, locales `app.name`, User-Agent, `CFBundleDisplayName` / `CFBundleName`, **`PP.app`** folder, DMG volume name, NSIS display/shortcuts labeled PP, Android launcher label |
| **Distribution** | **pp-dude** | Repo, CMake target and project, executable (`pp-dude` / `pp-dude.exe`), CPack package and file names (`pp-dude-<ver>-…`), CI artifact and release names |
| **Internal** | **pp-browser** | Config/data dirs, log files and tags, wire/protocol/crypto domains, reverse-DNS IDs, signing App IDs, entitlements file names, AUMID — stable identifiers, kept across the repo rename |

**`PP.app` vs identifiers:** the on-disk / Finder bundle folder is **`PP.app`**. Only `CFBundleIdentifier` and related signing IDs use the `pp-browser` scheme.

`PP_BROWSER_DIST_NAME` (`pp-dude`) names the executable and packages; `PP_BROWSER_PRODUCT_SLUG` / `kProductSlug` (`pp-browser`) stays the runtime identity. The two are independent.

**Search tip:** `PP` is too short to grep reliably. Use `kProductName` / `PP_BROWSER_PRODUCT_NAME` for the marketing name; use `kProductSlug` / `pp-browser` for internal identity and `pp-dude` for the repo and executable.

### Platform identifiers

| Platform | Identifier | Notes |
|----------|------------|--------|
| macOS | `dev.pp-browser.app` | `MACOSX_BUNDLE_GUI_IDENTIFIER`; Developer ID signing |
| iOS (PP) | `org.ppdude.app` | `CFBundleIdentifier` |
| iOS (PP Dev) | `org.ppdude.app.dev` | `CFBundleIdentifier`; display name PP Dev, tester build, TestFlight only |
| Windows AUMID | `dev.pp-browser.app` | Toast notifications |
| Android | `dev.pp_browser.app` | **Underscore required** — Android `applicationId` cannot contain hyphens |

### Constants (single source of truth)

C++ — [`src/foundation/product/ProductBranding.h`](../../src/foundation/product/ProductBranding.h):

```cpp
kProductName       = "PP"           // user-visible (marketing)
kProductBundleName = "PP"           // macOS/iOS .app folder + bundle executable
kProductSlug       = "pp-browser"   // runtime identity slug (paths, logs, protocols)
kProductLogTag     = "pp-browser"   // logcat / os_log / stderr dev prefix
kProductTagline    = "The internet, rendered for you."
kProductAumid      = "dev.pp-browser.app"
kAppIconAsset      = "branding/app-icon.png"
```

CMake — [`cmake/ProductBranding.cmake`](../../cmake/ProductBranding.cmake) (keep in sync):

- `PP_BROWSER_PRODUCT_NAME` → `kProductName`
- `PP_BROWSER_PRODUCT_SLUG` → `kProductSlug`
- `PP_BROWSER_DIST_NAME` → executable, CPack and artifact names only (no C++ counterpart)

Plists under `packaging/*/Info.plist` hardcode **PP** for bundle display strings; update when `kProductName` changes.

Locales: `assets/locales/*/app.name` should match `kProductName`. Most UI binds `{{i18n:app.name}}`.

---

## Icon

**Asset:** [`assets/branding/app-icon.png`](../../assets/branding/app-icon.png) (1024² master; Windows uses [`app-icon.ico`](../../assets/branding/app-icon.ico)). iOS PP Dev (TestFlight tester app) uses [`app-icon-dev.png`](../../assets/branding/app-icon-dev.png): the same icon with a red DEV banner across the bottom, so the two apps differ on the home screen.

Mark: two stacked speech-bubble frames (sessions silhouette) in dual materials — matte teal in front, glossy sky-blue behind — on a light squircle.

Exploratory alternates live under [`design/branding/icon-candidates/`](../../design/branding/icon-candidates/) (outside `assets/`, not packaged).

**Runtime:** [`WindowIcon`](../../src/foundation/platform/WindowIcon.cpp) loads `branding/app-icon.png` via SDL after window creation (desktop). macOS/iOS bundles embed the same PNG.

---

## Wiring

| Surface | Value |
|---------|--------|
| SDL window title | `kProductName` (PP) |
| Desktop in-app title bar | PP (`i18n:app.name` in `#shell-titlebar`) |
| Startup brand cover | `app-icon.png` + `i18n:app.name` / `startup.preparing` (`#shell-startup-cover`) |
| Linux `notify-send --app-name` | PP |
| HTTP User-Agent (web search tool) | `PP/<version> …` |
| Locales `app.name` / `app.tagline` | PP + tagline (EN, zh-Hans) |
| macOS bundle (packaged) | `PP.app`, id `dev.pp-browser.app` |
| iOS bundle | `PP.app`, display name PP, id `org.ppdude.app` (PP Dev: `org.ppdude.app.dev`) |
| Windows CPack / NSIS | Display name PP; artifact `pp-dude-<ver>-windows-x64.exe` |
| macOS CPack DMG | Volume name PP; artifact `pp-dude-<ver>-macos.dmg` |
| Android launcher | PP (`strings.xml`); id `dev.pp_browser.app` |
| Dev logs | `kProductLogTag` (`pp-browser`) — `adb logcat -s pp-browser:W` |
| README | PP as product name; pp-dude as repo name; pp-browser as internal slug |

### Advanced / technical copy (keep pp-browser)

| Surface | Example |
|---------|---------|
| Firewall help | “Allow PP (pp-browser) in your OS firewall…” |
| Wire / paste formats | `pp-browser-psk-bundle-v1`, `pp-browser-link-offer:` / `pp-browser-link-reply:` (LINK_DEVICE.md) |
| Config paths | `~/.config/pp-browser`, … |

---

## Internal surfaces (already `pp-browser`)

| Area | Notes |
|------|--------|
| Config/data dirs | See [DATA_LAYOUT.md](../contracts/DATA_LAYOUT.md) |
| Crypto / signing domains | On-disk / clipboard / API |
| Entitlements files | `packaging/*/pp-browser.entitlements` |

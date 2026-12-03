# iOS build and signing

**Tier:** ops

How to build **PP** for iOS (simulator and device) and connect an **Apple Developer Program** account for on-device testing. User-visible product is **PP** (`PP.app`); signing / reverse-DNS ID is **`org.ppdude.app`**. The tester app **PP Dev** uses **`org.ppdude.app.dev`** ([PRODUCT_BRANDING.md](../ui/PRODUCT_BRANDING.md)).

**Related:** [BUILD.md](BUILD.md), [PLATFORMS.md](../architecture/PLATFORMS.md), [MACOS_SIGNING.md](MACOS_SIGNING.md) (macOS Developer ID — separate from iOS provisioning), [PRODUCT_BRANDING.md](../ui/PRODUCT_BRANDING.md).

---

## Overview

| What | Value in this repo |
|------|-------------------|
| iOS app bundle | `PP.app` |
| Bundle ID | PP: `org.ppdude.app`; PP Dev: `org.ppdude.app.dev` (`IOS_BUNDLE_IDENTIFIER`; default in [`packaging/ios/Info.plist`](../../packaging/ios/Info.plist), [`cmake/IosBundle.cmake`](../../cmake/IosBundle.cmake)) |
| Local artifact root | `out-ios/` (gitignored; override with `IOS_OUT_DIR`) — build / install / dist |
| Build script | [`scripts/platform/ios_build.sh`](../../scripts/platform/ios_build.sh) |
| Signing script | [`scripts/platform/ios_sign.sh`](../../scripts/platform/ios_sign.sh) |
| Entitlements | [`packaging/ios/pp-browser.entitlements`](../../packaging/ios/pp-browser.entitlements) |
| Local env template | [`packaging/ios/signing.env.example`](../../packaging/ios/signing.env.example) |
| Export template | [`packaging/ios/ExportOptions.plist.example`](../../packaging/ios/ExportOptions.plist.example) |

iOS builds require **macOS + Xcode**. Linux CI can cross-compile some dependencies, but producing a runnable `.app` is macOS-only today.

Until you fill in signing placeholders, **simulator builds work unsigned**; **device installs require** a development certificate and provisioning profile.

---

## Prerequisites

- macOS with **Xcode matching the device iOS major** (e.g. iPhone on **iOS 26.5** needs **Xcode 26.5+**; Xcode 26.5+ itself needs **macOS Tahoe 26.2+**)
- **App Store Connect / TestFlight uploads** (since 2026-04-28): must be built with **Xcode 26+** and the **iOS 26 SDK** ([Apple upcoming requirements](https://developer.apple.com/news/upcoming-requirements/?id=04282026a)). Device USB installs can still use an older Xcode if it matches the phone; ASC rejects iOS 18 SDK IPAs.
- **CMake 3.24+**, **Ninja** (recommended)
- Vendored trees present (`./scripts/vendor/vendor_import.sh` if needed)

Install command-line tools if needed:

```bash
xcode-select --install
```

If `xcrun devicectl` reports **developer disk image could not be mounted**, the Mac’s Xcode is older than the phone’s iOS — update Xcode (and macOS if required) before device install/debug will work.

---

## Quick start (simulator)

From the repository root:

```bash
chmod +x scripts/platform/ios_build.sh scripts/platform/ios_sign.sh   # once, if not executable
./scripts/platform/ios_build.sh sim
```

Open **Simulator.app**, then:

```bash
./scripts/platform/ios_build.sh run-sim
```

On first launch, open **Me → Assistant** and enter a cloud API key (same as Android/desktop).

### Soft keyboard (Simulator)

Focusing a text field calls `SDL_StartTextInput` → UIKit `becomeFirstResponder`. That is enough for a **device**. On the **Simulator**, macOS’s hardware keyboard is usually “connected”, and iOS hides the software keyboard.

To show it:

- **I/O → Keyboard → Toggle Software Keyboard** (or **⌘K**)
- Or uncheck **I/O → Keyboard → Connect Hardware Keyboard** so the soft keyboard appears whenever a field is focused

If typing with the Mac keyboard works but nothing appears on screen, the app path is fine — only the Simulator soft-keyboard visibility is off.

---

## Artifact layout

All local iOS intermediates go under **`out-ios/`** (gitignored). Override the root with `IOS_OUT_DIR`.

| Path | Role |
|------|------|
| `out-ios/build/device/` | CMake Ninja tree (device / `iphoneos`) |
| `out-ios/build/simulator/` | CMake Ninja tree (simulator) |
| `out-ios/install/PP.app` | `cmake --install` output (sign / run / IPA source) |
| `out-ios/dist/*.ipa` | TestFlight / App Store IPA (`export-ipa`) |

`./scripts/platform/ios_build.sh clean` removes `out-ios/` and any legacy `build-ios-*` / `install-ios/` / `dist-ios/` roots.

## Build commands

```bash
./scripts/platform/ios_build.sh configure-sim     # CMake → out-ios/build/simulator/
./scripts/platform/ios_build.sh configure-device  # CMake → out-ios/build/device/
./scripts/platform/ios_build.sh build             # Build current tree
./scripts/platform/ios_build.sh install           # Install to out-ios/install/PP.app
./scripts/platform/ios_build.sh sim               # configure + build + install (simulator)
./scripts/platform/ios_build.sh device            # configure + build + install (device)
./scripts/platform/ios_build.sh run-sim           # install + launch on Simulator
./scripts/platform/ios_build.sh run-device        # sign (from signing.env) + install + launch on iPhone
./scripts/platform/ios_build.sh xcode             # -G Xcode for IDE debugging
./scripts/platform/ios_build.sh clean             # Remove out-ios/ (+ legacy roots)
```

Optional version metadata:

```bash
export PP_BROWSER_VERSION=0.1.0
export PP_BROWSER_RELEASE_VERSION=0.1.0-rc1
./scripts/platform/ios_build.sh sim
```

Manual CMake (equivalent to `configure-sim`):

```bash
cmake -B out-ios/build/simulator -S . \
  -DCMAKE_SYSTEM_NAME=iOS \
  -DCMAKE_OSX_SYSROOT=iphonesimulator \
  -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DCMAKE_BUILD_TYPE=Debug \
  -DPP_BROWSER_PACKAGED_BUILD=ON \
  -G Ninja
cmake --build out-ios/build/simulator -j
cmake --install out-ios/build/simulator --prefix out-ios/install
```

The first clean iOS build can take **15–30 minutes** (libp2p + RmlUi + BoringSSL), similar to Android NDK.

---

## One-time: Apple Developer Portal

Do this at [developer.apple.com/account](https://developer.apple.com/account) after enrolling in the Apple Developer Program.

### 1. Register the iOS bundle ID

1. **Certificates, Identifiers & Profiles → Identifiers → App IDs**
2. Register **`org.ppdude.app`** (PP) and **`org.ppdude.app.dev`** (PP Dev), or your own IDs
3. If you change the ID, update:
   - [`packaging/ios/Info.plist`](../../packaging/ios/Info.plist)
   - `PP_BROWSER_IOS_BUNDLE_ID` in [`cmake/IosBundle.cmake`](../../cmake/IosBundle.cmake)
   - [`packaging/ios/signing.env.example`](../../packaging/ios/signing.env.example)
   - Entitlements / export templates under [`packaging/ios/`](../../packaging/ios/)
4. Pre-release installs using `dev.frame.ios` are not migrated — delete the old app and reinstall.

### 2. Create an iOS Development certificate

1. **Certificates → +**
2. Choose **Apple Development** (for device testing) or **Apple Distribution** (TestFlight/App Store)
3. Create a CSR in Keychain Access → upload → download cert → double-click to install

### 3. Create a provisioning profile

1. **Profiles → + → iOS App Development** (or Ad Hoc / App Store)
2. Select the App ID (**`org.ppdude.app`** or **`org.ppdude.app.dev`**; one profile per App ID)
3. Select your development certificate and test devices
4. Download **`pp-browser_iOS_Development.mobileprovision`**

### 4. Note your Team ID

**Membership details → Team ID** (10 characters, e.g. `AB12CD34EF`).

### 5. APNs key (relay send)

Client registration is in-tree (`IosPushDeviceRegistrar` + SDL app-delegate hooks). The **.p8** stays on the www/relay host:

1. **Identifiers → each App ID** (both) → enable **Push Notifications** and **Time Sensitive Notifications** (incoming-call alerts break through Focus, P012); regenerate Development + App Store profiles (`aps-environment`, `com.apple.developer.usernotifications.time-sensitive`). With the default PIN, CallKit builds (`PP_BROWSER_IOS_CALLKIT`, default on, P020) add the `voip` background mode to Info.plist, link CallKit / PushKit and receive calls as VoIP pushes with the same APNs key (topic `<bundle id>.voip`); no extra capability is expected (confirm on the first signed build). A custom PIN rings by this alert (P019). For the China storefront, where App Store review rejects CallKit, build with `-DPP_BROWSER_IOS_CALLKIT=OFF` (`PP_BROWSER_IOS_CALLKIT=OFF ./scripts/platform/ios_build.sh ipa`): calls then always ring by this alert
2. **Keys → + → Apple Push Notifications service (APNs)** → download **`AuthKey_XXXX.p8`** (once)
3. On www: set `BRF_WWW_APNS_KEY_ID` / `TEAM_ID` / `KEY_PATH` / `BUNDLE_ID` (see www README). Use `BRF_WWW_APNS_USE_SANDBOX=1` only for USB development tokens. Without it the relay sends to the production gateway, so only TestFlight / App Store builds receive pushes; a development-signed build registers a sandbox token that the production gateway rejects (`BadDeviceToken`). The client does not report the token environment, so one relay cannot serve both build types at once.

---

## Local signing setup

```bash
cp packaging/ios/signing.env.example packaging/ios/signing.env
# Edit signing.env — replace YOUR_* placeholders
source packaging/ios/signing.env
```

| Variable | Placeholder | Purpose |
|----------|-------------|---------|
| `IOS_BUNDLE_IDENTIFIER` | `org.ppdude.app` | Must match the profile's App ID (`ios_sign.sh` fails otherwise) |
| `IOS_DISPLAY_NAME` | unset | Optional `CFBundleDisplayName` (CI: `PP` / `PP Dev`) |
| `IOS_APP_ICON_PNG` | `assets/branding/app-icon.png` | 1024² icon master for `ios_prepare_app_icons.sh` (CI: `app-icon-dev.png`, red DEV banner, for PP Dev) |
| `IOS_DEVELOPMENT_TEAM` | `YOUR_TEAM_ID` | 10-character Team ID |
| `IOS_SIGNING_IDENTITY` | `Apple Development: …` | From Keychain |
| `IOS_PROVISIONING_PROFILE_PATH` | `packaging/ios/*.mobileprovision` | Development profile (gitignored) |

Sign + install on a connected iPhone:

```bash
./scripts/platform/ios_build.sh device          # once, or when sources change
source packaging/ios/signing.env
./scripts/platform/ios_build.sh run-device      # embeds profile, codesigns, devicectl install + launch
```

Or manually: `./scripts/platform/ios_sign.sh sign-app out-ios/install/PP.app` then  
`xcrun devicectl device install app --device <UDID> out-ios/install/PP.app`.

---

## TestFlight / App Store Connect

Development USB install and TestFlight use **different** certificates and profiles.

| Path | Certificate | Profile |
|------|-------------|---------|
| `run-device` | Apple **Development** | iOS App **Development** (device UDIDs) |
| TestFlight IPA | Apple **Distribution** | **App Store** (same App ID as the app) |

### Portal one-time (while setting up ASC)

1. **Certificates → Apple Distribution** — CSR → install `.cer` in Keychain.
2. **Profiles → App Store** for each App ID (`org.ppdude.app`, `org.ppdude.app.dev`) — download the `.mobileprovision` files into `packaging/ios/` (gitignored).
3. [App Store Connect](https://appstoreconnect.apple.com) → create two iOS apps: PP (`org.ppdude.app`) and PP Dev (`org.ppdude.app.dev`). PP Dev stays in TestFlight and is never submitted for review.
4. Optional upload API: **Users and Access → Integrations → App Store Connect API** → create a key; save `AuthKey_*.p8`, Key ID, Issuer ID.

Confirm identities:

```bash
security find-identity -v -p codesigning
```

### Local `signing.env` (distribution block)

```bash
cp packaging/ios/ExportOptions.plist.example packaging/ios/ExportOptions.plist
# Edit ExportOptions.plist: teamID + provisioningProfiles name
# (portal Name, e.g. pp-browser-ios-dist — not the filename)
```

In `packaging/ios/signing.env`:

```bash
IOS_EXPORT_METHOD=app-store
IOS_DISTRIBUTION_SIGNING_IDENTITY="Apple Distribution: YOUR_ORG (TEAMID)"
IOS_DISTRIBUTION_PROVISIONING_PROFILE_PATH=packaging/ios/pp-browser_iOS_App_Store.mobileprovision
PP_BROWSER_VERSION=0.1.0
PP_BROWSER_BUILD_NUMBER=1   # bump every upload
# Optional Transporter alternative:
# IOS_ASC_KEY_ID=...
# IOS_ASC_ISSUER_ID=...
# IOS_ASC_P8_PATH=/path/to/AuthKey_....p8
```

### Build, export, upload

```bash
./scripts/platform/ios_build.sh ipa              # Release device build + out-ios/dist/*.ipa
./scripts/platform/ios_build.sh upload-ipa       # or open out-ios/dist/ in Transporter.app
```

`ipa` forces `IOS_EXPORT_METHOD=app-store` if unset, signs with Distribution + App Store profile, uses a secure codesign timestamp, strips `get-task-allow`, and stamps `CFBundleShortVersionString` / `CFBundleVersion` from the env vars above. Each App Store Connect upload needs a **new** `PP_BROWSER_BUILD_NUMBER`.

### After upload

1. Wait for build processing in App Store Connect.
2. Answer **export compliance** — cheat sheet: [APP_STORE_EXPORT_COMPLIANCE.md](APP_STORE_EXPORT_COMPLIANCE.md). Info.plist already sets `ITSAppUsesNonExemptEncryption=true`.
3. **TestFlight → Internal Testing** → add group / testers → enable the build.
4. External testing needs Beta App Review + more listing metadata.

**Encryption / export compliance** (questionnaire, crypto inventory, French declaration if France is available): see [APP_STORE_EXPORT_COMPLIANCE.md](APP_STORE_EXPORT_COMPLIANCE.md).

---

## GitHub Actions / TestFlight

[`ios-testflight.yml`](../../.github/workflows/ios-testflight.yml) uploads a Distribution IPA to App Store Connect. It does **not** run on push/PR — verify CI stays in [`build.yml`](../../.github/workflows/build.yml) (unsigned iOS compile check). Two ways in ([RELEASE.md](RELEASE.md#dev-and-internal-builds)):

```text
Actions → ios-testflight → Run workflow          (PP Dev, channel dev; main only)
  → optional version / build_number overrides
  → ios_build.sh ipa → upload-ipa → tag internal/<build number>

push vX.Y.Z-rc.<n> on release/app-X.Y           (release.yml calls this workflow once)
  → channel store: PP, version X.Y.Z exactly → ipa → upload-ipa → tag rc-build/<build number>
```

| Channel | App | Bundle ID | Profile secret | Build kind |
|---------|-----|-----------|----------------|------------|
| `store` | PP | `org.ppdude.app` | `IOS_PROVISIONING_PROFILE_BASE64` | store build: prod only, `PP_TESTER_BUILD=OFF`; TestFlight, then App Store |
| `dev` | PP Dev | `org.ppdude.app.dev` | `IOS_DEV_PROVISIONING_PROFILE_BASE64` | tester build: `PP_TESTER_BUILD=ON`, staging and dev, no prod; TestFlight only, never submitted for review |

The bundle ids differ, so the apps have separate data containers, Keychains, push topics and App Store Connect records, and install side by side ([BUILD § Backend origin](BUILD.md#backend-origin)). Both keep the `custom` backend. Both register the same URL schemes (`pp`, `pp-browser-contact-v1`), so with both installed an invite link may open in either; tell testers.

Defaults: PP Dev's marketing version on a by-hand run is `PP_BROWSER_VERSION` in `CMakeLists.txt` on `main`; a candidate's PP build uses its tag's X.Y.Z. Build numbers are one counter per app: PP counts after the highest `rc-build/<n>`; PP Dev after the highest `internal/<n>` (both with floor 143, the last upload before builds were tagged); a `build_number` override that is already a tag is refused. The tag is made only after the upload succeeded, so `TestFlight X.Y.Z (<n>)` of an app maps to one commit. Only PP's `rc-build/<n>` is ever promoted.

### Repository secrets

| Secret | Purpose |
|--------|---------|
| `IOS_CERTIFICATE_BASE64` | Base64 of Apple **Distribution** `.p12` |
| `IOS_CERTIFICATE_PASSWORD` | `.p12` export password |
| `IOS_PROVISIONING_PROFILE_BASE64` | Base64 of the **App Store** `.mobileprovision` for `org.ppdude.app` (PP) |
| `IOS_DEV_PROVISIONING_PROFILE_BASE64` | Base64 of the **App Store** `.mobileprovision` for `org.ppdude.app.dev` (PP Dev) |
| `IOS_DISTRIBUTION_SIGNING_IDENTITY` | Exact codesign identity (e.g. `Apple Distribution: Org (TEAMID)`) |
| `IOS_DEVELOPMENT_TEAM` | 10-character Team ID |
| `IOS_ASC_KEY_ID` / `IOS_ASC_ISSUER_ID` / `IOS_ASC_P8_BASE64` | App Store Connect API key for `altool` upload |
| `IOS_EXPORT_COMPLIANCE_CODE` | Optional — paste after ASC issues an encryption compliance code |

The certificate, team and ASC API key secrets are shared by both apps; the workflow sets `IOS_BUNDLE_IDENTIFIER` and `IOS_DISPLAY_NAME` (`PP` / `PP Dev`) per channel; PP Dev also gets the red-DEV-banner icon (`IOS_APP_ICON_PNG`).

Encode locally (same pattern as [MACOS_SIGNING.md](MACOS_SIGNING.md)):

```bash
base64 -i AppleDistribution.p12 | pbcopy          # → IOS_CERTIFICATE_BASE64
base64 -i packaging/ios/pp-browser_iOS_App_Store.mobileprovision | pbcopy
base64 -i AuthKey_XXXXXX.p8 | pbcopy              # → IOS_ASC_P8_BASE64
```

The runner needs **Xcode 26+ / iOS 26 SDK** (ASC requirement). The workflow selects `Xcode_26*.app` when present; if the hosted image lacks it, use a self-hosted Mac or wait for the image update.

**Runners.** Repository variables route the Mac jobs: `CI_MAC_BUILD_LABELS` (the iOS compile check and the desktop macOS build in `build.yml`; a fork PR's macOS build stays on hosted `macos-15`, and its iOS check is skipped) and `CI_MAC_RELEASE_LABELS` (this workflow and `release.yml`'s macOS job). Both point at our self-hosted Mac, whose two runners run as that Mac's own user — so the signing scripts put the user's keychain search list back on exit and remove the provisioning profile they installed. A self-hosted Mac needs Xcode's first launch done for that user and that Xcode (`sudo xcode-select -s /Applications/Xcode.app`, `sudo xcodebuild -license accept`, `sudo xcodebuild -runFirstLaunch`, and on Xcode 26+ `xcodebuild -downloadPlatform iOS`): without it `actool` (the app icons) fails with "A required plugin failed to load", while the compile check still passes. This workflow checks both right after choosing Xcode (`xcodebuild -checkFirstLaunchStatus`, then `actool` on an empty catalog) and stops there with these steps. Set a variable to `"macos-15"` (or unset it) to use the hosted runner; `CI_MAC_RELEASE_LABELS` is `"macos-15"` until the Mac's Xcode passes that check.

Tagged App Store / GitHub Release iOS shipping is still separate — macOS/Windows/Android remain in [`release.yml`](../../.github/workflows/release.yml).

---

## Architecture notes

| Component | iOS behavior |
|-----------|--------------|
| Renderer | OpenGL ES 3 via SDL (same pattern as Android) |
| Assets | `PP.app/assets/` — staged by [`cmake/IosBundle.cmake`](../../cmake/IosBundle.cmake) |
| Paths | [`IosPathProvider`](../../src/foundation/platform/IosPathProvider.cpp) — SDL pref path under sandbox |
| MCP | HTTP URL only — no subprocess on mobile |
| libp2p | PeerId + key wire only (A017); no Host/protoc bootstrap |
| Keychain / APNs | `aps-environment` from provisioning profile; APNs token + silent wake in-tree |

See [PLATFORMS.md](../architecture/PLATFORMS.md) for lifecycle and GL reset behavior (mirror Android where applicable).

---

## Troubleshooting

| Symptom | Likely fix |
|---------|------------|
| `iOS builds require macOS` | Run on a Mac; simulator/device tooling is not available on Linux agents |
| Codesign / profile mismatch | Ensure App ID, profile, and `IOS_BUNDLE_IDENTIFIER` all match (`ios_sign.sh` fails on a profile for another App ID; in CI check the profile secret of the channel) |
| Instant quit on open (older iPhone) | Binary `minos` must match deployment target. Check with `vtool -show-build PP.app/PP` — if `minos` is the SDK (e.g. 18.0) instead of `15.0`, reconfigure with `CMAKE_OSX_DEPLOYMENT_TARGET` (see `scripts/platform/ios_build.sh`) and rebuild. Xcode attribute alone does not affect Ninja. |
| `0xe800003a` / could not be verified | App was signed without `application-identifier`. `ios_sign.sh` must extract entitlements from the `.mobileprovision` (fixed via `plutil -extract`); re-run `sign-app` / `run-device`. |
| ASC rejects IPA / Invalid Signature | Use `IOS_EXPORT_METHOD=app-store`, **Distribution** identity, **App Store** profile (not Development). Confirm `codesign -d --entitlements :-` has no `get-task-allow`. |
| ASC rejects reused version | Bump `PP_BROWSER_BUILD_NUMBER` (CFBundleVersion) every upload |
| `altool` cannot find API key | Place `AuthKey_<KEY_ID>.p8` via `IOS_ASC_P8_PATH`, or upload with Transporter |
| Blank window / GL error | Confirm `UIRequiredDeviceCapabilities` includes `opengles-3`; check device logs in Xcode |
| Missing assets | Re-run `cmake --build` so POST_BUILD asset copy runs; verify `PP.app/assets/` |

---

## Quick checklist

- [ ] Xcode + command-line tools installed
- [ ] `./scripts/platform/ios_build.sh sim` succeeds
- [ ] Simulator launch via `./scripts/platform/ios_build.sh run-sim`
- [ ] App IDs `org.ppdude.app` and `org.ppdude.app.dev` registered (or plist/CMake updated)
- [ ] Development cert + provisioning profile created
- [ ] `packaging/ios/signing.env` filled from example
- [ ] `./scripts/platform/ios_sign.sh sign-app out-ios/install/PP.app` verifies on device
- [ ] Apple Distribution cert + one App Store provisioning profile per App ID
- [ ] App Store Connect iOS apps for `org.ppdude.app` and `org.ppdude.app.dev`
- [ ] `IOS_DISTRIBUTION_*` + `IOS_EXPORT_METHOD=app-store` in `signing.env`
- [ ] `./scripts/platform/ios_build.sh ipa` → `out-ios/dist/*.ipa`
- [ ] Upload (script or Transporter) + export compliance + Internal TestFlight
- [ ] Encryption answers / docs per [APP_STORE_EXPORT_COMPLIANCE.md](APP_STORE_EXPORT_COMPLIANCE.md)

# Platforms

**Tier:** architecture

Platform code file layout and `#ifdef` policy: [PLATFORM_CODE.md](PLATFORM_CODE.md).

## Desktop

pp-browser ships as a desktop SDL3 + OpenGL3 application. Path resolution uses XDG on Linux, Application Support on macOS, and AppData on Windows.

### Live window resize

On several OSes, `SDL_PollEvent` / `SDL_WaitEventTimeout` block for the whole interactive resize (or move) drag. The main loop cannot Present, so the compositor stretches the last frame — edge-repeat when growing.

Fix: `SDL_AddEventWatch` in `BrowserHost` invokes an app-registered redraw on `PIXEL_SIZE_CHANGED` / `RESIZED` / live `EXPOSED` (`data1 == 1`). The handler (`Application::Run`) runs `SyncContext` → `ShellHost::Update` → `Context::Update` → `BeginFrame` / `Render` / `PresentFrame`. Duplicate size events for the same pixel size are coalesced.

See [SDL wiki: AppFreezeDuringDrag](https://wiki.libsdl.org/SDL3/AppFreezeDuringDrag).

## A/V media (SDL + calls)

Voice/video capture and playback go through **SDL3 audio/camera** in [`MediaEngine`](../../capabilities/media/src/lib/media/MediaEngine.cpp) — [p2p-av-calls](../../projects/p2p-av-calls/) V014 / V017–V019 / **V026**. Signaling is mesh/E2E; **media is libp2p** (direct `/pp/realtime/1.0.0` or blind `media_relay`). Every active call encodes Opus + H264 (V019); video encode/decode uses **platform HW H264** (Media Foundation / VideoToolbox / MediaCodec; Linux **libva DRM** VA-API best-effort) — not OpenH264 as product default. Audio is mandatory; video is best-effort. Mobile upright capture uses [`CameraCaptureOrientation`](../../capabilities/media/src/lib/media/CameraCaptureOrientation.h) (Android Camera2 `SENSOR_ORIENTATION` + display rotation; iOS interface orientation).

| Platform | SDL audio backend | Extra build packages? | Product needs |
|----------|-------------------|----------------------|----------------------------------|
| Linux | PulseAudio + ALSA | **Yes** — `libpulse-dev` + `libasound2-dev`; video: `libva-dev` ([BUILD.md](../ops/BUILD.md)) | Dev packages + reconfigure if stuck on dummy; VA driver at runtime for H264 |
| Windows | WASAPI | No | OS microphone privacy (also voice messages) |
| macOS | CoreAudio | No | Mic (calls and voice messages) / camera + **macOS 15+ Local Network** (`NSLocalNetworkUsageDescription` in [`packaging/macos/Info.plist`](../../packaging/macos/Info.plist)) |
| Android | AAudio / OpenSL ES | No | Manifest `RECORD_AUDIO` (calls and voice messages) + `CAMERA` + runtime; link `mediandk` + `camera2ndk` |
| iOS | CoreAudio | No | `NSMicrophoneUsageDescription` (calls **and voice messages**) + `NSCameraUsageDescription`; `AVAudioSession` VoIP/play-and-record; `UIBackgroundModes` `audio` (+ `voip` on CallKit builds, `PP_BROWSER_IOS_CALLKIT`) |

**Voice messages** (`lib/media`: `VoiceRecorder`, `VoicePlayer`, `OggOpus`): Mac, Windows, iOS and Android record (Opus 24 kbps, Ogg) and play; **Linux has no microphone button and no player** (`VoiceMessagesSupported()` is false, a received voice message is a file row). Both go through `MediaDeviceArbiter` (the microphone is exclusive with calls; playback is refused while a call or ringtone holds the speaker, and a ringing call stops a recording, keeping what was said, and a clip). The first press only asks for the microphone (`MicPermission`: AVCaptureDevice on Apple, `checkSelfPermission` / `SDL_RequestAndroidPermission` on Android; Windows and Linux have no per-app prompt) and then says to press again; a refusal is told as such. iOS uses its own `playback` audio session (`VoiceAudioSession_Ios.mm`, loudspeaker, audible with the silent switch on), separate from `AudioSession`; Android plays at media volume on the speaker (SDL's media role, nothing to switch).

**Agent traps**

| Wrong | Right |
|-------|--------|
| Require Pulse/ALSA on Windows/macOS/mobile | Only Linux needs those `-dev` packages |
| Claim mobile voice without manifest/plist permissions | Add Android/iOS mic (and later camera) entitlements first |
| Assume LAN ICE proves mobile NAT | Mobile NAT needs mesh seed SFU ([p2p-av-calls](../../projects/p2p-av-calls/)) |
| Ship macOS PP.app without Local Network usage string | Add `NSLocalNetworkUsageDescription` (and Bonjour services key); otherwise Sequoia silently blocks ICE host UDP to Android/LAN peers |
| Test LAN calls only from an IDE's integrated terminal | Prefer a normal OS terminal or the packaged `.app` — an IDE's environment can break host UDP while signaling still works |
| Hardcode Android camera rotation | Use `CameraCaptureOrientation` / Camera2 metadata |

`Backend::Initialize` must **not** fail window bring-up on audio — init audio on demand in `MediaEngine` (`SDL_InitSubSystem(SDL_INIT_AUDIO)`).

## Android (milestone 2)

Android builds use Gradle + NDK (`android/`) and produce a debug APK with `libmain.so`. The chat shell uses OpenGL ES 3.0 in the RmlUi backend.

| Component | Desktop | Android |
|-----------|---------|---------|
| `Platform::Detect()` | `Desktop` | `Android` |
| `IPathProvider` | `DesktopPathProvider` | `AndroidPathProvider` (internal storage) |
| `IAssetLocator` | `PP_BROWSER_ASSETS_DIR` / bundle | APK assets via `AndroidAssetLocator` + `SdlAssetFileInterface` |
| `AssetIO` | `std::ifstream` on bundle path | `SDL_IOFromFile` on relative APK paths |
| `PlatformDefaults` | Brief LLM + network (origin from `PP_BROWSER_ORIGIN` / `PP_API_URL_PROD`; empty disables) | Same as desktop |
| `ICredentialStore` | `EnvCredentialStore` | `EnvCredentialStore` (inline API key in Settings; Keystore deferred) |
| libp2p | Built and linked (`p2p::p2p`) | Built and linked (same vendor tree) |
| `ConversationsHub` | Foreground poll loop | `BackgroundSyncScheduler`: 2s foreground; background push only (20 s wake window); FCM wake + WorkManager when enabled |
| Push / call screen | N/A (desktop local notify) | FCM token asked for at each start (`PpFirebaseMessagingService.requestToken`); notification permission asked at start (13+). A ring the app does not show itself rings the incoming-call notification (`PpCallNotifications`, `AndroidCallSystemUi` behind `CallSystemUiBridge`; [P014](../../projects/push-notifications/DECISIONS.md)): channel ringtone, full screen when locked, Answer / Decline. A push with the app stopped starts only the process: `call_wake` rings "Incoming call" and its full-screen notification starts the app, `inbox_wake` shows a generic "New message" unless Show notifications is off |
| Call in progress | — | `PpCallService` (native `OngoingCallService`, [V061](../../projects/p2p-av-calls/DECISIONS.md#v061--android-keeps-a-calls-microphone-in-the-background)): a `microphone` foreground service with an ongoing-call notification (who with, Hang up) for as long as the device is in a call, so the mic is not silenced in the background (9+). Started only with the app in front and the mic allowed; otherwise, or when it was refused or stopped since (`PpCallService.isForeground`), at the next resume |
| Navigation | Escape → dismiss then exit | Back → dismiss then minimize; Escape same as desktop |
| MCP stdio | Supported | Skipped; use `mcp.url` |
| HTTPS (curl + BoringSSL) | Host CA bundle / Secure Transport / Schannel | `os::ApplyPlatformCurlSsl` → system CAPATH (`TlsCaPath`); same entry as iOS via `ApplyCurlSslDefaults` |

Profile-scoped data layout (`profiles/{id}/`) is unchanged on mobile.

### Android GL lifecycle (rotation / Recents)

**UI orientation is locked to portrait** (`android:screenOrientation="portrait"` + `SDL_HINT_ORIENTATIONS=Portrait` before `SDL_Init`). The shell does not follow device rotation — avoids EGL surface churn, cropped/black frames, and in-call video crashes. Free rotation is deferred polish.

Android still keeps the activity alive across other config changes (`configChanges` in the manifest). SDL tears down and restores the EGL surface on pause/resume (and would during rotations if unlocked).

| Event | App response |
|-------|----------------|
| Soft keyboard (IME) | Manifest `windowSoftInputMode=adjustNothing` (do not resize/pan EGL). `MainActivity` publishes **keyboard-only** bottom inset via IMM/`WindowInsets` (never status/nav — those are already window-fitted on API &lt; 30) → SDL safe-area → `ShellHost::RefreshSafeAreaInsets`. Same channel as iOS; moto g(7) play / API 28 verified. In-app emoji **Insert** on mobile/compact uses `ShellHost::SetBottomChrome` (latched IME height, remount-only, no scrim) |
| `SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED` / display scale / safe area | `Backend::SyncContext` updates RmlUi dimensions, DP ratio, and GL viewport; next frame is forced (no long power-save wait) |
| UI task posted (`AppRuntime::PostUI`) | `SetUIWakeCallback` → `Backend::RequestForceFrame` (force next poll + always-push wake event). `Application::Run` also forces when `HasPendingUITasks()`. Do **not** use `WakeEventLoop` alone — that left SyncLayout/call chrome pending until mouse move when WaitEventTimeout lied |
| Call chrome dirty (`Backend::RequestForceFrame`) | Skips the next idle wait so ring/accept overlays Present without waiting for input (also implied by PostTask(UI)) |
| `ShellHost::RequestSyncLayout` | Posts flush + `RequestForceFrame` so deferred remounts do not stall behind idle wait |
| Shell timers (gesture dismiss slide-out, toast expiry) | `ShellHost::NotifyFrameEnd` calls `Context::RequestNextUpdate` **after** `Context::Update` so power-save wakes for the next deadline without waiting for input |
| Idle power-save wait | **Poll + ≤50ms Delay slices** capped at **2s**. Mid-idle abort if `force_next_frame` / wake pending. **Forbidden:** `SDL_WaitEventTimeout` for idle — some X11/SDL builds ignored the timeout until real input (Sessions tab), freezing Present while coordinator poll still advanced |
| `SDL_EVENT_RENDER_DEVICE_RESET` | Rebuild GL3 shaders/FBOs, release TextLoupe GPU state, `Rml::ReleaseTextures` / `ReleaseCompiledGeometry` / `ReleaseFontResources`, then `SyncContext` |
| `SDL_EVENT_DID_ENTER_FOREGROUND` | `SyncContext` + theme sync (size may have changed while backgrounded) |
| Invalid surface / zero pixel size | Skip `BeginFrame` / `PresentFrame` (avoids clearing into a dead surface) |
| `onPause` / focus loss (before surface destroy) | `MainActivity` best-effort `PixelCopy` of `SDLSurface` into `TaskDescription` so Recents is less likely to show a black tile — never while a secret is on screen (below) |
| A secret on screen (`SecureScreen`: the PIN gate; Me → Account & security, where the recovery phrase shows; the PIN gate and the page are governed by the Screen protection setting, default on, the recovery phrase never is — P012) | `FLAG_SECURE` on the window (no screenshot, screen recording, cast or Recents preview of it) and the task's icon back to the app's; iOS: a plain cover while the app is not active, so the app switcher's picture shows none of it, and, while the recovery phrase shows and the screen is recorded or mirrored, a cover that says why (`SetSecretLegible`); a system screenshot is never blocked on iOS and the PIN gate is not covered during a recording. Windows / macOS desktop: the window is left out of screen sharing and screenshots (`WDA_EXCLUDEFROMCAPTURE` / `NSWindowSharingNone`). The recovery phrase hides when the app goes to the background |

Do not issue OpenGL calls after `SDL_EVENT_WILL_ENTER_BACKGROUND`; SDL may have already backed up the EGL context.

**A/V:** `RECORD_AUDIO` for voice; a3 also needs `CAMERA` + runtime prompt before `MediaEngine` opens capture (V019). See [§ A/V media](#av-media-sdl--calls).

Build: [BUILD.md](../ops/BUILD.md#android-local).

## iOS (scaffold)

iOS builds use CMake + Xcode toolchains from the repo root (no separate Gradle-style wrapper yet). Simulator builds work unsigned; device builds need Apple provisioning.

| Component | Desktop | iOS |
|-----------|---------|-----|
| `Platform::Detect()` | `Desktop` | `IOS` (`TARGET_OS_IPHONE`) |
| `IPathProvider` | `DesktopPathProvider` | `IosPathProvider` (SDL pref path sandbox) |
| `IAssetLocator` | `DesktopAssetLocator` | `IosAssetLocator` → `PP.app/assets/` |
| `AssetIO` | filesystem | `SdlAssetFileInterface` + bundle-relative paths |
| Renderer | OpenGL 3.3 | OpenGL ES 3 (SDL) |
| libp2p | Built and linked | Built and linked |
| MCP | stdio + HTTP | HTTP URL only |
| Push | N/A (desktop local notify) | APNs token via `IosPushDeviceRegistrar` + silent wake → `BackgroundSyncScheduler`; call invites arrive, with the default PIN on CallKit builds (`PP_BROWSER_IOS_CALLKIT`, default on), as a VoIP push that rings CallKit's screen (P020, `CallSystemUi_Ios.mm`); with a custom PIN, or on a build without CallKit (China), as a Time Sensitive alert (P012, P019) whose tap, after the PIN unlock, routes to the ringing call or the missed-call chat (P015, P018); `IosLocalNotifier` banners |
| HTTPS (curl + BoringSSL) | Secure Transport (macOS) | `os::ApplyPlatformCurlSsl` → Security.framework `SecTrust` verify callback (system roots / MDM); no bundled CA file |

### Mobile HTTPS trust (curl + BoringSSL)

Mobile builds link curl against vendored BoringSSL (no Secure Transport on iOS). BoringSSL has no built-in CA store, so peer verification must use the OS:

| Platform | Mechanism | Tracks OS distrust / MDM roots? |
|----------|-----------|----------------------------------|
| Android | `CURLOPT_CAPATH` → Conscrypt/system hashed PEMs (`os::TlsCaPath`) | Yes (OS CA updates) |
| iOS | `CURLOPT_SSL_CTX_FUNCTION` → `SecTrustEvaluateWithError` | Yes (Keychain trust store) |

Entry point: `ApplyCurlSslDefaults` → `os::ApplyPlatformCurlSsl` (`capabilities/base/src/foundation/tls/OsTlsPlatformCurl_*`; a base mechanism, not the product's platform layer — capability-repos CR015).

**A/V ([V016](../../projects/p2p-av-calls/DECISIONS.md#v016--a3-delivery-slice-lan-video-mobile-wiring-included)):** `NSMicrophoneUsageDescription` + `NSCameraUsageDescription` in [`packaging/ios/Info.plist`](../../packaging/ios/Info.plist); `AVAudioSession` play-and-record / VoIP via `AudioSession` before capture; when an interruption ends (a phone call, Siri, an alarm) or the media services reset, `AudioSession` takes the session back and every capturing `MediaEngine` reopens its audio devices (each engine adds its own handler, `AddInterruptionEndedHandler`); `UIBackgroundModes` → `audio` for in-call background. **Portrait-only** (`UISupportedInterfaceOrientations` + `SDL_HINT_ORIENTATIONS`) — same rotation lock as Android. Physical device dogfood optional.

Build and signing placeholders: [IOS_BUILD.md](../ops/IOS_BUILD.md). Scripts: [`scripts/platform/ios_build.sh`](../../scripts/platform/ios_build.sh), [`scripts/platform/ios_sign.sh`](../../scripts/platform/ios_sign.sh).

## Deferred

- Android Keystore / iOS Keychain for API keys
- Release signing and Play distribution

## libp2p background

Desktop may run as a mesh **Node** (listen preferred on TCP **18517**, busy-port fallback per [p2p-mesh N016](../../projects/p2p-mesh/DECISIONS.md)) or **Client** (`node_enabled` off). Mobile defaults to **Client** (no always-on listen). During a **foreground call on Wi‑Fi**, ephemeral listen may run per [N025](../../projects/p2p-mesh/DECISIONS.md#n025--mobile-call-scoped-listen-on-wi-fi-not-full-node) / [V027](../../projects/p2p-av-calls/DECISIONS.md#v027--mobile-call-scoped-listen-on-wi-fi) — not full Node. See [p2p-mesh](../../projects/p2p-mesh/) and [CONFIGURATION.md](../ops/CONFIGURATION.md).

On `AppLifecycle::OnWillEnterBackground`, messaging suspends cold peer connections (`PeerSessionManager::SuspendColdPeers`) while keeping the warm (active-thread) set. Foreground resume may re-warm the open thread.

Inbox sync uses [`BackgroundSyncScheduler`](https://github.com/people-post/pp-cpp-core/blob/main/capabilities/base/src/foundation/runtime/BackgroundSyncScheduler.h): foreground poll every 2s. In the background a phone is reached by push only (P010, for power): its work is paused (`AppLifecycle`), and a push or WorkManager wake resumes it for `kBackgroundWakeWindowMs` (20 s: fetch the inbox, ring), then pauses again. A call (ringing or on) keeps it running until the call ends, so a hang-up or a ring answered from the lock screen goes through with the app in the background. A minimized desktop window is not background: it keeps working and notifies. Android's opt-in **Stay connected in the background** (P011) keeps the work running there (a foreground service, `PpConnectionService`) and polls the relay every 30 s, for phones without a push service. Android additionally uses WorkManager (~15 min when notifications are off; rarer backup when on) and optional FCM opaque wakes when `google-services.json` is present. See [projects/push-notifications](../../projects/push-notifications/).

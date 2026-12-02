# P2P A/V calls — decisions

> **How to read this file.** It is history: what was decided, when and why, in order, never rewritten. Later entries amend or supersede earlier ones, and code sometimes moved on before an entry recorded it. So:
> - **What holds now is [docs/architecture/CALLS.md](../../docs/architecture/CALLS.md).** Where this file and CALLS.md disagree, CALLS.md is right.
> - Before acting on an entry, read its **Status** line and search below for later entries that name it.
> - When you amend or supersede an entry, add the new entry, update the old entry's Status in the same change, and update CALLS.md.
>
> | Topic | Current rule | Its history here |
> |-------|--------------|------------------|
> | Group call SFU hop: who picks, which relay | [CALLS.md § Group call hop](../../docs/architecture/CALLS.md#group-call-hop--the-rule-now) | V021 → V023 → V028 → V029 → V035 → V050 → **V054** |
> | Group topology (1:1 first, planned hop, monotonic) | [CALLS.md § Topology rules](../../docs/architecture/CALLS.md#topology-rules-v021--v026--v038) | V021 → V038 → **V050**, V053 |
> | Who is still in a group call (a participant whose app died) | [CALLS.md § Participant liveness](../../docs/architecture/CALLS.md#participant-liveness-v067) | B97, V053 → **V067** |
| When a rotated media key is sealed with | [CALLS.md § Media key rotation](../../docs/architecture/CALLS.md#media-key-rotation-v003-v068) | V003 → **V068** |

Cross-project refs: [p2p-mesh N009–N015](../p2p-mesh/DECISIONS.md), [push P001–P004](../push-notifications/DECISIONS.md), [group-chat G008](../group-chat/DECISIONS.md), [e2e E022](../e2e-message-crypto/DECISIONS.md).

---

## V001 — Hybrid media stack (Option C)

**Date:** 2026-07-28  
**Status:** **Superseded by [V026](#v026--libp2p-only-call-media-http--libp2p-networking)**  
**Decision:** **Signaling and call state** ride the Brief mesh / E2E messaging path. **Media** uses a **WebRTC-shaped** stack (ICE + encrypted realtime media). **Fallback** is mesh Node **`audio_relay` / `video_relay`** SFU (or TURN-like), preferring contact-first then org seed (N014). Do **not** implement a long-lived custom Opus-over-mesh media stack as the product path.  
**Rationale:** Mobile is always Client (no listen); NAT makes pure full-mesh unreliable; WebRTC delivers expected call quality and congestion control; mesh keeps discovery, SFU ops, and product crypto under Brief.  
**Alternatives:** (A) Full WebRTC including third-party SaaS SFU only — rejected as default (ops may still use extra seeds). (B) Custom A/V solely on libp2p streams — rejected for v1 product quality/time.

---

## V002 — Hostless calls; epoch coordinator = min identity

**Date:** 2026-07-28  
**Decision:** Calls are **hostless**: no end-for-all; session ends when the last participant leaves. For **media key rotation**, the **epoch coordinator** among remaining **joined** participants is the one with the **minimum communicating-identity string** (UTF-8 lexicographic order, e.g. `relay:…`). That peer mints the next `media_epoch` key and fans out `call_media_key`. Coordinator is **not** a product “host” and may change after each leave.  
**Rationale:** Matches hostless UX; deterministic rule needs no election protocol; reuses identity strings already on the wire.  
**Alternatives:** Sticky creator as crypto host (conflicts with hostless leave); SFU mints keys (couples confidentiality to relay); Raft/election (overkill).

---

## V003 — Rotate media key on every leave; overlapping epochs

**Date:** 2026-07-28  
**Status:** Accepted; its overlap is made exact by [V068](#v068--a-rotations-minter-seals-with-the-new-key-once-the-others-hold-it) (who switches when, and the bound).  
**Decision:** On every participant leave, remaining members **rotate** the shared media key (`media_epoch++`). Implementations **SHOULD** use **overlapping epochs** (accept previous epoch for a short grace, e.g. ~2s) so leave does not hard-cut audio.  
**Rationale:** Prevents ex-participants from decrypting subsequent media; overlap preserves UX.  
**Alternatives:** Rotate only on new call (weaker); rotate without overlap (jarring UX).

---

## V004 — Shared call media key (not group N-ciphertext)

**Date:** 2026-07-28  
**Updated:** 2026-08-18 — **V034** video_lo uses this same rule (one seal per AU; hop copies ciphertext).  
**Decision:** All joined call participants share **one** media key per epoch — **not** one key per subscriber. Key **wrap** to each peer uses existing **pairwise** E2E channels. Do **not** use group-chat N ciphertexts (G008/D095) for media frames. Publisher AEAD-seals each audio or video AU **once**; the hop fans out that ciphertext.  
**Rationale:** Realtime uplink cost — per-target encrypt would multiply video bytes by N−1. SFU stays blind (one ciphertext class). Chat pairwise remains for confidentiality of key distribution.  
**Alternatives:** Per-recipient media encrypt (rejected — N× uplink); MLS sender keys for v1 (deferred).

---

## V005 — Call session separate from chat thread; invite-only join

**Date:** 2026-07-28  
**Decision:** Each call has a distinct **`call_id`** and **`call_participants`** roster. Optional link to `origin_thread_id` / `origin_group_id` for history and “start from chat.” **Join requires invite** (including late join and guests). Guests **need not** be added to the chat group. No ambient Join for all group members without invite in v1.  
**Rationale:** Free add/remove of call-only people; simpler authz than open group Join; avoids leaking group history to guests.  
**Alternatives:** Call ≡ group thread (rejected); ambient Join chip (deferred / rejected for v1).

---

## V006 — `call_wake` push shape

**Date:** 2026-07-28  
**Decision:** Introduce opaque push type **`call_wake`**, distinct from **`inbox_wake`**. Payload carries **no** `call_id`, names, or media. Client treats wake as “fetch pending call invites / sync then ring.” Vault-locked behavior follows push P003 (generic incoming-call copy, no decrypt-for-banner).  
**Rationale:** Lets the client prioritize call UI over chat badge; keeps E2E threat model on the push path.  
**Alternatives:** Overload `inbox_wake` only (rejected — weak ring UX); put `call_id` in push (rejected — metadata to FCM/relay).

---

## V007 — Participant cap 16 (soft); engineering floor 8

**Date:** 2026-07-28  
**Decision:** Protocol / product soft maximum **16** joined participants. Until SFU + mobile bandwidth prove out, clients **MAY** enforce **8**. Prefer **SFU topology** for N≥3; do not ship full-mesh at 16.  
**Rationale:** Normal group-call ceiling; avoids early mobile meltdown.  
**Alternatives:** Cap 4 only; full-mesh for small N only as debug.

---

## V008 — Org seed SFU required for mobile v1; more seeds post-release

**Date:** 2026-07-28  
**Decision:** v1 mobile↔mobile assumes at least one **org `pp-node` seed** offering volunteer **audio/video SFU** (mesh capabilities). **Additional SFU seeds** are an explicit **ops** follow-up after release (not blocked on a single seed forever). Desktop friend Nodes with caps on remain preferred via N014 when available.  
**Rationale:** Clients cannot host; without seed SFU, NAT’d mobile calls fail the “normal app” bar.  
**Alternatives:** Desktop-only video until many Seeds (rejected for v1 scope); third-party TURN SaaS as sole path (avoid as default).

---

## V009 — Any group member may start; camera off by default on join

**Date:** 2026-07-28  
**Status:** Camera default **superseded** by [V051](#v051--voice-or-video-answer-video-calls-start-with-the-camera-on) (video calls start with the camera on); the group-start rule stands.  
**Decision:** Starting a call from a group does **not** require owner role. Video sessions join with **camera off** until the user enables it; mic defaults on (user can mute).  
**Rationale:** Matches common messengers; reduces surprise camera-on.  
**Alternatives:** Owner-only start (rejected); camera-on by default (rejected).

---

## V010 — Parallel delivery: signaling now; media dogfood until seed SFU

**Date:** 2026-07-28  
**Decision:** Ship **a1 (signaling / session / ring)** in parallel with mesh **np→n3→n4 SFU**. **a2+ media** may land on a **LAN / same-network ICE dogfood** path first; **NAT’d mobile green path** waits for org-seed volunteer SFU (V008). Do not block a1 on mesh SFU.  
**Rationale:** Session and ring UX are independently valuable and unblocks UI/crypto wrap work; pretending NAT’d WebRTC works without SFU wastes effort.  
**Alternatives:** Serial “all mesh first” (slows product learning); full media before SFU claiming mobile-ready (false).

---

## V011 — Call state in `profile.db`; media key material vault-backed

**Date:** 2026-07-28  
**Decision:** Persist **`call_sessions`** and **`call_participants`** (and pending invite rows) in **`profile.db`**, not per-thread `thread.db`. Link to origin via `origin_thread_id` / `origin_group_id` columns. **Media epoch key bytes** live in the profile secrets / DEK vault (same class as chat PSKs) — never plaintext in `thread.db`. History hints (`call_started` / `call_ended`) remain normal messages in the origin `thread.db`.  
**Rationale:** Calls span threads and guests; sidebar/active-call queries must not scan every thread DB; aligns with `group_rosters` / `chat_targets` living on profile.  
**Alternatives:** Store sessions only in origin `thread.db` (breaks guests / multi-origin); plaintext keys in SQLite (rejected — at-rest policy).

---

## V012 — Signaling over direct E2E `ChatPayload` system controls

**Date:** 2026-07-28  
**Decision:** v1 call signaling is **`content_type=system`** with call `control_type` values (`call_invite`, `call_accept`, `call_decline`, `call_leave`, `call_roster`, `call_media_key`, `call_ended`, …) carried as **direct** E2E envelopes (pairwise), reusing outbox / ingest / sync. Origin-thread history uses the same payload family locally (and may fan-out as system rows without requiring group N-ciphertext for control). A dedicated libp2p call protocol is **out of v1** unless E2E messaging proves too high-latency for ICE trickle (revisit at a2).  
**Rationale:** Maximum reuse of crypto, delivery, and `call_wake`→fetch path; one less transport to secure.  
**Alternatives:** Always-on libp2p `/pp-browser/call-signal/1.0.0` (deferred); signaling via group N-ciphertext (rejected for guests — V005).

---

## V013 — WebRTC library choice deferred to a2 spike

**Date:** 2026-07-28  
**Decision:** Do **not** vendor a WebRTC stack in a1. Phase **a2** starts with a short **spike ADR** choosing among libwebrtc, a slim datachannel+media helper, or platform Media APIs + custom SRTP — scored on mobile/desktop CMake fit, binary size, SDL/RmlUi video blit, and license. Spike must prove 1:1 Opus on LAN before NAT/SFU work.  
**Rationale:** Wrong library pick is costly; signaling does not need it.  
**Alternatives:** Pick libwebrtc now without spike (rejected).  
**Superseded by:** [V014](#v014--media-stack-libdatachannel--libopus--sdl)

---

## V014 — Media stack: libdatachannel + libopus + SDL

**Date:** 2026-07-28  
**Status:** **Transport superseded by [V026](#v026--libp2p-only-call-media-http--libp2p-networking)** (libdatachannel PeerConnection no longer product path). Opus + SDL capture/playback remain useful.  
**Decision:** Ship a2+ voice media with:

| Layer | Choice |
|-------|--------|
| WebRTC transport | Vendored **libdatachannel** (ICE/DTLS/SRTP/RTP; MPL-2.0) |
| Audio codec | Vendored **libopus** |
| Capture / playback | **SDL3 audio** (enable `SDL_AUDIO`; init in host) |
| Signaling | Existing `ChatPayload` call controls + **`call_sdp` / `call_ice`** |

**Wire crypto (a2):** DTLS-SRTP from libdatachannel provides media confidentiality on the peer connection. The shared call **media epoch key** (V004) is still minted and distributed via pairwise AEAD wrap for rotate-on-leave and for a later app-level frame AEAD / SFU-blind path — not used to replace DTLS-SRTP in a2.

**Rejected for a2:** Full **libwebrtc** (GN build, binary size, BoringSSL conflict); GStreamer `webrtcbin`; LiveKit/mediasoup client SDKs (leaves mesh-owned SFU); custom Opus-over-libp2p (V001).

**Rationale:** CMake-friendly, small footprint, fits vendored `third_party/` + BoringSSL via existing `FindOpenSSL.cmake`, SDL already owns the shell, leaves room for a3 video blit without Chromium.

**Spike exit:** 1:1 Opus on LAN through Brief signaling; document LAN vs NAT in CURRENT_STATE.

---

## V015 — Pairwise wrap AAD for `call_media_key`

**Date:** 2026-07-28  
**Status:** Superseded for calls by [multi-device M024](../multi-device-account/DECISIONS.md#m024--the-control-lane-goes-per-device-a-calls-media-key-rides-the-copy) (2026-11-08): the key rides the control-lane message itself (`media_key_b64`), each copy sealed for one device; this wrap, under the account pair's session, went beside it for one bridge release; neither sent nor read since 2026-11-12 (no bridges pre-release; [COMPATIBILITY § Clean cutovers](../../docs/contracts/COMPATIBILITY.md#clean-cutovers-pre-release)). Shipped form: [WIRE_SCHEMAS § Call media keys](../../docs/contracts/WIRE_SCHEMAS.md).  
**Decision:** Inner wrap of epoch key bytes uses `MessageCipher` under the peer's active pairwise session key (`SessionKeyDeriver` + `IPskSessionStore`), channel matching call DMs (`e2e_public` today). AAD string:

`call_media_key|<call_id>|<media_epoch>|<media_key_id>`

Blob encoding matches chat: `EncryptedPayload::EncodeBlob` → base64 as `wrapped_key_b64`. Do not reuse message CanonicalAAD fields.

**Rationale:** Binds wrap to call/epoch; reuses proven AEAD stack without inventing a second cipher.

---

## V016 — a3 delivery slice: LAN video; mobile wiring included

**Date:** 2026-07-28 (updated 2026-07-31 — LAN dogfood includes macOS + Win↔Mac; a3 closed)  
**Decision:** Phase **a3** ships **desktop + Android + iOS wiring** for 1:1 video on the LAN/same-network ICE path, with H264 locked (V017), camera-off-by-default (V009), shell video surfaces (V018), and unified Opus+H264 / same in-call (V019). Explicitly **out of a3 “done”**:

| Deferred | Where it lands |
|----------|----------------|
| NAT’d mobile ↔ desktop / mobile↔mobile via seed SFU | Mesh **nr → nu → n3 → n4** SFU + call consumer; do **not** claim in a3 |
| STUN/TURN beyond host ICE | With SFU / mesh reachability work |

Same pattern as a2 (V010): LAN dogfood proves media + UI; NAT claims wait for org-seed SFU (V008).

**a3 exit criteria (claimable):**

1. Two devices on LAN: video call → accept → remote video visible when peer enables camera; local preview when self enables  
2. Camera **off** on join until user toggles on; mic defaults on (V009 — camera default superseded by [V051](#v051--voice-or-video-answer-video-calls-start-with-the-camera-on))  
3. Codec preference **H264** in SDP; encode/decode via **platform HW** (V017)  
4. Desktop camera permissions / OS privacy prompts exercised; Android `CAMERA` (+ `RECORD_AUDIO`); **iOS** `NSMicrophoneUsageDescription` + `NSCameraUsageDescription` + `AVAudioSession` play-and-record + `UIBackgroundModes` `audio` (V019) — **wiring complete**; physical iOS device dogfood optional follow-up  
5. Docs: CURRENT_STATE marks LAN video path + mobile wiring; NAT/SFU still unclaimed; Linux video **send** may fail without camera and/or usable HW encoder (accepted); voice continues (V019)

**Dogfood claimed (2026-07-31):** Android ↔ Windows, **Android ↔ macOS**, and **Windows ↔ macOS** bidirectional video; Android→Linux / Windows→Linux / **Mac→Linux** one-way when Linux dogfood host had no camera (receive/display OK). Voice OK on those pairs. **iOS** device dogfood still optional. NAT / seed SFU not claimed. macOS packaged builds need `NSLocalNetworkUsageDescription` for Sequoia LAN ICE.

**Rationale:** Mesh SFU is still pre-nr; blocking a3 on it repeats the false “mobile-ready” trap. iOS A/V session + plist work ships with a3 so mobile shares one codec/UI path; NAT dogfood still mesh-gated.  
**Alternatives:** Full a3 checklist including SFU (rejected — mesh-gated); defer iOS to separate bring-up (superseded 2026-07-30 — wiring-only iOS exit).

---

## V017 — Video codec H264 via platform HW

**Date:** 2026-07-28  
**Decision:** a3+ video uses **H.264 (AVC), Constrained Baseline** in SDP (`Description::Video` + libdatachannel `H264RtpPacketizer` / `H264RtpDepacketizer`). Encode/decode through **OS hardware APIs** behind a thin `IVideoCodec` (YUV/NAL in, NAL/YUV or RGBA out) — not a vendored soft codec as the product path. **VP8 is not the a3 primary.**

**Wire profile (locked):**

| Item | Choice |
|------|--------|
| Codec name in SDP | `H264` |
| Profile | Constrained Baseline (WebRTC-friendly; target HW encoders accordingly) |
| Packetization | libdatachannel H264 RTP helpers |
| Audio | Unchanged Opus (V014) |
| Encode / decode | **Platform HW** (below) |

**Platform backends:**

| OS | API | a3 expectation |
|----|-----|----------------|
| Windows | Media Foundation (prefer); QSV/NVENC later if needed | Primary desktop dogfood target |
| macOS | VideoToolbox | Primary desktop dogfood target |
| Android | MediaCodec | **In a3** dogfood (V019) |
| iOS | VideoToolbox | **In a3** wiring (plist + AVAudioSession); device dogfood optional |
| Linux | VA-API (and/or V4L2 M2M) when present | **Best-effort** — no soft-codec product fallback in a3 |

**Linux constraint (accepted):** Video **send** requires a capture device **and** a usable H264 encoder. Many Linux hosts (VMs, headless, missing iGPU drivers, no camera) fail one or both. a3 dogfood Linux had **no camera** (receive OK from Android/Windows/**macOS**). Do **not** block a3 on universal Linux soft encode. Receiving/decoding may still work when a HW decoder exists.

**Rejected for a3 product path:**

| Option | Why not |
|--------|---------|
| OpenH264 as default | Cisco MPEG-LA coverage requires **their** downloadable binary + install-time download + user toggle + attribution — not a static `third_party/` link like Opus. Building from source drops Cisco’s royalty coverage ([FAQ](https://www.openh264.org/faq.html)). |
| FFmpeg libavcodec as default | LGPL/size; patents unchanged; mobile better served by MediaCodec/VideoToolbox |
| libvpx / VP8 primary | Diverges from H264 lock |
| Full libwebrtc | Rejected (V014) |

**Rationale:** Avoids OpenH264 distribution/patent dance; best battery and quality on Win/macOS/Android; matches long-term mobile path. Linux unevenness accepted for LAN dogfood.  
**Alternatives:** OpenH264 portable soft default (rejected after patent/binary review); FFmpeg (rejected as primary).

---

## V018 — Video capture / render path in SDL + RmlUi shell

**Date:** 2026-07-28  
**Decision:** a3 video uses this pipeline (1:1 LAN):

```text
SDL3 camera (capture) → YUV/RGBA convert → platform HW H264 encode (V017)
  → libdatachannel video Track + H264RtpPacketizer
  → DTLS-SRTP (existing PC)
  → H264RtpDepacketizer → platform HW decode → RGBA
  → persistent GL texture → shell RML video tiles (layout)
```

### Capture

- Init camera on demand: `SDL_InitSubSystem(SDL_INIT_CAMERA)` (same pattern as audio — do not fail window bring-up).  
- Open device only when user **enables camera** (V009); closing camera on disable.  
- Prefer front-facing when `SDL_GetCameraPosition` reports it.  
- **Orientation:** SDL does not apply sensor orientation. Before encode/preview, rotate via `CameraCaptureOrientation` — Android: `ACAMERA_SENSOR_ORIENTATION` + `Display.getRotation()` (CameraX compensation); iOS: conventional facing angles + interface orientation; desktop: identity. Portrait mobile encodes ~360×640 after rotation; desktop ~640×360. **Mobile UI is portrait-locked** (manifest/plist + `SDL_HINT_ORIENTATIONS`) until free rotation + EGL/live re-orient are hardened — display rotation for capture is effectively fixed while locked.  
- **Render fit:** `CallVideoTileRenderer` letterboxes/pillarboxes into `#call-remote-tile` / `#call-local-tile` (do not stretch).  
- Permissions: OS privacy prompts via SDL; Android `CAMERA` (+ runtime) + link `camera2ndk` for metadata; **iOS** `NSMicrophoneUsageDescription` + `NSCameraUsageDescription` + `AVAudioSession` before capture (V016).

### Peer connection

- Always add **audio + video** tracks in the initial offer/answer (V019) — not only when `media_mode == video`, and not via mid-call renegotiation for camera toggle.  
- When camera off: keep the video m-line; do not send frames; remote UI shows placeholder — not a black full-screen surprise.  
- Signal `video_enabled` on participant media (design entity already has `{ audio_muted, video_enabled }`); reuse roster / lightweight control as needed — no new push type.

### Render in shell (chosen approach)

**Chosen: layout-owned tiles + persistent GL texture updates** (not a free-floating post-Present overlay).

| Approach | Verdict |
|----------|---------|
| **A. Shell RML placeholders** (`data-if` video stage) + **persistent `TextureHandle`** updated with `glTexSubImage2D` / `CallbackTextureInterface::SetTextureHandle` | Optional — Rml `CallbackTexture` release calls `ReleaseTexture`/`glDeleteTextures`, so app-owned handles need careful lifetime transfer |
| **B. Custom `<call-video-tile>` element `OnRender` + app-owned persistent GL tex** (`glTexSubImage2D`, letterbox `RenderGeometry`) | **Adopt** — paints in document stacking (below banner/dialogs); app keeps texture ownership; DirtyCallChrome only |
| **C. OpenGL blit after `Context::Render` / `PresentFrame`** | Reject — breaks stacking (video over banner), hit-testing, safe-area |
| **D. Remount full shell when video / Accept appears** | **Forbidden** — destroys chat panes / broke Samsung Accept hit-test. Layer identity uses `RemountCallChrome` (dedicated mounts only); video stage/PiP inside an already-mounted bar stays `data-if` + `DirtyCallChrome` ([WINDOW_SHELL](../../docs/ui/WINDOW_SHELL.md)) |
| **E. `GenerateTexture` every frame** (full reallocate) | Reject for steady state — GC/alloc cost at 15–30 fps |

**UI composition (1:1 a3; V019 — same in-call for Voice/Video start):**

1. In-call chrome is unified once connected: icon mute / camera / leave + meters / elapsed (allowed on voice-started calls too). Compact layout uses a stacked bar so controls stay on-screen.  
2. When remote (or local) video is active, expand an in-shell **stage** (still overlay, not a new nav tab): large **remote** tile; small **local PiP** when local camera on; placeholder / avatar when remote camera off. Compact bar-only when neither side has video frames.  
3. Camera toggle off → on requests permission + opens SDL camera (encode starts then).  
4. Chrome gate: `CallChromeSync` — **layer identity** → `RemountCallChrome`; **labels / pulse / meters / video flags** → `DirtyCallChrome` without remounting the in-call mount (frame pixels update in place).

**Threading:** decode/upload on media thread → hand RGBA or GPU upload to UI thread before `Context::Render` (same discipline as audio level meters today). Never touch GL from the capture thread without a documented share context (prefer UI-thread upload).

**Rationale:** Reuses SDL camera + GL3 render interface already shipping; avoids Chromium; keeps call chrome in the shell model proven in a2.  
**Alternatives:** Full-screen native video widget (rejected for a3 shell unity); GStreamer pipeline (rejected — V014).

---

## V019 — Unified call media shape; Voice/Video entry only

**Date:** 2026-07-29  
**Decision:** Treat **Voice** and **Video** header actions as two familiar entry buttons only. Once the PeerConnection is up, **do not** treat voice-started and video-started calls as different media sessions.

| Rule | Detail |
|------|--------|
| Wire / SDP | **Always** negotiate **Opus audio + H264 video** m-lines in the **initial** offer/answer (every 1:1 call). No mid-call renegotiation for mute or camera. |
| Content policy | Mute / camera change **what is sent** (silence or no frames), not the SDP shape. Open SDL camera + HW encode **only** when Camera is on. |
| Failure model | **Audio is mandatory** for a connected call; **video is best-effort**. Missing HW encoder → Camera fails/disabled, voice continues. Missing decoder / bad bitstream → placeholder tile, voice continues. Do **not** fail `Start()` / accept solely because video HW is absent. |
| Voice + Camera | **Allowed** — Camera toggle on voice-started calls. |
| Remote video | **Show** whenever the peer sends frames (including voice-started calls). |
| `media_mode` | May remain on invite / history (“started as voice/video”) for copy; **runtime media UX is the same**. |
| a3 dogfood | **Win** (Media Foundation) + **macOS** (VideoToolbox) primary; **Android** (MediaCodec + `CAMERA`) + **iOS** (VideoToolbox + plist/session wiring) **in a3**; Linux VA-API best-effort (V017). |
| Encode defaults (a3) | Desktop ~**640×360**; portrait mobile ~**360×640** after orientation @ 15–24 fps; network-adaptive bitrate/resolution **later** if not cheap. |

**Rationale:** One PC setup path; camera/mute never touch offer/answer; users get the UI they expect from two buttons without maintaining two in-call protocols.  
**Alternatives:** Audio-only SDP for voice + renegotiate on camera (rejected — glare, second SDP round, dual code paths); keep voice chrome without Camera (rejected — same in-call model).  
**Supersedes soft language in** V018 peer-connection “renegotiate or include when video mode.”

---

## V020 — a4 requires true SFU; no full-mesh media

**Date:** 2026-07-30  
**Decision:** Phase **a4** (group ≤8, guests, rotate-on-leave) **requires a true selective-forwarding SFU** for media when N≥3. Do **not** ship full-mesh PeerConnections as the group product path (even for LAN dogfood).

| Rule | Detail |
|------|--------|
| Topology | **True SFU** — each participant uplinks once; SFU fans out. **Not** TURN-as-SFU (N−1 PCs through relay). **Not** full-mesh. |
| Audio + video | a4 includes **both** Opus audio and H264 video through the SFU. |
| Codecs | **Reuse** a3 platform HW path (V017–V019). Do **not** expand encode/decode matrix for newer devices/codecs in a4 — that is a separate later slice. |
| SFU hosts | Org **`pp-node`** + desktop **`media_relay`** (blind; volunteer **default on** — N018 / V021). Mobile default Client; call-scoped listen / in-call hop — **V027** / **N025**. |
| Mesh gate | a4 media depends on mesh **n4-media**. Hop pick: **V023** / **N020**. |
| Blindness / migrate | See **V021**. |
| Bandwidth / bills | See **V022**. |
| Pricing | Schema now (rate 0); **regulates** later — not revenue-first (V023 / N020). |
| Out of a4 “done” | Full-mesh group media; peer `message_relay`; paid SFU UI/settle; network-adaptive / new device codecs. |

**a4 exit criteria (claimable when mesh SFU exists):**

1. N=3…8 on SFU: join/leave, multi-invite + mid-call guest, rotate-on-leave (V003), in-call roster (mute/camera; speaking if cheap)  
2. Audio mandatory through SFU; video best-effort (same failure model as V019)  
3. Cap **8** enforced in client until load-tested (V007)  
4. Docs: CURRENT_STATE marks SFU group path; do not over-claim NAT until seed+desktop dogfood covers the intended matrix  

**Rationale:** Full-mesh uplink and glare cost dominate mobile; V007 already forbids shipping full-mesh at 16. Parallel LAN-mesh (a2/a3 style) would create a throwaway topology. True SFU is the durable product path.  
**Alternatives:** LAN full-mesh for a4 dogfood then SFU later (rejected — dual media paths); TURN-only (rejected — still N−1 encode/upload); wait for paid pricing before SFU (rejected — N017).  
**Cross-link:** Mesh [N017](../p2p-mesh/DECISIONS.md#n017--split-n4-media-sfu-first-message-relay-separate-pricing-later).

---

## V021 — Blind media forwarder; 1:1 P2P; soft migrate to group SFU

**Date:** 2026-07-30  
**Decision:** Refine V020’s “true SFU” into a **homegrown blind selective forwarder** (mesh **n4-media** / N018). The relay **must not** learn media contents: no call media keys on the relay, no codec decode, no audio-vs-video inspection of payloads.

| Topic | Rule |
|-------|------|
| **Blindness** | Relay forwards opaque media datagrams / framed blobs. It may use **routing metadata only** (publisher/subscriber ids, stream ids, byte counters, session membership). Payload confidentiality = **app-layer AEAD under the shared call media key** (V004) end-to-end among participants. DTLS/SRTP to the hop (if any) does **not** replace E2E call-key protection on the SFU path. |
| **One module** | Single **`media_relay`** service (not separate audio/video decode pipelines). Capacity is expressed as **bandwidth / byte budget**, not “this is video.” |
| **Client camera policy** | Driven by **A↑** / session **B↑** (V022): if allowance cannot support video uplink class, **disable Camera**. Relay enforces by **dropping / rate-limiting by size**, never by inspecting content. |
| **1:1** | Stay **direct P2P** when N=2 and ICE works (a2/a3 path). |
| **Invite → N≥3** | **Same `call_id` / session** — do **not** end-and-restart a new call. Soft-migrate: coordinator picks SFU → all joined peers attach → tear down the 1:1 PC. UX may briefly show reconnecting; product copy must not feel like “call ended.” |
| **N drops to 2** | **Stay on SFU** until hangup for v1 (avoid P2P↔SFU flip-flop). Optional later: re-P2P when alone-as-pair. |
| **Who picks SFU** | **Initiator** at start; thereafter **epoch coordinator** (V002) applies the **same pick policy** on invite-to-group, hop failure, or other reestablish events → **re-pick** and reattach. |
| **Stack** | **Own** forwarder on `pp-node` / desktop Node runtime — relay only; no vendored LiveKit/mediasoup as the product path. |
| **Hosts** | Org seed + desktop Node; capability **default volunteer on** when Node is on (N018). Mobile: default Client; **V027** call-scoped listen on Wi‑Fi. |

**Rationale:** Aligns confidentiality with V004 (SFU must not need keys); bandwidth-limited friend Nodes are real; soft-migrate preserves history/roster/key epoch continuity better than tear-down; staying on SFU after N→2 keeps one media code path.  
**Alternatives:** Classic DTLS-terminating media SFU that sees clear RTP (rejected — contents exposure); hard end/restart call on 3rd invite (rejected — worse UX); separate audio/video relay processes that classify codecs (rejected — needs content awareness); return to P2P when N=2 in v1 (deferred — flip-flop risk).  
**Cross-link:** Mesh [N018](../p2p-mesh/DECISIONS.md#n018--blind-media_relay-bandwidth-budgets-volunteer-default-on).

---

## V022 — Media relay bandwidth (↑/↓) + quote; no surprise payer bills

**Date:** 2026-07-30  
**Decision:** Define **upload and download** budgets separately for blind `media_relay` sessions, with a **pre-attach quote** so the **session payer** never gets a surprising bill. SFU **pick priority ranking remains TBD** (separate discussion); this ADR only locks metering / caps / billing UX shape. Mesh twin: [N019](../p2p-mesh/DECISIONS.md#n019--media_relay-updown-budgets-quotes-no-surprise-bills).

### Perspectives

| Perspective | Role |
|-------------|------|
| **Participant** | Bound by per-user uplink / downlink allowances |
| **Payer** | Settles metered usage (v1: **call initiator**, sticky for the session) |
| **Relay** | Advertises capacity, grants session budgets, enforces byte caps, may charge later (N010) |

### Budget numbers (bytes/s or equivalent)

| Symbol | Name | Meaning |
|--------|------|---------|
| **A↑** | `per_user_uplink` | Max this participant may **send** to the relay |
| **A↓** | `per_user_downlink` | Max this participant may **receive** from the relay |
| **B↑** | `session_uplink` | Max aggregate **ingress** for this call on the relay |
| **B↓** | `session_downlink` | Max aggregate **egress** for this call on the relay |
| **C↑ / C↓** | `node_capacity_up` / `node_capacity_down` | Relay global ceilings; session budgets ≤ remaining capacity |

Camera / send policy uses **A↑** (and session **B↑**). Receive / subscribe pressure uses **A↓** and **B↓**. Relay still never classifies audio vs video — only byte volume (V021).

### Quote + no surprise bills

1. **Before attach** (and before soft-migrate 1:1→SFU): coordinator requests a **quote** from the candidate hop for estimated N + video intent.  
2. Quote includes: proposed **A↑/A↓**, **B↑/B↓**, pricing mode/rate (0 if volunteer), **usage estimate**, and a hard **billing ceiling** (max chargeable bytes and/or max settlement amount for this accept).  
3. **Payer explicitly accepts** the quote (volunteer: accept is still required for caps; money = 0).  
4. Relay **must not bill above** the accepted ceiling. Enforcement = rate-limit / drop / force Camera off when caps hit — not open-ended metering.  
5. **Re-quote + re-accept** when N grows, Camera would exceed **A↑**, re-pick hop, or payer would exceed ceiling. No silent upsell.  
6. Paid settle UI may ship later (N017); **schema and quote flow are designed now** so volunteer=`rate 0` uses the same path.

**Rationale:** Fan-out makes download dominate relay cost; splitting ↑/↓ matches physics. Initiator-as-payer is the simplest hostless rule. Ceilings prevent bill shock when pricing turns on.  
**Alternatives:** Single combined bps (rejected — hides fan-out); bill without quote (rejected); each participant pays own share in v1 (deferred); coordinator as payer (rejected — initiator is clearer for “who started the call”).  
**Pick policy:** Locked in **V023** / mesh **N020** (was TBD when V022 shipped).

---

## V023 — Media hop pick: short-term closed set; pricing regulates later

**Date:** 2026-07-30  
**Status:** Accepted — **amended by [V054](#v054--one-hop-picker-durable-relays-first-for-the-group-sfu)**: the group SFU hop ranks durable relays before contacts (the closed set stays for other relay roles)  
**Decision:** Hop selection for blind `media_relay` is a **risk-aware scorer over eligibility classes**, not a hardcoded contacts→seed→public list. **Making money is not the product goal**; the **pricing model exists to regulate** scarcity, strangers, and abuse over time. Mesh twin: [N020](../p2p-mesh/DECISIONS.md#n020--media-hop-pick-short-term-closed-set-pricing-as-regulation). **Scope escalation (outer loop):** [N023](../p2p-mesh/DECISIONS.md#n023--relay-scope-and-domain-bridging-not-geography-tiers) / [RELAY_SCOPE.md](../p2p-mesh/RELAY_SCOPE.md) — short term still closed set; `link`/`site` boost same-LAN contacts only.

### Thesis

> Volunteer + **closed eligibility** first; quote/pricing **schema always present** (rate 0); paid / public classes unlock later to **ration capacity and gate untrusted hops** — revenue is not the success metric. Abuse / flood / fraud outrank friend preference and cheapness.

### Short term (must-have for a4 / n4-media)

| Rule | Detail |
|------|--------|
| **Feasible set** | **Contacts ∪ household/trusted ∪ org seed** only. **No open public** media_relay market. |
| **Auth** | Attach only with authenticated call session (call_id + roster proof from coordinator). |
| **Capacity** | V022 ↑/↓ fit required; byte enforce on relay. |
| **Quote** | V022 quote + ceiling; initiator accept; volunteer rate = 0 on same path. |
| **Pick** | Filter (eligible, auth, ↑/↓ fit, not excluded) → score (**affinity + quality floor + capacity residual**; price = 0) → quote/accept. |
| **Friends vs quality** | Affinity is a **bonus**, not a veto: contact below quality floor is skipped. |
| **Re-pick** | On hop failure / cool-down exclude; same policy. |
| **Provider** | Prefer serving contacts; limit or refuse strangers on volunteer desktop Nodes. |

Expected UX often looks like “friend then seed” — that is an **outcome** of the closed set + score, not a stage machine to hardcode.

### Mid term (pricing as regulation)

| Step | Regulatory effect |
|------|-------------------|
| Curated public class (directory / allowlist) | Controlled entry |
| Paid rate on public / overflow capacity | Ration when free C is scarce |
| Friends: free for contacts; paid or refuse strangers | Preference without special-case tiers |
| Stronger quality + failure history in score | Punish bait hops |
| Soft concentration penalty | Slow single-operator capture |
| Re-quote when leaving volunteer ceiling | Money only when user opts into more capacity |

### Long term (ecosystem)

Bonds/stake for public relays; receipts / soft reputation; anti-dumping (outlier cheap = higher risk); stronger anti-concentration + optional multi-homing; optional paid seed overflow for ops sustainability — **not** “we sell SFU” as mission.

### Explicit non-goals (short term)

Open public directory; paid settle UI; pure `min(price)` sort; hardcoded N014 stage list as the algorithm.

**Rationale:** Closed set removes sybil/cheap-bait/capture for v1; scorer + quote schema avoid a rewrite when regulation via price turns on; friend preference without guaranteeing flaky home uplinks.  
**Alternatives:** Hardcoded priority list (rejected — brittle, gameable); open public + min price in v1 (rejected — abuse); revenue-first paid SFU (rejected).  
**Updates:** Softens “pick TBD” in V020–V022; aligns with N014 as **illustrative outcome** (see N020).

---

## V024 — Adaptive call media (1:1 P2P and SFU); generic relay channels

**Date:** 2026-07-30  
**Updated:** 2026-07-30 — policy applies to **1:1 P2P** as well as group/SFU  
**Status:** Accepted; audio's "FIFO; even if late" / `reliable_ordered` is **superseded by** [V065](#v065--call-audio-keeps-a-delay-budget-audio-before-video) (a delay budget: on time or concealed, never resent; the priority below stands)  
**Decision:** One **adaptation policy** for all calls: priority **audio ≫ video_lo ≫ video_hi**, producer rate control first, prefer fluent low video over stalled high. **Transport backends differ**; do not force 1:1 through `media_relay` when P2P ICE works. Mesh hop framing: [N021](../p2p-mesh/DECISIONS.md#n021--generic-media_relay-framing-qos-channel-types). **No new codec matrix** in a4 — reuse Opus + H264 HW (V017–V019).

### Same policy brain, two backends

| | **1:1 P2P** (ICE OK) | **SFU / group** (N≥3 only; see V025) |
|--|----------------------|--------------------------------------------------|
| Transport | Existing libdatachannel PeerConnection / RTP | `media_relay` + N021 framing |
| Fan-out | N/A (one peer) | Subscribe `(stream_id, channel_id)` |
| Producer | Same: publish audio; lo/hi by uplink + network | Same |
| Receiver demand | Peer feedback / “want hi” via signaling or datachannel | Subscribe set to hop |
| Stale video / audio FIFO | Sender rate + receiver jitter/playout; stack may drop late video | Relay `latest_lossy` / `reliable_ordered` (N021) |
| ↑/↓ quotes (V022) | N/A on pure P2P; apply when a hop is used | Full A/B/C + quote |

**Agents:** Implement adaptation as a **shared module** (publish set, bitrate ladder, focus-hi). Wire P2P and relay as backends. Soft-migrate 1:1→group (V021) keeps the same roles so policy does not restart from scratch.

### Priority

```text
audio  ≫  video_lo  ≫  video_hi
```

Audio is mandatory for a connected call; video is best-effort (V019). Prefer fluent low video over stalled high video.

### Call track mapping (app layer)

| App role | Publish when | Semantic QoS | On `media_relay` `channel_type` |
|----------|--------------|--------------|--------------------------------|
| **audio** | In call (unless muted) | FIFO; even if late | **`reliable_ordered`** |
| **video_lo** | Camera on + uplink/network allow | Prefer latest under loss | **`latest_lossy`** (`mark` on IDR) |
| **video_hi** | Spare uplink + stable; encode only if useful | Prefer latest under loss | **`latest_lossy`** |

On P2P, map the same roles to RTP/tracks; QoS semantics are identical even if headers differ.

### Three decision layers (cost order)

| Layer | Who | Decision |
|-------|-----|----------|
| **1. Producer** (cheapest) | Sender | Send rate + layers (reserve audio; then lo; then hi). Stop hi→lo under congestion. |
| **2. Receiver** | Each participant | Demand: need lo vs hi (and whose video in group). P2P = feedback; SFU = subscribe. |
| **3. Path** | P2P stack and/or relay | Last resort: drop stale video; never skip-to-latest on audio. Relay uses N021; P2P uses local/playout policy. |

### Relay-only details (when hop is used)

- Fan-out by subscription; byte **B↓** pressure → per-`channel_type` policy (N021).  
- Shed order: **video_hi → video_lo → never sacrifice audio FIFO**.  
- Relay is **not** the primary rate controller.

### Feedback

Demand signals (“want hi?”, subscribe set) inform producers so they do not encode/upload unused layers. Heavy video loss may trigger consumer→producer keyframe/`mark` request via call signaling (E2E).

### Phasing

| Slice | Scope |
|-------|--------|
| **a4 must (SFU)** | N021 framing + subscribe; audio + ≥1 video `latest_lossy`; producer rate + Camera; relay stale-drop |
| **a4 / follow-on (1:1)** | Same priority ladder + producer rate on P2P path (may start as single video layer); share policy module with SFU |
| **a4 polish / a5** | Full **video_lo + video_hi**; focus-only hi; encode-hi-only-when-useful on both backends |

**Rationale:** Users need fluent A/V on volatile links in 1:1 too; duplicating policy only for group causes drift. Shared brain + different pipes matches V021 soft-migrate.  
**Alternatives:** Adaptation only on SFU (rejected — 1:1 regresses); force all 1:1 via relay (rejected — extra hop when P2P works); always encode hi+lo (rejected on weak mobiles).  
**Updates:** SFU column “1:1 ICE fail → hop” superseded by [V025](#v025--no-auto-sfu-for-11-ice-fail-retry-on-p2p).

---

## V025 — No auto-SFU for 1:1 ICE fail; Retry on P2P

**Date:** 2026-07-31  
**Decision:** Auto `media_relay` attach is **group-only (N≥3)**. Plain 1:1 must not enter SFU attach-wait or “group needs media_relay” UX when ICE fails or the PC closes.

| Path | Rule |
|------|------|
| **N=2** | Stay on P2P. On ICE `failed` or connect timeout (~15s): mark connect-failed; keep session; UI shows honest failure + **Retry** (rebuild PC as offerer). Do **not** auto-leave and do **not** start SFU. |
| **N≥3** | Soft-migrate (V021) + ICE-fail → SFU recovery remain wired. |
| **Future NAT 1:1** | May use a hop only via an **explicit** product path / ADR — not by binding ICE `failed` to `ShouldUseMediaRelay`. |

**Rationale:** Auto 1:1→SFU misfired attach-wait and group-only toasts when no hop existed; LAN/Local Network failures need Retry + OS tips, not a group path.  
**Alternatives:** Auto SFU on 1:1 ICE fail when hop exists (deferred — false group UX); leave call on timeout (rejected — Retry is better).  
**Cross-link:** [CALLS.md](../../docs/architecture/CALLS.md) topology rules; `CallMediaTopology::ShouldUseMediaRelay` is N≥3 only.  
**Status:** Partially superseded by [V026](#v026--libp2p-only-call-media-http--libp2p-networking) — ICE Retry is legacy; 1:1 undialable peers use libp2p hop / circuit (mesh), not PeerConnection rebuild.

---

## V026 — Libp2p-only call media; HTTP + libp2p networking

**Date:** 2026-07-31  
**Decision:** Product networking is **HTTP + libp2p only** ([NETWORKING.md](../../docs/architecture/NETWORKING.md)). Call **media** (1:1 and group) uses **libp2p** — direct streams and/or blind `media_relay` — with **app-layer E2E** under the shared call media key (V004). **Voice-first**; video on libp2p is deferred. Do **not** extend WebRTC/libdatachannel/ICE as the product path.

| Topic | Rule |
|-------|------|
| **N=2** | Prefer **direct libp2p** media between dialable peers; if undialable, use mesh hop / circuit (explicit path — not ICE Retry). |
| **N≥3** | Blind `media_relay` star (V020/V021 topology intent retained; transport is libp2p only). |
| **Signaling** | Keep system `call_*` controls; `call_sdp` / `call_ice` are **legacy** (remove with teardown). Hop reachability is **in Amp mesh** ([media-hop-reachability](https://github.com/people-post/pp-cpp-mesh/tree/main/docs/projects/media-hop-reachability) H007 — no app addr gather; punch planned H009). |
| **HTTP** | Preferred for org backend (Brief, billing UX) when reachable. |
| **Settle** | HTTP backend preferred for price/settle; **chain settle backup** when HTTP unavailable ([N022](../p2p-mesh/DECISIONS.md#n022--libp2p-investment-http-settle-preferred-chain-backup)). |
| **Teardown** | Remove libdatachannel PeerConnection path from product on a dedicated phase after voice-on-libp2p dogfood; until then treat PC code as legacy. |

**Supersedes / updates:** [V001](#v001--hybrid-media-stack-option-c) (hybrid WebRTC); product intent of [V014](#v014--media-stack-libdatachannel--libopus--sdl) (libdatachannel transport); [V021](#v021--blind-media-forwarder-11-p2p-soft-migrate-to-group-sfu) “1:1 stay on ICE P2P”; [V024](#v024--adaptive-call-media-11-p2p-and-sfu-generic-relay-channels) dual WebRTC/SFU backends → one mesh media backend family; [V025](#v025--no-auto-sfu-for-11-ice-fail-retry-on-p2p) ICE Retry as product recovery.

**Rationale:** One peer stack to deepen (NAT, discovery, QoS, incentives); HTTP for backends; accept realtime/NAT tradeoffs for **audio-first**; avoid maintaining ICE and multiaddr dial in parallel.

**Alternatives:** Keep WebRTC 1:1 + libp2p SFU (prior V001 — rejected going forward); WebRTC star with inner E2E (deferred — second SFU shape); full video on libp2p before voice green (rejected — scope).

**Dogfood claimed (2026-08-02):** Android ↔ Android LAN 1:1 bidirectional voice on libp2p `call-media` (moto g7 play ↔ Samsung SM-T380). Desktop matrix and NAT/hop not claimed. Details: [CURRENT_STATE.md](CURRENT_STATE.md).

**Cross-link:** [media-hop-reachability](https://github.com/people-post/pp-cpp-mesh/tree/main/docs/projects/media-hop-reachability) (dialability); mesh N018–N022.

---

## V027 — Mobile call-scoped listen on Wi‑Fi

**Date:** 2026-08-01  
**Status:** Accepted (**implemented** — see mesh N025 / `ConversationsHub::SyncMobileEphemeralListen`)  
**Decision:** Mobile does **not** become a full mesh **Node**. During an **active foreground call on Wi‑Fi**, the app may **listen ephemerally** and publish dialable addrs (mesh **N025**) so that:

| Scenario | Benefit |
|----------|---------|
| **LAN 1:1 libp2p (m1)** | Callee reachable **by PeerId** without pasted multiaddr or desktop in the middle |
| **LAN group (N≥3)** | Phone on the call may act as **in-call `media_relay` hop** (`PreferInCallMediaHops`) when policy allows |
| **Address book** | Identify ads populate peerstore for contacts — helps **L4** PeerId-only messaging |

**Does not replace:** **`call_wake`** for incoming when app is background/killed (V006). **Does not replace:** org seed / desktop hop on **cellular** or when not in an eligible call session (V008 still applies off-LAN).

**Optional later:** user opt-in **Help on Wi‑Fi** (N025 mode 3) outside a call — separate from call-scoped listen; strict caps.

**Gating (product):** Wi‑Fi detected + foreground call (or explicit Wi‑Fi helper); **contacts-only** relay admission on mobile; no public/paid relay surface on phone.

**Rationale:** Client-only mobile blocked LAN PeerId call goals; full Node wrong for OS/battery. Call-scoped listen aligns with when the user already expects realtime media and the app is foreground.  
**Alternatives:** Require desktop/seed for all mobile LAN (rejected for UX); full mobile Node (rejected); ICE-only LAN forever (superseded by V026).  
**Mesh ADR:** [N025](../p2p-mesh/DECISIONS.md#n025--mobile-call-scoped-listen-on-wi-fi-not-full-node). **Phase:** [m1](PHASES.md#m1--libp2p-only-voice-v026) + mesh [nm](../p2p-mesh/PHASES.md#nm--mobile-call-scoped-listen-n025).

**Dogfood:** Mobile LAN 1:1 path exercised with call-scoped listen (2026-08-02) — see V026 dogfood note / [CURRENT_STATE.md](CURRENT_STATE.md).

---

## V028 — Call-scoped media_relay admission + prefer owner hop

**Date:** 2026-08-03  
**Status:** Accepted (**implemented**) — **amended by [V054](#v054--one-hop-picker-durable-relays-first-for-the-group-sfu)**: §3 PreferLocal is only the owner's choice of its own Node; durable relays rank before contacts  
**Decision:** For N≥3 SoftMigrate:

1. **Owner picks the hop** (sticky initiator SoftMigrate, unchanged V021/V022).
2. **Admission:** the first dialer (or `AttachAsLocalHop`) that opens a `media_relay` session for `call_id` must pass normal contact/scope admission. **After** that session exists, further attaches to the same `call_id` are admitted even if the dialer is not in the hop’s contact set — including mid-call stranger joiners. Mobile remains non-Public for *new* sessions (V027); only join-to-existing-call is the exception.
3. **Ranking:** when the initiator is a **durable Node** with `media_relay` started **and call hop scope is Link/Site** (or Wide with non-private advertise MA), prefer **self** as hop (`PreferLocalMediaHop` → `AttachAsLocalHop`) ahead of PreferInCall phones / seeds. **Not** for mobile ephemeral `media_relay` (V027) — phones must not SoftMigrate themselves into the SFU host role. **Amended by [V035](#v035--scope-aware-softmigrate-hop-pick):** do not PreferLocal-first on Wide/cross-net calls.

**Rationale:** Guests need not be mutual contacts of each other or of an in-call phone hop. Owner-sponsored call semantics match signaling (owner can reach each invitee). PreferLocal keeps the owner **Node** as the default host when available on LAN; ephemeral mobile Start() alone must not claim PreferLocal (dogfood: Android hop crash → peer `Connection reset`).

**Alternatives:** Require mutual contacts among all participants (rejected — UX); open mobile Public for new sessions (rejected — V027); signed owner attach tokens (deferred — same product rule, stronger crypto later).

## V029 — Durable hop rank + guest hop hints

**Date:** 2026-08-03  
**Status:** Accepted (**implemented**) — **amended by [V054](#v054--one-hop-picker-durable-relays-first-for-the-group-sfu)**: §2 ranks durable relays before contacts' nodes  
**Decision:** For N≥3 SoftMigrate / attach:

1. **Owner picks + broadcasts** (`CallSfuAttach`) remains the sole attach authority (V021/V028).
2. **Ranking:** PreferLocal only for **durable Node** (`prefer_local_as_hop`) when scope allows ([V035](#v035--scope-aware-softmigrate-hop-pick)). Do **not** PreferInCall phones as SFU host (amends V027 “in-call hop” for group SFU). Then ranked contact∪seed hops.
3. **Guest attach failure:** guest sends `call_sfu_attach_failed` with ordered `preferred_hop_peer_ids` (dialable hops, capped). Owner intersects with its dialable rank (excluding the failed hop):
   - Intersection non-empty → SoftMigrate re-pick under migration FSM (preferred hop first; same hop = re-fan-out only) + new `CallSfuAttach` fan-out. **Amended by V035:** hop-hint is rare recovery after a wrong-band first pick, not the primary WAN path.
   - Empty → `call_hop_refuse` to guest + eject; friendly copy for guest and owner toast.
4. **Mid-call add/remove:** same SoftMigrate / hint / refuse loop when hop must change.

**Rationale:** Owner cannot know guest↛hop a priori; guest prefs turn attach failure into switch-or-refuse instead of blind thrash or silent leave. Phones must not PreferLocal/PreferInCall into the SFU host role (dogfood crash).

**Cross-link:** V023 / V027 / V028 / V035; [CALLS.md](../../docs/architecture/CALLS.md) media_relay.

---

## V030 — Call capability ads (`caps`) for SoftMigrate hop eligibility

**Date:** 2026-08-03  
**Status:** Accepted (**implemented**)  
**Decision:** SoftMigrate must not treat “dialable listen addr” as “hosts `media_relay`.”

1. **Wire (additive):** `call_invite` / `call_accept` may include `"caps": { "v": 1, "media_relay": bool }`. Old peers ignore unknown keys. Missing `caps` = old peer.
2. **Advertise `media_relay` only** when durable **Node** + capability + service started. Ephemeral mobile listen-only must send `media_relay: false` (or omit hosting).
3. **Ranking:** PreferLocal (durable) + org seeds always eligible; **contact** hops only if cached `media_relay` ad is true (fail closed). PreferLocal self is prepended after this filter.
4. **Versioning:** bump `caps.v` only on semantic break; newer unknown `v` → treat as unusable for hop pick (do not fail invite parse).
5. **UX:** SoftMigrate / attach failures surface friendly copy (`call.error.no_media_relay_hop`, `call.error.local_media_relay_unavailable`) — not raw `media_relay not started`.
6. **Follow-up:** Identify capability ads (mesh PHASES ns) so hops are known before a call.

**Rationale:** Dogfood: tablets publish listen addrs (N025) and were wrongly SoftMigrated into SFU host → `media_relay not started` / Couldn't connect.

**Cross-link:** V029; [COMPATIBILITY.md](../../docs/contracts/COMPATIBILITY.md) additive wire; mesh [PHASES ns](../p2p-mesh/PHASES.md).

---

## V031 — Call chrome modes (Minimized / Expanded / Immersive)

**Date:** 2026-08-05  
**Status:** Accepted (implementing)  
**Decision:** In-call UI has **three modes** with clear jobs — not arbitrary window sizes.

| Mode | Job | Default |
|------|-----|---------|
| **Expanded** | Top call bar (+ stage when video); multitask under it | 1:1 on join |
| **Immersive** | Call is primary surface; full participant grid (voice avatars now, video tiles later) | Group / `show_roster` on join |
| **Minimized** | Ambient presence while using the app | Explicit collapse only |

### Mode ladder

```text
Immersive  ↔  Expanded  ↔  Minimized
```

One-step transitions only (no Immersive → Minimized in one fling). Restore from Minimized returns to the last non-minimized mode.

### Gestures (top-anchored chrome)

| Mode | Gesture | Result |
|------|---------|--------|
| **Expanded** | **Tap** non-button call chrome (bar / stage) | → Immersive |
| **Expanded** | **Tap** outside call chrome (not on modal overlays) | → Minimized |
| **Immersive** | Swipe / pull **down** on non-button chrome, **or** pull **down** starting in the people list when `scrollTop == 0` | → Expanded |
| **Minimized** | **Tap** chip | Restore last Expanded/Immersive |
| **Minimized** | **Drag** chip | Reposition; snap to corner |
| **Minimized** | Swipe | **None** (avoids fighting drag) |

**Hit-test model (Expanded):** the mount layer is `pointer-events: none` except the visible bar/stage; taps outside chrome reach the shell and dismiss to Minimized (click is consumed — chat controls underneath do not activate). Tap on chrome (not buttons) enters Immersive.

**Hit-test model (Immersive):** button → control; scroll region (when not at top / not pulling down) → scroll; everything else → mode swipe. Same idea as `ShellBottomSheetGesture` (ignore buttons; scroll-at-top handoff).

**Hard rules:** Ring stays modal. No gesture ends the call. Escape/back still does not hang up. Immersive keeps visible expand control mirroring pull-down dismiss. Mode changes remount `#shell-call-in-progress-mount` only (`RemountCallChrome`); re-attach gestures after remount.

**Rationale:** Multitasking needs a true minimize; group voice needs everyone visible — Expanded cannot honestly show 8–16 peers. Three jobs beat three decorative sizes. Pull-down to leave Immersive matches list overscroll-at-top and reuses sheet gesture patterns.

**Alternatives rejected:** Three free-floating resizable windows; pinch-to-mode-change; swipe-to-end; side-pad-only Immersive swipes as v1 layout; OS PiP / post-Present overlay (still V018).

**Cross-link:** V018 (in-shell tiles); V019 (unified in-call); [WINDOW_SHELL.md](../../docs/ui/WINDOW_SHELL.md); [DESIGN.md](DESIGN.md) UI sketch.

---

## V032 — Media QoS enforcement, playout, SFU E2E

**Date:** 2026-08-06  
**Status:** Accepted (implementing); **amended by** [V065](#v065--call-audio-keeps-a-delay-budget-audio-before-video) — audio keeps a delay budget and goes before video where they queue together (a best-effort lane holds no queue to drop the oldest from; no media rides a reliable channel — V065 2, 6), and the receiver's jitter target is 60–300 ms adaptive with a 400 ms cap, not 60 / 200 ms (V065 8)  
**Decision:** Close the structural gaps between N019/N021/V024 **docs** and host/receiver **code** before further quality tuning. Policy matrix: [HOST_RECEIVE_POLICY.md](HOST_RECEIVE_POLICY.md).

| Area | Rule |
|------|------|
| **A↑ / A↓ enforcement** | Hop enforces with token buckets on Fanout ingress (publisher A↑) and egress (subscriber A↓). Sender also paces via Opus `target_audio_bps`. Quote fields are not decorative. |
| **B↑ / B↓ + ceiling** | Session totals soft-cap fan-out; hard stop when `bytes_total > ceiling_bytes` (unchanged intent, still enforced). |
| **Audio under pressure** | Never use LatestLossy skip-to-latest on audio. Extreme hop outbound backlog: **drop-oldest** (live preference). Receiver never skip-to-latest. |
| **Host load admission** | Max **4** concurrent `HostSession`s; max **8** participants per session (matches eng call cap). Refuse quote/attach over limit. |
| **Receiver delay** | Per-`stream_id` Opus decoder + jitter target **60 ms**, max **200 ms**, PLC on gap; mix to one playback device. Hop stays blind (no jitter buffering on hop). |
| **Adaptation actuators** | `path_pressure` (playout underruns / hop drops) drives Opus bitrate within V024 ladder (`kMinAudioBps`…`kDefaultAudioBps`) and continues to gate video. |
| **SFU E2E** | Encrypt/decrypt SFU payloads with the call media key (same AEAD family as 1:1). AAD includes `stream_id`. Hop never holds keys. |
| **1:1** | Unchanged wire; already AEAD. Shares engine playout path (`stream_id` 0). |

**Rationale:** Group voice degraded without per-stream decode/playout and without real ↑/↓ enforcement — budgets and adaptation existed as schema/policy only. Structure must land before constant-tuning the “goes silent” dogfood bug.

**Alternatives rejected:** MCU mix on hop (breaks blindness); hop-side jitter buffer (wrong layer); shared single OpusDecoder for all publishers; defer SFU E2E indefinitely.

**Cross-link:** V022 / V024; mesh N019 / N021; [CALLS.md](../../docs/architecture/CALLS.md); [HOST_RECEIVE_POLICY.md](HOST_RECEIVE_POLICY.md).

---

## V033 — Transport session machines (not host-wide inbound SM)

**Date:** 2026-08-07  
**Status:** Accepted (**s2a done** — call-media phases in code; media-relay N026 **s3a+s3b done**; circuit compose loopbacks green)  
**Decision:** Introduce explicit **flat enum + `Apply(event)`** state machines for **long-lived** mesh host media sessions — first **`CallMediaDirectService`** (one active 1:1 session), then **`MediaRelayService`** per-inbound-stream attach ([N026](../p2p-mesh/DECISIONS.md#n026--media_relay-per-stream-attach-state-machine)). Do **not** build a host-wide “incoming request” state machine. Do **not** rewrite one-shot RPCs (chat, chat-history, dial-back) as SMs. Do **not** move product `CallPhase` / `CallLifecycle` into `base/p2p`.

| Rule | Detail |
|------|--------|
| **Style** | Mirror `CallLifecycle` — phases, events, `Apply`, INFO `phase=` / `event=` logs. No SM framework. |
| **Layer** | Transport SM in `CallMediaDirectService` (integration/host). Product ring/accept/InCall stays in `CallLifecycle`. Bridge/Topology decide *when* to Connect/Detach; SM owns stream session legality. |
| **Threading** | Handler on host io → control handshake on worker **Normal** (never Critical). `Apply` on one strand per service. Duplex R/W on host io. Waiters/timeouts owned by the SM. |
| **Migration** | Docs → freeze open questions → strangler one service at a time → loopback goldens. No wire bump required. No drive-by chat/history refactors in the same PR. |
| **Spec** | [SESSION_MACHINES.md](SESSION_MACHINES.md) |

**Rationale:** m1 call-media works but is held together by flags (`outbound_hello_inflight`, `settled` atomics) and comments (glare, SoftMigrate EOF). That knowledge belongs in an explicit machine before more patches. A blanket host inbound SM would add ceremony to simple RPCs and blur protocol differences.

**Alternatives rejected:** Host-wide inbound SM; hierarchical/Harel frameworks; absorbing CallLifecycle into the host; big-bang rewrite of ConversationsHub; SM-ifying chat/dial-back.

**Cross-link:** [CALLS.md](../../docs/architecture/CALLS.md) (CallLifecycle + critical races); [HOST_RECEIVE_POLICY.md](HOST_RECEIVE_POLICY.md); mesh [N026](../p2p-mesh/DECISIONS.md#n026--media_relay-per-stream-attach-state-machine); [THREADING.md](../../docs/architecture/THREADING.md).

---

## V034 — Video on libp2p (video_lo; E2E; same streams)

**Date:** 2026-08-18  
**Status:** Accepted (**implementing**); the hop-queue rule stands as [V065](#v065--call-audio-keeps-a-delay-budget-audio-before-video) states it: video is shed before audio wherever they queue together (V063 had dropped it); `ReliableOrdered` is now `Forward` (V065 7); the frame row (v2, "decrypt v1 bodies as channel 0") by [adp A029](https://github.com/people-post/pp-cpp-amp/blob/main/docs/DECISIONS.md#a029--a-smaller-packet-one-sealed-header-derived-nonces-no-second-tag) H2 — one media frame, any other version refused ([WIRE_SCHEMAS § Media frames](../../docs/contracts/WIRE_SCHEMAS.md#media-frames))  
**Decision:** Product **video** rides the existing libp2p voice path — not WebRTC. Capture/encode/decode/tiles stay the a3 SDL + platform HW H264 stack ([V017](#v017--video-codec-h264-via-platform-hw) / [V018](#v018--video-capture--render-path-in-sdl--rmlui-shell)). Transport is **encrypted H264 video_lo** on the same 1:1 duplex and the same blind `media_relay` hop as Opus.

| Topic | Rule |
|-------|------|
| **Codec** | H264 Constrained Baseline Annex-B via `IVideoCodec` (~640×360 desktop / ~360×640 mobile after orientation @ ~20 fps). |
| **Layer** | **video_lo only.** `allow_video_hi` stays false; simulcast / `video_hi` is a later horizon. |
| **1:1** | Same `/pp-browser/realtime/1.0.0` duplex as audio. Frame **v2**: `ver=2 \| seq \| mark \| channel \| nonce \| ct`. Channel `0` = Opus, `1` = H264 AU. Decrypt **v1** bodies as channel 0 (voice interop). Cap **128 KiB** (no NAL fragmentation in this slice). |
| **E2E / uplink** | **One key per call epoch** ([V004](#v004--shared-call-media-key-not-group-n-ciphertext)), not per subscriber. Publisher AEAD-seals each AU **once**; hop copies that ciphertext to subscribers. Per-target encrypt is rejected — it would multiply video uplink by N−1. AAD `stream_id` + channel is replay binding, not a per-peer key. |
| **Group / SFU** | Existing N021 `channel_id=1` + `LatestLossy` + `mark=1` on IDR. Hop **never** inspects H264. Same shared-key AEAD on **all** channels as audio. |
| **Hop queues** | Never shed `ReliableOrdered` (audio) to enqueue `LatestLossy` (video). Drop stale video first. |
| **Camera** | On once connected for video calls ([V051](#v051--voice-or-video-answer-video-calls-start-with-the-camera-on); was off on join, V009). Adaptation `camera_user_wants` follows `IsCameraEnabled()`. Missing encoder/decoder must not tear down voice ([V019](#v019--unified-call-media-shape-voicevideo-entry-only)). |
| **IDR** | Encoder `force_keyframe` on start / SoftMigrate send-swap / inbound `call_video_refresh`. Periodic IDR remains a backstop. |
| **Group UI** | Expanded: one remote stage + local PiP. Immersive: per-peer tiles (cap concurrent HW decoders, e.g. 4). |
| **Non-goals** | `video_hi`, screen share, recording, CallKit, libdatachannel, Linux soft-codec, N021 header change. |

**Updates:** [V026](#v026--libp2p-only-call-media-http--libp2p-networking) “video deferred” — video_lo is now in scope after voice-on-libp2p. [V024](#v024--adaptive-call-media-11-p2p-and-sfu-generic-relay-channels) single-layer mapping unchanged.

**Rationale:** Voice path, hop framing, and camera stack already exist. The gap is encrypted send/receive + hop audio-priority queues + per-stream decode — not a second media stack. Group video stays **one seal per AU** so camera uplink stays a single stream regardless of roster size.

**Cross-link:** [CALLS.md](../../docs/architecture/CALLS.md); [HOST_RECEIVE_POLICY.md](HOST_RECEIVE_POLICY.md); [PHASES.md](PHASES.md) **lv** (libp2p video).

---

## V035 — Scope-aware SoftMigrate hop pick

**Date:** 2026-09-14  
**Status:** Accepted (**implementing**) — **amended by [V054](#v054--one-hop-picker-durable-relays-first-for-the-group-sfu)**: a Node that is not the owner never picks  
**Decision:** SoftMigrate first-hop selection is **scope-aware** (N023 link → site → org), not PreferLocal-first with hop-hint recovery.

1. **Call hop scope** — From joined peers’ invite/accept `listen_multiaddrs` vs local advertise:
   - `Link` if every remote shares IPv4 /24 with local
   - `Site` if every remote is private-IPv4 and local is private (v1)
   - Else `Wide` (cross-net / unknown). **Empty remotes map or a remote with missing listen MAs → `Wide`** (fail closed toward public hop).
2. **First hop** (`SelectCallMediaHop`):
   - `Link` + durable Node + local advertise MA + **LAN reachability confirmed** (Amp connected / mDNS) → PreferLocal first
   - `Site` → **never** PreferLocal (different private subnets cannot dial PreferLocal MA)
   - Unconfirmed `Link` (same-/24 alone — common CGNAT/home collision) → treat PreferLocal as disallowed; pick org/directory public MA
   - `Wide` → **never** PreferLocal with a private advertise MA; pick first dialable OrgSeed / DirectoryNode / DhtDiscovered with non-private MA
   - PreferLocal on `Wide` only when local advertise MA is non-private
   - Contact hops remain V030-gated (`media_relay` ad)
3. **Fan-out** — PreferLocal `CallSfuAttach` with RFC1918 MA only when hop is PreferLocal **and** Link is LAN-confirmed. Never put RFC1918 PreferLocal MA on `CallSfuAttach` for Wide/unconfirmed calls.
4. **Migration FSM** (per `call_id` on owner Topology):
   - `Idle` → `Attaching(hop)` → `Attached(hop)`
   - Same hop → re-fan-out only (no Detach)
   - At most one SoftMigrate in flight; further hop-hints coalesce to `pending_hop_prefer_` and flush once
   - `migrate_generation_` bumps on Leave/teardown — not on every hop-hint
5. **Guest path** — Private hop MA only when same /24, local is private-only, **and** hop peer is LAN-confirmed; else fail-fast `call_sfu_attach_failed`. Ignore inbound attach/refuse for non-active `call_id`. Hop-hint is a rare re-pick after one attach failure to the *planned* hop, not the primary WAN path.

**Supersedes / amends:** V028§3 PreferLocal-first ranking; V029 hop-hint as primary recovery (hints remain under FSM as rare re-pick). Keeps V021 owner pick, V025 no 1:1 auto-SFU, V027/V029 no phone PreferLocal host, V030 caps filter.

**Rationale:** Cross-net dogfood PreferLocal-prepended private LAN MA into `CallSfuAttach` → guest timeout → hop-hint SoftMigrate gen stampede / stuck Connecting. Same RFC1918 /24 across different LANs falsely inferred Link — PreferLocal requires Amp/mDNS confirmation. Scope-aware first pick + idempotent migration matches [RELAY_SCOPE.md](../p2p-mesh/RELAY_SCOPE.md).

**Cross-link:** [CALLS.md](../../docs/architecture/CALLS.md); V021–V030; mesh N023.

---

## V036 — MediaSeat / exclusive media epoch

**Date:** 2026-09-14
**Status:** Accepted (**Phase 3 landed**)
**Decision:** One process-wide **MediaSeat** owns the exclusive bind between `call_id` and call media (engine + path). Signaling (lifecycle / session / roster) stays separate.

| API | Meaning |
|-----|---------|
| `Acquire(call_id)` | Exclusive bind. Releases any other bound call first. Returns a token (`epoch` + `call_id`). MediaState → `Connecting`. |
| `Release(call_id \| token)` | Ordered teardown: topology Detach / `OnMediaStopped`, then engine `Stop` (UI). Clears bind → `Idle`. Stale token → no-op. |
| `NoteStart(call_id)` | Confirms StartSfu under the bind; bumps epoch so in-flight `Release` cannot kill the new session. Stays `Connecting` until `NoteLive`. |
| `NotePath(Direct \| Hop)` | SoftMigrate marks hop without `Release` (capture stays up). |
| `NoteLive(call_id)` | Duplex ready — chrome **Connected** gate. |
| `NoteFailed(call_id)` | Connect/attach failure for chrome. |
| `BeginAttach` / `EndAttach*` | Single in-flight SFU attach (same hop coalesce; other hop defer). |
| `MatchesToken` / `AllowsPathOp` | Strict epoch match vs path-op bind (survives NoteStart epoch bump). |
| `IsBound(call_id)` / `IsLive(call_id)` / `State()` | Topology gates + dual-FSM chrome snapshot. |

**Rules:**

1. SoftMigrate = **path replace under the same token** (`NotePath(Hop)` + `ReleaseDirect`) — never seat `Release` (that would Stop capture).
2. Leave / Ended session / Accept leftover purge → seat `Release` only (no parallel Stop policy outside the seat).
3. `CallSfuAttach` / SoftMigrate / StartSfu stale work is keyed by seat epoch (absorbs ad-hoc `MediaSessionGeneration` races).
4. **Chrome (Phase 2):** Connected only from **(signaling joined × media Live)**. `ReleaseDirect` → `DirectConnected` advances lifecycle `InCall` but must **not** alone paint Connected; `NoteLive` is required (direct stream up or hop attach complete). Reconnecting while Live comes from media health, not demoting seat to Connecting.
5. **Attach flight (Phase 2):** at most one hop AcceptAndAttach under the seat; parallel `CallSfuAttach` coalesces or defers.
6. **Path demotion (Phase 3):** `CallDirectPath` / `CallHopPath` façades over Bridge / Topology; path Start/ReleaseTransport/CompleteAttach require `AllowsPathOp(token)`. CSM is **signaling-only** for duplex start/stop (`ScheduleStart` / `seat.Release`) — does not call `StopMeshMedia` when a seat is wired.

**Dogfood drivers:** End left SFU capture running → next call Connected/reconnecting with zombie RX; Accept async Stop raced `StartSfu` → both sides Calling; topology vetoed new `CallSfuAttach` via leftover engine `ActiveCallId`; JoinedLocal + leftover TX with no attach → sticky Calling; `ReleaseDirect` promoted Connected without duplex.

**Phase 1:** `CallMediaSeat` + wire Stop/Start/active gates; keep `CallMediaBridge` / `CallTopologyController` names as Direct/Hop path implementations.
**Phase 2:** dual-FSM chrome snapshot + seat-owned attach flight.
**Phase 3:** thin Path facades (token-gated) + CSM signaling-only for duplex start/stop.

**Rationale:** Topology, Bridge, Lifecycle, and disk `Active` rows each held a partial “who owns media?” clock. An exclusive seat makes begin/end and SoftMigrate races structural rather than heuristic.

**Cross-link:** [CALLS.md](../../docs/architecture/CALLS.md); V021 SoftMigrate; V026 Amp media; V035 scope-aware hop.

---

## V037 — CallLifecycle State + Status (one planner armed)

**Date:** 2026-09-14
**Status:** Accepted (phased)
**Decision:** Evolve **`CallLifecycle`** into a hierarchical FSM: **`CallPhase` = State** (ring/accept/chrome shell) and **`CallMediaStatus` = Status** (which media planner may run). At most one planner is **armed** per `(phase, status)`. Seat bind/epoch ([V036](DECISIONS.md#v036--mediaseat--exclusive-media-epoch)) remains the exclusive media resource lock; Status is the **planner arming** authority (supersedes informal dual-FSM chrome wording where Status and seat Live diverge).

### Status (under Calling-like phases / InCall)

| Status | Armed | Allowed |
|--------|-------|---------|
| `None` | — | Idle / Ringing / Accepting |
| `Deciding` | Lifecycle | Sync N/hint; choose next status; bump `media_cancel_gen` |
| `DirectConnecting` | Bridge | 1:1 reach / Connect / StartSfu |
| `HopWaiting` | Topology | WaitForAttach; reject ScheduleStart |
| `HopAttaching` | Topology | AcceptAndAttach / StartSfu(hop) |
| `DirectLive` / `HopLive` | Bridge / Topology | Health; chrome Connected |
| `Migrating` | Topology | SoftMigrate sequence; Bridge must not ScheduleStart |
| `DegradedTxOnly` | Bridge | TX-only escalate; chrome not Connected |
| `Failed` | — | Retry / Leave |

**Calling-like phases** (planner arming aliases until enum rename): `JoinedLocal`, `MediaPending`, `MediaConnecting`, plus `OutboundCalling` when media has started.

### Invariants

1. `ScheduleStartDirectMedia` / Bridge BeginSession only when Status arms Bridge (`DirectConnecting`, `DegradedTxOnly`).
2. `OnInboundSfuAttach` / SoftMigrate start / CompleteAttach `StartSfu` only when Status arms Topology (`HopWaiting`, `HopAttaching`, `Migrating`).
3. Entering `Deciding` or Leave bumps **`media_cancel_gen`**; late AcceptAndAttach must match gen + Status before StartSfu.
4. Chrome **Connected** only for `InCall` + (`DirectLive` | `HopLive`) — not TX-only, not StartSfu alone.
5. SoftMigrate is **`Migrating`** (exclusive), not concurrent Bridge+Topology.

### Phases

| Phase | Deliverable |
|-------|-------------|
| 0 | `CallMediaStatus` + cancel gen on Lifecycle; log `phase+status` |
| 1 | Illegal-op gates on ScheduleStart / inbound attach / CompleteAttach |
| 2 | Live/Failed ownership + chrome from Status |
| 3 | SoftMigrate → `Migrating` |
| 4 | Docs: Calling alias; cancel-gen ownership; race list |

**Rationale:** Dogfood (brief hop audio then “direct” silence) came from Direct and Hop both armed after Accept chose P2P. One Status arming switch makes late hop StartSfu structurally illegal.

**Cross-link:** [CALLS.md](../../docs/architecture/CALLS.md); V036 MediaSeat; V021 SoftMigrate.

---

## V038 — N=2 circuit for NAT; SoftMigrate reserved for N≥3

**Date:** 2026-09-14  
**Status:** Accepted  
**Decision:** Lock the Amp call-media rewrite payoff path for undialable peers. **Circuit** and **`media_relay` SoftMigrate** are different layers — do not use SoftMigrate as 1:1 NAT recovery.

| Joined N | Media path | NAT / undialable |
|----------|------------|------------------|
| **2** | Prefer **direct** Amp call-media (`/pp-browser/realtime/1.0.0`) | **publish → punch → circuit-carried nested Session** (A024); never auto SoftMigrate / `media_relay` attach for NAT alone |
| **≥3** | SoftMigrate → blind **`media_relay`** star (V021) | Circuit may still be used underneath to *reach* the hop PeerId |
| **N drops to 2** | **Stay on SFU** until hangup (v1) | Avoid P2P↔SFU flip-flop (V021); monotonic group rules in [V050](#v050--group-call-topology-11-first-planned-hop-monotonic) |

### Normative rules

1. **Circuit enables PeerId dial** (opaque tunnel / nested carrier). Media remains A↔B E2E call-media under the call media key.
2. **`media_relay` changes topology** (blind fan-out among joined peers). It is the multiparty SFU path, not the default 1:1 NAT fix.
3. **Dialable ≠ duplex.** TX-only after DirectConnected escalates via **circuit Ensure** + re-`BeginSession` (once per call) — not SoftMigrate.
4. **V037 Status** arms Bridge for Direct* / `DegradedTxOnly`; Topology for Hop* / `Migrating`. Inbound `CallSfuAttach` must not `StartSfu` while Status is Direct*.
5. **`CallMediaEngine::StartSfu`** means start capture + duplex send fn for **both** 1:1 and hop — not “join SFU” alone (document-only; no rename campaign).

**Rationale:** SoftMigrate-for-NAT mixed dialability with group topology, imported quote/attach/WaitForAttach UX onto plain 1:1, and misfired when no hop existed (V025). V026 already pointed undialable 1:1 at mesh hop/circuit; this ADR freezes that as the rewrite payoff requirement and bans reopening SoftMigrate-for-1:1 without a new ADR.

**Alternatives:** Always SoftMigrate 1:1 to `media_relay` when undialable (rejected — false group path); revive WebRTC/ICE for NAT (rejected — V026 one peer stack).

**Cross-link:** [V025](#v025--no-auto-sfu-for-11-ice-fail-retry-on-p2p); [V026](#v026--libp2p-only-call-media-http--libp2p-networking); [V037](#v037--calllifecycle-state--status-one-planner-armed); [L4_PROTOCOL_KINDS.md](../../docs/contracts/L4_PROTOCOL_KINDS.md) (NAT → circuit; call over NAT → nested realtime); [CALL_MEDIA_CIRCUIT.md](../adp/CALL_MEDIA_CIRCUIT.md); [CALLS.md](../../docs/architecture/CALLS.md); phase [rd](PHASES.md#rd--amp-call-media-rewrite-debt-v038).

---

## V039 — Call Direct/Hop planner machines

**Date:** 2026-09-14  
**Status:** Accepted (phased)  
**Decision:** Layer **Apply-based planner machines** under `CallLifecycle` Status arming. Product chrome stays Lifecycle; N=2 media path is the **Direct planner** (today `CallMediaBridge`); N≥3 SoftMigrate/attach is the **Hop planner** (today `CallTopologyController`). Transport duplex/attach SMs remain under V033 / N026. No class rename campaign.

### Layering

| Layer | Owner | Role |
|-------|--------|------|
| Product State+Status | `CallLifecycle` | Phase chrome; Status arms one planner (V037) |
| Direct planner | `CallMediaBridge` + [`CallDirectPlannerLogic`](../../src/lib/calls/CallDirectPlannerLogic.h) | Schedule / key-wait / Connect / TX-only circuit / Release |
| Hop planner | `CallTopologyController` + [`CallHopPlannerLogic`](../../src/lib/calls/CallHopPlannerLogic.h) | WaitForAttach / SoftMigrate / inbound CallSfuAttach |
| Transport | `CallMediaDirectService` / media_relay attach SM | Stream hello/duplex / AcceptAndAttach |

### Invariants

1. Events in, effects out (`Apply`); illegal events ignored + logged — never assert on mesh reorder.
2. At most one planner armed (`CallMediaStatus`).
3. Cross-planner cancel uses Lifecycle `media_cancel_gen`; each planner keeps attempt-local gens (`connect_generation_`, `migrate_generation_`).
4. SoftMigrate is Hop `SoftMigrateRequested` → Status `Migrating` — never a Bridge side flag / 1:1 NAT path (V038).
5. Planner `Apply` product callbacks run on **UI** (PostUIFront); transport stays MeshPump / MeshControl.
6. Failed planner reports Lifecycle `ConnectFailedEvt` / Status `Failed` once; do not stick in Failed.
7. Primary control path is events + SM-owned timers — UI-tick `Poll*` is backstop only after timers land.

### Event catalogs (normative names)

**Direct:** `ScheduleOfferer`, `ScheduleAnswerer`, `KeyReady`, `KeyTimeout`, `ConnectSucceeded`, `ConnectFailed`, `TxOnlyGraceExpired`, `CircuitEscalated`, `ReleaseTransport`, `Stop`.

**Hop:** `LocalAcceptN3`, `RemoteAcceptN3`, `SfuAttachInbound`, `SoftMigrateRequested`, `AttachSucceeded`, `AttachFailed`, `AttachWaitExpired`, `HopRefuse`, `Stop`.

### Phases

| Phase | Deliverable |
|-------|-------------|
| pm0 | This ADR + SESSION_MACHINES planner section + PHASES `pm` |
| pm1 | Direct `Apply` strangler + pure logic gtests |
| pm2 | Hop `Apply` strangler + SoftMigrate-as-event |
| pm3 | SM timers replace PollMeshConnectHealth / PollPendingSfuAttach primary path |
| pm4 | Lifecycle/CSM thin Accept media router; CALLS race homes → planner phases |

**Rationale:** Hybrid callback + Status gates + UI polls caused dogfood races (stale hop StartSfu, Kick thrash, SoftMigrate-on-1:1). Layered FSMs with epoch cancel match Amp/NAT/glare/SoftMigrate without a mega-SM.

**Alternatives:** Single mega event bus (rejected — Leave vs late Connect); rename Bridge→DirectPlanner campaign (rejected — noise); SoftMigrate-for-NAT (rejected — V038).

**Cross-link:** [V033](#v033--transport-session-machines-not-host-wide-inbound-sm); [V037](#v037--calllifecycle-state--status-one-planner-armed); [V038](#v038--n2-circuit-for-nat-softmigrate-reserved-for-n3); [SESSION_MACHINES.md](SESSION_MACHINES.md#planner-machines-v039); [CALLS.md](../../docs/architecture/CALLS.md); phase [pm](PHASES.md#pm--call-planner-machines-v039).

---

## V040 — CallMediaPlane / CallStack ownership collapse

**Date:** 2026-09-17  
**Status:** Accepted — outcomes superseded by [CALLS.md](../../docs/architecture/CALLS.md) (ConversationsHub / CallStack + file map)  
**Decision:** `CallStack` is a **phase assembler** only. Co-lived mesh-media objects move under **`CallMediaPlane`**. N025 listen *desire* lives solely on `CallLifecycle` (no duplicate stack bool).

### Ownership

| Owner | Owns |
|-------|------|
| **CallStack** | `CallStackDeps`; profile stores (`CallSessionStore`, `CallMediaKeyStore`, `CallMediaEngine`); `CallSessionManager`; `CallLifecycle`; `CallMediaSeat`; `unique_ptr<CallMediaPlane>`; phase hooks (`InitializeStores` / `BuildSessions` / mesh start-stop / `Shutdown`) |
| **CallMediaPlane** | Amp call-media transport; `PeerSessionDialRegistry`; `AmpMediaRelayClient`; `AmpCircuitHopReach`; `CallMediaBridge` (+ bound-CSM pointer); test transport/dial overrides; dial book (peer listen multiaddrs + LAN-confirmed PeerIds); `Wire` / reach / warm-bootstrap helpers |

### Rules

1. Hub / `CallUiBackend` / Application keep calling **`CallStack::*`**; stack thin-forwards to the plane where needed.
2. Do **not** recreate dial registry / bridge mid-call on N025 listen sync — rebuild bridge only when `CallSessionManager*` changes.
3. Listen desire: `CallLifecycle::WantEphemeralListen` only; stack callback only runs Hub `sync_mobile_ephemeral_listen`.
4. Seat stays on CallStack (not inside CSM) in this ADR.
5. Hub still owns mesh admission, LAN mDNS note glue, N025 listen *execution*.

### Phases

| Phase | Deliverable |
|-------|-------------|
| cs0 | This ADR + PHASES `cs`; drop `ephemeral_listen_desired_` |
| cs1 | `CallMediaPlane` extract (behavior-preserving) |
| cs2 | CALLS.md ownership promote; trim redundant stack helpers |

**Rationale:** CallStack accumulated sibling unique_ptrs and wiring that belong with mesh media lifetime, not signaling/lifecycle assembly.

**Alternatives:** Fat Bridge owning dial/relay (rejected — Bridge is Direct planner); Seat inside CSM now (deferred — couples signaling to media epoch).

**Cross-link:** [CALLS.md](../../docs/architecture/CALLS.md); phase [cs](PHASES.md#cs--callstack-ownership-collapse-callmediaplane); [V036](#v036--mediaseat--exclusive-media-epoch); [V037](#v037--calllifecycle-state--status-one-planner-armed).

---

## V041 — CallLifecycle signaling ports / Stack composition root

**Date:** 2026-09-17  
**Status:** Accepted — outcomes superseded by [CALLS.md](../../docs/architecture/CALLS.md) (composition-root table)  
**Decision:** `CallLifecycle` must not hold a standing `CallSessionManager*`. Stack installs **`CallLifecycleSignalingPorts`**. CallStack remains the sole sibling composition root (peers use ports / bind-args / Set* facets).

### Ports

| Port | Maps to |
|------|---------|
| `accept_invite` | `CallSessionManager::AcceptInvite` |
| `decline_invite` | `DeclineInvite` |
| `leave_call` | `LeaveCall` |
| `retry_p2p_media` | `RetryP2pMedia` |
| `kick_answerer_direct_media` | `KickAnswererDirectMediaIfArmed` |
| `media_active_for_call` | engine active + `ActiveCallId` match |

Async workers **copy** `std::function`s into lambdas; `ClearBinding` bumps `async_epoch_` and clears ports (same UAF rules as before).

### Composition root (normative summary)

| Piece | Standing ptrs to siblings | How wired |
|-------|---------------------------|-----------|
| CallStack | owns all | Bind*/Set*/deps |
| CallLifecycle | none to CSM | SignallingPorts from Stack |
| CallMediaSeat | none | teardown hooks from Stack |
| CallMediaPlane | none to CSM/seat/life | BindBridge args + deps callbacks |
| CallSessionManager | stores (ctor); lifecycle/bridge/seat as **installed facets** | Set* from Stack |

### Phases

| Phase | Deliverable |
|-------|-------------|
| ci0 | This ADR + PHASES `ci` |
| ci1 | Ports + BindSignalingPorts |
| ci2 | BindSeatTeardown on Stack |
| ci3 | CALLS.md composition table |

**Rationale:** Continues V040 — independence via stack wiring, not peer live-refs.

**Alternatives:** Keep `Bind(CallSessionManager*)` (rejected — concrete sibling edge); Seat inside CSM (still deferred).

**Cross-link:** [V040](#v040--callmediaplane--callstack-ownership-collapse); [V037](#v037--calllifecycle-state--status-one-planner-armed); [CALLS.md](../../docs/architecture/CALLS.md); phase [ci](PHASES.md#ci--callstack-composition-independence-lifecycle-ports).

---

## V042 — CallDirectMediaPorts / CSM without CallMediaBridge*

**Date:** 2026-09-17  
**Status:** Accepted — outcomes superseded by [CALLS.md](../../docs/architecture/CALLS.md) (composition-root table); the "no standing pointer to an owned child" rule withdrawn by [V055](#v055--call-model-first-one-owner-per-fact-calls-down--events-up-one-media-call-per-device)  
**Decision:** `CallSessionManager` must not hold a standing `CallMediaBridge*`. Stack installs **`CallDirectMediaPorts`** via private `CallStack::MakeDirectMediaPorts()` (wraps `CallDirectPath` + bridge ops). Port struct lives on the consumer header (`CallSessionManager.h`).

### Ports (representative)

ScheduleStart / Retry / MediaAttempted / connect-fail health / NotePeerIdRelayMapping / StopMeshMedia (no-seat fallback) / ReleaseDirectTransport / OnMediaKeyReady / MediaPathKind.

### Rules

1. `BindMediaProducts` sets ports after `BindBridge`; mesh stop clears ports with `{}`.
2. Seat / Lifecycle sibling facets removed in **V043** (`CallMediaSeatPorts` / `CallSessionLifecyclePorts`).
3. Behavior-preserving — same SoftMigrate / Kick / Accept KeyReady paths.

**Rationale:** Same independence pattern as V041 Lifecycle ports; Direct planner stays on the plane.

**Cross-link:** [V041](#v041--calllifecycle-signaling-ports--stack-composition-root); [V036](#v036--mediaseat--exclusive-media-epoch); phase [dm](PHASES.md#dm--csm-direct-media-ports-no-callmediabridge).

---

## V043 — CallSessionLifecyclePorts + CallMediaSeatPorts

**Date:** 2026-09-17  
**Status:** Accepted — outcomes superseded by [CALLS.md](../../docs/architecture/CALLS.md) (composition-root table); amended by [V055](#v055--call-model-first-one-owner-per-fact-calls-down--events-up-one-media-call-per-device) (owners hold what they own; owned parts report events)  
**Decision:** `CallSessionManager` must not hold standing `CallLifecycle*` or `CallMediaSeat*` sibling facets. Stack installs **`CallSessionLifecyclePorts`** and **`CallMediaSeatPorts`**. Owned child `CallTopologyController` still receives seat/lifecycle via **`WireTopologySeat` / `WireTopologyLifecycle`** (composition, not peer live-refs).

### Lifecycle ports (representative)

`allows_direct_path` / status+armed names for logs / `set_direct_connecting` / accepting+active call ids / `apply_remote_ended` / `is_outbound_calling`.

### Seat ports

`release(call_id)` / `bind_hop_for_attach(call_id)` (closes over topology + seat via `CallSessionManager::MakeSeatPorts`). Port structs live on `CallSessionManager.h`; Stack installs Lifecycle ports via private `MakeSessionLifecyclePorts()`.

### Rules

1. Stack installs ports after CSM exists; mesh stop / reset clears ports with `{}` and wires topology null.
2. Topology remains a CSM-owned child — `WireTopology*` is allowed; Bridge still gets seat/lifecycle from `BindBridge`.
3. Behavior-preserving Accept / Kick / Sweep / StopMedia / hop bind.
4. **Do not** split `CallSessionManager` across more `.cpp` files for size — [AGENTS.md](../../AGENTS.md#conventions); inbound arms stay in `CallSessionManager.cpp`.

**Rationale:** Completes V041/V042 independence for the remaining CSM sibling facets.

**Cross-link:** [V042](#v042--calldirectmediaports--csm-without-callmediabridge); [V041](#v041--calllifecycle-signaling-ports--stack-composition-root); phase [sl](PHASES.md#sl--csm-seat--lifecycle-ports-no-sibling-facets).

---

## V044 — CallSessionWorkflow (durable session/roster)

**Date:** 2026-09-17  
**Status:** Accepted — outcomes superseded by [CALLS.md](../../docs/architecture/CALLS.md)  
**Decision:** Extract durable session / roster / invite-leave orchestration from `CallSessionManager` into CSM-owned **`CallSessionWorkflow`**. Not a second chrome Lifecycle — `CallLifecycle` remains the only local UX/Status machine (V037). Pure transitions stay in `CallSessionLogic`.

### Pattern

Mirror `BroadcastSessionCoordinator` (since removed — media-client-layers l6): Workflow holds store refs; side effects via **`HostPorts`** filled by CSM (`BindWorkflowHostPorts`). Hub façade methods on CSM remain thin delegates.

### Owns on Workflow

Start/Invite/Accept/Decline/Leave/End, inbound `HandleInbound*`, Sweep/Abandon, media-key rotate-on-leave, initiation pending charge / answerer-kick memory.

### Stays on CSM

Topology/MediaHost, dial-book maps, delivery, port install, device mute/camera, chrome pass-throughs, `Broadcast()`.

**Non-goals:** Parallel `Apply(SessionEvent)` chrome SM; splitting Workflow across `.cpp` files.

**Cross-link:** [V043](#v043--callsessionlifecycleports--callmediaseatports); phase [sw](PHASES.md#sw--callsessionworkflow-extract).

---

## V045 — CallSessionWorkflow hygiene (wire-first + query dedupe)

**Date:** 2026-09-17  
**Status:** Accepted — outcomes superseded by [CALLS.md](../../docs/architecture/CALLS.md)  
**Decision:** After V044 extract, fix durable-session footguns without expanding HostAdapters / peer-reach book merge.

### Rules

1. **Wire before durable commit** for Invite / Accept / Decline: encode+`send_direct` success precedes Upsert Joined/Ringing/pending (and planner arm / MarkOffered). Failed send must not leave Joined or SoftMigrate half-started. B-CONFLICT superseded Accept still LeaveCall after wire Accept when chrome moved on.
2. **Local Decline** ends the durable session like Sweep expire (`EndCallLocal`), clears sticky Accept charge / answerer-kick memory; Lifecycle still owns click → Idle.
3. **Single query home:** `ActiveLocalCall` / `TopPendingInvite` live on Workflow; CSM thin-forwards. `TopPendingInvite` sweeps expired first (same gate as StartCall / ListPendingInvites).
4. **`PeekPendingAnswererKick`** (rename; does not clear) + null-guards on optional `HostPorts` before invoke.

**Non-goals:** Peer dial-book collapse into plane; Host adapter rewrite; transactional multi-invite StartCall rollback.

**Cross-link:** [V044](#v044--callsessionworkflow-durable-sessionroster); phase [wh](PHASES.md#wh--callsessionworkflow-hygiene).

---

## V046 — CallTopologyController independence

**Date:** 2026-09-17  
**Status:** Accepted — outcomes superseded by [CALLS.md](../../docs/architecture/CALLS.md)  
**Decision:** Apply the CSM composition-independence arc to **`CallTopologyController`**: cluster SoftMigrate/attach race state, replace virtual **`CallTopologyHost`** and raw Lifecycle/Seat facets with ports, then extract **`CallHopMigrateWorkflow`** owned by Topology. Topology remains the Hop planner façade (`Apply` / public On*).

### Sequence

1. **State clusters** — nested PODs: `SoftMigrateFlight`, `AttachWait`, `InboundAttachGate`, `GuestSfuSession`, `PublisherStreams`, `SfuSurface`.
2. **HostPorts** — drop virtual `CallTopologyHost` + CSM dual-inheritance; CSM fills lambdas.
3. **Lifecycle / Seat ports** — `CallTopologyLifecyclePorts` / `CallTopologySeatPorts` (Topology’s fuller seat surface; not CSM’s thinner `CallMediaSeatPorts`); Stack installs.
4. **`CallHopMigrateWorkflow`** — SoftMigrate async + attach completion / guest reattach; Topology owns the member.

### Rules

1. No same-class multi-`.cpp` splits ([AGENTS.md](../../AGENTS.md)).
2. Behavior-preserving SoftMigrate / attach races (port null-guards only).
3. Pure who-picks stay in `SoftMigrateLogic` / `CallHopAttachLogic` / `CallHopPlannerLogic`.
4. Do not start Workflow extract until Host + Lifecycle/Seat ports exist.

**Non-goals:** Peer dial-book merge; `CallMediaHost` rewrite; Bridge Lifecycle/Seat ports in this ADR.

**Cross-link:** [V043](#v043--callsessionlifecycleports--callmediaseatports); [V044](#v044--callsessionworkflow-durable-sessionroster); phase [tp](PHASES.md#tp--calltopologycontroller-independence-v046).

---

## V047 — CallHopMigrateWorkflow owns clusters (no friend)

**Date:** 2026-09-17  
**Status:** Superseded by [V057](#v057--the-calls-media-is-the-paths-only-way-to-the-engine-parts-report-events) 6 (2026-11-02): the topology and the migrate workflow are one `CallHopPath` again — the split had cut one state in two and joined it through three port structs and a TopologyOps bundle.  
**Decision:** Finish Topology ↔ SoftMigrate composition independence: **`CallHopMigrateWorkflow` owns** SoftMigrate/attach race clusters and takes **Host / Lifecycle / Seat ports + TopologyOps**. Drop **`friend class CallHopMigrateWorkflow`** and all private `topo_` field poke. Topology remains the Hop planner façade; it holds **references** into Workflow-owned clusters for local control paths and binds Ops/ports at construction / `Set*`.

### Rules

1. Shared types: `CallTopologyHostPorts`, `CallTopologyMediaRelayDeps` (no circular Workflow↔Topology headers for nested ports).
2. TopologyOps covers Apply / rank / fan-out / attach-wait helpers that stay on Topology.
3. Behavior-preserving SoftMigrate / attach races (null-guards only).
4. No same-class multi-`.cpp` splits.

**Non-goals:** Peer dial-book merge; Bridge facet ports; collapsing Topology façade into Workflow.

**Cross-link:** [V046](#v046--calltopologycontroller-independence); phase [hm](PHASES.md#hm--callhopmigrateworkflow-no-friend-v047).

---

## V048 — Composition vocabulary (no upward concepts)

**Date:** 2026-09-18  
**Status:** Accepted — project guideline; first code follow-up in [PHASES.md](PHASES.md#ha--hop-arming-vocabulary-v048). Amended by [V055](#v055--call-model-first-one-owner-per-fact-calls-down--events-up-one-media-call-per-device): owned parts report to their owner as events, not through port bags; the vocabulary rule stands  
**Decision:** Adopt a **repo-wide** composition rule: lower peers must not embed **codes, calls, or concepts** from higher peers. Ports that smuggle a sibling’s domain model (enums, chrome status writers) are upward coupling even when raw pointers are gone. Canonical write-up: [COMPOSITION_VOCABULARY.md](../../docs/architecture/COMPOSITION_VOCABULARY.md).

Ownership stays under composition roots (`Application`, `CallStack`, …). **Dependency of meaning** points downward or sideways via narrow ports that speak the **consumer’s needs**; the root **projects** outcomes upward.

### Rules

1. Design ports from the lower peer’s POV (“what do I need / report?”), not from the higher peer’s type sheet.
2. Higher products observe lower progress; lower products do not write higher chrome/policy enums.
3. Shared neutral contracts may live in `common/`; higher-owned phase/Status types must not appear in lower headers.
4. Applies beyond calls (mesh, UI↔functional, feature peers) — same litmus as [COMPOSITION_VOCABULARY.md](../../docs/architecture/COMPOSITION_VOCABULARY.md).

### First application (calls)

`CallTopologyController` speaks hop needs via **`CallHopArmingPorts`** (struct on Topology header). Owned **`CallHopMigrateWorkflow`** speaks migrate/attach needs via **`CallHopMigrateHostPorts`** / **`CallHopMigrateArmingPorts`** / **`CallHopMigrateSeatPorts`** (Topology projects). `CallMediaBridge` speaks Direct needs via **`CallDirectArmingPorts`** / **`CallDirectSeatPorts`**. **`CallDirectPath` / `CallHopPath`** take Ops only (no standing Bridge/Seat pointers). Stack / Topology private `Make*` adapters map → Lifecycle Status / `Apply` events — see [COMPOSITION_VOCABULARY.md § Port type ownership](../../docs/architecture/COMPOSITION_VOCABULARY.md#port-type-ownership).

Topology needs (example of the litmus): arming, cancel epoch, hop-native progress, seat bind — not `CallMediaStatus` / `CallPhase`.

### Non-goals (this ADR)

- Implementing every debt site in one pass (phase **ha** starts with Topology).
- Deepening ownership trees so Topology becomes a Lifecycle child.
- Moving hop SoftMigrate races into Lifecycle.

**Cross-link:** [COMPOSITION_VOCABULARY.md](../../docs/architecture/COMPOSITION_VOCABULARY.md); [OWNERSHIP.md](../../docs/architecture/OWNERSHIP.md); [V037](#v037--calllifecycle-state--status-one-planner-armed); [V039](#v039--call-directhop-planner-machines); [V046](#v046--calltopologycontroller-independence); [CALLS.md](../../docs/architecture/CALLS.md#calltopologycontroller-v046v047).

---

## V049 — Simultaneous dial on Accept (cross-NAT open)

**Date:** 2026-09-23  
**Status:** Accepted — addresses dogfood **B31** ([PR #214](https://github.com/people-post/pp-dude/pull/214))  
**Decision:** On call-media Connect, **both offerer and answerer dial immediately**. Within the dial budget, **re-attempt `EnsureAssociation`** after a short backoff when a miss (or ok-but-not-connected) leaves no Connected PeerLink. Do **not** wait a long offerer-only inbound grace before the first dial.

**Rationale:** Carrier IPv6 and home-router firewalls drop unsolicited inbound UDP. A flow works only after the inside host has sent to that remote IP:port. The previous policy (answerer dials once; offerer waits ~15 s then falls back) made **Mac → phone** succeed (phone opens the carrier hole; Mac dials into it) and **phone → Mac** fail (Mac dials into a closed hole and stops; windows barely overlap). Amp already elects one PeerLink under [A026](https://github.com/people-post/pp-cpp-amp/blob/main/docs/DECISIONS.md#a026--one-session-per-peerid-under-dual-dial-mesh-election); `CallMediaDirect` claims one stream — the old Critical-pool dual-hello deadlock is gone.

**Alternatives rejected:**
- Keep asymmetric grace (fails reverse direction under stateful NAT).
- Offerer-only dial (answerer never opens the carrier hole toward the Mac).
- Punch-only without simultaneous ADP dial (still needs B27 introducer registration).

**Implementation notes:** `CallMediaBridge::StartConnectSequence` dials both roles; miss path backs off ~1.5 s and clears `assoc_started` while budget remains (blocks circuit pivot during backoff). Extra wait after direct exhaustion renamed `kPeerDialOverlapMs` (shared, not offerer-only grace).

**Still open (not this ADR):** B30 CN-reachable relay / push (client poll fail-fast landed) — see [CROSS_NETWORK_B25_B31.md](CROSS_NETWORK_B25_B31.md). B26 reflexive IPv4, B27 circuit reserve/ServeDial + re-park, B28 RegisterEndpoints probing, and B29 H012 signaling punch are landed.

**Cross-link:** [A026](https://github.com/people-post/pp-cpp-amp/blob/main/docs/DECISIONS.md#a026--one-session-per-peerid-under-dual-dial-mesh-election); [HOLE_PUNCH.md](https://github.com/people-post/pp-cpp-mesh/blob/main/docs/projects/media-hop-reachability/HOLE_PUNCH.md); [SESSION_MACHINES.md](SESSION_MACHINES.md).

---

---

## V050 — Group call topology: 1:1 first, planned hop, monotonic

**Date:** 2026-09-28  
**Status:** Accepted — phase [gt](PHASES.md#gt--group-call-topology-v050) — **amended by [V054](#v054--one-hop-picker-durable-relays-first-for-the-group-sfu)** (who picks; hop order)  
**Decision:** One small rule set for calls with 3+ invitees. Topology only moves **up** (direct → hop, or hop → a hop that can serve a newcomer); it is never re-evaluated because someone left.

| When | Rule |
|------|------|
| `StartCall` (≥2 invitees) | The initiator picks a **planned hop** from the **invite list** (everyone it hopes will join, not only acceptors) with the usual policy — unknown / non-LAN invitees → Wide → public org seed. The planned hop rides each `CallInvite` as `planned_hop` (**not** `sfu_hint`, which keeps meaning "the call is already on this hop"). Nobody attaches yet. |
| Ringing | Invitees may probe the planned hop; `CallAccept` reports whether it is reachable plus the relays the invitee can reach. |
| First accept (2 joined) | **Direct 1:1** between initiator and acceptor (V038). Media planners arm on **joined** count on every side — ringing / invited rows never arm the hop planner. |
| Third join (≥3 joined) | SoftMigrate onto the planned hop — or, if an accept reported it unreachable, **one** adjustment to a relay nobody reported unreachable and the refusing participant positively reached (a hop still being probed is unknown and excludes nothing — invitees may accept before their probes finish). No such relay → keep the planned hop and refuse the joiner (`CallHopRefuse`). The initiator decides from the joiner's **CallAccept** (it carries the report), never from a CallRoster that happens to arrive first — for a joiner it invited itself (a CallAccept goes only to the inviter; a guest another member added reaches the initiator only as a roster, so that roster forms the group). The decision is made once per call: after the plan is kept or adjusted, later joins take the later-join path. |
| Later joins | Re-pick **only** when the current hop is **insufficient** for the newcomer: the hop is **full** (quote / attach refused for capacity) or the newcomer **cannot reach** it — both surface as the newcomer's attach failure, reported to the owner (`CallSfuAttachFailed`), so no separate wire reason is needed. The new hop must be one no member reported unreachable (their accept reports; a hop they never probed is unknown) and the newcomer can dial. Everyone moves — guests follow a `CallSfuAttach` for a different hop only from the owner (other members' attaches are publisher announces). One attempt per join (failing again on the hop the group moved to → refuse; without it the group ping-pongs between hops); failure → keep the hop, refuse the joiner. |
| Anyone leaves | No re-evaluation. N dropping to 2 stays on the hop until hangup (V038 row "N drops to 2"). Recovery from a hop **failure** (guest re-attach, re-pick) is not re-evaluation and stays. |
| Initiator leaves | The earliest-joined remaining participant becomes the hop owner for re-picks (`SoftMigrateLogic` initiator = earliest `joined_at` among Joined). Paid-hop ownership handover (confirmation dialog, prepaid window, renewal) is deferred to pricing [P004](../pricing/DECISIONS.md#p004--paid-hop-ownership-handover-deferred). |

**Invariants:** join stamps (`joined_at`) come from one clock — the inviter stamps each join, invites and `CallRoster` carry the stamps, and an invitee never stamps itself or the inviter from its own clock — so every side names the same next owner from its own rows; ties break by identity. Invites carry the full roster (every invitee, not a snapshot taken mid-loop) **and** planners arm on joined count — the two ship together. The first acceptor's path used to depend on invite order (it took the 1:1 path only because its invite omitted later invitees); fixing the roster alone would make it wait for a hop while the initiator dials it directly.

**Rationale:** Monotonic topology removes P2P↔SFU flip-flop and leave-driven races (V021). Deciding the planned hop from the invite list makes the pick independent of accept order and lets invitees check it before media depends on it; picking but not attaching avoids paying for a hop while phones ring. 1:1-first keeps the cheap direct path when only one invitee answers (V038: no hop-routed 1:1 for NAT).

**Alternatives rejected:** Go to the hop before any accept (a declined group becomes a hop-routed 1:1 for the whole call); pick only at the third join (accept-order dependent, no pre-check); re-evaluate on leave (flip-flop, more races); a second relay for an unreachable guest (multi-SFU non-goal).

**Cross-link:** [V021](#v021--blind-media-forwarder-11-p2p-soft-migrate-to-group-sfu) · [V022](#v022--media-relay-bandwidth--quote-no-surprise-payer-bills) · [V035](#v035--scope-aware-softmigrate-hop-pick) · [V038](#v038--n2-circuit-for-nat-softmigrate-reserved-for-n3); tests `call_group_stack_compose_test` (B-GROUP-CALL), hard-lab B-HARD-GROUP-CALL-NAT.

---

## V051 — Voice or video answer; video calls start with the camera on

**Date:** 2026-09-28  
**Status:** Accepted — PR #230 (supersedes V009's camera default)  
**Decision:** The caller picks **voice** or **video** when starting a call. A video ring offers **Answer as voice** besides Answer. A video call turns the local camera **on** once media connects (the user can turn it off); a voice call never does.

| Rule | Detail |
|------|--------|
| Voice answer on the wire | `call_accept.video_allowed: false` — written **only** for a voice answer to a video call. Missing field = unchanged (old peers, video answers). Never `true`: the field only **narrows**. |
| Who narrows | The callee narrows its own session. The caller narrows the call only when it was started from a **direct** thread (no `origin_group_id`) — keyed on the call's origin, not the live participant count, so a group-thread call with one invitee or a guest added before the accept lands cannot leave the two sides disagreeing. Ended sessions and relay replays never widen. |
| Auto camera | Stays pending (not dropped) while the camera button would be hidden (no encoder, or the path policy disallows video) — never on without a way to turn it off. The caller also waits while the callee is joined only through an implicit accept (B30, invite status `accepted_implicit`): the voice answer rides the real `call_accept`. |

**Rationale:** Matches the messengers users know (voice/video choice at both ends); a video call that starts with the camera off reads as broken. The narrowing field is additive and one-directional, so old peers keep today's behavior.

**Cross-link:** [V009](#v009--any-group-member-may-start-camera-off-by-default-on-join) · [V035](#v035--scope-aware-softmigrate-hop-pick) (`video_allowed`); tests `CallerNarrowsOnVoiceOnlyAccept`, `VoiceAnswerNarrowingFollowsTheCallOrigin`, `AnswerersHelloActsAsAcceptWhenTheRelayAcceptIsLate`.

## V052 — The call phase is a projection of the calls; intents live on the session manager

**Date:** 2026-09-29  
**Status:** Accepted — outcomes in [CALLS.md § Call lifecycle](../../docs/architecture/CALLS.md#call-lifecycle); supersedes the `CallLifecycle` class of [V037](#v037--calllifecycle-state--status-one-planner-armed) / [V041](#v041--calllifecycle-signaling-ports--stack-composition-root) / [V043](#v043--callsessionlifecycleports--callmediaseatports) (their State + Status rules stand)  
**Decision:** There is no separate phase machine. Each `LiveCall` carries its call state and its own media progress (Status, live since the last failure, waiting for the key); `LiveCall::Phase()` projects them to `CallPhase`, and the device shows the active call, else the ring. `CallSessionManager::Apply(event)` runs the user's clicks (accept / decline / leave / retry / resume, answerer kick) and moves the call's media progress on media events. CSM builds the path arming ports over `LiveCalls`; the stack publishes the projection, refreshes chrome and wakes N025 listen on changes.

| Rule | Detail |
|------|--------|
| One source | Phase, Status, the gates and the ring come from the calls; nothing mirrors them |
| Per call | A media event for a closed or unknown call changes nothing; the gates read the active call |
| Cancel generation | Bumped on a new path decision (`Deciding`) and on a call closing |
| Placed calls | `OutboundCalling` only until someone answers; then connecting / live like any joined call |

**Rationale:** The lifecycle duplicated what the workflow already tracked on `LiveCall` (accepting, joined, ended) and kept a second, drifting copy of the active / accepting call ids, synced through two port sets. Projecting removes the drift and the ports.

**Cross-link:** tests `CallLifecycleTest.*` (projection), `AcceptClickedDedupesWhileInFlight`, `ADuplicateResumeThatFailsLeavesTheResumedCallInCall`.

## V053 — Group calls behave like Teams / Signal: join while it lasts, stay when alone, removal ends your part

**Date:** 2026-10-22  
**Status:** Accepted (product owner: "same as Teams or Signal") — supersedes DESIGN.md rows 4 (late join: invite only) and the "no ambient Join" line for **group** calls; 1:1 calls are unchanged — **amended by [V062](#v062--guests-in-a-groups-call-labelled-brought-by-members-removed-by-owner-and-admins)** (accepted and implemented 2026-11-05): guests in a group's call are labelled, brought by members allowed to invite, and removable by the owner and admins  
**Decision:**

| Rule | Detail |
|------|--------|
| Join while it lasts | Anyone a group call was offered to — declined, missed (ring expired, app closed), or left — can join it while it goes on. The joiner sends `call_join_request {call_id}` to every participant it knows of; the earliest joiner still in the call answers with a fresh `CallInvite` (current roster, the hop in use, the media key) — the mid-call invite path — and the joiner accepts it without ringing. One answerer keeps two invites from racing; if none comes within half the 15 s wait, the request goes again with `any: true` and anyone in the call answers. Nobody answering within 15 s means the call is over. |
| Who may ask | The sender must hold a participant row for the call (it was offered to them); the call must be a group call (`origin_group_id`) this device is still in. Strangers and 1:1 calls: dropped, as before. |
| Stay when alone | In a group call the last one left stays in it ("waiting for others"); the call ends when the last participant leaves. After 2 min alone it leaves by itself (a call left running by mistake; 5 min until 2026-10-30, shortened by the product owner — long enough for a dropped phone to come back). Leaving with others still in no longer ends it for them. 1:1: the other side leaving ends the call, as before. |
| The end reaches everyone | The last participant's `call_ended` goes to everyone the call was offered to (declined / missed / left too), so no one keeps a Join for a call that is over. |
| Call = Join | The call button on a group whose call this device may join joins it instead of placing a second call; the button reads "Join" meanwhile. |
| One call per group | Two members calling the group at the same moment (each before the other's invite arrives): as two people calling each other — both keep the lower call id while their own call has nobody else in it; the other's starter answers it and drops its own, whose `call_ended` stops its ring everywhere. |
| Removal | Who is no longer in the group (removed, or left it) is no longer in its call. Each device in the call reads the group roster it already keeps: someone it saw in the group and no longer does is taken as gone (as a `call_leave`: the key rotates without them, V003); the device of the one removed leaves the call. Only members may ask to join or see Join. Nothing new on the wire: a removed device that never hears of its removal is still cut off by everyone else. |

**Rationale:** In a group, declining is "not now", not "never" — people drop out and back in. Ending a group call for the last person, and with it everyone's way back in, makes the call die the moment the second-to-last leaves. Removal is usually for a reason; keeping the removed person in the call (and its key) surprises the owner. The join handshake reuses the mid-call invite instead of letting a stale view of the call pick a media path: the answering participant knows the roster and the hop.

**Cross-link:** app lab `pp_app_lab.py` group scenarios; CALLS.md § Group calls.

---

## V054 — One hop picker; durable relays first for the group SFU

**Date:** 2026-10-25
**Status:** Accepted (**implemented**, [#385](https://github.com/people-post/pp-dude/issues/385)) — the current rule is [CALLS.md § Group call hop](../../docs/architecture/CALLS.md#group-call-hop--the-rule-now)
**Decision:**
1. **The owner is the only picker** (earliest-joined; V050). Every other member waits for its `CallSfuAttach`. Retired: a phone owner deferring its pick to "a durable media_relay Node" (a code rule from 2026-09-17, never recorded here) and a non-owner PreferLocal Node picking itself (an override V035 was implemented with).
2. **Participants suggest, the owner decides** — V050's planned hop, accept reports and attach-failure hints, unchanged.
3. **Durable relays first:** for the group SFU hop the owner ranks org seeds and directory / DHT `media_relay` nodes before contacts' nodes, whatever `prefer_contacts_for_routing` says; the owner's own Node on a LAN-confirmed `Link` stays first (V035).

**Rationale:** The deferral counted any listed media relay as a Node that would pick, but relays never pick; prod's seeds are listed in the directory, so a phone-owned group call never reached a hop (#385). Two pickers race. An SFU's upload grows with the square of the members, so a durable relay is the likely right host as a group grows; the old "short-term closed set" preference (V023) put a contact's home node first.

**Later:** a desktop Node in the call offers itself (first in its `reachable_hops`) for a small all-LAN call; load / RTT hints among durable relays.

**Alternatives rejected:** keep the deferral with a timeout (every phone-owned group call waits it out); let a Node host whenever it can (a second picker).

---

## V055 — Call model first: one owner per fact, calls down / events up, one media call per device

**Date:** 2026-11-02
**Status:** Accepted (Hongwei, 2026-11-02); decision 3 amended by [V056](#v056--device-level-and-call-level-the-media-paths-are-per-call-objects). Amends [V042](#v042--calldirectmediaports--csm-without-callmediabridge), [V043](#v043--callsessionlifecycleports--callmediaseatports) and, for owned parts, [V048](#v048--composition-vocabulary-no-upward-concepts); the rule is [COMPOSITION_VOCABULARY.md § Ports](../../docs/architecture/COMPOSITION_VOCABULARY.md#ports). Work: [PHASES § cm](PHASES.md#cm--call-model-v055).
**Context:** A survey of calls (2026-11-02) found the rules "hold no pointer to a sibling" (V042 / V043) and "ports in the consumer's vocabulary" (V048) were met by adding ports, not by deciding who owns what: about 200 `std::function`s across 20 port structs, plus a 12-virtual host and 14 callback members on the session manager; the same few session-manager effects reached through four or five port shapes; ports that loop back into their owner (topology → "leave call" → session manager → seat → topology). Meanwhile the same fact had many writers: the active call in about 8 places, the media path in 7, failure details in 4 classes, the session rows written by 5 classes; the seat kept a media state nobody read. The ports hid types but encapsulated nothing.
**Decision:**
1. **One owner per fact.** Each fact about a call has one writer; the rest read it or send that owner events. `LiveCall` owns call state, media status, path, failure and recovery reason (CALLS.md § Call state: one owner); the session workflow is the one writer of the session rows; the seat is the exclusive lock only.
2. **Calls down, events up.** An owner calls what it owns directly (it may hold it: V042's and V043's "no standing pointer" rule is withdrawn for owned children). An owned part reports to its owner as events on the owner's queue (`OwnerOutbox` / `CallSessionEvents`), never through a port bag that calls back into the owner. `std::function` ports stay at a capability's edges (the app, delivery, mesh) and between siblings that do not own each other. V048's vocabulary rule stands: what a part reports is in its own terms.
3. **One media call per device.** Calls may ring several at once; only one call has media. The active call's media runs in one per-call session object created when its media starts and destroyed when it stops, owning one path strategy at a time (direct or hop) behind one interface; only it touches the media engine. Path drivers keep no process-wide "current call".
4. **Narrow interfaces from below.** Calls takes role interfaces sized to what it uses (contacts it lists and finds, the local identity it reads, the transcript it writes a summary to, billing), not the lower capabilities' concrete stores; it uses delivery's and pricing's own APIs rather than repeating their logic; the app sees media through a read-only view, not the engine.
**Rationale:** Encapsulation comes from one writer per fact; the ports came from forbidding the pointer, not from deciding the owner. Events up remove the cycles and most callbacks; one media session per call removes the stale call-id fields and the duplicated 1:1 / group machinery.
**Consequence:** Phased refactor, one PR each (PHASES § cm): hygiene; narrow interfaces below; one owner per fact; the per-call media session with direct / hop strategies; a thin session manager; call concepts out of the layers below. Behaviour is kept except where a phase fixes a defect it finds; each phase is checked by the compose tests and the call lab scenarios.

## V056 — Device level and call level: the media paths are per-call objects

**Date:** 2026-11-02
**Status:** Accepted (Hongwei, 2026-11-02). Amends [V055](#v055--call-model-first-one-owner-per-fact-calls-down--events-up-one-media-call-per-device) decision 3; the model is [CALLS.md § Device level and call level](../../docs/architecture/CALLS.md#device-level-and-call-level). **Amended 2026-12-01** by [live-sessions LS002](../live-sessions/DECISIONS.md#ls002--the-single-writer-moves-with-the-state) (with V057 decision 6's split limit, superseded there): the device and call levels move to live's `LiveDevice` and `LiveSession`.
**Context:** V055 decision 3 had the per-call media session "created when its media starts and destroyed when it stops", with path strategies behind it. Read that way, the 1:1 bridge and the hop topology had to split into a long-lived service plus per-call state: a failed call stays open (its path must outlive its media), and an inbound 1:1 hello can arrive before the call's media starts. Both paths mixed device-level parts with about 20 (bridge) and six clusters (hop) of per-call fields, each with its own call id and "is this still my call" checks.
**Decision:**
1. **Two levels.** *Device level* — one of each, long-lived, never a "current call": the media engine and the seat (one call has media), the mesh services (connectivity / reach, relay client), the hop service (relay deps, hop ranking, hop planning — it runs before a call has media), a doorway for inbound call media (hands a hello to the call it names, holding it while that call is not there yet), and `LiveCalls`. A device-level part may hold a call id only as an index. *Call level* — one per open call, alive from admission to close: `LiveCall` (its facts) and the call's media session, which holds at most one path.
2. **The paths are whole per-call objects.** The 1:1 path (today's bridge) and the group path (today's topology + migrate workflow) are built for one call and know it; they report to their session (V055 events, the call implied). Direct → Hop is a hand-off, never back: the session holds both paths while the 1:1 leg keeps the link until the others are heard on the hop (#431), then releases the 1:1 leg. A call's paths share one flag, "the hop carries this call's media" (the hop path writes it, the 1:1 path reads it on transport I/O).
3. **The session lives with the call** (admission to close), not with its media: a failed, open call keeps its path for Retry and the peer's reconnect.
4. **Facts the paths kept about the call move to `LiveCall`** (media attempted, failed but open).
**Rationale:** The split service / per-call-state shape would keep two objects per path and a routing layer between them; per-call objects remove the current-call fields, the generation stamps and the call-id checks outright, and make the session the only thing that touches the engine.
**Consequence:** cm3 runs as: the inbound doorway and the facts onto `LiveCall` (cm3a); the bridge per call (cm3b); the hop path per call with a small device-level hop service (cm3c); the session holds one path behind one interface and the session manager's call-id routing goes (cm3d).

## V057 — The call's media is the paths' only way to the engine; parts report events

**Date:** 2026-11-02
**Status:** Accepted (Hongwei, 2026-11-02). Builds on [V055](#v055--call-model-first-one-owner-per-fact-calls-down--events-up-one-media-call-per-device) and [V056](#v056--device-level-and-call-level-the-media-paths-are-per-call-objects). Work: [PHASES § cn](PHASES.md#cn--call-model-second-pass-v057). **Amended 2026-12-01** by [live-sessions LS002](../live-sessions/DECISIONS.md#ls002--the-single-writer-moves-with-the-state): decision 6's split limit is superseded; the device and call levels move to live's `LiveDevice` and `LiveSession`.

**Context:** After cm0–cm5 the paths are per call and the session manager is a router over `CallDevice`, but the paths still read the engine directly (about 87 uses, 66 of them "does the engine run my call?" from its session id and packet mode), so each path guesses who holds the media — the "current call" back through the engine; one guard built that way (`media_active_mesh_for_call`) can never be true. `CallDevice` still builds about 118 `std::function` ports and a 13-method host for the parts, some looping back into their owner; three per-call screen facts (the activity line, the media error, the failed accept) sit on the device; inbound control is split between the router and the workflow; the group path's state is shared by reference between topology and the migrate workflow; and the names still say bridge / topology / P2P.

**Decision:**
1. **One engine handle per call.** `CallMedia` owns a `CallEngine` for its call and lends it to its paths: whether the engine runs this call and on which path (set by `CallMedia::StartEngine`, cleared on stop), and the data plane (inbound packets, drops, pressure, targets, health). Paths never read the engine's session id and never start or stop it; another call's leftover media is the device's to stop (the seat, `LiveCallMedia`).
2. **Parts report events.** Host and port callbacks that tell the owner something become events on the owner's queue (V055 2); what remains are queries and the capability edges.
3. **Per-call screen facts on `LiveCall`:** the activity line ("Switching media path…"), which the snapshot reads from the shown call. The two error values (`last_error`: a failed accept, "That call has ended"; the media error) are not call facts but one-shot notices the screen shows once — they outlive the call they came from — and stay the device's.
4. **Inbound call control is a table in the router:** each control type → who may send it → its handler (the workflow or the call's media). The sender gates are the edge's, the durable steps the workflow's.
5. **Names say what they are:** `CallDirectPath` / `CallHopPath`; no `P2p` prefixes.
6. **The group path is one object** (`CallHopPath`): the planner, the move to the hop, the attach and the guest reattach over one hop state it alone writes. Supersedes V047's split (the topology and the migrate workflow shared that state by reference and joined through three port structs and a TopologyOps bundle). Its hop media data plane — frames, keys, publisher streams, with their own state and threads — may become its own object (PHASES § cn6b).

**Rationale:** The engine handle makes "who carries this call's media" one fact with one writer, which is what the per-call model promised; events finish V055's "calls down, events up"; the rest are the owners V055 named but the code had not reached.

**Consequence:** Phased (PHASES § cn), one commit per step, compose tests and the call lab each time.

## V058 — Call control is live on the control lane; group calls ride the group's roster

**Date:** 2026-11-02
**Status:** Accepted (Hongwei, 2026-11-02). Work: [PHASES § cl](PHASES.md#cl--call-control-on-a-live-lane-v058).

**Context:** Call control was meant to reuse messaging, live instead of stored. It does: it rides the control lane ([P2P_MESSAGING § The control lane](../../docs/architecture/P2P_MESSAGING.md#the-control-lane)) — E2E per pair, unsequenced, never stored, relay first plus a copy over a live link. Three things fell short of "live" or of "reuse":

- A relay send that failed was retried only on the next inbox wake, and a quiet inbox may not wake for a long time.
- A group call fans its control out by hand. Calls loop over members in four places (`FanOutToJoined`, its ringing variant, `InviteAll`, which stops at the first failure, and `SendToEveryoneOffered`), and group membership has its own `FanOutPairwise`.
- A group call learns who left its group by reading the roster every second (`DropWhoLeftTheGroup`), not from the group's own events.

**Decision:**
1. **Prompt retries, no wire change.** A failed control-lane relay send goes again on a short backoff (1 s, doubling to 16 s) while it is fresh (two minutes), not on the next inbox wake (`ControlRetryAfter`, `DeliveryOutbox`).
2. **One multi-recipient control send in delivery** (`ControlLane::SendToMany`). It resolves each recipient (its route, maybe a directory lookup; the pair's session, maybe opened) and seals its copy on the critical workers, in parallel, and gives one result per recipient. Today each of those ran serially on the caller's thread, which for calls is the calls loop. The users:
   - **Calls' fire-and-forget fan-outs** (roster, attach, ended, join requests): `CallControlClient::SendToEach`.
   - **Group membership's roster check**, and the device-list notice to contacts.
   - **Not group membership's member events.** They ride the stored, ordered chat stream (G016's pending sends depend on it), not the control lane.
   - **Not invites.** They stay synchronous on the calls loop, because an accept must find its invite recorded. They become best-effort: whoever can be invited rings, and a start fails only when nobody could be (it used to stop at the first failure, after earlier invitees had rung).
3. **Group roster changes are events.** Messaging publishes them (a member left or was removed, the group dissolved). Calls subscribes and drops the one-second poll.
4. **Acks are deferred.** A control ack could only say "queued". The call family's apply is asynchronous (queued on the calls loop), so the ack cannot say "applied". The family that must know its peer has a message, media keys, already resends it (#381), and that resend also covers a key the peer cannot open yet. Latency is the relay's delivery time, which an ack does not shorten. What an ack would catch, a message the relay took that was lost before it was applied, is rare. Revisit if the lab shows such losses.
5. **Send-once group control is a design note, not work.** One copy for the group would need one of three things: a group key (groups have none: [group-chat](../group-chat/DESIGN.md) is pairwise, N ciphertexts per message), relay fan-out (the relay does not know groups), or the hop carrying control. Each is a wire and trust change. At ≤ 50 members (G014), parallel pairwise copies (2) are enough.

**Rationale:** Control already reuses messaging. What it lacked was the "live" part (1) and a group-shaped edge onto it (2, 3), and none of that needs a wire change. Acks and a group key would cost a protocol for problems the call family already covers or that the size limit keeps small.

**Consequence:** Phased (PHASES § cl), one commit per step.

---

## V059 — Spotlight one person in Immersive

**Date:** 2026-11-04
**Status:** Accepted (Hongwei, 2026-11-04). Implemented: `gui/CallSpotlight.h`, `gui/CallActiveSpeaker.h`, `ShellCallChromeRml`, `CallVideoTileRenderer` (fill).

**Context:** Immersive (V031) shows every participant as an equal card. People want one person bigger — the peer in a 1:1 call, the one speaking or the one they care about in a group.

**Decision:**
1. **A tap on a card spotlights that person.** Their card fills the call area; everyone else lines up in a strip of small cards below, and a tap on one of those spotlights them instead. A grid button in the header goes back to the grid. A tap on the spotlight itself does nothing (a double tap toggles fill / fit, and with a remount between taps a tap-to-leave would toggle twice).
2. **Defaults.** A 1:1 call's Immersive spotlights the peer (the self-view is a strip card; a tap swaps them). A group call spotlights its **active speaker** (`CallActiveSpeaker`: a peer whose level, `MediaStreamHealth::peak_level`, stays at or above 0.08 for 0.6 s; the spotlit one keeps it at least 3 s and gives it up only once quiet while someone else speaks; when everyone is quiet the last speaker stays) and shows the grid until someone speaks. The user's choice holds while that person is in the call and wins over the speaker; "back to grid" holds until the next tap; all reset with the call.
3. **Fill or fit.** The spotlit tile covers its area, cropped evenly (`fit="fill"`); a double tap shows the whole frame, letterboxed (`fit`) — for a sender holding the phone the other way. Strip cards fill; grid cards fit, as before.
4. **The chrome remounts on a spotlight change** (who, fill / fit), like a mode change; the spotlit row and the strip's rows are bound arrays of their own (`call_in_progress_spotlight_rows`, `_strip_rows`), not filters over the roster.
5. **No cost on the wire or the battery:** the spotlit tile draws the same decoded stream, larger.

**Later:** pinch to zoom in the spotlight; for a sharper group spotlight, a higher layer from that sender (simulcast). The speaking level (0.08) is a first guess: tune it from phone calls (the lab's probes send silence).

**Alternatives rejected:** A draggable floating self-view in 1:1 (a strip card does the job with one layout); tap-the-spotlight-to-leave (see 1).

## V069 — Group calls no longer spotlight the active speaker by themselves

**Date:** 2026-12-02 (placed next to V059, which it amends; V059's own text is left as it was written)
**Status:** Product decision (Kenneth, 2026-12). Implemented: `gui/CallSpotlight.h`, `CallController::NoteActiveSpeaker`, `ShellCallChromeRml`, `ShellHost::HandleDismiss`. Plan: `DEV/PLAN-desktop-call-ui.md` step A.

**Context:** V059 2 made a group call spotlight its active speaker. Testers found the picture jumping to whoever talks distracting, and wanted to pick who is big themselves.

**Decision:**
1. **A group call shows the grid until the user taps someone** (phone and desktop). Only the user's tap spotlights; a spotlight stays until the user taps another person or goes back to the grid. 1:1 calls are unchanged (the peer is big by default).
2. **The speaking highlight stays.** Whoever is heard has the lit border (`row.speaking`, from `CallActiveSpeaker::Speaking`), on the phone tiles and now on the desktop cards too. `CallActiveSpeaker`'s debounce is kept for it; its `Current()` no longer decides anything on screen.
3. **Leaving the spotlight (group calls):** a tap on the big tile, the grid button, and Escape / system back (after an open dialog, before the platform's own back) all return to the grid. Fill / fit moves from a double tap to a small corner button on the big tile, because the engine sends a click for the first tap of a double tap, so one tile cannot have both. 1:1 calls keep their double tap.
4. **Media is unaffected.** V059 5 stands: the spotlight is a UI field; subscriptions, quality and decode counts do not read it.

**Alternatives rejected:** a setting to turn auto-spotlight on (one more switch for something nobody asked to keep); a delayed single tap to keep the double tap (adds a lag to every tap).

## V060 — A call says when it is on hold or its camera is paused

**Date:** 2026-11-05
**Status:** Accepted (Hongwei, 2026-11-05: an interrupted / on-hold state, and telling the other side when the camera stops because the app went to the background). Implemented: `AudioSession::NotifyInterruptionBegan` / `IsInterrupted`, `CallSessionManager::SetLocalOnHold` / `SetLocalVideoPaused`, `CallController::SyncLocalHold` / `OnAppBackground`.

**Context:** A phone call, Siri or another app's call takes a call's audio (iOS interrupts the session, Android takes the audio focus). The microphone gives silence; the other side saw "Reconnecting…" or "no audio from them" for a call that was fine, and the capture loop counted the silence toward giving up voice processing (three reopens turn echo cancellation off for the rest of the call). In the background the OS stops the camera; the other side saw the picture freeze, then "Reconnecting…".

**Decision:**
1. **On hold.** `AudioSession` keeps whether the OS has the live session: from an interruption's start (iOS `AVAudioSessionInterruptionTypeBegan`; Android a loss of the call's audio focus, not a duck) to its end (iOS: the end, a media services reset, or the app active again with the session free — iOS does not always send the end; Android: the focus back), or the session's end. Meanwhile a starved capture is not a broken device: no reopen, none counted. The screen's tick reads it and the call tells the others (`SetLocalOnHold`).
2. **Camera paused.** On mobile, a call whose camera is on turns it off when the app goes to the background and on again when it comes back (`SetLocalVideoPaused`): the device is closed properly instead of starved, and reopens cleanly.
3. **The roster carries both**, beside mute and camera: `on_hold` and `video_paused` in a roster row (`CallRosterEntry`, `CallParticipantMedia`, the store's `call_participants`), sent only when set. A paused camera also sends `video_enabled: false`, so an older app shows "Camera off"; an older app ignores `on_hold`. One mechanism for 1:1 and group calls (V058: group calls ride the roster).
4. **The other side shows it.** 1:1: "On hold on {name}'s side" in place of the timer, "On hold" or "Camera paused" on the video stage; while either side is on hold, only a lost path reads "Reconnecting…", and no "no audio" hint shows. The side on hold reads "On hold: another call has your microphone".
5. **On the person.** An "On hold" pill (a pause icon, the warning tint) sits under the name on the 1:1 voice and video pages while either side is on hold; in a group, and on desktop cards, a member on hold has the pill on their tile with their picture or avatar dimmed, and the roster chips a pause icon. A paused camera's tile reads "Camera paused". All bound per row (`CallRosterParticipantState::on_hold` / `video_paused`, `call_in_progress_on_hold`), so a change dirties, it does not remount.

**Later:** Android Telecom (`ConnectionService`) for the system's hold; a camera in the background (Android's camera foreground service, iOS multitasking camera access) where a platform allows it.

**Alternatives rejected:** the call-media heartbeat (500 ms, already on every 1:1 path): it has no group path, and the state would need plumbing through every layer between the coordinator and the screen; the roster already goes there. Muting instead of holding: the user's own mute is theirs to undo, and the other side could not tell the two apart.

## V061 — Android keeps a call's microphone in the background

**Date:** 2026-11-05
**Status:** Accepted (Hongwei, 2026-11-05: the follow-ups of the interruption audit). Implemented: `OngoingCallService` (foundation/platform), `PpCallService.java`, `CallController::SyncOngoingCall`.

**Context:** Android gives an app in the background silence from the microphone (9+) unless it runs a foreground service, and from Android 14 that service must be of the microphone type. Only the opt-in "Stay connected" service (P011, `specialUse`) ran one, so a call with the app in the background (another app opened, the screen locked) sent silence.

**Decision:**
1. **While this device is in a call** (the presenter's active call), `PpCallService` runs: a foreground service of type `microphone`, with an ongoing-call notification — who the call is with, Hang up (the system's call style; a tap opens the app). It stops when the call ends, or with the app's activity.
2. **Started only when Android allows it:** the app in front and the microphone granted. A start the system refuses after the launch would crash the app (`startForegroundService` without `startForeground`), so the app checks first; a call that started in the background gets the service at the next resume.
3. **The camera is not kept:** a call pauses it in the background (V060), so the service needs no camera type.

**Later:** Android Telecom (`ConnectionService`, the `phoneCall` type) — the system's own call routing, Bluetooth answer and hold.


## V062 — Guests in a group's call: labelled, brought by members, removed by owner and admins

**Date:** 2026-11-05
**Status:** Accepted (Hongwei, 2026-11-05) — **implemented 2026-11-05** (`lib/calls/CallGuests`, `call_remove`, the `guest` / `brought_by` fields; the current rule is [CALLS.md § Guests in a group's call](../../docs/architecture/CALLS.md)); with the open-groups work ([group-chat G017–G022](../group-chat/DECISIONS.md#g017--open-groups-roles-and-two-presets), PHASES § O there). Amends V053 (who is in a group's call). "Add {name} to the group" is offered to the owner until members invite (group-chat o4).

**Context:** Guests already exist: any participant can add anyone to any call from the in-call "Add people" picker (`CallPresenter::InviteToActiveCall`, the mid-call invite), and a guest joins without joining the group (DESIGN row 4). What a group's call lacks is a way to see who is a guest, a say for the group in who may bring one, and a way to remove one — today nobody can remove anyone from a call.

**Decision:**

1. **Brought by.** In a group's call (`origin_group_id`), the mid-call invite to someone outside the group's roster carries `guest: true` and `brought_by` (the member who sent it). Every participant shows "{name} joined as {brought_by}'s guest", and the guest's tile is labelled "Guest".
2. **Who may bring a guest:** a group member allowed to invite under the group's preset (G017: any member in an Open group, admins and the owner in a Managed one). Guests do not bring guests: a guest's device has no roster to check against, and chains of strangers would follow. Each participant's device checks the bringer against the group's roster and refuses an invite that breaks the rule.
3. **Who may remove a guest:** the group's owner and admins (G017). `call_remove {call_id, identity}` from one of them, checked against the group roster, is taken by every participant as that guest's leave: the media key rotates without them (V003), and their device leaves. A device that ignores it is cut off by the rotation. **Members are not removed from a call:** a member could tap Join again at once (V053); to keep a member out, remove them from the group, which drops them from its call (V053, unchanged).
4. **A guest stays a guest.** No chat history, no member list, no group membership. A guest who leaves cannot ask to rejoin (V053: only members may ask); a member in the call brings them back. A member allowed to invite can turn them into a group invite ("Add {name} to the group"), which the guest still accepts (G019).
5. **What the guest is told:** "Joining shows you to the N people in this call." Signalling needs their card on every participant's device.
6. **Calls with no group are unchanged:** anyone may add people, and nobody removes anyone (anyone can leave). Groups bring roles; a call that needs them can become a group ([G022](../group-chat/DECISIONS.md#g022--make-a-group-during-a-call)).

**Rationale:** An open group lets its members bring friends into its call; order is kept the way the group keeps it, by its owner and admins, under the same preset as invites. Labelling guests and who brought them keeps an open call accountable without a gate.
**Alternatives:** A separate guest setting (a second knob next to the preset); guests bring guests (unchecked chains); removal of members from a call (undone by Join); the bringer may remove its guest (a second rule next to the group's); a host for ad-hoc calls (calls are hostless, DESIGN row 5).


## V063 — Call audio is best effort; the codec recovers losses

**Date:** 2026-11-06
**Status:** **Superseded by [V065](#v065--call-audio-keeps-a-delay-budget-audio-before-video)** (2026-11-11): audio keeps a delay budget and goes before video wherever they queue together; "no class priority" was drift, not design. Was: Accepted (Hongwei, 2026-11-06), recording what the code had done since 2026-08 (1:1) and 2026-11-03 (groups: pp-cpp-mesh v3.1.0, the hop's data lane), superseding audio's `reliable_ordered` / "FIFO; even if late" in V024 and N021 and the hop-queue rule in V032 / V034. The current rule: [MEDIA_CHANNELS § Channel type](../../docs/contracts/MEDIA_CHANNELS.md#channel-type-relay-qos).

**Context:** V024 and N021 put call audio on `reliable_ordered` (deliver in order, even if late), and V032 / V034 told the hop never to shed it for video. An audit while stress-testing pp-node (2026-11-06, [STRESS_LAB.md](../../docs/ops/STRESS_LAB.md)) found the code had moved on: audio is not resent on any normal path, and the stamp changes nothing.

**Decision:**

1. **Every normal path is best effort.** A 1:1 call's media rides the BestEffort `Realtime` channel, direct or through a circuit (the inner media channel is BestEffort; the outer splice too, [CALL_MEDIA_CIRCUIT](../adp/CALL_MEDIA_CIRCUIT.md)). A group call's media rides the participant's data lane on the hop (`/pp-mesh/media-relay-data/1.0.0`, BestEffort, the oldest dropped). A lost frame costs that frame, never a stall.
2. **The fallback stays reliable.** Without a data lane (a hop reached through a circuit, or one older than pp-cpp-mesh v3.1.0) group media rides the participant's control channel, which is Reliable. That is a compatibility path, not a policy. *Amended 2026-11-11 (pp-cpp-mesh v6.8.0):* a lane that is opening, or that timed out or ended, is no longer a reason for the fallback. Until then a slow lane open put a member's media on the reliable channel for the rest of its call, seconds late. Now media waits for the lane, dropped meanwhile, and the fallback drops a frame past 150 ms (audio) or 300 ms (video) of queue. Current rule: [MEDIA_CHANNELS § Channel type](../../docs/contracts/MEDIA_CHANNELS.md#channel-type-relay-qos).
3. **`ReliableOrdered` is a label.** Senders still stamp audio `0` (the wire keeps its values); a hop treats it like any other frame. Only `LatestLossy` changes a hop's behaviour (the stale non-keyframe drop). The hop's queues have no class priority.
4. **The codec covers losses:** Opus in-band FEC (tuned for 10 % loss), loss concealment on a gap, and the receiver's jitter buffer (target 60–400 ms, adapting to arrival jitter; at most 800 ms).
5. **Resending audio is rejected for real-time calls:** a resent 20 ms frame arrives after its playout slot, and under load resends add to the very queue that is late. Audio before video stays a sender rule (V024's priority and rate ladder), not a transport class.

**Rationale:** Late audio is worse than lost audio in a conversation; FEC and concealment hide single losses well. One best-effort lane per peer keeps the hop simple and blind.
**Open:** a deadline on real-time media in a link's send queue — under overload media waits there instead of being dropped (STRESS_LAB § What limits a node, with the data plane's threading).


## V064 — Call waiting (Hold & Accept): not now

**Date:** 2026-11-07
**Status:** Accepted (Hongwei, 2026-11-07) — **implemented 2026-11-07** (the clearer conflict ring, "Call back", the system screen rule below; the current rule is [CALLS.md](../../docs/architecture/CALLS.md), the Conflict rows and § The phone's own call screen). Answers Kenneth's [PROPOSAL-call-waiting.md](PROPOSAL-call-waiting.md) with its alternative. V055 3 (several may ring, one call has media) unchanged.

**Context:** A second PP call ringing during a call offers End & accept / Ignore. Kenneth proposed Hold & Accept with a Switch row (two open 1:1 calls, one with media, the held side shown "On hold" via V060). The client side is days; the calls side is not: two open calls with one running media means about four weeks, because today:

- `CallMediaSeat::Acquire` force-tears-down the call bound to the seat — a second call takes the seat by ending the first one's media, not by parking it.
- `CallMediaLegCoordinator` allows one live bundle per device: an outbound `StartLeg` tears the others down, and an inbound hello for another call gets `RejectBusy` (`OtherBundleBusy`).
- `LiveCalls::Active()` assumes one active call; call state, chrome and the presenter read "the" call.
- A held call's path cannot re-anchor: `CallDirectPath` gates on the engine running, so a held call loses its path and resume is a reconnect.
- The peer keeps sending media to the held side: `on_hold` (V060) is a label, nothing pauses the peer's TX.
- The phones are set up for one call: CallKit `maximumCallGroups = 1`, `supportsHolding = NO` (`CallSystemUi_Ios.mm`); Android has one call notification.

**Decision:**

1. **No Hold & Accept for now.** A ring over a call keeps End & accept / Ignore; one open call.
2. **The ring says what accepting does:** "{caller} is calling" and "Accepting ends your call with {name}." (a group's call: "…your call in {group}."; the caller being that call's peer: "…your other call with {caller}."). The app's background alert for it says the same.
3. **A ring over a call never goes to the phone's call screen** (CallKit, Android's call notification). Their Answer would end the call in the app without saying so — it did, silently, with the app in the background. The app rings it; the push's call waiting for it is ended, an Answer given on that push's call is not applied (a Decline is). A call answered on CallKit stays there while the second rings in the app.
4. **"Call {name} back?"** once the call taken in its place is over and no other call is up: Call back calls the ended 1:1 call's chat, voice or video as it was. Not for a group's call (it goes on; its chat's call bar offers Join), nor when the caller was that call's peer.

**Revisit when** call waiting is designed as a decision of its own, covering: a seat that can park a call (hand the media epoch to another call and back without tearing the first down); two bundles per device (a held leg kept, the busy rule per call); the peer pausing its TX on a remote `on_hold` (and resuming); a held call's path policy (kept warm or re-anchored on resume, with a timeout); CallKit holding (`supportsHolding`, two call groups) and Android's two calls.

**Rationale:** The proposal's own alternative gets most of the value — no surprise that a call ends, and an easy way back — at no protocol or media cost; the system screen rule closes the one path where a call ended with no word at all.
**Alternatives:** Hold & Accept now (four weeks, mostly the media stack); words on the system screen's ring (CallKit and Android's call style take a caller name, not a sentence, and Answer stays one tap).


## V065 — Call audio keeps a delay budget; audio before video

**Date:** 2026-11-11
**Status:** Accepted (Hongwei, 2026-11-11) — **supersedes [V063](#v063--call-audio-is-best-effort-the-codec-recovers-losses)**. **Amended by [V066](#v066--media-frames-carry-their-capture-time-playout-schedules-by-it-the-frame-has-an-extension-block)** (2026-11-13): decision 8's buffer schedules by the sender's capture time, not by seq; budget, target, cap and silence catch-up unchanged. It restores the middle ground of V024 (audio ≫ video), N021, V032 (drop the oldest audio, never skip to the latest) and V034 (never shed audio to queue video), as a delay budget instead of "deliver even if late". Decisions 6–8 were taken the same day, after the audit in decision 2 (pp-cpp-mesh v7.0.0, pp-cpp-amp v6.0.0). The current rule: [MEDIA_CHANNELS § Channel type](../../docs/contracts/MEDIA_CHANNELS.md#channel-type-relay-qos).

**Context:** V063 found that call audio was best effort on every normal path and that the hop's queues had no class priority, and made that the rule. That accepted drift as design. Plain best effort gives up "audio before video" wherever the two share a queue; strict reliability ("deliver even if late") makes a conversation lag behind itself. What a listener needs is audio on time, and its losses covered.

**Decision:**

1. **A delay budget.** Call audio aims at about 300 ms mouth to ear, and never more than 400 ms (ITU-T G.114: conversation stays usable to ~400 ms). Inside the budget audio comes first, and a loss is recovered where it can be: Opus in-band FEC, the jitter buffer waiting for a late packet. Past the budget a frame is concealed, never waited for.
2. **Audio before video wherever they queue together.** Under congestion video is shed first; audio drops only its own oldest frames and never skips to the latest. Transports stay content-agnostic: if a link or a hop needs to know, it gets a generic rank per frame, never "audio" or "video" ([COMPOSITION_VOCABULARY](../../docs/architecture/COMPOSITION_VOCABULARY.md)). Where media waited (audit 2026-11-11):
   - **A best-effort lane holds nothing.** The 1:1 `Realtime` channel (direct or through a circuit) and a member's data lane to the hop, both ways, send in the same pump round, straight to the socket. Under overload frames are lost in the kernel: a node's receive buffer ([STRESS_LAB](../../docs/ops/STRESS_LAB.md)), a phone link's queue. Those are first in, first out, and the app cannot rank in them. There only the sender's rate acts (V024's ladder: video gives way first).
   - **The reliable fallback was the one shared queue** (media on a hop's control channel: a hop behind a circuit, or one older than the data lane). A first cut dropped video there sooner than audio; decision 6 removed the fallback instead.
3. **Catch-up is never heard.** The receiver never plays faster to catch up and never cuts speech while there is silence to skip.
4. **No resends in this step.** NACK / resend inside the budget, Opus DRED, adaptive FEC and time-scaling are decisions of their own.
5. **Measured by what users hear.** The app lab reports, per listener: concealed audio time (PLC and FEC), speech cut to catch up, packets that came after their slot, underruns (`heard_<name>`, [TEST_STRATEGY § Video](../../docs/ops/TEST_STRATEGY.md)).
6. **Media rides a best-effort lane on every path; nothing carries it reliably.** Both lanes — a reliable control channel and a best-effort data lane — exist on every connection to a hop: direct, and through a circuit. A hop reachable only through a circuit is reached by a link nested through the relay (A024, as a 1:1 call's peer is), and both lanes open on it. Media is never sent on a control channel: until the lane is open it is dropped and the lane tried again. A hop that does not serve the lane is not a media hop: the attach fails, and the caller picks another hop or path. **No compatibility with hops older than the data lane**, and no other bridge for older peers: pre-release, old code goes. The reliable fallback, its 150 / 300 ms deadlines, the media-relay tunnel through a circuit and the channels' drop-oldest outbound queues (they never filled) are removed.
7. **A frame's channel type says only what a relay does with it:** `Forward` (audio: every frame forwarded as it came) or `LatestLossy` (video: a stale non-keyframe is dropped). It was `ReliableOrdered`, a label nothing honoured. The wire keeps its values (0, 1); a third value (2, `BestEffort`) is refused.
8. **The jitter buffer holds at most 400 ms** (the budget). Its adaptive target runs 60–300 ms, so there is room above it to catch up in silences. Above the target the engine skips decoded silence, one frame per slot; past the cap it skips silence first, as much as the excess, and cuts speech to the cap only when the head of the buffer is speech. A surplus within the cap is no longer trimmed after 500 ms (that cut speech whatever it held). **An outage is not jitter** ([#593](https://github.com/people-post/pp-dude/issues/593): a relayed call's audio stopped for 0.6–1.5 s every 10–30 s, then came in a burst; the target pinned at its 400 ms top for the rest of the call and the overflow cut speech): a packet later than the target's top could hold starts an outage, and its backlog does not feed the target. An underrun waits for the next packet up to the target's top, then conceals its slots; their packets are dropped as late when they come.

**Rationale:** Late audio is worse than lost audio, and lost audio is worse than lost video. A budget says when to stop waiting; "audio first" says what gives way before that. Both keep the hop blind. One lane kind per purpose on every path leaves nothing to fall back to, so nothing can quietly make media reliable again.
**Alternatives:** keep V063 (pure best effort: video can push audio out of a shared queue); reliable audio (N021: a conversation that falls behind); a separate lane per class (two lanes per member, for a queue that is not in userspace); keep the fallback with per-kind deadlines (the first cut of decision 2: still media on a reliable channel, for hops no release needs); derive the relay's class from the channel byte instead of a type (it would tie a relay to the app's channel layout; the type keeps it blind).
**Open:**
- Audio first at the bottleneck itself (a phone's uplink, a member's downlink): the sender's rate and the subscriber's choice of video are the levers there. On a 600 kbit/s uplink with no loss, listeners lose 0.6–1.6 % of the audio (lab, 2026-11-11), most likely behind video keyframes in the phone's own queue.
- Speech is still cut when a burst past the cap starts with speech (counted as speech drops).
- The lower top costs concealment where audio waits behind video in a phone's uplink: lab `group_video_on_the_road` 7.4 → 11–14 % concealed, `video_group_narrow` 1.6 → 6 % (2026-11-11), with no speech cut. The knob is how long an underrun waits (the target's top now; up to the cap would conceal less and add delay).

## V066 — Media frames carry their capture time; playout schedules by it; the frame has an extension block

**Date:** 2026-11-13
**Status:** Accepted (Hongwei, 2026-11-13). Amends [V065](#v065--call-audio-keeps-a-delay-budget-audio-before-video) decision 8. Current rule: [WIRE_SCHEMAS § Media frames](../../docs/contracts/WIRE_SCHEMAS.md#media-frames), [CALLS.md § Audio playout](../../docs/architecture/CALLS.md). pp-cpp-mesh v8.0.0 (frame v4).

**Context:** #605: after a sender's audio paused for a second or more (a Siri interruption or hold, a speaker toggle, a mute), the receiver never played it again until redial. V065's buffer (9c150e948, for #593) treated `seq` as a clock: during an underrun the expected seq moved on with wall time, so a network gap's stale backlog was dropped as late. But a sender that pauses sends nothing and uses no seq; it resumes one seq after where it stopped, behind the moved-on expectation, at the nominal rate — every packet late, forever. Before V065 the buffer waited and played the next packet (a pause was fine, a burst queued its backlog as delay: #593). Seq cannot tell the two apart; time can.

**Decision:**
1. **The sender is honest about time.** Every media frame carries `capture_ts`: ms since the sender session started, of its first sample (audio: counted in the packets' length while the microphone streams, stepped to the steady clock across a gap — `AudioCaptureClock`; video: the camera frame's time). It is in the frame's core header, authenticated as associated data; the nonce is unchanged.
2. **The receiver schedules by time; seq keeps order.** A playout head on the sender's clock; a packet plays its target delay after it arrives; one whose time has passed is a late drop (#593's backlog); a time gap with no seq missing is a pause (silence, then on time — #605); a missing seq is a loss (FEC / PLC). Clock drift is absorbed by silence catch-up and underruns, no estimator. A new `instance` starts over; a stream only late for a second is re-timed.
3. **The frame can grow without a cutover.** Frame v4 adds an extension block after the core: `ext_len`, then `type · len · value`; a receiver skips types it does not know, except those with the must-understand bit (0x80), which drop the frame at receivers (hops forward them); malformed blocks are dropped everywhere. The version changes only when the core, the seal or the nonce changes meaning.
4. **`jb_late_drops`** goes into the `media_health` line, so a stream stuck as late would show at a glance.

**Rationale:** a sequence number answers "which packet, is one missing"; a timestamp answers "when". Using one for both forced a guess (#593 vs #605). Putting the time in the core, not an extension, keeps the frame smaller (4 B, not 7) and at a fixed offset; the extension block keeps the next optional field from needing a cutover.
**Alternatives:** receiver-only (re-anchor when late packets keep coming at the nominal pace without the lag shrinking: a heuristic, fails on a paced backlog); time-based seq (no format change, but a pause then reads as loss and FEC never applies across it); the capture time as an extension (+3 B a frame for a field every frame has).
**Cost:** a wire cutover — frame v3 and v4 do not interoperate; apps and pp-node (hops) ship together ([COMPATIBILITY.md](../../docs/contracts/COMPATIBILITY.md)). 5 B more per frame (the 4 B time, the 1 B `ext_len`).

## V067 — Every participant sends every 40 ms; each device watches each participant

**Date:** 2026-11-16
**Status:** Accepted (Hongwei, 2026-11-16) → built (2026-11-16); amended 2026-11-17 (8: a device cut off itself asks back in — its first Open item; the second is [V068](#v068--a-rotations-minter-seals-with-the-new-key-once-the-others-hold-it)). Narrows B97's call-wide watch (`StepNoMediaWatch`) to a group call off the hop; composes with V053's wait alone and V003's rotation. The current rule: [CALLS.md § Participant liveness](../../docs/architecture/CALLS.md#participant-liveness-v067).

**Context:** [#617](https://github.com/people-post/pp-dude/issues/617): in a 3-party video call one phone's app was killed by iOS. A killed process sends no `call_leave`; the other two kept him in the call, his last video frame on screen, and nothing would ever have removed him. A participant left only by `call_leave`, a media `bye` or a decline. Heartbeats are per media path, and in the SFU topology the path ends at the hop, which stays up when a publisher dies; the only timeout was call-wide (B97: nothing from anyone for 30 s ends the call). The follow-up on the issue adds that even after a clean leave the departed publisher's stream stays subscribed and in the engine until the call ends (playout concealing it, ~50 underruns/s). Small groups have no direct mesh (N ≥ 3 is always the hop, V038); a group call with two on its 1:1 path has that path's own liveness.

**Decision:**

1. **The liveness invariant.** Every participant sends a sealed audio frame every 40 ms — silence included — from joining media until leaving; the camera does not matter (audio carries liveness). Audit of the paths where a live participant might have sent nothing (2026-11-16):

   | Path | Before | Now |
   |------|--------|-----|
   | Mute | zeros the PCM, frames go on | same |
   | OS audio interruption (iOS phone call, Siri; the session held elsewhere) | silence, frames go on (#605); opens fail → the no-mic path | same |
   | No mic: permission denied, refused, none | paced silence | same |
   | Mic gives nothing: wedged, starved, lost for good (`capture_lost`), voice processing given up (falls back to SDL) | silence after 500 ms | same |
   | Capture thread held by device work: the first open behind the OS mic prompt (the open budget is 20 s, per device), the mic handover wait, the ringback session wait, a reopen, an audio rebuild, a route change, the SDL fallback's reopen | **nothing sent** for as long as it took | **closed:** the engine's silence keeper (`pp.keeper`) sends silence after 1 s (`kSilenceKeeperAfterMs`), on the same sequence and capture clock, until the capture thread sends again |
   | Camera off, video-only views | audio independent of the camera | same |
   | The process suspended (iOS background without audio, the device asleep) | nothing (cannot be helped) | the others take it as gone at 30 s; on waking it leaves (6) |

2. **What is a sign of life:** a frame that opened under the call's key and advanced its sender's sequence (frame v4's `seq` per channel and `instance`, V066). The hop cannot forge a frame; a repeat or an older seq counts for nothing (`PublisherFrameFreshness`, four sender instances kept per stream and channel). Noted per publisher stream by the group path's data plane.
3. **The rule, on every receiver of a group call on the hop** (`ParticipantLivenessWatch`, stepped every second by the call's `CallHopPath`): nothing for 3 s → that participant's tile reads "Reconnecting…" (zh-Hans 重新连接中…), dimmed, their last picture not shown as live, on phone tiles and desktop cards; nothing for 30 s (`kCallMediaReconnectWindowMs`, the 1:1 reconnect window) → gone, exactly as their leave (`ParticipantGone`: out of the live call, the key rotates without them per V003, the roster says so), and the screen says "{name} lost connection". Frames resuming before that clear it. Someone not heard yet (joining the hop) is not dimmed and is taken as gone only after their attach wait plus the window (75 s). Someone gone who comes back rejoins through the normal join request (V053).
4. **Each device decides alone,** from the same signal: no coordinator authority over who is gone (the key's coordinator among the rest rotates, as on any leave). The last other taken as gone leaves this device alone: V053's 2 min wait. B97's call-wide count no longer runs on the hop (it would race the per-participant rule at 30 s); it stays for a group call on its 1:1 path.
5. **Our side pauses it.** While our own media is not live (not attached, being moved, reattaching, the hop lost) or this device was asleep (two steps more than 5 s apart), every clock starts over and nobody is dimmed: our own drop removes nobody.
6. **Asleep for the whole window** (the process suspended at least 30 s while in the call): the others have taken this device as gone and moved the key on, so it leaves and says so ("You were away too long, so you left the call"); the group's Join takes it back.
7. **A departed publisher's stream goes, however they left** (a leave, a removal, an ejection, 3, or a roster that no longer lists them as joined — the key's coordinator sends one with the rotated key, often before this device's own window ends): the hop path drops the stream (what the hop still forwards of it is dropped) and the engine lets it go (`MediaEngine::ReleaseRemoteStream`: the audio track, the video decoder, its frames; the slot is free for someone new).
8. **Cut off ourselves** (amended 2026-11-17, closing the first Open item). A device whose own network goes is, to the others, a participant gone quiet: at 30 s they take it as gone and move the key on. Before, it took each of them as gone in turn (rotating a key of its own, alone), waited alone 2 min and left — and its `call_ended` then ended the call for the others. Now it tells its side from theirs by two signals, both from what reaches it:
   - **Everyone stopped at once:** two or more others, heard before and not taken as gone, whose last frames came within 2 s of each other (`kParticipantsQuietTogetherMs`), and nothing since. Independent people do not stop in the same moment; one network does. Meanwhile nobody is dimmed and nobody's clock decides (a tile is dimmed only once the others' last frames are more than 2 s apart): the call reads "Reconnecting…". With one other in the call nothing tells the two apart: the per-participant rule holds (and the next signal catches our side).
   - **Frames that never open:** frames keep coming through the hop and none opens under any key held, while nothing opens (5 s, `kShutOutMs`, after 3 s of nothing opening): the others are there and seal with a key we lack — they took us as gone. A rotation's own gap (V068) and a missed `CallMediaKey`'s first resend (2 s) are shorter. This also covers being alone after taking the one other as gone, and our hop's own reattach (our side paused, then frames that no longer open).

   **Then:** once the others must have taken us as gone (everyone at once for the 30 s window, or shut out for 5 s), the device asks back in through the normal join (`call_join_request` to everyone offered → the earliest joiner's mid-call invite; the half-time retry lets anyone answer) while staying in the call ("Reconnecting…"). The invite that answers ends this device's part there — nothing sent: no `call_leave`, no `call_ended` — and is accepted without ringing, as a relaunched app's join is: the hop, the roster and the key the others hold now. No history line for the gap (`LiveCallEndReason::Rejoining`).
   **If nobody answers** (15 s): everyone-at-once with nothing at all coming back means they may really have gone together (two dying in the same moment, the hard case): each is then judged on their own — taken as gone, and this device waits alone (V053), never leaving on its own for it; frames that then come and do not open still ask back in. Shut out (their frames come) and unanswered twice: the device leaves and says so ("You were disconnected from the call"); the group's Join is there.
   **Misfire analysis:** others who really left by `call_leave`, a bye or the roster are out of the watch before either signal can hold. Two really dying at once costs 15 s more before the wait alone, and no wrong leave or drop. A key that reaches us late reads "Reconnecting…" for a moment and asks nothing (frames open again within the 5 s). A hop forging unopenable frames can at most make us ask to join (it can already drop our media).
   **A `call_ended` from someone no longer in the call does not end it** for a device in it with others (`CallSessionLogic::CallEndedStands`): a device that took everyone as gone (cut off, before this) and left alone said the call was over when it was not.
   Asleep for the whole window (6) still leaves and says so: there the user put the device away; here they did not.

**Not built:** a hop-side "publisher went away" hint (the relay telling subscribers that a publisher's session ended). Considered: faster for a dead app, but it trusts the relay with who is in the call (a relay could drop someone by lying) and only covers a dead hop session, not a publisher whose app hangs or whose uplink dies with its session up; the media itself is the signal every receiver can verify. Also not built: an unsubscribe to the relay for a gone stream (the mesh client has none; a leaver sends nothing, so the relay forwards nothing).

**Rationale:** the call already sends the signal (B97 relied on it); using it per participant needs no wire change and no new authority, and makes "in the call" mean "heard from lately" for everyone the same way. The window is the 1:1 call's, so a phone in a tunnel survives the same outage in both kinds of call.
**Alternatives:** a roster TTL refreshed by control messages (a new heartbeat on the control lane: more traffic, and a dead media path with live control would still look alive); a relay hint (above); a shorter gone window (a phone switching networks takes longer than 10 s, K008).
**Open** (both taken 2026-11-17):
- ~~A device cut off by its own network for longer than the window comes back with the old key.~~ → 8.
- ~~After a leave the coordinator seals with the new epoch about 1.2 s before the rest hold it.~~ → [V068](#v068--a-rotations-minter-seals-with-the-new-key-once-the-others-hold-it).

---

## V068 — A rotation's minter seals with the new key once the others hold it

**Date:** 2026-11-17
**Status:** Accepted (Hongwei's brief, 2026-11-17) → built (2026-11-17). Makes V003's overlap exact. The current rule: [CALLS.md § Media key rotation](../../docs/architecture/CALLS.md#media-key-rotation-v003-v068).

**Context:** #617's follow-up: after a leave (or a participant taken as gone, V067), the key's coordinator minted the next epoch, sent it (`CallMediaKey`, no ack) and sealed its own media with it at once. The key reached the others about 1.2 s later; meanwhile none of the coordinator's frames opened for them (~30 frames per receiver: an audio gap). V003 asked for overlapping epochs; receivers did keep the previous epoch for 3 s, but that covers the other direction only — nobody can open a frame under a key not yet received.

**Decision:**
1. **The minter keeps sealing with the old epoch until each remaining participant has shown it holds the new one**: a frame of theirs that opened under the new epoch (`SfuKeyRing::NoteOpened`). The others switch when the key reaches them (as before), so their first new frames are the acknowledgement — no wire change, no new message. Bounded: at most 3 s (`kSealHoldMaxMs`), then it seals with the new key whoever showed it (a member who never got it is cut off from the minter's media until a resend lands, as before).
2. **Opening:** every epoch from the one sealed with on (the newest included at once: the others may already seal with it); an epoch no longer sealed with opens for 3 s after this device stopped sealing with it (`kPreviousEpochGraceMs`), then never.
3. A key taken from a peer (or the attach's first key) seals at once; a newer rotation during a hold replaces it (the hold waits for the newest).

**Security window (V003's property):** the removed participant can open the minter's media until every remaining participant holds the new key — in practice the key's delivery time (~1 s), at most 3 s after the rotation — and each other member's media until the key reaches that member (as before: unavoidable without a hold of everyone). After the rotation completes (everyone seals with the new epoch) nothing they send opens for the removed one; the old epoch stops opening frames 3 s later. Acceptable: a few seconds of the call the leaver was in a moment ago, which V003 already allowed (~2 s overlap), and the removed participant must also still be subscribed at the hop to get it.

**What is left:** the skew between the others' copies of the key: one who gets it first seals with it at once, and a frame of theirs may not open for one who gets it a moment later (a frame or two in the lab).

**Rationale:** the others' own frames already say they hold the key; waiting for them fixes the gap at its root (the minter switching early) without an ack on the wire.
**Alternatives:** a fixed delay for everyone (the window would be the delay, not the delivery time, and a slow delivery still gaps); an explicit key ack (a wire change, for what the frames already say); receivers buffering frames until the key lands (late audio is dropped by the jitter buffer anyway, V065).

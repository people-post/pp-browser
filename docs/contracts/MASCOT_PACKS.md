# Mascot look packs

**Tier:** contract

**Status:** Built (mascot look packs, steps P2/P3), not yet live: the signing key and the
URL are placeholders (§ Open items), so the app neither fetches nor takes a pack yet.
**Related:** [SIGNED_EXTENSIONS.md](SIGNED_EXTENSIONS.md) (signed bytes, typed blobs, the receiver's order),
[DATA_LAYOUT.md](DATA_LAYOUT.md) (`{data_dir}/mascot/`, `ai_dot_look`), [COMPATIBILITY.md](COMPATIBILITY.md),
release-compatibility INVENTORY S5–S6.

The assistant mascot's looks can change without an app release: the app fetches one public, signed JSON file at most
once a day, checks all of it, and joins its looks to the built-in ones (a–g everyday, h Christmas). A pack can add
looks, replace an everyday look's drawing, and show a look on given dates (holidays) to users whose look setting is
Automatic. A pack holds only pictures (SVG) and style rules (a checked subset of RCSS): no code.

Code: `src/gui/shell/MascotPackFile.{h,cpp}` (format, constants, reading), `MascotPackRules.{h,cpp}` (the content
rules), `MascotPackCache.{h,cpp}` (disk), `MascotPack.{h,cpp}` (joining, the looks in use), `src/gui/MascotPackController.{h,cpp}`
(fetch, apply, crash guard, preview), `src/gui/tools/MascotPackCheckMain.cpp` (the rules as a command),
`scripts/mascot/pack_mascot.py` (build, sign, preview).

## Where

| Constant (`MascotPackFile.h`, the only place each is set) | Value |
|---|---|
| `kMascotPackUrl` | `https://www.ppdude.org/media/mascot/packs-v1.json` — **placeholder**, path to be confirmed with the website's owner |
| `kMascotPackPublicKeyB64` | `""` — **placeholder**: no key, so nothing is fetched or taken (§ Open items) |
| `kMascotPackMinVersion` | `1` — raised to the published version at each app release |

## The file (format 1)

```json
{
  "format_version": 1,
  "payload_b64": "<standard base64 of the payload's exact UTF-8 bytes>",
  "sig_b64": "<typed ML-DSA-65 signature, standard base64: 0x01 ‖ 3309 bytes>"
}
```

Signed bytes (SIGNED_EXTENSIONS § Signed bytes; the `u8` is `format_version`, read outside):

```
"pp-browser:mascot-pack" 00 ‖ u8 1 ‖ LenBytes(payload) ‖ ext area (u64 0: format 1 has no entries)
```

The signature covers the payload bytes as they are, so no JSON canonicalisation is needed. The public key is a typed
ML-DSA-65 key (`0x01 ‖ 1952 bytes`). Unknown outer fields are ignored (the tool's preview file adds `"preview": true`
and has no `sig_b64`).

The payload:

```json
{
  "version": 12,
  "looks": [
    {
      "id": "snow-2026",
      "names": {"en": "Snowy", "zh-Hans": "雪人"},
      "icon": "<svg …>…</svg>",
      "layers": [
        {"part": 0, "classes": "", "svg": "<svg …>…</svg>"},
        {"part": 1, "classes": "ai-dot-eyes-front ai-dot-open", "group": "", "svg": "<svg …>…</svg>"}
      ],
      "rcss": ".ai-dot--pack-snow-2026.ai-dot--blink .ai-dot-eyes-front { animation: 1.2s cubic-in-out pack-snow-2026-bob; } @keyframes pack-snow-2026-bob { from { transform: translateY(0%); } 50% { transform: translateY(-8%) scale(1.05); } to { transform: translateY(0%); } }",
      "motion": {"tempo": "normal", "idle": ["blink", "sway"]},
      "act": "xmas-sleigh"
    }
  ],
  "schedule": [{"look": "snow-2026", "from": "2026-12-27", "to": "2026-12-31"}],
  "replace": {"d": "plain-blue"}
}
```

| Field | Meaning |
|---|---|
| `version` | Integer ≥ 1, one more than the published pack each time (the tool enforces it) |
| `looks[].id` | `[a-z0-9-]{1,32}`, unique, not a built-in id (`a`–`h`) |
| `names` | Settings button text by language tag (exact tag, then primary subtag, then `en`) |
| `icon` | Optional SVG for the Settings button (else the default look's picture) |
| `layers[]` | 1–24 SVG layers in drawing order: `part` 0 back bubble, 1 front, 2 over both; `classes` / `group` from the built-in looks' classes, so the built-in idle keyframes move them |
| `rcss` | Optional style rules scoped to `.ai-dot--pack-<id>` (§ Rules) |
| `motion` | `tempo` `normal` / `calm` / `slow`; `idle`: the built-in idle actions the look rotates through (unknown names are dropped) |
| `act` | Optional act played **only on a tap** (`xmas-sleigh` today; an unknown name: the usual poke). The format has no field that plays anything by itself |
| `schedule[]` | Automatic shows `look` from `from` to `to` (both included, real dates with their year: no yearly rule) |
| `replace{}` | An everyday built-in look (`a`–`g`) drawn with a pack look instead; it keeps its id, weekday and Settings place |

Precedence: the date table is read before the weekday, so a scheduled day wins over `replace`; on a day both the
pack's table and the built-in Christmas days (12-20…12-26) hold, the pack's look wins; the built-in Christmas look
stays the fallback for days the pack does not cover. Holiday looks show only under Automatic (Kenneth 2026-12-02).

## Validation

In the receiver's order (SIGNED_EXTENSIONS § The receiver's order); any failure refuses the **whole** file:

1. Size ≤ 512 KB; outer JSON; `format_version` = 1.
2. `payload_b64` base64; `sig_b64` a typed signature; the build's key a typed key (the empty placeholder never is).
3. `VerifyTyped` over the rebuilt signed bytes.
4. `version` ≥ the higher of `kMascotPackMinVersion` and the cached version; not on the device's blacklist.
5. Limits: ≤ 16 looks, ≤ 24 layers each, SVG ≤ 64 KB, RCSS ≤ 32 KB, ≤ 32 date entries, names ≤ 64 bytes of plain
   text (no `< > & { } "` or control characters), dates `YYYY-MM-DD` in order, tables naming only looks in the pack.

### Rules (`MascotPackRules.h`)

- **Layer classes and groups**: only the built-in looks' own `ai-dot-…` classes (computed from the built-in pack).
- **SVG** (layers and icon): one well-formed `<svg>` root (XML declaration and comments allowed before it); no
  DOCTYPE, ENTITY or CDATA, no `script`, `style`, `image`, `foreignObject`, `iframe`, `a`, `feImage`, no event
  attributes (`on…=`), no `javascript:` or `data:`; `href` / `xlink:href` and `url(` only to `#id` inside the picture.
  PNG is not accepted in format 1.
- **RCSS**: comments are dropped; no strings, escapes, `!important`, control characters or `url(`; only rules and
  `@keyframes` (every other at-rule refused: `@import`, `@media`, `@decorator`, `@spritesheet`, `@font-face`, …).
  Every selector of a comma group starts `.ai-dot--pack-<id>`, may add state classes on that element
  (`ai-dot--<idle action>`, `ai-dot--shown`, `ai-dot--pack`), then needs at least one descendant (space) or child
  (`>`) step of whitelisted layer / figure classes: no `~`, `+`, ids, tags, attributes, pseudo-classes or `*`, and no
  rule on the mascot's own element (it carries the dot's placement). `@keyframes` names start `pack-<id>-`; stops are
  `from`, `to` or 0–100%. Properties: `transform` (only `rotate`, `scale` 0.5–1.5, `translate` in percent ≤ 50, the
  same inside keyframes), `transform-origin` (keywords or 0–100%), `opacity` 0–1, `visibility`, `animation*` (names
  `pack-<id>-…`), `transition*`. The host gives a pack look's element `overflow: hidden` (`.ai-dot--pack`).

So the worst a signed pack can do is draw the mascot wrong: it cannot cover, hide or take taps from the rest of the
screen, and makes the app load nothing from anywhere.

## Client behaviour

- **Fetch**: one GET of `kMascotPackUrl`, 30 s after the first frame and again when the app comes to the front, at most
  once per 24 h; a failed fetch counts as the day's try. Headers sent by the app: `Accept: application/json` only —
  no account, device id, token, `X-PP-Client` or User-Agent (pp-cpp-core's `HttpClient` sets no User-Agent; libcurl
  adds only `Host`). Public HTTPS only, 512 KB cap, no redirects, off the UI thread. Nothing is fetched while the
  build has no key, and never in the UI demo.
- **Store**: a fetched pack that passes is written whole to `{data_dir}/mascot/` (DATA_LAYOUT) and **not applied**
  then; it is applied at the next start, or when the app comes back to the front and no act is playing. File names
  are the app's (`<look>-<layer>.svg`), never the pack's; folders are joined at load time.
- **Load**: the cached file goes through every check again (key, minimum, rules) and each picture file must equal its
  payload text; anything missing or changed: the built-in looks. If the engine refuses the style rules, the built-in
  looks too.
- **Crash guard**: before a pack is applied, and before one of its looks is first drawn or its act first played in a
  run, its version is written to `applying.json`; the next frame drawn (or the act's end) removes it. A start that
  finds it still there puts that version on `blacklist.json` (never applied or taken again on this device), uses the
  built-in looks and writes the Diag line `mascot.pack what=blacklisted version=N`.
- **No reminders**: no notice, badge, prompt or setting about new looks (a product decision: new looks are a surprise).

### The look pref

`ai_dot_look` (`preferences.json`) holds `auto`, `a`–`g`, or any `[a-z0-9-]{1,32}` id; an id no look in use names is
**kept** (prefs are read before any pack loads) and auto's look is drawn; Settings then lights "Automatic" without
changing the pref; only the user's own choice replaces it. Anything else reads back as `auto`.

**An older app** (before this change; `origin/main` `ConfigJson.cpp`, `ProfilePrefsFromObject`) reads any value other
than `auto` and `a`–`g` back as `auto` and writes `auto` the next time it saves the profile's preferences. So going
back to an older build loses a picked pack look (the mascot shows Automatic); nothing crashes and nothing else is
touched. It never reads `{data_dir}/mascot/`.

## Preview (test builds only)

`config.json` `dev_mascot_pack` (a file path; CMake `PP_DEV_MASCOT_PACK` bakes one in) makes the app load that local
file instead of the downloaded packs: its signature is not checked, every other rule is; its pictures go to
`{data_dir}/mascot-preview/`; nothing is fetched or cached. Honoured only where the date override is
(`MascotPackPreviewPath`: a developer build, or a build with `PP_DEV_MASCOT_DATE` / `PP_DEV_MASCOT_PACK` baked in,
which CMake refuses for release builds). With `dev_mascot_date` it shows a holiday look on its day.
`pack_mascot.py preview` writes such a file without a key.

## Versioning and withdrawal

- A new pack is always the published version + 1 (`pack_mascot.py build --previous`), so a mistyped huge number cannot
  lock devices out of later packs.
- To withdraw or fix a look, publish a higher version without it (or fixed). Devices take it within a day.
- Each app release raises `kMascotPackMinVersion` to the published version, so an older pack still on the CDN cannot
  come back on a fresh install.
- A format change is a new `format_version` and a new file name (`packs-v2.json`); format 1 readers ignore it.

## Privacy

Every user gets the same file; the request carries no account, device or token, so the server learns only that an
address fetched the public file at some time. Whether the bucket and CDN keep access logs, and for how long, is the
website owner's to confirm (§ Open items); until then nothing may say "we keep no logs".

Proposed privacy-policy sentence (not yet in any legal document; to be added after the headers and logs are confirmed):

> The app downloads public decorative content from our website (such as holiday looks for the assistant). These
> requests contain no account information; our servers can see the IP address a request comes from, and we do not
> use it to identify you.

## How to publish a pack

Steps and commands (input folder, local preview, build and sign, upload, withdraw or replace):
[ops/MASCOT_PACKS_PUBLISHING.md](../ops/MASCOT_PACKS_PUBLISHING.md). `scripts/mascot/pack_mascot.py` takes any input
folder path; nothing in this repository assumes where the art is kept.

## Open items

- The signing key: who keeps the private half and where (offline), decided by the owner with the security owner;
  then `kMascotPackPublicKeyB64` is set. Until then no pack is fetched or taken.
- The URL path under `media/` and its cache time; whether bucket / CDN access logs are on and how long they are kept.
- A pp-specs vector file for these signed bytes (SIGNED_EXTENSIONS § Vector files); today the bytes are frozen by
  `MascotPackFileTest.TheSignedBytesAreFrozen`.

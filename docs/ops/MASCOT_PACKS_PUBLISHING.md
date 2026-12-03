# How to publish a mascot look pack

The format, the rules and what the app does are in [contracts/MASCOT_PACKS.md](../contracts/MASCOT_PACKS.md). This
page is the publishing steps. The tool takes any input folder; where the art is kept is up to its owners.

> Not live yet: the signing key and the URL are placeholders (the contract's Open items). Until the public key is in
> the build, the app fetches nothing, so only the local preview (step 3) works.

## 1. Set up (once)

```sh
cmake --build build --target pp_mascot_pack_check -j8   # the app's own checks, used by the tool (desktop build with tests)
export PP_OPENSSL=/opt/homebrew/bin/openssl             # signing needs OpenSSL 3.5+ (macOS's own openssl is too old)
```

The private key is kept offline by its custodian and never goes into a repository, a chat or a shared drive.

## 2. Make the input folder

```
<folder>/
  manifest.json   the looks, their layers, names, motion, dates
  *.svg           one picture per layer, plus an optional Settings icon
  *.rcss          optional style rules
```

A working example: `src/gui/tests/data/mascot_pack_sample/`. Ids are `[a-z0-9-]{1,32}` (not `a`–`h`); `schedule`
dates are real dates with their year; a look without dates is offered in Settings; `replace` redraws an everyday look.
What classes, SVG and RCSS may contain: the contract's § Rules.

## 3. Check it and preview it locally (no key needed)

```sh
python3 scripts/mascot/pack_mascot.py preview --src <folder> --out <output dir>/mascot-preview.json
```

A refusal names the look and the file, e.g. `look 'spring-2027', layer 1 (eyes.svg): a picture with <image`.

Load the preview in a test build (developer builds, or builds with `PP_DEV_MASCOT_DATE` / `PP_DEV_MASCOT_PACK`; never
release builds), together with the date the look should show on:

- Desktop developer build — in the test `config.json` (a scratch `PP_BROWSER_CONFIG`, never a real profile):
  `"dev_mascot_pack": "<path>/mascot-preview.json", "dev_mascot_date": "2027-02-05"`.
- iOS simulator / tester build — at configure time:
  `cmake … -DPP_DEV_MASCOT_PACK=<absolute path> -DPP_DEV_MASCOT_DATE=2027-02-05`
  (the simulator reads the Mac's path; a real device needs the file somewhere the app can read: not yet tried).

The log says `mascot pack PREVIEW from … in use`, or `mascot pack preview refused (…): <why>`.

## 4. Build and sign (the key's custodian)

```sh
# The first pack ever:
python3 scripts/mascot/pack_mascot.py build --src <folder> --key <private key.pem> --first --out packs-v1.json
# Every later one: the published pack is read and verified, and the new version is its version + 1.
python3 scripts/mascot/pack_mascot.py build --src <folder> --key <private key.pem> \
  --previous https://www.ppdude.org/media/mascot/packs-v1.json --out packs-v1.json
```

The tool checks with the app's rules, signs, then reads the result back the way the app does before writing it. The
version cannot be typed by hand (a huge number would lock every device out of later packs). A new key pair:
`pack_mascot.py keygen --private-out <key.pem> --public-out <key.pub>` (offline; `key.pub` goes into
`kMascotPackPublicKeyB64`).

## 5. Upload

Upload `packs-v1.json` to the website bucket's `media/mascot/` by its manual media upload. **The path and the command
are placeholders until the website's owner confirms them.** Upload a few days early: a device fetches at most once a
day, and applies a new pack at its next start or return to the front.

## 6. Confirm on a tester device

With a tester build whose date override is on the look's day, open the app (a day after its last fetch) and look at the
log: `mascot pack version N stored`, then `mascot pack version N in use`; a refusal is `fetched pack refused (…)`.

## 7. Withdraw or replace

- Publish a higher version without the look, or with it fixed (steps 4–5). Devices take it within a day; no app
  release is needed.
- An older pack left on the CDN is harmless: devices never take a version below their cached one, and each app release
  raises `kMascotPackMinVersion` (`src/gui/shell/MascotPackFile.h`) to the published version, so fresh installs skip it.
- A pack that crashes the app is blacklisted by each device at its next start (built-in looks, Diag line
  `mascot.pack what=blacklisted`); a fixed, higher version is taken again normally.
- To stop all downloaded looks: a pack needs at least one look, so publish a higher version whose only look is
  scheduled on a past date. Users who had picked a withdrawn look see Automatic; their stored choice is kept.

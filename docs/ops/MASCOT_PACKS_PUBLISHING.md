# How to publish a mascot look pack

The formats, the rules and what the app does are in [contracts/MASCOT_PACKS.md](../contracts/MASCOT_PACKS.md). This
page is the publishing steps. The tool takes any input folder; where the art is kept is up to its owners.

> Not live yet: the root keys and the API paths are placeholders (the contract's Open items). Until the root public
> keys are in the build, the app fetches nothing, so only the local preview (step 3) works.

## 1. Set up (once)

```sh
cmake --build build --target pp_mascot_pack_check -j8   # the app's own checks, used by the tool (desktop build with tests)
export PP_OPENSSL=/opt/homebrew/bin/openssl             # signing needs OpenSSL 3.5+ (macOS's own openssl is too old)
```

Keys (offline, by their custodians; a private key never goes into a repository, a chat or a shared drive):

```sh
python3 scripts/mascot/pack_mascot.py keygen --private-out root.pem   --public-out root.pub     # primary root
python3 scripts/mascot/pack_mascot.py keygen --private-out backup.pem --public-out backup.pub   # backup root
python3 scripts/mascot/pack_mascot.py keygen --private-out sign-2026a.pem --public-out sign-2026a.pub  # a signing key
```

`root.pub` and `backup.pub` go into `kMascotRootKeysB64` (`src/gui/shell/MascotPackFile.h`) in an app release. Roots
only sign key lists; signing keys only sign packs.

## 2. Publish a key list (first time, and whenever signing keys change)

`keys.json` names the signing keys (public key files beside it; dates UTC, both included):

```json
{"keys": [{"key_id": "sign-2026a", "public_key_file": "sign-2026a.pub",
           "not_before": "2026-12-01", "not_after": "2027-12-31"}]}
```

```sh
python3 scripts/mascot/pack_mascot.py keylist --root-key root.pem --keys keys.json --first --out mascot-keys.json
# later: the published list is read and verified, and the new list_version is its version + 1
python3 scripts/mascot/pack_mascot.py keylist --root-key root.pem --keys keys.json \
  --previous <published key list: file or https URL> --out mascot-keys.json
```

## 3. Make the input folder, check it and preview it locally (no key needed)

```
<folder>/
  manifest.json   the looks, their layers, names, motion, dates
  *.svg           one picture per layer, plus an optional Settings icon
  *.rcss          optional style rules
```

A working example: `src/gui/tests/data/mascot_pack_sample/`. Ids are `[a-z0-9-]{1,32}` (not `a`–`h`, `auto`,
`none`, `default`); `schedule` dates are real dates with their year; a look without dates is offered in Settings;
`replace` redraws an everyday look. What classes, SVG and RCSS may contain: the contract's § Rules.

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

## 4. Build and sign the pack (a signing key's custodian)

```sh
# The first pack ever:
python3 scripts/mascot/pack_mascot.py build --src <folder> --key sign-2026a.pem --key-id sign-2026a \
  --first --out mascot-pack.json
# Every later one: the published pack is read and verified, and the new version is its version + 1.
python3 scripts/mascot/pack_mascot.py build --src <folder> --key sign-2026a.pem --key-id sign-2026a \
  --previous <published pack: file or https URL> --out mascot-pack.json
# (published pack signed by another key: add --previous-public-key <that key>.pub)
```

The tool checks with the app's rules, signs, then reads the result back the way the app does before writing it. The
version cannot be typed by hand (the app also refuses anything above 10^9).

## 5. Upload

Give `mascot-keys.json` and `mascot-pack.json` to the API owner's upload for each backend that should show the look
(prod, staging, dev): they are served at `<api base>/v1/mascot/keys` and `<api base>/v1/mascot/packs`. **The paths and
the upload procedure are placeholders until the API owner confirms them.** Publish a new key list before the first pack
it signs. Upload a few days early: a device fetches at most about once a day and applies what it got at its next start
or return to the front.

## 6. Confirm on a tester device

With a tester build of that backend whose date override is on the look's day, open the app (a day after its last
fetch) and look at the log: `mascot key list N stored`, `mascot pack version N stored`, then `mascot pack version N in
use`; a refusal is `fetched key list refused (…)` or `fetched pack refused (…)`.

## 7. Withdraw, replace, rotate, revoke

- **Withdraw or fix a look**: publish a higher pack version without it, or with it fixed (step 4–5). Republishing the
  same version changes nothing for devices that already hold it.
- **An older pack** left online is harmless: devices never take a version below their cached one, and each app release
  raises `kMascotPackMinVersion` to the published version, so fresh installs skip it too.
- **A pack that crashes the app** is blacklisted by each device after two unclean starts in a row (built-in looks, Diag
  line `mascot.pack what=blacklisted`); a fixed, higher version is taken again normally.
- **Stop all downloaded looks**: a pack needs at least one look, so publish a higher version whose only look is
  scheduled on a past date. Users who had picked a withdrawn look see Automatic; their stored choice is kept.
- **Rotate the signing key**: publish a key list naming both keys, then packs signed by the new key, then a key list
  without the old one.
- **Emergency revoke** (a signing key leaked): publish a key list without it, signed by a root. Devices drop packs
  signed by it at their next list fetch, even one on screen.
- **A root**: lost or retired primary → sign key lists with the backup root (no app update); the next app release puts
  a new pair into `kMascotRootKeysB64`. Changing the roots always needs an app release.

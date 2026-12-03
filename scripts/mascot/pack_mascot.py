#!/usr/bin/env python3
"""Builds, checks and signs the mascot's look packs and key lists (docs/contracts/MASCOT_PACKS.md; how to publish:
docs/ops/MASCOT_PACKS_PUBLISHING.md). FOLDER may be any path: the art can live anywhere.

    pack_mascot.py preview --src FOLDER --out preview.json
        An unsigned file for the app's local preview (config.json `dev_mascot_pack`, test builds only). No key needed.

    pack_mascot.py build --src FOLDER --key SIGN.pem --key-id ID --out pack.json (--previous FILE_OR_URL | --first)
        The pack to publish: FOLDER/manifest.json and the files it names, checked with the app's own rules, numbered
        (the published pack's version + 1, read from --previous and verified, with this key when the published pack
        has the same key id, else with --previous-public-key; --first: --min-version, default 1), signed with the
        signing key SIGN.pem under its key id (read at run time, never written anywhere), then read back the way the app
        reads it before it is written to --out.

    pack_mascot.py keylist --root-key ROOT.pem --keys KEYS.json --out keys.json (--previous FILE_OR_URL | --first)
        The key list to publish: the signing keys in KEYS.json (see below), numbered (the published list's version
        + 1, verified with this root or --previous-root-public; --first: 1), signed with a root key, read back the way
        the app reads it. Taking a key out of the list revokes it on every device at its next list fetch.

    pack_mascot.py keygen --private-out KEY.pem --public-out KEY.pub
        A new ML-DSA-65 key pair, for a root or a signing key. Run it offline; a private key never goes into a
        repository. KEY.pub holds the typed public key (standard base64): a root's goes into kMascotRootKeysB64
        (src/gui/shell/MascotPackFile.h), a signing key's into KEYS.json.

    pack_mascot.py pubkey --key KEY.pem
        Prints the typed public key of a private key.

The checks are the app's own, run through `pp_mascot_pack_check` (src/gui/tools/MascotPackCheckMain.cpp; build it
with `cmake --build build --target pp_mascot_pack_check`): this tool keeps no copy of the rules. It is found with
--checker, PP_MASCOT_PACK_CHECK, or as the newest one built under the repository's build*/ folders. A refusal names
the look and the file to fix.

Signing uses OpenSSL 3.5 or newer (ML-DSA-65, pure, empty context: the app's pp-cpp-crypto MlDsa::Verify). Set
PP_OPENSSL to its path when `openssl` on the PATH is older (macOS's own is LibreSSL; Homebrew's is new enough).

Exit codes: 0 done, 1 refused (the reason on stderr), 2 usage, 3 no ML-DSA-capable openssl, 4 no checker built.

The manifest (file names relative to FOLDER, no "..", no absolute paths):

    {"looks": [{"id": "snow-2026", "names": {"en": "Snowy"}, "icon": "icon.svg",
                "layers": [{"part": 0, "classes": "", "svg": "body.svg"},
                           {"part": 1, "classes": "ai-dot-eyes-front ai-dot-open", "svg": "eyes.svg"}],
                "rcss": "look.rcss", "motion": {"tempo": "normal", "idle": ["blink", "sway"]}}],
     "schedule": [{"look": "snow-2026", "from": "2026-12-27", "to": "2026-12-31"}],
     "replace": {"d": "snow-2026"}}

KEYS.json (public key files relative to it; dates are UTC: not_before from 00:00:00, not_after to 23:59:59):

    {"keys": [{"key_id": "sign-2026a", "public_key_file": "sign-2026a.pub",
               "not_before": "2026-12-01", "not_after": "2027-12-31"}]}
"""
import argparse
import base64
import calendar
import datetime
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.request

PACK_DOMAIN = b"pp-browser:mascot-pack"
KEYS_DOMAIN = b"pp-browser:mascot-keys"
FORMAT_VERSION = 1
ALG_ML_DSA_65 = 1
PUBLIC_KEY_BYTES = 1952
SIGNATURE_BYTES = 3309
MAX_PACK_BYTES = 512 * 1024
MAX_KEYS_BYTES = 64 * 1024
ID_RE = re.compile(r"^[a-z0-9-]{1,32}$")
# The SubjectPublicKeyInfo head of an ML-DSA-65 key (OID 2.16.840.1.101.3.4.3.18), the raw key after it.
SPKI_PREFIX = bytes.fromhex("308207b2300b0609608648016503040312038207a100")


class Refused(Exception):
    pass


# --- The checks: the app's own (pp_mascot_pack_check) -------------------------------------------------------------

def find_checker(explicit):
    for candidate in (explicit, os.environ.get("PP_MASCOT_PACK_CHECK")):
        if candidate:
            if not os.path.isfile(candidate):
                raise Refused(f"no checker at {candidate}")
            return candidate
    repo = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    found = [p for pattern in ("build*/**/pp_mascot_pack_check", "build*/**/pp_mascot_pack_check.exe")
             for p in glob.glob(os.path.join(repo, pattern), recursive=True) if os.path.isfile(p)]
    if not found:
        print("needs the app's checker: cmake --build build --target pp_mascot_pack_check (or pass --checker)",
              file=sys.stderr)
        sys.exit(4)
    return max(found, key=os.path.getmtime)


def explain(detail, manifest):
    """The checker's `look N: layer K: …` with the manifest's names, so the message names the file to fix."""
    m = re.match(r"look (\d+): (.*)$", detail)
    if not m or manifest is None:
        return detail
    index, rest = int(m.group(1)), m.group(2)
    looks = manifest.get("looks", [])
    look = looks[index] if index < len(looks) else {}
    where = f"look {look.get('id', index)!r}"
    layer = re.match(r"layer (\d+): (.*)$", rest)
    if layer:
        layers = look.get("layers", [])
        k = int(layer.group(1))
        name = layers[k].get("svg") if k < len(layers) else None
        return f"{where}, layer {k}" + (f" ({name})" if name else "") + ": " + layer.group(2)
    for field in ("icon", "rcss"):
        if rest.startswith(field + ": "):
            return f"{where}, {look.get(field, field)}: " + rest[len(field) + 2:]
    return f"{where}: {rest}"


def check_with_app(checker, args, manifest=None):
    done = subprocess.run([checker] + args, capture_output=True, text=True)
    line = (done.stdout or done.stderr).strip()
    if done.returncode != 0:
        detail = line.split(": ", 1)[1] if line.startswith("refused") and ": " in line else line
        raise Refused(explain(detail, manifest))
    return line


# --- Signing (OpenSSL) --------------------------------------------------------------------------------------------

def openssl():
    return os.environ.get("PP_OPENSSL", "openssl")


def require_ml_dsa():
    try:
        out = subprocess.run([openssl(), "list", "-signature-algorithms"], capture_output=True, text=True)
    except OSError:
        out = None
    if not out or out.returncode != 0 or "ML-DSA-65" not in out.stdout:
        print("needs OpenSSL 3.5+ with ML-DSA-65 (set PP_OPENSSL)", file=sys.stderr)
        sys.exit(3)


def run(args):
    done = subprocess.run(args, capture_output=True)
    if done.returncode != 0:
        raise Refused("openssl failed: " + done.stderr.decode(errors="replace").strip())
    return done.stdout


def u64(n):
    return n.to_bytes(8, "big")


def pack_signed_bytes(key_id, payload):
    """domain ‖ 0x00 ‖ u8 format ‖ LenUtf8(key_id) ‖ LenBytes(payload) ‖ ext area (none): MascotPackSignedBytes."""
    kid = key_id.encode("utf-8")
    return PACK_DOMAIN + b"\x00" + bytes([FORMAT_VERSION]) + u64(len(kid)) + kid + u64(len(payload)) + payload + u64(0)


def keys_signed_bytes(payload):
    """domain ‖ 0x00 ‖ u8 format ‖ LenBytes(payload) ‖ ext area (none): MascotKeysSignedBytes."""
    return KEYS_DOMAIN + b"\x00" + bytes([FORMAT_VERSION]) + u64(len(payload)) + payload + u64(0)


def raw_public_key(key_path):
    der = run([openssl(), "pkey", "-in", key_path, "-pubout", "-outform", "DER"])
    if len(der) != len(SPKI_PREFIX) + PUBLIC_KEY_BYTES or der[:len(SPKI_PREFIX)] != SPKI_PREFIX:
        raise Refused(f"{key_path} is not an ML-DSA-65 key")
    return der[-PUBLIC_KEY_BYTES:]


def typed_b64(raw):
    return base64.b64encode(bytes([ALG_ML_DSA_65]) + raw).decode()


def raw_from_typed_file(path):
    """A .pub file (typed key, base64) as raw key bytes."""
    with open(path) as f:
        typed = base64.b64decode(f.read().strip(), validate=True)
    if len(typed) != PUBLIC_KEY_BYTES + 1 or typed[0] != ALG_ML_DSA_65:
        raise Refused(f"{path} is not a typed ML-DSA-65 public key")
    return typed[1:]


def write(path, data):
    with open(path, "wb") as f:
        f.write(data)


def sign(key_path, message, work):
    msg, sig = os.path.join(work, "message.bin"), os.path.join(work, "signature.bin")
    write(msg, message)
    run([openssl(), "pkeyutl", "-sign", "-inkey", key_path, "-rawin", "-in", msg, "-out", sig])
    with open(sig, "rb") as f:
        signature = f.read()
    if len(signature) != SIGNATURE_BYTES:
        raise Refused("not an ML-DSA-65 signature")
    return signature


def verify(public_raw, message, signature, work):
    pub, msg, sig = (os.path.join(work, n) for n in ("public.der", "previous.bin", "previous.sig"))
    write(pub, SPKI_PREFIX + public_raw)
    write(msg, message)
    write(sig, signature)
    done = subprocess.run([openssl(), "pkeyutl", "-verify", "-pubin", "-keyform", "DER", "-inkey", pub, "-rawin",
                           "-in", msg, "-sigfile", sig], capture_output=True)
    return done.returncode == 0


def read_published(src, max_bytes):
    if src.startswith("https://"):
        with urllib.request.urlopen(src, timeout=30) as r:  # a published file: public, no credentials
            return r.read(max_bytes + 1).decode("utf-8")
    with open(src, encoding="utf-8") as f:
        return f.read()


def outer_parts(text, what):
    outer = json.loads(text)
    if outer.get("format_version") != FORMAT_VERSION:
        raise Refused(f"the published {what} is not format 1")
    payload = base64.b64decode(outer["payload_b64"], validate=True)
    sig = base64.b64decode(outer["sig_b64"], validate=True)
    if len(sig) != SIGNATURE_BYTES + 1 or sig[0] != ALG_ML_DSA_65:
        raise Refused(f"the published {what}'s signature is not ML-DSA-65")
    return outer, payload, sig[1:]


# --- Payloads -----------------------------------------------------------------------------------------------------

def source_file(folder, name, kind):
    if not isinstance(name, str) or not name or os.path.isabs(name) or ".." in name.replace("\\", "/").split("/"):
        raise Refused(f"a {kind} file name that leaves the folder: {name!r}")
    path = os.path.join(folder, name)
    if not os.path.isfile(path):
        raise Refused(f"{name} is named but not in {folder}")
    with open(path, encoding="utf-8") as f:
        return f.read()


def build_payload(folder, version):
    try:
        with open(os.path.join(folder, "manifest.json"), encoding="utf-8") as f:
            manifest = json.load(f)
    except json.JSONDecodeError as e:
        raise Refused(f"manifest.json is not valid JSON: {e}")
    payload = {"version": version, "looks": []}
    for look in manifest.get("looks", []):
        out = {k: v for k, v in look.items() if k not in ("icon", "layers", "rcss")}
        if "icon" in look:
            out["icon"] = source_file(folder, look["icon"], "icon")
        out["layers"] = []
        for layer in look.get("layers", []):
            entry = {k: v for k, v in layer.items() if k != "svg"}
            entry["svg"] = source_file(folder, layer.get("svg"), "picture")
            out["layers"].append(entry)
        if "rcss" in look:
            out["rcss"] = source_file(folder, look["rcss"], "style")
        payload["looks"].append(out)
    for key in ("schedule", "replace"):
        if key in manifest:
            payload[key] = manifest[key]
    return manifest, payload


def checked_payload(args, work, version):
    """The pack payload's bytes, after the app's own checks passed on them."""
    manifest, payload = build_payload(args.src, version)
    payload_bytes = json.dumps(payload, ensure_ascii=False, separators=(",", ":"), sort_keys=True).encode("utf-8")
    path = os.path.join(work, "payload.json")
    write(path, payload_bytes)
    check_with_app(find_checker(args.checker), ["payload", path], manifest)
    return manifest, payload, payload_bytes


def utc_seconds(date_text, end_of_day):
    try:
        day = datetime.date.fromisoformat(date_text)
    except (TypeError, ValueError):
        raise Refused(f"KEYS.json: {date_text!r} is not a YYYY-MM-DD date")
    seconds = calendar.timegm(day.timetuple())
    return seconds + 86399 if end_of_day else seconds


# --- Commands -----------------------------------------------------------------------------------------------------

def cmd_keygen(args):
    require_ml_dsa()
    if os.path.exists(args.private_out):
        raise Refused("the private key file exists already")
    run([openssl(), "genpkey", "-algorithm", "ML-DSA-65", "-out", args.private_out])
    os.chmod(args.private_out, 0o600)
    with open(args.public_out, "w") as f:
        f.write(typed_b64(raw_public_key(args.private_out)) + "\n")


def cmd_pubkey(args):
    require_ml_dsa()
    print(typed_b64(raw_public_key(args.key)))


def cmd_build(args):
    require_ml_dsa()
    if not ID_RE.match(args.key_id):
        raise Refused("--key-id must be [a-z0-9-]{1,32}")
    checker = find_checker(args.checker)
    out_dir = os.path.dirname(os.path.abspath(args.out))
    with tempfile.TemporaryDirectory(prefix=".pack-mascot-", dir=out_dir) as work:  # beside the output
        public_raw = raw_public_key(args.key)
        if args.first:
            version = args.min_version
        else:
            outer, payload, sig = outer_parts(read_published(args.previous, MAX_PACK_BYTES), "pack")
            previous_id = outer.get("key_id", "")
            if previous_id == args.key_id:
                previous_key = public_raw
            elif args.previous_public_key:
                previous_key = raw_from_typed_file(args.previous_public_key)
            else:
                raise Refused(f"the published pack is signed by key {previous_id!r}: pass --previous-public-key")
            if not verify(previous_key, pack_signed_bytes(previous_id, payload), sig, work):
                raise Refused("the published pack does not verify with that key")
            # The published version + 1, never a number typed by hand (a too-large one would lock devices out).
            version = int(json.loads(payload)["version"]) + 1
        manifest, payload, payload_bytes = checked_payload(args, work, version)
        signature = sign(args.key, pack_signed_bytes(args.key_id, payload_bytes), work)
        outer = {"format_version": FORMAT_VERSION, "key_id": args.key_id,
                 "payload_b64": base64.b64encode(payload_bytes).decode(),
                 "sig_b64": base64.b64encode(bytes([ALG_ML_DSA_65]) + signature).decode()}
        text = json.dumps(outer, separators=(",", ":")) + "\n"
        if len(text.encode()) > MAX_PACK_BYTES:
            raise Refused("the pack is over 512 KB: make the pictures smaller or ship fewer looks")
        staged = os.path.join(work, "pack.json")
        write(staged, text.encode())
        # Read back the way the app reads it: format, the signature by this key id, every rule.
        check_with_app(checker, ["pack", staged, args.key_id, typed_b64(public_raw)], manifest)
        shutil.copyfile(staged, args.out)
    print(f"packed and verified version {version} (key {args.key_id}): {len(payload['looks'])} looks, "
          f"{len(text)} bytes -> {args.out}")


def cmd_keylist(args):
    require_ml_dsa()
    checker = find_checker(args.checker)
    out_dir = os.path.dirname(os.path.abspath(args.out))
    with open(args.keys, encoding="utf-8") as f:
        spec = json.load(f)
    folder = os.path.dirname(os.path.abspath(args.keys))
    keys = []
    for key in spec.get("keys", []):
        kid = key.get("key_id", "")
        if not isinstance(kid, str) or not ID_RE.match(kid):
            raise Refused(f"KEYS.json: key_id {kid!r} is not [a-z0-9-]{{1,32}}")
        name = key.get("public_key_file", "")
        if not name or os.path.isabs(name) or ".." in name.replace("\\", "/").split("/"):
            raise Refused(f"KEYS.json: public_key_file {name!r} leaves the folder")
        keys.append({"key_id": kid, "public_key_b64": typed_b64(raw_from_typed_file(os.path.join(folder, name))),
                     "not_before": utc_seconds(key.get("not_before"), False),
                     "not_after": utc_seconds(key.get("not_after"), True)})
    with tempfile.TemporaryDirectory(prefix=".pack-mascot-", dir=out_dir) as work:
        root_raw = raw_public_key(args.root_key)
        if args.first:
            version = 1
        else:
            _, payload, sig = outer_parts(read_published(args.previous, MAX_KEYS_BYTES), "key list")
            candidates = [root_raw] + ([raw_from_typed_file(args.previous_root_public)]
                                       if args.previous_root_public else [])
            if not any(verify(c, keys_signed_bytes(payload), sig, work) for c in candidates):
                raise Refused("the published key list is not signed by this root (pass --previous-root-public)")
            version = int(json.loads(payload)["list_version"]) + 1
        payload_bytes = json.dumps({"list_version": version, "keys": keys}, separators=(",", ":"),
                                   sort_keys=True).encode("utf-8")
        signature = sign(args.root_key, keys_signed_bytes(payload_bytes), work)
        outer = {"format_version": FORMAT_VERSION, "payload_b64": base64.b64encode(payload_bytes).decode(),
                 "sig_b64": base64.b64encode(bytes([ALG_ML_DSA_65]) + signature).decode()}
        text = json.dumps(outer, separators=(",", ":")) + "\n"
        staged = os.path.join(work, "keys.json")
        write(staged, text.encode())
        check_with_app(checker, ["keys", staged, typed_b64(root_raw)])
        shutil.copyfile(staged, args.out)
    print(f"key list version {version} signed and verified: {len(keys)} keys -> {args.out}")


def cmd_preview(args):
    out_dir = os.path.dirname(os.path.abspath(args.out))
    with tempfile.TemporaryDirectory(prefix=".pack-mascot-", dir=out_dir) as work:
        _, payload, payload_bytes = checked_payload(args, work, 1)
    outer = {"format_version": FORMAT_VERSION, "payload_b64": base64.b64encode(payload_bytes).decode(), "preview": True}
    with open(args.out, "w") as f:
        f.write(json.dumps(outer, separators=(",", ":")) + "\n")
    print(f"preview file (unsigned, for a test build's local preview only): {len(payload['looks'])} looks -> {args.out}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    checker_help = "pp_mascot_pack_check (default: PP_MASCOT_PACK_CHECK or the newest built)"
    v = sub.add_parser("preview")
    v.add_argument("--src", required=True)
    v.add_argument("--out", required=True)
    v.add_argument("--checker", help=checker_help)
    b = sub.add_parser("build")
    b.add_argument("--src", required=True)
    b.add_argument("--key", required=True, help="the signing key's private key file")
    b.add_argument("--key-id", required=True, help="its id in the published key list")
    b.add_argument("--out", required=True)
    b.add_argument("--checker", help=checker_help)
    which = b.add_mutually_exclusive_group(required=True)
    which.add_argument("--previous", help="the published pack: a file or an https:// URL")
    which.add_argument("--first", action="store_true", help="no pack published yet")
    b.add_argument("--previous-public-key", help="the .pub of the key the published pack is signed with, if another")
    b.add_argument("--min-version", type=int, default=1, help="with --first: the app's kMascotPackMinVersion")
    k = sub.add_parser("keylist")
    k.add_argument("--root-key", required=True, help="a root's private key file")
    k.add_argument("--keys", required=True, help="KEYS.json: the signing keys to list")
    k.add_argument("--out", required=True)
    k.add_argument("--checker", help=checker_help)
    which = k.add_mutually_exclusive_group(required=True)
    which.add_argument("--previous", help="the published key list: a file or an https:// URL")
    which.add_argument("--first", action="store_true", help="no key list published yet")
    k.add_argument("--previous-root-public", help="the .pub of the other root, if it signed the published list")
    g = sub.add_parser("keygen")
    g.add_argument("--private-out", required=True)
    g.add_argument("--public-out", required=True)
    p = sub.add_parser("pubkey")
    p.add_argument("--key", required=True)
    args = parser.parse_args()
    try:
        {"preview": cmd_preview, "build": cmd_build, "keylist": cmd_keylist, "keygen": cmd_keygen,
         "pubkey": cmd_pubkey}[args.command](args)
    except (Refused, OSError, ValueError, KeyError) as e:
        print("refused: " + str(e), file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Builds, checks and signs the mascot's look pack (docs/contracts/MASCOT_PACKS.md; how to publish one:
docs/ops/MASCOT_PACKS_PUBLISHING.md). FOLDER may be any path: the art can live anywhere, this repository included or not.

    pack_mascot.py preview --src FOLDER --out preview.json
        An unsigned file for the app's local preview (config.json `dev_mascot_pack`, test builds only). No key needed.

    pack_mascot.py build --src FOLDER --key KEY.pem --out packs-v1.json (--previous FILE_OR_URL | --first)
        The pack to publish: FOLDER/manifest.json and the files it names, checked with the app's own rules, numbered
        (the published pack's version + 1, read from --previous and verified with the key; --first: --min-version,
        default 1), signed with KEY.pem (read at run time, never written anywhere), then read back the way the app
        reads it (format, signature, rules) before it is written to --out.

    pack_mascot.py keygen --private-out KEY.pem --public-out KEY.pub
        A new ML-DSA-65 key pair. Run it offline; the private key never goes into a repository. KEY.pub holds the
        typed public key (standard base64) for kMascotPackPublicKeyB64 (src/gui/shell/MascotPackFile.h).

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

    {"looks": [{"id": "snow-2026", "names": {"en": "Snowy", "zh-Hans": "雪人"}, "icon": "icon.svg",
                "layers": [{"part": 0, "classes": "", "svg": "body.svg"},
                           {"part": 1, "classes": "ai-dot-eyes-front ai-dot-open", "svg": "eyes.svg"}],
                "rcss": "look.rcss", "motion": {"tempo": "normal", "idle": ["blink", "sway"]}}],
     "schedule": [{"look": "snow-2026", "from": "2026-12-27", "to": "2026-12-31"}],
     "replace": {"d": "snow-2026"}}
"""
import argparse
import base64
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.request

DOMAIN = b"pp-browser:mascot-pack"
FORMAT_VERSION = 1
ALG_ML_DSA_65 = 1
PUBLIC_KEY_BYTES = 1952
SIGNATURE_BYTES = 3309
MAX_FILE_BYTES = 512 * 1024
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
    if not m:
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


def check_with_app(checker, args, manifest):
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


def signed_bytes(payload_bytes, fmt=FORMAT_VERSION):
    """domain ‖ 0x00 ‖ u8 format ‖ LenBytes(payload) ‖ ext area (none): MascotPackSignedBytes in the app."""
    return DOMAIN + b"\x00" + bytes([fmt]) + len(payload_bytes).to_bytes(8, "big") + payload_bytes + \
        (0).to_bytes(8, "big")


def raw_public_key(key_path):
    der = run([openssl(), "pkey", "-in", key_path, "-pubout", "-outform", "DER"])
    if len(der) != len(SPKI_PREFIX) + PUBLIC_KEY_BYTES or der[:len(SPKI_PREFIX)] != SPKI_PREFIX:
        raise Refused("not an ML-DSA-65 key")
    return der[-PUBLIC_KEY_BYTES:]


def typed_b64(raw):
    return base64.b64encode(bytes([ALG_ML_DSA_65]) + raw).decode()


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


def published_version(text, public_raw, work):
    """The published pack's version, after its signature verifies with our key."""
    outer = json.loads(text)
    if outer.get("format_version") != FORMAT_VERSION:
        raise Refused("the published pack is not format 1")
    payload = base64.b64decode(outer["payload_b64"], validate=True)
    sig = base64.b64decode(outer["sig_b64"], validate=True)
    if len(sig) != SIGNATURE_BYTES + 1 or sig[0] != ALG_ML_DSA_65:
        raise Refused("the published pack's signature is not ML-DSA-65")
    if not verify(public_raw, signed_bytes(payload), sig[1:], work):
        raise Refused("the published pack is not signed with this key")
    return int(json.loads(payload)["version"])


# --- The payload --------------------------------------------------------------------------------------------------

def source_file(folder, name, kind):
    if not isinstance(name, str) or not name or os.path.isabs(name) or ".." in name.replace("\\", "/").split("/"):
        raise Refused(f"manifest.json: a {kind} file name that leaves the folder: {name!r}")
    path = os.path.join(folder, name)
    if not os.path.isfile(path):
        raise Refused(f"manifest.json names {name}, which is not in {folder}")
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
    """The payload's bytes, after the app's own checks passed on them."""
    manifest, payload = build_payload(args.src, version)
    payload_bytes = json.dumps(payload, ensure_ascii=False, separators=(",", ":"), sort_keys=True).encode("utf-8")
    path = os.path.join(work, "payload.json")
    write(path, payload_bytes)
    check_with_app(find_checker(args.checker), ["payload", path], manifest)
    return manifest, payload, payload_bytes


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
    checker = find_checker(args.checker)
    out_dir = os.path.dirname(os.path.abspath(args.out))
    with tempfile.TemporaryDirectory(prefix=".pack-mascot-", dir=out_dir) as work:  # beside the output
        public_raw = raw_public_key(args.key)
        if args.first:
            version = args.min_version
        else:
            src = args.previous
            if src.startswith("https://"):
                with urllib.request.urlopen(src, timeout=30) as r:  # the published pack: public, no credentials
                    text = r.read(MAX_FILE_BYTES + 1).decode("utf-8")
            else:
                with open(src, encoding="utf-8") as f:
                    text = f.read()
            # The published version + 1, never a number typed by hand (a too-large one would lock every device out
            # of the packs after it).
            version = published_version(text, public_raw, work) + 1
        manifest, payload, payload_bytes = checked_payload(args, work, version)
        signature = sign(args.key, signed_bytes(payload_bytes), work)
        outer = {"format_version": FORMAT_VERSION,
                 "payload_b64": base64.b64encode(payload_bytes).decode(),
                 "sig_b64": base64.b64encode(bytes([ALG_ML_DSA_65]) + signature).decode()}
        text = json.dumps(outer, separators=(",", ":")) + "\n"
        if len(text.encode()) > MAX_FILE_BYTES:
            raise Refused("the pack is over 512 KB: make the pictures smaller or ship fewer looks")
        staged = os.path.join(work, "packs.json")
        write(staged, text.encode())
        # Read back the way the app reads it: format, signature with this key, every rule.
        check_with_app(checker, ["file", staged, typed_b64(public_raw)], manifest)
        shutil.copyfile(staged, args.out)
    print(f"packed and verified version {version}: {len(payload['looks'])} looks, {len(text)} bytes -> {args.out}")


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
    v = sub.add_parser("preview")
    v.add_argument("--src", required=True)
    v.add_argument("--out", required=True)
    v.add_argument("--checker", help="pp_mascot_pack_check (default: PP_MASCOT_PACK_CHECK or the newest built)")
    b = sub.add_parser("build")
    b.add_argument("--src", required=True)
    b.add_argument("--key", required=True)
    b.add_argument("--out", required=True)
    b.add_argument("--checker", help="pp_mascot_pack_check (default: PP_MASCOT_PACK_CHECK or the newest built)")
    which = b.add_mutually_exclusive_group(required=True)
    which.add_argument("--previous", help="the published pack: a file or an https:// URL")
    which.add_argument("--first", action="store_true", help="no pack published yet")
    b.add_argument("--min-version", type=int, default=1, help="with --first: the app's kMascotPackMinVersion")
    k = sub.add_parser("keygen")
    k.add_argument("--private-out", required=True)
    k.add_argument("--public-out", required=True)
    p = sub.add_parser("pubkey")
    p.add_argument("--key", required=True)
    args = parser.parse_args()
    try:
        {"preview": cmd_preview, "build": cmd_build, "keygen": cmd_keygen, "pubkey": cmd_pubkey}[args.command](args)
    except (Refused, OSError, ValueError, KeyError) as e:
        print("refused: " + str(e), file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()

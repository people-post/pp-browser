#pragma once

#include "gui/shell/MascotPack.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/PbrCompat.h"

namespace pbr {

/**
 * The signed look pack file and the signed key list (docs/contracts/MASCOT_PACKS.md): where the app fetches them, the
 * root keys it trusts, the oldest pack version it takes, and how both are read and checked. The constants below are the
 * only place these are set.
 */

/**
 * Where the files are fetched from: these paths under the selected backend's API base (the backend table's
 * client-compat service address, BackendTable::client_compat_url: prod, staging, dev or a custom backend). The API
 * owner serves them from a bucket of its own. Placeholders: to be confirmed by the API owner.
 */
inline constexpr std::string_view kMascotPackPath = "/v1/mascot/packs";
inline constexpr std::string_view kMascotKeysPath = "/v1/mascot/keys";

/**
 * The root keys (typed ML-DSA-65 public keys, TypedBlob.h, standard base64): a primary and a backup slot. Roots are
 * kept offline and sign only key lists; a key list names the keys that sign packs. Empty: no root yet, so no key list
 * or pack is ever taken and none is fetched (MascotPackController).
 * TODO(mascot packs): the real roots and who keeps their private halves (offline, apart) are being decided by the owner
 * with the security owner (Leo); put the public keys here once decided. Changing a root needs an app update.
 */
inline constexpr std::string_view kMascotRootKeysB64[2] = {"", ""};

/**
 * The oldest pack version this build takes, even with nothing cached (a pack withdrawn by a newer one cannot come back
 * on a fresh install): raised to the version online at each app release.
 */
inline constexpr int64_t kMascotPackMinVersion = 1;
/** The highest pack or key-list version taken: a mistaken huge (signed) number cannot lock devices out. */
inline constexpr int64_t kMascotPackMaxVersion = 1'000'000'000;

/** Both files' format: `format_version` outside, the byte after the domain inside the signed bytes. */
inline constexpr uint8_t kMascotPackFormatVersion = 1;
/** The signing domains (SIGNED_EXTENSIONS § Signed bytes). */
inline constexpr std::string_view kMascotPackDomain = "pp-browser:mascot-pack";
inline constexpr std::string_view kMascotKeysDomain = "pp-browser:mascot-keys";

/** Limits: a file larger, or holding more, is refused whole. */
inline constexpr size_t kMascotPackMaxBytes = 512 * 1024;
inline constexpr size_t kMascotKeysMaxBytes = 64 * 1024;
inline constexpr size_t kMascotKeysMaxKeys = 8;
inline constexpr size_t kMascotPackMaxLooks = 16;
inline constexpr size_t kMascotPackMaxLayers = 24;
inline constexpr size_t kMascotPackMaxSvgBytes = 64 * 1024;
inline constexpr size_t kMascotPackMaxRcssBytes = 32 * 1024;
inline constexpr size_t kMascotPackMaxSchedule = 32;
inline constexpr size_t kMascotPackMaxNameBytes = 64;

/** The build's root keys (kMascotRootKeysB64, the empty slots left out). */
std::vector<std::string> MascotRootKeys();

/** `domain ‖ 0x00 ‖ u8 format ‖ LenUtf8(key_id) ‖ LenBytes(payload) ‖ ext area (none)`: what a pack's signature covers. */
std::vector<uint8_t> MascotPackSignedBytes(std::string_view key_id, std::span<const uint8_t> payload,
                                           uint8_t format = kMascotPackFormatVersion);
/** `domain ‖ 0x00 ‖ u8 format ‖ LenBytes(payload) ‖ ext area (none)`: what a key list's root signature covers. */
std::vector<uint8_t> MascotKeysSignedBytes(std::span<const uint8_t> payload, uint8_t format = kMascotPackFormatVersion);

/** One pack signing key of a key list: valid from `not_before` to `not_after` (Unix seconds, both included). */
struct MascotSigningKey {
  std::string key_id;
  std::string public_key_b64;
  int64_t not_before = 0;
  int64_t not_after = 0;
};

/** A key list whose root signature verified. */
struct MascotKeyList {
  int64_t list_version = 0;
  std::vector<MascotSigningKey> keys;
};

/** What a pack is checked against besides itself. */
struct MascotPackCheck {
  /** The verified key list (none: every signed pack is refused). */
  std::optional<MascotKeyList> keys;
  /** Now (Unix seconds): a key outside its validity is not used. */
  int64_t now_unix = 0;
  /** Versions below this are refused: the higher of kMascotPackMinVersion and the cached pack's version. */
  int64_t min_version = kMascotPackMinVersion;
  /** Versions that crashed this device (MascotPackCache): never taken again. */
  std::set<int64_t> blacklist;
};

/** Why a file was not taken. */
enum class MascotPackRefusal {
  None,
  /** Not the outer JSON, its fields missing or not base64, or a format this build does not read. */
  Malformed,
  /**
   * No root or key list, a key id not in the list or outside its validity, a key or signature of an unknown algorithm,
   * or a signature that does not verify.
   */
  Unsigned,
  /** Below the minimum (the build's or the cache's). */
  Older,
  /** A version that crashed this device. */
  Blacklisted,
  /** Signed, but its content breaks a rule (MascotPackRules.h, the limits, ids, dates). */
  Invalid,
};

/** A file that passed: the pack (files named, files_dir empty) and the pictures to write, by those names. */
struct MascotPackContent {
  DownloadedMascotPack pack;
  std::vector<std::pair<std::string, std::string>> files;
};

struct MascotPackRead {
  MascotPackRefusal refusal = MascotPackRefusal::Malformed;
  /** For the log: the rule and where (never the pack's text). */
  std::string detail;
  /** The payload's version once the signature verified (0 before). */
  int64_t version = 0;
  std::optional<MascotPackContent> content;
};

/**
 * Reads and checks a fetched or cached pack file (`{format_version, key_id, payload_b64, sig_b64}`), in the receiver's
 * order (SIGNED_EXTENSIONS): outer format, then the signature by the key `key_id` names in the verified key list (valid
 * at check.now_unix), then the payload: version (minimum, ceiling, blacklist), then every rule; one failure refuses the
 * whole file. Pure.
 */
MascotPackRead ReadMascotPackFile(std::string_view file, const MascotPackCheck& check);

/**
 * The payload's checks alone (step 6 of ReadMascotPackFile: version, blacklist, every rule), for a payload whose
 * signature was verified, a local preview (MascotPackPreviewPath) or the packing tool's checker
 * (tools/MascotPackCheckMain.cpp): the one set of rules the app, the preview and scripts/mascot/pack_mascot.py share.
 */
MascotPackRead ReadMascotPackPayload(std::string_view payload_json, const MascotPackCheck& check);

/** A preview file's payload: the decoded `payload_b64` of a pack file (its signature not checked), else the text. */
std::string MascotPackPreviewPayload(std::string_view file);

/**
 * The local pack file to preview instead of the downloaded ones (config.json `dev_mascot_pack`, CMake
 * PP_DEV_MASCOT_PACK baked in): honoured only where the mascot's date override is (a developer build, or a build with a
 * baked-in test date or pack: tester / developer / test / UI-demo builds; CMake refuses both for release builds);
 * the config key wins. "" otherwise. Pure.
 */
std::string MascotPackPreviewPath(std::string_view config_value, bool dev_build, std::string_view baked_date,
                                  std::string_view baked_pack);

struct MascotKeyListRead {
  MascotPackRefusal refusal = MascotPackRefusal::Malformed;
  std::string detail;
  std::optional<MascotKeyList> list;
};

/**
 * Reads a key list file (`{format_version, payload_b64, sig_b64}`, payload `{list_version, keys}`): format 1, a
 * signature by any of `root_keys_b64`, `list_version` in 1..kMascotPackMaxVersion and not below `min_list_version`
 * (Older), at most kMascotKeysMaxKeys keys with plain ids, typed keys and not_before <= not_after. Pure.
 */
MascotKeyListRead ReadMascotKeyList(std::string_view file, const std::vector<std::string>& root_keys_b64,
                                    int64_t min_list_version);

/** The refusal's word for logs and tests. */
const char* MascotPackRefusalName(MascotPackRefusal refusal);

} // namespace pbr

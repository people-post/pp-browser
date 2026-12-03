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
 * The signed look pack file (docs/contracts/MASCOT_PACKS.md): where the app fetches it, the key it must be signed with,
 * the oldest version it takes, and how it is read and checked. The three constants below are the only place these are
 * set.
 */

/**
 * Where the pack is fetched from. A placeholder until the website's owner confirms the path (`media/` on the site's
 * bucket is uploaded by hand; docs/ops/MASCOT_PACKS_PUBLISHING.md).
 */
inline constexpr std::string_view kMascotPackUrl = "https://www.ppdude.org/media/mascot/packs-v1.json";

/**
 * The pack signing key: a typed ML-DSA-65 public key (TypedBlob.h, standard base64). Empty: no key yet, so no pack is
 * ever taken and none is fetched (MascotPackController).
 * TODO(mascot packs): the real key and who keeps its private half (offline) are being decided by the owner with the
 * security owner (Leo); put the public key here once decided.
 */
inline constexpr std::string_view kMascotPackPublicKeyB64 = "";

/**
 * The oldest pack version this build takes, even with nothing cached (a pack withdrawn by a newer one cannot come back
 * on a fresh install): raised to the version online at each app release.
 */
inline constexpr int64_t kMascotPackMinVersion = 1;

/** The file's format: `format_version` outside, the byte after the domain inside the signed bytes. */
inline constexpr uint8_t kMascotPackFormatVersion = 1;
/** The signing domain (SIGNED_EXTENSIONS § Signed bytes). */
inline constexpr std::string_view kMascotPackDomain = "pp-browser:mascot-pack";

/** Limits: a file larger, or holding more, is refused whole. */
inline constexpr size_t kMascotPackMaxBytes = 512 * 1024;
inline constexpr size_t kMascotPackMaxLooks = 16;
inline constexpr size_t kMascotPackMaxLayers = 24;
inline constexpr size_t kMascotPackMaxSvgBytes = 64 * 1024;
inline constexpr size_t kMascotPackMaxRcssBytes = 32 * 1024;
inline constexpr size_t kMascotPackMaxSchedule = 32;
inline constexpr size_t kMascotPackMaxNameBytes = 64;

/** `domain ‖ 0x00 ‖ u8 format ‖ LenBytes(payload) ‖ ext area` (no entries in format 1): what the signature covers. */
std::vector<uint8_t> MascotPackSignedBytes(std::span<const uint8_t> payload, uint8_t format = kMascotPackFormatVersion);

/** What a pack is checked against besides itself. */
struct MascotPackCheck {
  /** The signing key (kMascotPackPublicKeyB64; tests pass their own). */
  std::string public_key_b64;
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
  /** No key in this build, a key or signature of an unknown algorithm, or a signature that does not verify. */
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
 * Reads and checks a fetched or cached pack file, in the receiver's order (SIGNED_EXTENSIONS): outer format, signature,
 * then the payload: version (minimum, blacklist), then every rule; one failure refuses the whole file. Pure.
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

/** The refusal's word for logs and tests. */
const char* MascotPackRefusalName(MascotPackRefusal refusal);

} // namespace pbr

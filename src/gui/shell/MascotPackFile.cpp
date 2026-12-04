#include "gui/shell/MascotPackFile.h"

#include "gui/shell/MascotFigure.h"
#include "gui/shell/MascotPackRules.h"

#include "core/crypto/CryptoUtil.h"
#include "core/crypto/SignedBytes.h"
#include "core/crypto/TypedBlob.h"

#include "common/ExtArea.h"
#include "common/ValueJson.h"

#include "crypto/AlgId.h"

#include <cstdint>
#include <map>
#include <set>

namespace pbr {

namespace {

using pp::common::Array;
using pp::common::Object;
using pp::common::Value;

MascotPackRead Refuse(const MascotPackRefusal refusal, std::string detail, const int64_t version = 0) {
  MascotPackRead read;
  read.refusal = refusal;
  read.detail = std::move(detail);
  read.version = version;
  return read;
}

/** A string field or nullopt (absent or not a string). */
std::optional<std::string> String(const Object& object, const char* key) {
  return object.getString(key);
}

/** An integer field (JSON numbers parse as i64; a u64 that fits too) or nullopt. */
std::optional<int64_t> Integer(const Object& object, const char* key) {
  if (const auto value = object.getIf<int64_t>(key)) {
    return value;
  }
  if (const auto value = object.getIf<uint64_t>(key); value && *value <= static_cast<uint64_t>(INT64_MAX)) {
    return static_cast<int64_t>(*value);
  }
  return std::nullopt;
}

/**
 * A name a pack gives a look: short, well-formed UTF-8, printable, nothing the markup could read as markup, and no
 * bidirectional controls (U+200E/200F, U+202A-202E, U+2066-2069: they could reorder the text around it).
 */
bool IsPlainName(const std::string& name) {
  if (name.empty() || name.size() > kMascotPackMaxNameBytes) {
    return false;
  }
  size_t i = 0;
  while (i < name.size()) {
    const auto u = static_cast<unsigned char>(name[i]);
    uint32_t code = 0;
    size_t length = 0;
    if (u < 0x80) {
      code = u;
      length = 1;
    } else if ((u & 0xe0) == 0xc0) {
      code = u & 0x1f;
      length = 2;
    } else if ((u & 0xf0) == 0xe0) {
      code = u & 0x0f;
      length = 3;
    } else if ((u & 0xf8) == 0xf0) {
      code = u & 0x07;
      length = 4;
    } else {
      return false;
    }
    if (i + length > name.size()) {
      return false;
    }
    for (size_t k = 1; k < length; ++k) {
      const auto next = static_cast<unsigned char>(name[i + k]);
      if ((next & 0xc0) != 0x80) {
        return false;
      }
      code = (code << 6) | (next & 0x3f);
    }
    static constexpr uint32_t kMin[5] = {0, 0, 0x80, 0x800, 0x10000};
    if (code < kMin[length] || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)) {
      return false; // overlong, out of range or a surrogate
    }
    if (code < 0x20 || (code >= 0x7f && code < 0xa0) || code == '<' || code == '>' || code == '&' || code == '{' ||
        code == '}' || code == '"' || code == 0x200e || code == 0x200f || (code >= 0x202a && code <= 0x202e) ||
        (code >= 0x2066 && code <= 0x2069)) {
      return false;
    }
    i += length;
  }
  return true;
}

/** Words the look pref uses for itself, never a pack look's id. */
bool IsReservedId(const std::string& id) {
  return id == "auto" || id == "none" || id == "default";
}

bool ParseIdle(const std::string& name, AiDotIdle& idle) {
  for (int k = static_cast<int>(AiDotIdle::Sway); k <= static_cast<int>(AiDotIdle::Float); ++k) {
    const auto candidate = static_cast<AiDotIdle>(k);
    if (candidate == AiDotIdle::Sleep || candidate == AiDotIdle::Poke || candidate == AiDotIdle::Pop) {
      continue; // never in a random rotation (AiDotMotion)
    }
    if (name == AiDotModel::IdleName(candidate)) {
      idle = candidate;
      return true;
    }
  }
  return false;
}

/** The acts this build can play on a tap (ShellHomeMascot); a pack naming another gets the usual poke. */
bool IsKnownAct(const std::string& act) {
  return act == kSleighAct;
}

/** One look of the payload; "" when it passes. Files go to `files` under program-made names. */
std::string ReadLook(const Object& json, const size_t index, MascotPackLook& look,
                     std::vector<std::pair<std::string, std::string>>& files) {
  const std::string where = "look " + std::to_string(index) + ": ";
  const std::optional<std::string> id = String(json, "id");
  if (!id || !IsPackLookId(*id)) {
    return where + "an id that is not [a-z0-9-]{1,32}";
  }
  if (FindLook(*id, BuiltInMascotPack()) != nullptr) {
    return where + "an id of a built-in look";
  }
  if (IsReservedId(*id)) {
    return where + "a reserved id (auto, none, default)";
  }
  look.id = *id;
  look.classes = "ai-dot--pack ai-dot--pack-" + *id;
  if (const Object* names = json.getObject("names")) {
    for (const auto& [tag, value] : names->fields()) {
      const std::optional<std::string> name = pp::common::asString(value);
      if (!name || !IsPlainName(*name) || tag.empty() || tag.size() > 16 || look.names.size() >= 8) {
        return where + "a name that is not short plain text";
      }
      look.names[tag] = *name;
    }
  }
  if (const std::optional<std::string> icon = String(json, "icon")) {
    if (icon->size() > kMascotPackMaxSvgBytes) {
      return where + "an icon over the size limit";
    }
    if (std::string problem = CheckMascotSvg(*icon); !problem.empty()) {
      return where + "icon: " + problem;
    }
    look.icon = std::to_string(index) + "-icon.svg";
    files.emplace_back(look.icon, *icon);
  } else if (json.contains("icon")) {
    return where + "an icon that is not text";
  }
  const Array* layers = json.getArray("layers");
  if (!layers || layers->elements.empty() || layers->elements.size() > kMascotPackMaxLayers) {
    return where + "no layers or too many";
  }
  for (size_t k = 0; k < layers->elements.size(); ++k) {
    const Object* layer = pp::common::asObject(layers->elements[k]);
    const std::string at = where + "layer " + std::to_string(k) + ": ";
    if (!layer) {
      return at + "not an object";
    }
    MascotPackLayer out;
    const std::optional<int64_t> part = Integer(*layer, "part");
    if (!part || *part < 0 || *part > 2) {
      return at + "a part other than 0, 1 or 2";
    }
    out.part = static_cast<int>(*part);
    out.classes = String(*layer, "classes").value_or("");
    if (std::string problem = CheckLayerClasses(out.classes); !problem.empty()) {
      return at + problem;
    }
    out.group = String(*layer, "group").value_or("");
    if (!out.group.empty() &&
        (out.group.find(' ') != std::string::npos || MascotLayerClassWhitelist().count(out.group) == 0)) {
      return at + "a group that is not one of the built-in looks' classes";
    }
    const std::optional<std::string> svg = String(*layer, "svg");
    if (!svg || svg->size() > kMascotPackMaxSvgBytes) {
      return at + "no picture, or one over the size limit";
    }
    if (std::string problem = CheckMascotSvg(*svg); !problem.empty()) {
      return at + problem;
    }
    out.src = std::to_string(index) + "-" + std::to_string(k) + ".svg";
    files.emplace_back(out.src, *svg);
    look.layers.push_back(std::move(out));
  }
  const std::string rcss = String(json, "rcss").value_or("");
  if (rcss.size() > kMascotPackMaxRcssBytes) {
    return where + "style rules over the size limit";
  }
  if (std::string problem = CheckLookRcss(rcss, look.id); !problem.empty()) {
    return where + "rcss: " + problem;
  }
  look.rcss = *StripRcssComments(rcss); // the text checked is the text injected
  // Motion: a tempo and the idle actions of its rotation; names this build does not know are left out.
  look.motion = LookOrDefault(kDefaultLook, BuiltInMascotPack()).motion;
  if (const Object* motion = json.getObject("motion")) {
    const std::string tempo = String(*motion, "tempo").value_or("normal");
    look.motion.tempo = tempo == "calm" ? AiDotTempo::Calm : tempo == "slow" ? AiDotTempo::Slow : AiDotTempo::Normal;
    if (const Array* idle = motion->getArray("idle")) {
      std::vector<AiDotIdle> known;
      for (const Value& value : idle->elements) {
        AiDotIdle parsed = AiDotIdle::None;
        if (const std::optional<std::string> name = pp::common::asString(value); name && ParseIdle(*name, parsed)) {
          known.push_back(parsed);
        }
      }
      if (!known.empty()) {
        look.motion.idle = std::move(known); // none known (or none given): the default look's rotation stays
      }
    }
  }
  // The act a tap plays; never played by itself (the file has no field that could start one).
  if (const std::optional<std::string> act = String(json, "act"); act && IsKnownAct(*act)) {
    look.act = *act;
  }
  return {};
}

std::string ReadPayload(const Object& json, MascotPackContent& content) {
  DownloadedMascotPack& pack = content.pack;
  const Array* looks = json.getArray("looks");
  if (!looks || looks->elements.empty() || looks->elements.size() > kMascotPackMaxLooks) {
    return "no looks or too many";
  }
  std::set<std::string> ids;
  for (size_t index = 0; index < looks->elements.size(); ++index) {
    const Object* look_json = pp::common::asObject(looks->elements[index]);
    if (!look_json) {
      return "a look that is not an object";
    }
    MascotPackLook look;
    if (std::string problem = ReadLook(*look_json, index, look, content.files); !problem.empty()) {
      return problem;
    }
    if (!ids.insert(look.id).second) {
      return "two looks with the id " + look.id;
    }
    pack.looks.push_back(std::move(look));
  }
  if (const Array* schedule = json.getArray("schedule")) {
    if (schedule->elements.size() > kMascotPackMaxSchedule) {
      return "a date table too long";
    }
    for (const Value& value : schedule->elements) {
      const Object* entry = pp::common::asObject(value);
      if (!entry) {
        return "a date entry that is not an object";
      }
      const std::string look = String(*entry, "look").value_or("");
      const std::optional<MascotDate> from = ParseMascotDate(String(*entry, "from").value_or(""));
      const std::optional<MascotDate> to = ParseMascotDate(String(*entry, "to").value_or(""));
      if (ids.count(look) == 0) {
        return "a date entry for a look not in the pack";
      }
      const auto key = [](const MascotDate& d) { return (d.year * 100 + d.month) * 100 + d.day; };
      if (!from || !to || key(*from) > key(*to)) {
        return "a date entry whose dates are not YYYY-MM-DD in order";
      }
      pack.schedule.push_back({look, {*from, *to}});
    }
  } else if (json.contains("schedule")) {
    return "a date table that is not a list";
  }
  if (const Object* replace = json.getObject("replace")) {
    for (const auto& [built_in, value] : replace->fields()) {
      const MascotPackLook* original = FindLook(built_in, BuiltInMascotPack());
      const std::optional<std::string> by = pp::common::asString(value);
      if (!original || !IsPickable(*original)) {
        return "a replacement of a look that is not a built-in everyday look";
      }
      if (!by || ids.count(*by) == 0) {
        return "a replacement by a look not in the pack";
      }
      pack.replace[built_in] = *by;
    }
  } else if (json.contains("replace")) {
    return "a replacement table that is not an object";
  }
  return {};
}

} // namespace

std::vector<std::string> MascotRootKeys() {
  std::vector<std::string> roots;
  for (const std::string_view root : kMascotRootKeysB64) {
    if (!root.empty()) {
      roots.emplace_back(root);
    }
  }
  return roots;
}

std::vector<uint8_t> MascotPackSignedBytes(const std::string_view key_id, const std::span<const uint8_t> payload,
                                           const uint8_t format) {
  return SignedBytesWriter(kMascotPackDomain, format).Utf8(key_id).Bytes(payload).Finish(pp::ExtArea{});
}

std::vector<uint8_t> MascotKeysSignedBytes(const std::span<const uint8_t> payload, const uint8_t format) {
  return SignedBytesWriter(kMascotKeysDomain, format).Bytes(payload).Finish(pp::ExtArea{});
}

namespace {

/** Steps 1-2 of both files: size, outer JSON, format 1, the base64 payload and the typed signature. */
struct Outer {
  Object json;
  ByteVector payload;
  TypedRead signature;
};

std::optional<Outer> ReadOuter(const std::string_view file, const size_t max_bytes, std::string& problem,
                               MascotPackRefusal& refusal) {
  refusal = MascotPackRefusal::Malformed;
  if (file.size() > max_bytes) {
    problem = "over the size limit";
    return std::nullopt;
  }
  std::optional<Object> json = pp::common::TryParseObject(std::string(file));
  if (!json) {
    problem = "not a JSON object";
    return std::nullopt;
  }
  const std::optional<int64_t> format = Integer(*json, "format_version");
  if (!format || *format != kMascotPackFormatVersion) {
    problem = "format_version missing or not 1";
    return std::nullopt;
  }
  const std::optional<std::string> payload_b64 = String(*json, "payload_b64");
  const std::optional<std::string> sig_b64 = String(*json, "sig_b64");
  if (!payload_b64 || !sig_b64) {
    problem = "payload_b64 or sig_b64 missing";
    return std::nullopt;
  }
  Roe<ByteVector> payload = Base64Decode(*payload_b64);
  if (!payload || payload->empty()) {
    problem = "payload_b64 is not base64";
    return std::nullopt;
  }
  Outer outer{std::move(*json), std::move(*payload), {}};
  outer.signature = ReadTypedBlobB64(pp::crypto::BlobKind::kSignature, *sig_b64, "mascot signature");
  if (!outer.signature.ok()) {
    refusal = MascotPackRefusal::Unsigned;
    problem = "sig_b64 is not a known signature";
    return std::nullopt;
  }
  return outer;
}

} // namespace

MascotKeyListRead ReadMascotKeyList(const std::string_view file, const std::vector<std::string>& root_keys_b64,
                                    const int64_t min_list_version) {
  MascotKeyListRead read;
  std::optional<Outer> outer = ReadOuter(file, kMascotKeysMaxBytes, read.detail, read.refusal);
  if (!outer) {
    return read;
  }
  // A signature by either root.
  bool verified = false;
  const ByteVector bytes = MascotKeysSignedBytes(outer->payload);
  for (const std::string& root_b64 : root_keys_b64) {
    const TypedRead root = ReadTypedBlobB64(pp::crypto::BlobKind::kSignaturePublicKey, root_b64, "mascot root key");
    if (root.ok() && VerifyTyped(root, bytes, outer->signature)) {
      verified = true;
      break;
    }
  }
  if (!verified) {
    read.refusal = MascotPackRefusal::Unsigned;
    read.detail = root_keys_b64.empty() ? "no root key in this build" : "not signed by a root key of this build";
    return read;
  }
  const std::optional<Object> inner = pp::common::TryParseObject(
      std::string(reinterpret_cast<const char*>(outer->payload.data()), outer->payload.size()));
  read.refusal = MascotPackRefusal::Invalid;
  if (!inner) {
    read.detail = "the key list payload is not a JSON object";
    return read;
  }
  const std::optional<int64_t> version = Integer(*inner, "list_version");
  if (!version || *version < 1 || *version > kMascotPackMaxVersion) {
    read.detail = "no list_version, or one above the ceiling";
    return read;
  }
  if (*version < min_list_version) {
    read.refusal = MascotPackRefusal::Older;
    read.detail = "list_version below the one stored";
    return read;
  }
  const Array* keys = inner->getArray("keys");
  if (!keys || keys->elements.size() > kMascotKeysMaxKeys) {
    read.detail = "no keys list, or too many keys";
    return read;
  }
  MascotKeyList list;
  list.list_version = *version;
  std::set<std::string> ids;
  for (const Value& value : keys->elements) {
    const Object* key = pp::common::asObject(value);
    MascotSigningKey out;
    if (!key) {
      read.detail = "a key that is not an object";
      return read;
    }
    out.key_id = String(*key, "key_id").value_or("");
    out.public_key_b64 = String(*key, "public_key_b64").value_or("");
    const std::optional<int64_t> not_before = Integer(*key, "not_before");
    const std::optional<int64_t> not_after = Integer(*key, "not_after");
    if (!IsPackLookId(out.key_id) || !ids.insert(out.key_id).second) {
      read.detail = "a key_id that is not [a-z0-9-]{1,32} or is listed twice";
      return read;
    }
    if (!ReadTypedBlobB64(pp::crypto::BlobKind::kSignaturePublicKey, out.public_key_b64, "mascot signing key").ok()) {
      read.detail = "a public_key_b64 that is not a known typed key";
      return read;
    }
    if (!not_before || !not_after || *not_before > *not_after) {
      read.detail = "a key whose not_before / not_after are missing or out of order";
      return read;
    }
    out.not_before = *not_before;
    out.not_after = *not_after;
    list.keys.push_back(std::move(out));
  }
  read.refusal = MascotPackRefusal::None;
  read.list = std::move(list);
  return read;
}

MascotPackRead ReadMascotPackFile(const std::string_view file, const MascotPackCheck& check) {
  std::string problem;
  MascotPackRefusal refusal = MascotPackRefusal::Malformed;
  std::optional<Outer> outer = ReadOuter(file, kMascotPackMaxBytes, problem, refusal);
  if (!outer) {
    return Refuse(refusal, problem);
  }
  const std::optional<std::string> key_id = String(outer->json, "key_id");
  if (!key_id || !IsPackLookId(*key_id)) {
    return Refuse(MascotPackRefusal::Malformed, "key_id missing or not [a-z0-9-]{1,32}");
  }
  // The signing key: in the verified key list and valid now (a key taken out of the list is revoked).
  if (!check.keys) {
    return Refuse(MascotPackRefusal::Unsigned, "no verified key list");
  }
  const MascotSigningKey* signer = nullptr;
  for (const MascotSigningKey& key : check.keys->keys) {
    if (key.key_id == *key_id) {
      signer = &key;
    }
  }
  if (!signer) {
    return Refuse(MascotPackRefusal::Unsigned, "a key_id not in the key list (unknown or revoked)");
  }
  if (check.now_unix < signer->not_before || check.now_unix > signer->not_after) {
    return Refuse(MascotPackRefusal::Unsigned, "a signing key outside its validity");
  }
  const TypedRead key =
      ReadTypedBlobB64(pp::crypto::BlobKind::kSignaturePublicKey, signer->public_key_b64, "mascot key");
  if (!key.ok() || !VerifyTyped(key, MascotPackSignedBytes(*key_id, outer->payload), outer->signature)) {
    return Refuse(MascotPackRefusal::Unsigned, "the signature does not verify");
  }
  // 6. Semantics: the payload.
  return ReadMascotPackPayload(
      std::string_view(reinterpret_cast<const char*>(outer->payload.data()), outer->payload.size()), check);
}

MascotPackRead ReadMascotPackPayload(const std::string_view payload_json, const MascotPackCheck& check) {
  if (payload_json.size() > kMascotPackMaxBytes) {
    return Refuse(MascotPackRefusal::Invalid, "the payload is over the size limit");
  }
  const std::optional<Object> inner = pp::common::TryParseObject(std::string(payload_json));
  if (!inner) {
    return Refuse(MascotPackRefusal::Invalid, "the payload is not a JSON object");
  }
  const std::optional<int64_t> version = Integer(*inner, "version");
  if (!version || *version < 1 || *version > kMascotPackMaxVersion) {
    return Refuse(MascotPackRefusal::Invalid, "no version, or one above the ceiling");
  }
  if (*version < check.min_version) {
    return Refuse(MascotPackRefusal::Older, "version below the minimum", *version);
  }
  if (check.blacklist.count(*version) != 0) {
    return Refuse(MascotPackRefusal::Blacklisted, "a version that crashed this device", *version);
  }
  MascotPackContent content;
  content.pack.version = *version;
  if (std::string problem = ReadPayload(*inner, content); !problem.empty()) {
    return Refuse(MascotPackRefusal::Invalid, problem, *version);
  }
  MascotPackRead read;
  read.refusal = MascotPackRefusal::None;
  read.version = *version;
  read.content = std::move(content);
  return read;
}

std::string MascotPackPreviewPayload(const std::string_view file) {
  if (const std::optional<Object> outer = pp::common::TryParseObject(std::string(file))) {
    if (const std::optional<std::string> payload_b64 = String(*outer, "payload_b64")) {
      if (Roe<ByteVector> payload = Base64Decode(*payload_b64)) {
        return std::string(payload->begin(), payload->end());
      }
      return {};
    }
  }
  return std::string(file);
}

std::string MascotPackPreviewPath(const std::string_view config_value, const bool dev_build,
                                  const std::string_view baked_date, const std::string_view baked_pack) {
  if (!dev_build && baked_date.empty() && baked_pack.empty()) {
    return {};
  }
  return std::string(!config_value.empty() ? config_value : baked_pack);
}

const char* MascotPackRefusalName(const MascotPackRefusal refusal) {
  switch (refusal) {
    case MascotPackRefusal::None:
      return "none";
    case MascotPackRefusal::Malformed:
      return "malformed";
    case MascotPackRefusal::Unsigned:
      return "unsigned";
    case MascotPackRefusal::Older:
      return "older";
    case MascotPackRefusal::Blacklisted:
      return "blacklisted";
    case MascotPackRefusal::Invalid:
      return "invalid";
  }
  return "unknown";
}

} // namespace pbr

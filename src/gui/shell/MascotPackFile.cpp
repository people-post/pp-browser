#include "gui/shell/MascotPackFile.h"

#include "gui/shell/MascotFigure.h"
#include "gui/shell/MascotPackRules.h"

#include "foundation/crypto/CryptoUtil.h"
#include "foundation/crypto/SignedBytes.h"
#include "foundation/crypto/TypedBlob.h"

#include "common/ExtArea.h"
#include "common/ValueJson.h"

#include "crypto/AlgId.h"

#include <cstdint>
#include <map>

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

/** A name a pack gives a look: short, printable, nothing the markup could read as markup. */
bool IsPlainName(const std::string& name) {
  if (name.empty() || name.size() > kMascotPackMaxNameBytes) {
    return false;
  }
  for (const char c : name) {
    const auto u = static_cast<unsigned char>(c);
    if (u < 0x20 || u == 0x7f || c == '<' || c == '>' || c == '&' || c == '{' || c == '}' || c == '"') {
      return false;
    }
  }
  return true;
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
  look.rcss = String(json, "rcss").value_or("");
  if (look.rcss.size() > kMascotPackMaxRcssBytes) {
    return where + "style rules over the size limit";
  }
  if (std::string problem = CheckLookRcss(look.rcss, look.id); !problem.empty()) {
    return where + "rcss: " + problem;
  }
  // Motion: a tempo and the idle actions of its rotation; names this build does not know are left out.
  look.motion = LookOrDefault(kDefaultLook, BuiltInMascotPack()).motion;
  if (const Object* motion = json.getObject("motion")) {
    const std::string tempo = String(*motion, "tempo").value_or("normal");
    look.motion.tempo = tempo == "calm" ? AiDotTempo::Calm : tempo == "slow" ? AiDotTempo::Slow : AiDotTempo::Normal;
    if (const Array* idle = motion->getArray("idle")) {
      look.motion.idle.clear();
      for (const Value& value : idle->elements) {
        AiDotIdle parsed = AiDotIdle::None;
        if (const std::optional<std::string> name = pp::common::asString(value); name && ParseIdle(*name, parsed)) {
          look.motion.idle.push_back(parsed);
        }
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
  for (size_t index = 0; index < looks->elements.size(); ++index) {
    const Object* look_json = pp::common::asObject(looks->elements[index]);
    if (!look_json) {
      return "a look that is not an object";
    }
    MascotPackLook look;
    if (std::string problem = ReadLook(*look_json, index, look, content.files); !problem.empty()) {
      return problem;
    }
    if (FindLook(look.id, MascotPack{pack.looks}) != nullptr) {
      return "two looks with the id " + look.id;
    }
    pack.looks.push_back(std::move(look));
  }
  const MascotPack in_pack{pack.looks};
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
      if (FindLook(look, in_pack) == nullptr) {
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
      if (!by || FindLook(*by, in_pack) == nullptr) {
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

std::vector<uint8_t> MascotPackSignedBytes(const std::span<const uint8_t> payload, const uint8_t format) {
  return SignedBytesWriter(kMascotPackDomain, format).Bytes(payload).Finish(pp::ExtArea{});
}

MascotPackRead ReadMascotPackFile(const std::string_view file, const MascotPackCheck& check) {
  if (file.size() > kMascotPackMaxBytes) {
    return Refuse(MascotPackRefusal::Malformed, "over the size limit");
  }
  const std::optional<Object> outer = pp::common::TryParseObject(std::string(file));
  if (!outer) {
    return Refuse(MascotPackRefusal::Malformed, "not a JSON object");
  }
  // 1. The outside version: this build reads format 1 only.
  const std::optional<int64_t> format = Integer(*outer, "format_version");
  if (!format || *format != kMascotPackFormatVersion) {
    return Refuse(MascotPackRefusal::Malformed, "format_version missing or not 1");
  }
  // 2. The fields.
  const std::optional<std::string> payload_b64 = String(*outer, "payload_b64");
  const std::optional<std::string> sig_b64 = String(*outer, "sig_b64");
  if (!payload_b64 || !sig_b64) {
    return Refuse(MascotPackRefusal::Malformed, "payload_b64 or sig_b64 missing");
  }
  Roe<ByteVector> payload = Base64Decode(*payload_b64);
  if (!payload || payload->empty()) {
    return Refuse(MascotPackRefusal::Malformed, "payload_b64 is not base64");
  }
  // 3. Algorithms; 4. the signature, over the rebuilt bytes with the version read outside.
  const TypedRead key = ReadTypedBlobB64(pp::BlobKind::kSignaturePublicKey, check.public_key_b64, "mascot pack key");
  if (!key.ok()) {
    return Refuse(MascotPackRefusal::Unsigned, "no usable signing key in this build");
  }
  const TypedRead signature = ReadTypedBlobB64(pp::BlobKind::kSignature, *sig_b64, "mascot pack signature");
  if (!signature.ok()) {
    return Refuse(MascotPackRefusal::Unsigned, "sig_b64 is not a known signature");
  }
  if (!VerifyTyped(key, MascotPackSignedBytes(*payload, static_cast<uint8_t>(*format)), signature)) {
    return Refuse(MascotPackRefusal::Unsigned, "the signature does not verify");
  }
  // 6. Semantics: the payload.
  return ReadMascotPackPayload(std::string_view(reinterpret_cast<const char*>(payload->data()), payload->size()),
                               check);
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
  if (!version || *version < 1) {
    return Refuse(MascotPackRefusal::Invalid, "no version");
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

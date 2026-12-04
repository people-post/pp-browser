#include "gui/shell/MascotPackCache.h"

#include "common/AtomicFileWrite.h"
#include "common/ValueJson.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>
#include <vector>

namespace pbr {

namespace fs = std::filesystem;

namespace {

using pp::common::Object;

/** A whole small file, or nullopt (missing, unreadable or over `max_bytes`). */
std::optional<std::string> ReadSmallFile(const fs::path& path, const size_t max_bytes) {
  std::error_code ec;
  const auto size = fs::file_size(path, ec);
  if (ec || size > max_bytes) {
    return std::nullopt;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return std::nullopt;
  }
  std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (data.size() != size) {
    return std::nullopt;
  }
  return data;
}

std::optional<Object> ReadJson(const fs::path& path) {
  const std::optional<std::string> text = ReadSmallFile(path, 64 * 1024);
  return text ? pp::common::TryParseObject(*text) : std::nullopt;
}

std::optional<int64_t> IntField(const Object& object, const char* key) {
  if (const auto value = object.getIf<int64_t>(key)) {
    return value;
  }
  return std::nullopt;
}

Roe<void> WriteJson(const fs::path& path, const Object& object) {
  return pp::AtomicFileWrite::Write(path.string(), pp::common::DumpJson(object), pp::AtomicFileWrite::Sync::None);
}

bool WriteWholeFile(const fs::path& path, const std::string& data) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(data.data(), static_cast<std::streamsize>(data.size()));
  out.close();
  return static_cast<bool>(out);
}

/** A version folder's name: digits only. */
bool IsVersionName(const std::string& name) {
  if (name.empty() || name.size() > 18) {
    return false;
  }
  for (const char c : name) {
    if (c < '0' || c > '9') {
      return false;
    }
  }
  return true;
}

/** Removes `child` when it is a direct child of `root` (the cache's own folders only). */
void RemoveChild(const fs::path& root, const fs::path& child) {
  std::error_code ec;
  if (child.parent_path() == root && !child.filename().empty()) {
    fs::remove_all(child, ec);
  }
}

} // namespace

namespace {
bool IsBackendKey(const std::string& backend) {
  if (backend.empty() || backend.size() > 64) {
    return false;
  }
  for (const char c : backend) {
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
      return false;
    }
  }
  return true;
}
} // namespace

MascotPackCache::MascotPackCache(const std::string& data_dir, const std::string& backend)
    : root_(data_dir.empty() || !IsBackendKey(backend) ? std::string()
                                                       : (fs::path(data_dir) / "mascot" / backend).generic_string()) {}

std::optional<MascotKeyList> MascotPackCache::LoadKeys(const std::vector<std::string>& root_keys_b64) const {
  if (root_.empty()) {
    return std::nullopt;
  }
  const std::optional<std::string> file = ReadSmallFile(fs::path(root_) / "keys.json", kMascotKeysMaxBytes);
  if (!file) {
    return std::nullopt;
  }
  return ReadMascotKeyList(*file, root_keys_b64, 0).list;
}

Roe<void> MascotPackCache::StoreKeys(const std::string_view file) const {
  if (root_.empty()) {
    return Error("no cache folder");
  }
  std::error_code ec;
  fs::create_directories(fs::path(root_), ec);
  return pp::AtomicFileWrite::Write((fs::path(root_) / "keys.json").string(), file, pp::AtomicFileWrite::Sync::None);
}

int64_t MascotPackCache::CurrentVersion() const {
  if (root_.empty()) {
    return 0;
  }
  const std::optional<Object> current = ReadJson(fs::path(root_) / "current.json");
  return current ? IntField(*current, "version").value_or(0) : 0;
}

Roe<void> MascotPackCache::Store(const std::string_view file, const MascotPackContent& content,
                                 const int64_t keep) const {
  if (root_.empty()) {
    return Error("no cache folder");
  }
  const fs::path root(root_);
  const int64_t version = content.pack.version;
  std::error_code ec;
  fs::create_directories(root, ec);
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path staging = root / ("tmp-" + std::to_string(version) + "-" + std::to_string(stamp));
  if (!fs::create_directory(staging, ec)) {
    return Error("could not make the staging folder");
  }
  bool written = WriteWholeFile(staging / "pack.json", std::string(file));
  for (const auto& [name, data] : content.files) {
    written = written && WriteWholeFile(staging / name, data);
  }
  if (!written) {
    RemoveChild(root, staging);
    return Error("could not write the pack's files");
  }
  const fs::path final_dir = root / std::to_string(version);
  RemoveChild(root, final_dir); // a version stored again (a damaged copy)
  fs::rename(staging, final_dir, ec);
  if (ec) {
    RemoveChild(root, staging);
    return Error("could not move the pack into place");
  }
  Object current;
  current.set("version", version);
  if (auto saved = WriteJson(root / "current.json", current); !saved) {
    return saved;
  }
  // The new version and the one in use stay (its pictures are on screen); staging folders left by a killed run go.
  std::vector<fs::path> gone;
  for (const fs::directory_entry& entry : fs::directory_iterator(root, ec)) {
    const std::string name = entry.path().filename().string();
    const bool kept = name == std::to_string(version) || (keep > 0 && name == std::to_string(keep));
    if (entry.is_directory(ec) && ((IsVersionName(name) && !kept) || name.rfind("tmp-", 0) == 0)) {
      gone.push_back(entry.path());
    }
  }
  for (const fs::path& path : gone) {
    RemoveChild(root, path);
  }
  return {};
}

MascotPackRead MascotPackCache::Load(MascotPackCheck check, const std::vector<std::string>& root_keys_b64) const {
  MascotPackRead none;
  none.refusal = MascotPackRefusal::Malformed;
  check.keys = LoadKeys(root_keys_b64);
  const int64_t version = CurrentVersion();
  if (version <= 0) {
    none.detail = "nothing cached";
    return none;
  }
  const fs::path dir = fs::path(root_) / std::to_string(version);
  const std::optional<std::string> file = ReadSmallFile(dir / "pack.json", kMascotPackMaxBytes);
  if (!file) {
    none.detail = "the cached pack file is missing";
    return none;
  }
  MascotPackRead read = ReadMascotPackFile(*file, check);
  if (!read.content) {
    return read;
  }
  if (read.version != version) {
    read.refusal = MascotPackRefusal::Invalid;
    read.detail = "the cached file is not the version current.json names";
    read.content.reset();
    return read;
  }
  for (const auto& [name, data] : read.content->files) {
    const std::optional<std::string> on_disk = ReadSmallFile(dir / name, kMascotPackMaxSvgBytes);
    if (!on_disk || *on_disk != data) {
      read.refusal = MascotPackRefusal::Invalid;
      read.detail = "a picture file is missing or changed";
      read.content.reset();
      return read;
    }
  }
  for (MascotPackLook& look : read.content->pack.looks) {
    look.files_dir = dir.generic_string();
  }
  return read;
}

std::optional<int64_t> MascotPackCache::LastAttemptUnix() const {
  const std::optional<Object> attempt = root_.empty() ? std::nullopt : ReadJson(fs::path(root_) / "attempt.json");
  return attempt ? IntField(*attempt, "last_attempt_unix") : std::nullopt;
}

Roe<void> MascotPackCache::SetLastAttemptUnix(const int64_t unix_seconds) const {
  if (root_.empty()) {
    return Error("no data folder");
  }
  Object attempt;
  attempt.set("last_attempt_unix", unix_seconds);
  return WriteJson(fs::path(root_) / "attempt.json", attempt);
}

MascotPackCache::Guard MascotPackCache::ReadGuard() const {
  Guard guard;
  const std::optional<Object> json = root_.empty() ? std::nullopt : ReadJson(fs::path(root_) / "guard.json");
  if (json) {
    guard.armed = IntField(*json, "armed");
    guard.unclean_version = IntField(*json, "unclean_version").value_or(0);
    guard.unclean_runs = static_cast<int>(IntField(*json, "unclean_runs").value_or(0));
  }
  return guard;
}

void MascotPackCache::WriteGuard(const Guard& guard) const {
  if (root_.empty()) {
    return;
  }
  Object json;
  if (guard.armed) {
    json.set("armed", *guard.armed);
  }
  json.set("unclean_version", guard.unclean_version);
  json.set("unclean_runs", static_cast<int64_t>(guard.unclean_runs));
  (void)WriteJson(fs::path(root_) / "guard.json", json);
}

std::set<int64_t> MascotPackCache::Blacklist() const {
  std::set<int64_t> versions;
  const std::optional<Object> list = root_.empty() ? std::nullopt : ReadJson(fs::path(root_) / "blacklist.json");
  if (const pp::common::Array* array = list ? list->getArray("versions") : nullptr) {
    for (const pp::common::Value& value : array->elements) {
      if (const auto* number = std::get_if<int64_t>(&value)) {
        versions.insert(*number);
      }
    }
  }
  return versions;
}

void MascotPackCache::AddToBlacklist(const int64_t version) const {
  if (root_.empty()) {
    return;
  }
  std::set<int64_t> versions = Blacklist();
  versions.insert(version);
  std::vector<pp::common::Value> values;
  for (const int64_t v : versions) {
    values.emplace_back(v);
  }
  Object list;
  list.set("versions", pp::common::ArrayValue(std::move(values)));
  (void)WriteJson(fs::path(root_) / "blacklist.json", list);
}

} // namespace pbr

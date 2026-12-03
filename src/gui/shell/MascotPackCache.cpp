#include "gui/shell/MascotPackCache.h"

#include "common/AtomicFileWrite.h"
#include "common/ValueJson.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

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

MascotPackCache::MascotPackCache(const std::string& data_dir)
    : root_(data_dir.empty() ? std::string() : (fs::path(data_dir) / "mascot").generic_string()) {}

int64_t MascotPackCache::CurrentVersion() const {
  if (root_.empty()) {
    return 0;
  }
  const std::optional<Object> current = ReadJson(fs::path(root_) / "current.json");
  return current ? IntField(*current, "version").value_or(0) : 0;
}

Roe<void> MascotPackCache::Store(const std::string_view file, const MascotPackContent& content) const {
  if (root_.empty()) {
    return Error("no data folder");
  }
  const fs::path root(root_);
  const int64_t version = content.pack.version;
  const int64_t previous = CurrentVersion();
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
  current.set("previous", previous != version ? previous : int64_t{0});
  if (auto saved = WriteJson(root / "current.json", current); !saved) {
    return saved;
  }
  // Only the current and the previous version stay; staging folders left by a killed run go.
  for (const fs::directory_entry& entry : fs::directory_iterator(root, ec)) {
    const std::string name = entry.path().filename().string();
    const bool keep = name == std::to_string(version) || (previous != 0 && name == std::to_string(previous));
    if (entry.is_directory(ec) && ((IsVersionName(name) && !keep) || name.rfind("tmp-", 0) == 0)) {
      RemoveChild(root, entry.path());
    }
  }
  return {};
}

MascotPackRead MascotPackCache::Load(const MascotPackCheck& check) const {
  MascotPackRead none;
  none.refusal = MascotPackRefusal::Malformed;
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

std::optional<int64_t> MascotPackCache::ApplyingVersion() const {
  const std::optional<Object> applying = root_.empty() ? std::nullopt : ReadJson(fs::path(root_) / "applying.json");
  return applying ? IntField(*applying, "version") : std::nullopt;
}

void MascotPackCache::SetApplying(const int64_t version) const {
  if (root_.empty()) {
    return;
  }
  Object applying;
  applying.set("version", version);
  (void)WriteJson(fs::path(root_) / "applying.json", applying);
}

void MascotPackCache::ClearApplying() const {
  if (root_.empty()) {
    return;
  }
  std::error_code ec;
  fs::remove(fs::path(root_) / "applying.json", ec);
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

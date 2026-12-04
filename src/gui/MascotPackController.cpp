#include "gui/MascotPackController.h"

#include "common/Logger.h"
#include "common/runtime/AppRuntime.h"
#include "core/base/Diag.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <utility>

namespace pbr {

namespace {

/** What a fetch came to, for the UI thread. */
struct FetchOutcome {
  bool stored = false;
  std::vector<std::string> notes;
};

/** Unclean runs in a row on one version before it is blacklisted. */
constexpr int kUncleanRunsToBlacklist = 2;

MascotPackRequest Request(const std::string& api_base, const std::string_view path, const size_t max_bytes) {
  MascotPackRequest request;
  std::string base = api_base;
  while (!base.empty() && base.back() == '/') {
    base.pop_back();
  }
  request.url = base + std::string(path);
  request.headers = {{"Accept", "application/json"}};
  request.max_bytes = max_bytes;
  request.timeout_s = 30;
  return request;
}

} // namespace

MascotPackRequest MascotPackController::KeysRequest(const std::string& api_base) {
  return Request(api_base, kMascotKeysPath, kMascotKeysMaxBytes);
}

MascotPackRequest MascotPackController::PackRequest(const std::string& api_base) {
  return Request(api_base, kMascotPackPath, kMascotPackMaxBytes);
}

MascotPackController::MascotPackController() {
  redirectLogger("MascotPacks");
  std::random_device device;
  jitter_s_ = std::uniform_int_distribution<int64_t>(0, kFetchJitterSeconds)(device);
}

MascotPackController::~MascotPackController() {
  if (started_) {
    SetMascotDrawObserver({});
  }
}

int64_t MascotPackController::NowUnix() const {
  if (now_unix_) {
    return now_unix_();
  }
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

MascotPackCheck MascotPackController::Check() const {
  MascotPackCheck check;
  check.min_version = kMascotPackMinVersion;
  check.blacklist = blacklist_;
  check.now_unix = NowUnix();
  return check;
}

void MascotPackController::Start(Ports ports) {
  if (started_) {
    return;
  }
  started_ = true;
  ports_ = std::move(ports);
  cache_ = std::make_unique<MascotPackCache>(ports_.data_dir, ports_.backend);
  guard_ = cache_->ReadGuard();
  blacklist_ = cache_->Blacklist();
  // The last run ended with the guard armed: an unclean run for that version (a crash while applying or first drawing
  // it, or a kill in front at that moment). Two in a row blacklist it; one alone (an unrelated crash) does not.
  if (guard_.armed) {
    const int64_t version = *guard_.armed;
    guard_.unclean_runs = guard_.unclean_version == version ? guard_.unclean_runs + 1 : 1;
    guard_.unclean_version = version;
    guard_.armed.reset();
    log().warning << "mascot pack version " << version << " did not get through loading in the last run ("
                  << guard_.unclean_runs << " in a row)";
    if (guard_.unclean_runs >= kUncleanRunsToBlacklist) {
      guard_.unclean_runs = 0;
      guard_.unclean_version = 0;
      Blacklist(version, "blacklisted");
    }
    cache_->WriteGuard(guard_);
  }
  last_attempt_unix_ = cache_->LastAttemptUnix();
  SetMascotDrawObserver([this](const MascotPackLook& look) { OnLookDrawn(look); });
  LoadAsync();
}

void MascotPackController::Blacklist(const int64_t version, const char* what) {
  cache_->AddToBlacklist(version);
  blacklist_.insert(version);
  log().warning << "mascot pack version " << version << " is not used again on this device (" << what << ")";
  if (std::string_view(what) == "blacklisted") {
    DiagLine("mascot.pack").Add("what", "blacklisted").Add("version", version).Emit();
  } else {
    DiagLine("mascot.pack").Add("what", "refused_by_engine").Add("version", version).Emit();
  }
}

bool MascotPackController::StartPreview(Ports ports, const std::string& path) {
  if (started_) {
    return false;
  }
  started_ = true;
  ports_ = std::move(ports);
  ports_.fetch = nullptr; // a preview never fetches
  namespace fs = std::filesystem;
  if (ports_.data_dir.empty() || !fs::path(ports_.data_dir).is_absolute()) {
    log().warning << "mascot pack preview: no data folder";
    return false;
  }
  std::ifstream in(fs::path(path), std::ios::binary);
  if (!in) {
    log().warning << "mascot pack preview: cannot read " << path;
    return false;
  }
  const std::string file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  MascotPackCheck check;
  check.min_version = 1;
  const MascotPackRead read = ReadMascotPackPayload(MascotPackPreviewPayload(file), check);
  if (!read.content) {
    log().warning << "mascot pack preview refused (" << MascotPackRefusalName(read.refusal) << "): " << read.detail;
    return false;
  }
  const fs::path dir = fs::path(ports_.data_dir) / "mascot-preview";
  std::error_code ec;
  fs::create_directories(dir, ec);
  for (const auto& [name, data] : read.content->files) {
    std::ofstream out(dir / name, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!out) {
      log().warning << "mascot pack preview: cannot write its pictures";
      return false;
    }
  }
  MascotPackContent content = *read.content;
  for (MascotPackLook& look : content.pack.looks) {
    look.files_dir = dir.generic_string();
  }
  SetActiveMascotPack(std::make_shared<MascotPack>(MergeMascotPack(BuiltInMascotPack(), content.pack)));
  applied_version_ = content.pack.version;
  log().warning << "mascot pack PREVIEW from " << path << " in use (" << content.pack.looks.size() << " looks)";
  return true;
}

void MascotPackController::LoadAsync() {
  if (!cache_ || loading_ || cache_->Root().empty()) {
    return;
  }
  loading_ = true;
  pending_load_ = false;
  std::weak_ptr<MascotPackController*> alive = alive_;
  AppRuntime::PostWorkerAndReplyOnUI<MascotPackRead>(
      WorkerLane::Normal,
      [data_dir = ports_.data_dir, backend = ports_.backend, roots = ports_.root_keys, check = Check()]() {
        return MascotPackCache(data_dir, backend).Load(check, roots);
      },
      [alive](MascotPackRead read) {
        const auto held = alive.lock();
        if (!held) {
          return;
        }
        MascotPackController& self = **held;
        self.loading_ = false;
        if (!read.content) {
          if (read.detail != "nothing cached") {
            // Missing or changed files, a key revoked or expired, a root or minimum that changed with an update.
            self.log().info << "cached mascot pack not used (" << MascotPackRefusalName(read.refusal)
                            << "): " << read.detail;
          }
          if (self.applied_version_ != 0) {
            SetActiveMascotPack(nullptr); // the pack in use no longer verifies: the built-in looks
            self.applied_version_ = 0;
          }
          return;
        }
        if (read.version == self.applied_version_ || self.blacklist_.count(read.version) != 0) {
          return;
        }
        self.Apply(*read.content);
      });
}

void MascotPackController::Apply(const MascotPackContent& content) {
  applied_version_ = content.pack.version;
  Arm(); // cleared by the next frame drawn (OnFramePresented), or a clean move to the background
  SetActiveMascotPack(std::make_shared<MascotPack>(MergeMascotPack(BuiltInMascotPack(), content.pack)));
  log().info << "mascot pack version " << applied_version_ << " in use (" << content.pack.looks.size() << " looks)";
  DiagLine("mascot.pack").Add("what", "applied").Add("version", applied_version_).Emit();
}

void MascotPackController::Arm() {
  if (!cache_ || applied_version_ == 0) {
    return;
  }
  armed_ = true;
  guard_.armed = applied_version_;
  cache_->WriteGuard(guard_);
}

void MascotPackController::Disarm() {
  if (!armed_ || !cache_) {
    return;
  }
  armed_ = false;
  if (guard_.armed && guard_.unclean_version == *guard_.armed) {
    guard_.unclean_runs = 0; // a clean pass ends the run of unclean ones
    guard_.unclean_version = 0;
  }
  guard_.armed.reset();
  cache_->WriteGuard(guard_);
}

void MascotPackController::OnLookDrawn(const MascotPackLook& look) {
  if (!IsPackLook(look) || applied_version_ == 0 || !cache_) {
    return;
  }
  if (drawn_.insert(std::to_string(applied_version_) + ":" + look.id).second && !armed_) {
    Arm();
  }
}

void MascotPackController::OnFramePresented() {
  Disarm();
}

void MascotPackController::OnBackground() {
  Disarm();
}

void MascotPackController::OnEngineRefused() {
  if (applied_version_ == 0 || !cache_) {
    return;
  }
  Disarm();
  Blacklist(applied_version_, "refused_by_engine");
  applied_version_ = 0; // the shell went back to the built-in looks
}

void MascotPackController::OnFirstPresent() {
  if (first_present_ || !FetchEnabled()) {
    return;
  }
  first_present_ = true;
  if (!AppRuntime::IsRunning()) {
    return;
  }
  std::weak_ptr<MascotPackController*> alive = alive_;
  // A random part of the jitter on top of the delay: the first fetch of a day is not at a fixed time after start.
  const int64_t delay_ms = kFirstFetchDelayMs + (jitter_s_ % 120) * 1000;
  AppRuntime::ScheduleCoordinatorOneShot(std::chrono::milliseconds(delay_ms), [alive]() {
    AppRuntime::PostUI([alive]() {
      if (const auto held = alive.lock(); held && (*held)->FetchDue()) {
        (void)(*held)->FetchAsync();
      }
    });
  });
}

void MascotPackController::OnForeground() {
  if (!started_ || !cache_) {
    return;
  }
  if (FetchEnabled() && FetchDue()) {
    (void)FetchAsync();
  }
  // What was stored while the app ran is loaded now, unless the Home's act plays (it waits for the next time).
  const bool playing = ports_.act_playing && ports_.act_playing();
  if (pending_load_ && !playing) {
    LoadAsync();
  }
}

bool MascotPackController::FetchDue() const {
  if (!last_attempt_unix_) {
    return true;
  }
  const int64_t now = NowUnix();
  return now < *last_attempt_unix_ || now - *last_attempt_unix_ >= kFetchIntervalSeconds + jitter_s_;
}

bool MascotPackController::FetchAsync() {
  if (fetching_ || !FetchEnabled()) {
    return false;
  }
  fetching_ = true;
  const int64_t now = NowUnix();
  last_attempt_unix_ = now; // a failed fetch counts too: no retry at every return to the front on a blocked network
  std::weak_ptr<MascotPackController*> alive = alive_;
  AppRuntime::PostWorkerAndReplyOnUI<FetchOutcome>(
      WorkerLane::Normal,
      [data_dir = ports_.data_dir, backend = ports_.backend, api_base = ports_.api_base, fetch = ports_.fetch,
       roots = ports_.root_keys, check = Check(), keep = applied_version_, now]() {
        const MascotPackCache cache(data_dir, backend);
        FetchOutcome outcome;
        (void)cache.SetLastAttemptUnix(now);
        // 1. The key list (signed by a root), never older than the stored one.
        std::optional<MascotKeyList> keys = cache.LoadKeys(roots);
        const MascotPackFetch got_keys = fetch(KeysRequest(api_base));
        if (got_keys.status == 200) {
          const MascotKeyListRead read = ReadMascotKeyList(got_keys.body, roots, keys ? keys->list_version : 0);
          if (!read.list) {
            outcome.notes.push_back(std::string("fetched key list refused (") + MascotPackRefusalName(read.refusal) +
                                    "): " + read.detail);
          } else if (!keys || read.list->list_version > keys->list_version) {
            if (auto stored = cache.StoreKeys(got_keys.body); stored) {
              keys = read.list;
              outcome.stored = true; // a newer list may revoke the pack in use: loaded again at the next chance
              outcome.notes.push_back("mascot key list " + std::to_string(keys->list_version) + " stored");
            } else {
              outcome.notes.push_back("fetched key list not stored: " + stored.error().message);
            }
          }
        } else {
          outcome.notes.push_back("no key list fetched (status " + std::to_string(got_keys.status) + ")");
        }
        if (!keys) {
          return outcome; // no list: no pack could be checked
        }
        // 2. The pack, signed by a key of the list.
        const MascotPackFetch got = fetch(PackRequest(api_base));
        if (got.status != 200) {
          outcome.notes.push_back("no pack fetched (status " + std::to_string(got.status) + ")");
          return outcome;
        }
        MascotPackCheck newer = check;
        newer.keys = keys;
        const int64_t cached = cache.CurrentVersion();
        newer.min_version = std::max(newer.min_version, cached);
        const MascotPackRead read = ReadMascotPackFile(got.body, newer);
        if (!read.content) {
          outcome.notes.push_back(std::string("fetched pack refused (") + MascotPackRefusalName(read.refusal) +
                                  "): " + read.detail);
          return outcome;
        }
        // The same version again is skipped only when the stored copy still loads whole (a damaged one is replaced).
        if (read.version == cached && cache.Load(check, roots).content) {
          return outcome;
        }
        if (auto stored = cache.Store(got.body, *read.content, keep); !stored) {
          outcome.notes.push_back("fetched pack not stored: " + stored.error().message);
          return outcome;
        }
        outcome.stored = true;
        outcome.notes.push_back("mascot pack version " + std::to_string(read.version) + " stored");
        return outcome;
      },
      [alive](FetchOutcome outcome) {
        const auto held = alive.lock();
        if (!held) {
          return;
        }
        MascotPackController& self = **held;
        self.fetching_ = false;
        for (const std::string& note : outcome.notes) {
          self.log().info << note;
        }
        // Stored only: loaded at the next start or return to the front (never mid-act, never with a notice).
        self.pending_load_ = self.pending_load_ || outcome.stored;
      });
  return true;
}

} // namespace pbr

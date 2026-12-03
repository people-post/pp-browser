#include "gui/MascotPackController.h"

#include "common/Diag.h"
#include "common/Logger.h"
#include "common/runtime/AppRuntime.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

namespace pbr {

namespace {

/** What a fetch came to, for the UI thread. */
struct FetchOutcome {
  int64_t stored_version = 0;
  std::string note;
};

} // namespace

MascotPackRequest MascotPackController::Request() {
  MascotPackRequest request;
  request.url = std::string(kMascotPackUrl);
  request.headers = {{"Accept", "application/json"}};
  request.max_bytes = kMascotPackMaxBytes;
  request.timeout_s = 30;
  return request;
}

MascotPackController::MascotPackController() {
  redirectLogger("MascotPacks");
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
  check.public_key_b64 = ports_.public_key_b64;
  check.min_version = kMascotPackMinVersion;
  check.blacklist = blacklist_;
  return check;
}

void MascotPackController::Start(Ports ports) {
  if (started_) {
    return;
  }
  started_ = true;
  ports_ = std::move(ports);
  cache_ = std::make_unique<MascotPackCache>(ports_.data_dir);
  // The last run left the guard armed: that version did not get through being applied or first drawn.
  if (const std::optional<int64_t> crashed = cache_->ApplyingVersion()) {
    cache_->AddToBlacklist(*crashed);
    cache_->ClearApplying();
    log().warning << "mascot pack version " << *crashed
                  << " did not finish loading in the last run; it is not used again on this device";
    DiagLine("mascot.pack").Add("what", "blacklisted").Add("version", *crashed).Emit();
  }
  blacklist_ = cache_->Blacklist();
  last_attempt_unix_ = cache_->LastAttemptUnix();
  SetMascotDrawObserver([this](const MascotDrawEvent event, const MascotPackLook& look) { OnDraw(event, look); });
  LoadAsync();
}

bool MascotPackController::StartPreview(Ports ports, const std::string& path) {
  if (started_) {
    return false;
  }
  started_ = true;
  ports_ = std::move(ports);
  ports_.fetch = nullptr; // a preview never fetches
  namespace fs = std::filesystem;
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
  std::weak_ptr<MascotPackController*> alive = alive_;
  AppRuntime::PostWorkerAndReplyOnUI<MascotPackRead>(
      WorkerLane::Normal,
      [data_dir = ports_.data_dir, check = Check()]() { return MascotPackCache(data_dir).Load(check); },
      [alive](MascotPackRead read) {
        const auto held = alive.lock();
        if (!held) {
          return;
        }
        MascotPackController& self = **held;
        self.loading_ = false;
        if (!read.content) {
          self.stored_version_ = self.applied_version_; // not tried again at every return to the front
          if (read.detail != "nothing cached") {
            // Missing or changed files, a key or minimum that changed with an app update: the built-in looks.
            self.log().info << "cached mascot pack not used (" << MascotPackRefusalName(read.refusal)
                            << "): " << read.detail;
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
  Arm(); // cleared by the next frame drawn (OnFramePresented)
  cache_->SetApplying(content.pack.version);
  SetActiveMascotPack(std::make_shared<MascotPack>(MergeMascotPack(BuiltInMascotPack(), content.pack)));
  applied_version_ = content.pack.version;
  stored_version_ = std::max(stored_version_, applied_version_);
  log().info << "mascot pack version " << applied_version_ << " in use (" << content.pack.looks.size() << " looks)";
  DiagLine("mascot.pack").Add("what", "applied").Add("version", applied_version_).Emit();
}

void MascotPackController::Arm() {
  armed_ = true;
}

void MascotPackController::OnDraw(const MascotDrawEvent event, const MascotPackLook& look) {
  if (event == MascotDrawEvent::ActEnded && act_armed_ && cache_) {
    act_armed_ = false; // whatever the look (an act cut short by the view going away ends it too)
    armed_ = false;
    cache_->ClearApplying();
    return;
  }
  if (!IsPackLook(look) || applied_version_ == 0 || !cache_) {
    return;
  }
  const std::string key = std::to_string(applied_version_) + ":" + look.id;
  switch (event) {
    case MascotDrawEvent::LookDrawn:
      if (drawn_.insert(key).second && !armed_) {
        cache_->SetApplying(applied_version_);
        Arm();
      }
      break;
    case MascotDrawEvent::ActStarted:
      if (acted_.insert(key).second) {
        cache_->SetApplying(applied_version_);
        Arm();
        act_armed_ = true;
      }
      break;
    case MascotDrawEvent::ActEnded:
      break;
  }
}

void MascotPackController::OnFramePresented() {
  if (armed_ && !act_armed_ && cache_) {
    armed_ = false;
    cache_->ClearApplying();
  }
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
  AppRuntime::ScheduleCoordinatorOneShot(std::chrono::milliseconds(kFirstFetchDelayMs), [alive]() {
    AppRuntime::PostUI([alive]() {
      if (const auto held = alive.lock(); held && (*held)->FetchDue()) {
        (void)(*held)->FetchAsync();
      }
    });
  });
}

void MascotPackController::OnForeground() {
  if (!started_) {
    return;
  }
  if (FetchEnabled() && FetchDue()) {
    (void)FetchAsync();
  }
  // A pack stored while the app ran is applied now, unless the Home's act plays (it waits for the next time).
  const bool playing = ports_.act_playing && ports_.act_playing();
  if (stored_version_ > applied_version_ && !playing) {
    LoadAsync();
  }
}

bool MascotPackController::FetchDue() const {
  if (!last_attempt_unix_) {
    return true;
  }
  const int64_t now = NowUnix();
  return now < *last_attempt_unix_ || now - *last_attempt_unix_ >= kFetchIntervalSeconds;
}

bool MascotPackController::FetchAsync() {
  if (fetching_ || !FetchEnabled() || !cache_ || cache_->Root().empty()) {
    return false;
  }
  fetching_ = true;
  const int64_t now = NowUnix();
  last_attempt_unix_ = now; // a failed fetch counts too: no retry at every return to the front on a blocked network
  std::weak_ptr<MascotPackController*> alive = alive_;
  AppRuntime::PostWorkerAndReplyOnUI<FetchOutcome>(
      WorkerLane::Normal,
      [data_dir = ports_.data_dir, fetch = ports_.fetch, check = Check(), now]() {
        const MascotPackCache cache(data_dir);
        FetchOutcome outcome;
        (void)cache.SetLastAttemptUnix(now);
        const MascotPackFetch got = fetch(Request());
        if (got.status != 200) {
          outcome.note = "no pack fetched (status " + std::to_string(got.status) + ")";
          return outcome;
        }
        MascotPackCheck newer = check;
        const int64_t cached = cache.CurrentVersion();
        newer.min_version = std::max(newer.min_version, cached);
        const MascotPackRead read = ReadMascotPackFile(got.body, newer);
        if (!read.content) {
          outcome.note =
              std::string("fetched pack refused (") + MascotPackRefusalName(read.refusal) + "): " + read.detail;
          return outcome;
        }
        if (read.version == cached) {
          return outcome; // the one stored already
        }
        if (auto stored = cache.Store(got.body, *read.content); !stored) {
          outcome.note = "fetched pack not stored: " + stored.error().message;
          return outcome;
        }
        outcome.stored_version = read.version;
        return outcome;
      },
      [alive](FetchOutcome outcome) {
        const auto held = alive.lock();
        if (!held) {
          return;
        }
        MascotPackController& self = **held;
        self.fetching_ = false;
        if (!outcome.note.empty()) {
          self.log().info << outcome.note;
        }
        if (outcome.stored_version > 0) {
          // Stored only: applied at the next start or return to the front (never mid-act, never with a notice).
          self.stored_version_ = std::max(self.stored_version_, outcome.stored_version);
          self.log().info << "mascot pack version " << outcome.stored_version << " stored";
        }
      });
  return true;
}

} // namespace pbr

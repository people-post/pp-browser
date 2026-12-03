#pragma once

#include "gui/shell/MascotPack.h"
#include "gui/shell/MascotPackCache.h"
#include "gui/shell/MascotPackFile.h"

#include "common/Module.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "common/PbrCompat.h"

namespace pbr {

/** One request a fetch makes: the URL and every header the app sets (nothing else is sent by it). */
struct MascotPackRequest {
  std::string url;
  std::map<std::string, std::string> headers;
  size_t max_bytes = 0;
  long timeout_s = 0;
};

/** What a fetch got: the HTTP status (0: no answer) and the body. */
struct MascotPackFetch {
  long status = 0;
  std::string body;
  std::string error;
};

/**
 * Downloaded looks for the mascot (docs/contracts/MASCOT_PACKS.md § Client behaviour): from the selected backend's API,
 * at most once a day (with a random delay, so no fixed daily rhythm), first the signed key list, then the signed pack;
 * both kept in `{data_dir}/mascot/<backend>/` (MascotPackCache). The pack becomes the looks in use (SetActiveMascotPack)
 * at start-up, or when the app comes back to the front with something new stored and no act playing; what a fetch gets
 * while the app runs is only stored. A pack that no longer verifies at that point (its key revoked or expired) gives
 * the built-in looks back. Never a notice, badge or prompt about a new look (new looks are a surprise).
 *
 * The crash guard: armed from applying a pack to the first frame drawn after it, and from a pack look's first drawing
 * in a run to the next frame (the shell also draws every picture of a pack, its Settings icons included, once in the
 * frame after it is applied); a normal move to the background or quit clears it. A start that finds it armed counts an
 * unclean run for that version; two in a row blacklist it (never applied or taken again on this device, a `mascot.pack`
 * Diag line). Style rules the engine refuses blacklist the version at once. UI thread, except the fetch port.
 */
class MascotPackController : public Module {
public:
  struct Ports {
    /** The app's data root, and the selected backend's key (BackendProfileKey: the cache's folder). */
    std::string data_dir;
    std::string backend;
    /** The selected backend's API base (BackendTable::client_compat_url); empty: never fetch. */
    std::string api_base;
    /** Fetches `request` (a worker thread). Empty: never fetch (the UI demo). */
    std::function<MascotPackFetch(const MascotPackRequest& request)> fetch;
    /** The AI Home's act plays now: something new waits. */
    std::function<bool()> act_playing;
    /** The root keys (MascotRootKeys(); tests their own). None: nothing is fetched or taken. */
    std::vector<std::string> root_keys = MascotRootKeys();
  };

  /** The key list request and the pack request for an API base: `Accept: application/json` only (no token, cookie,
   * account or device id, X-PP-Client or User-Agent), the size caps; public HTTPS only (the port's job). */
  static MascotPackRequest KeysRequest(const std::string& api_base);
  static MascotPackRequest PackRequest(const std::string& api_base);
  static constexpr int64_t kFetchIntervalSeconds = 24 * 60 * 60;
  /** A random 0..this added to each run's interval and the first fetch's delay (seconds). */
  static constexpr int64_t kFetchJitterSeconds = 3 * 60 * 60;
  static constexpr int64_t kFirstFetchDelayMs = 30 * 1000;

  MascotPackController();
  ~MascotPackController() override;
  MascotPackController(const MascotPackController&) = delete;
  MascotPackController& operator=(const MascotPackController&) = delete;

  /** Reads the crash guard, then loads the cached pack (a worker) and applies it. Once, before the first frame. */
  void Start(Ports ports);
  /**
   * A local pack instead (MascotPackPreviewPath: developer / tester / test / UI-demo builds only): the file at `path`
   * (a pack the tool built, signed or not; no signature or key list is checked, every other rule is), its pictures
   * written to `{data_dir}/mascot-preview/`, applied at once. Nothing is fetched, cached or guarded. False (and the
   * built-in looks) when there is no data folder, the file is missing or breaks a rule; the reason goes to the log.
   */
  bool StartPreview(Ports ports, const std::string& path);
  /** The first frame was drawn: the first fetch a little later, if the day's interval has passed. */
  void OnFirstPresent();
  /** Back in front: a fetch if the interval has passed; what was stored meanwhile is applied (no act playing). */
  void OnForeground();
  /** The app went to the background, or quits normally: a clean end, the guard is cleared. */
  void OnBackground();
  /** A frame was drawn: the guard armed for an apply or a first drawing is cleared. */
  void OnFramePresented();
  /** The engine refused the applied pack's style rules (ShellHost): that version is blacklisted. */
  void OnEngineRefused();

  /** Fetches now (a worker); false when one is in flight or fetching is off. Tests and the schedule. */
  bool FetchAsync();
  /** Whether this run's interval (a day plus its jitter) has passed since the last try (or the clock went back). */
  bool FetchDue() const;
  /** A load or a fetch is in flight. */
  bool Busy() const { return loading_ || fetching_; }
  /** The pack in use (0: the built-in looks). */
  int64_t AppliedVersion() const { return applied_version_; }
  /** Something stored since the last load (a pack or a key list): the next return to the front loads again. */
  bool PendingLoad() const { return pending_load_; }
  /** The guard is armed now. */
  bool GuardArmed() const { return armed_; }
  /** Tests: the clock (Unix seconds), and this run's jitter (seconds) instead of a random one. */
  void SetClock(std::function<int64_t()> now_unix) { now_unix_ = std::move(now_unix); }
  void SetJitterForTest(int64_t seconds) { jitter_s_ = seconds; }

private:
  MascotPackCheck Check() const;
  void LoadAsync();
  void Apply(const MascotPackContent& content);
  void OnLookDrawn(const MascotPackLook& look);
  void Arm();
  void Disarm();
  void Blacklist(int64_t version, const char* what);
  int64_t NowUnix() const;
  bool FetchEnabled() const {
    return static_cast<bool>(ports_.fetch) && !ports_.api_base.empty() && !ports_.root_keys.empty() && cache_ &&
           !cache_->Root().empty();
  }

  Ports ports_;
  std::unique_ptr<MascotPackCache> cache_;
  MascotPackCache::Guard guard_;
  std::set<int64_t> blacklist_;
  std::optional<int64_t> last_attempt_unix_;
  int64_t applied_version_ = 0;
  int64_t jitter_s_ = 0;
  bool started_ = false;
  bool first_present_ = false;
  bool loading_ = false;
  bool fetching_ = false;
  bool armed_ = false;
  bool pending_load_ = false;
  /** "<version>:<look>" drawn this run (each arms the guard once). */
  std::set<std::string> drawn_;
  std::function<int64_t()> now_unix_;
  std::shared_ptr<MascotPackController*> alive_ = std::make_shared<MascotPackController*>(this);
};

} // namespace pbr

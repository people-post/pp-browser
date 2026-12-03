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

#include "common/PbrCompat.h"

namespace pbr {

/** The one request a pack fetch makes: the URL and every header it sets (nothing else is sent by the app). */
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
 * Downloaded looks for the mascot (docs/contracts/MASCOT_PACKS.md § Client behaviour): fetches
 * the signed pack file at most once a day, keeps it in `{data_dir}/mascot/` (MascotPackCache) and makes it the looks
 * in use (SetActiveMascotPack) at start-up, or when the app comes back to the front with a newer one stored and no act
 * playing; a pack fetched while the app runs is only stored. Scheduled like ClientCompatController: the first fetch a
 * while after the first frame, again when the app comes to the front once a day has passed; a failed fetch counts as a
 * try. Never a notice, badge or prompt about a new look (new looks are a surprise).
 *
 * The crash guard: before a pack is applied, and before one of its looks is first drawn or its act first played in a
 * run, its version is written to `applying.json`; the next frame drawn (the act's end, for an act) clears it. A start
 * that finds it still there blacklists that version on this device (never applied or taken again), uses the built-in
 * looks and writes a `mascot.pack` Diag line. UI thread, except the fetch port.
 */
class MascotPackController : public Module {
public:
  struct Ports {
    /** The app's data root (the cache is its `mascot/`). */
    std::string data_dir;
    /** Fetches `request` (a worker thread). Empty: never fetch (no key, the UI demo). */
    std::function<MascotPackFetch(const MascotPackRequest& request)> fetch;
    /** The AI Home's act plays now: a newer pack waits. */
    std::function<bool()> act_playing;
    /** The signing key (kMascotPackPublicKeyB64; tests their own). */
    std::string public_key_b64 = std::string(kMascotPackPublicKeyB64);
  };

  /** The request every fetch sends: kMascotPackUrl, `Accept: application/json` only (no account, device, token,
   * X-PP-Client or User-Agent), at most kMascotPackMaxBytes, public HTTPS only (the port's job). */
  static MascotPackRequest Request();
  static constexpr int64_t kFetchIntervalSeconds = 24 * 60 * 60;
  static constexpr int64_t kFirstFetchDelayMs = 30 * 1000;

  MascotPackController();
  ~MascotPackController() override;
  MascotPackController(const MascotPackController&) = delete;
  MascotPackController& operator=(const MascotPackController&) = delete;

  /** Reads the crash guard, then loads the cached pack (a worker) and applies it. Once, before the first frame. */
  void Start(Ports ports);
  /**
   * A local pack instead (MascotPackPreviewPath: developer / tester / test / UI-demo builds only): the file at `path`
   * (a pack the tool built, signed or not; its signature is not checked, every other rule is), its pictures written to
   * `{data_dir}/mascot-preview/`, applied at once. Nothing is fetched, cached or guarded. False (and the built-in looks)
   * when the file is missing or breaks a rule; the reason goes to the log in plain words.
   */
  bool StartPreview(Ports ports, const std::string& path);
  /** The first frame was drawn: the first fetch, kFirstFetchDelayMs later, if a day has passed since the last. */
  void OnFirstPresent();
  /** Back in front: a fetch if a day has passed; a pack stored since it was applied is applied (no act playing). */
  void OnForeground();
  /** A frame was drawn: the guard armed for an apply or a first drawing is cleared. */
  void OnFramePresented();

  /** Fetches now (a worker); false when one is in flight or fetching is off. Tests and the schedule. */
  bool FetchAsync();
  /** Whether a day has passed since the last try (or the clock went back). */
  bool FetchDue() const;
  /** A load or a fetch is in flight. */
  bool Busy() const { return loading_ || fetching_; }
  /** The pack in use (0: the built-in looks), and the newest one stored. */
  int64_t AppliedVersion() const { return applied_version_; }
  int64_t StoredVersion() const { return stored_version_; }
  /** The guard is armed now. */
  bool GuardArmed() const { return armed_; }
  /** Tests: the clock (Unix seconds). */
  void SetClock(std::function<int64_t()> now_unix) { now_unix_ = std::move(now_unix); }

private:
  MascotPackCheck Check() const;
  void LoadAsync();
  void Apply(const MascotPackContent& content);
  void OnDraw(MascotDrawEvent event, const MascotPackLook& look);
  void Arm();
  int64_t NowUnix() const;
  bool FetchEnabled() const { return static_cast<bool>(ports_.fetch) && !ports_.public_key_b64.empty(); }

  Ports ports_;
  std::unique_ptr<MascotPackCache> cache_;
  std::set<int64_t> blacklist_;
  std::optional<int64_t> last_attempt_unix_;
  int64_t applied_version_ = 0;
  int64_t stored_version_ = 0;
  bool started_ = false;
  bool first_present_ = false;
  bool loading_ = false;
  bool fetching_ = false;
  bool armed_ = false;
  bool act_armed_ = false;
  /** "<version>:<look>" drawn, and acts played, this run (each arms the guard once). */
  std::set<std::string> drawn_;
  std::set<std::string> acted_;
  std::function<int64_t()> now_unix_;
  std::shared_ptr<MascotPackController*> alive_ = std::make_shared<MascotPackController*>(this);
};

} // namespace pbr

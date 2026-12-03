#pragma once

#include "gui/shell/MascotPackFile.h"

#include "common/Error.h"

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>

#include "common/PbrCompat.h"

namespace pbr {

/**
 * The downloaded look pack on disk: `{data_dir}/mascot/` (docs/contracts/DATA_LAYOUT.md), the device's, in no profile
 * (every user gets the same file):
 *
 *   current.json     {"version": V, "previous": U}      the pack in use (0: none)        written by the fetch
 *   attempt.json     {"last_attempt_unix": T}           the last fetch, failed or not   written by the fetch
 *   applying.json    {"version": V}                     the crash guard (present: armed) UI thread
 *   blacklist.json   {"versions": [V, …]}               versions that crashed here      UI thread, at start
 *   <V>/pack.json    the signed file as fetched
 *   <V>/<n>-<k>.svg  its pictures, named by the app (never by the pack)
 *
 * A pack is stored whole or not at all: written into `tmp-…/`, renamed to `<V>/`, then current.json replaced
 * atomically; only the current and the previous version are kept. Loading reads `<V>/pack.json` again through every
 * check (the signature, the build's minimum, the rules) and compares each picture file with it: anything missing or
 * changed refuses the whole pack. Files are joined to the folder only when loaded (an iOS container moves on update).
 */
class MascotPackCache {
public:
  /** `data_dir`: the app's data root; the cache is its `mascot/`. */
  explicit MascotPackCache(const std::string& data_dir);

  const std::string& Root() const { return root_; }

  /** The version in current.json (0: none or unreadable). */
  int64_t CurrentVersion() const;
  /** Stores a checked pack (`file` as fetched, `content` its reading) as the current one. Worker. */
  Roe<void> Store(std::string_view file, const MascotPackContent& content) const;
  /** Reads the current pack back through `check` (min_version: the build's) and its files; files_dir set. */
  MascotPackRead Load(const MascotPackCheck& check) const;

  /** When a fetch was last tried (Unix seconds; nullopt: never). */
  std::optional<int64_t> LastAttemptUnix() const;
  Roe<void> SetLastAttemptUnix(int64_t unix_seconds) const;

  /** The crash guard: the version being applied or drawn for the first time (nullopt: not armed). */
  std::optional<int64_t> ApplyingVersion() const;
  void SetApplying(int64_t version) const;
  void ClearApplying() const;

  /** Versions that crashed this device: never applied or taken again. */
  std::set<int64_t> Blacklist() const;
  void AddToBlacklist(int64_t version) const;

private:
  std::string root_;
};

} // namespace pbr

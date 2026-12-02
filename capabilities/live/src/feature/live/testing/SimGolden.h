#pragma once

#include <string>

namespace pbr::live_testing {

/** What comparing a trace with its golden file found. */
struct SimGoldenCheck {
  bool ok = false;
  /** Why not (the first line that differs, both texts), or that the file was written. */
  std::string message;
};

/**
 * A scenario's trace against its golden file (live-sessions S2: one `<name>.trace` per scenario, next to the tests that
 * record it). The file is the trace's text as `SimTrace::GoldenText` gives it.
 *
 * `PP_UPDATE_LIVE_TRACES=1` in the environment writes the file instead of comparing (ok, and the message says so): a
 * step that changes a path's behaviour on purpose regenerates the traces it changes and commits them in a named commit
 * with the reason (LS004). A missing file fails, with the trace to write.
 */
SimGoldenCheck CheckGoldenTrace(const std::string& path, const std::string& actual);

/** True when `PP_UPDATE_LIVE_TRACES=1` asks for the golden files to be written. */
bool UpdatingGoldenTraces();

} // namespace pbr::live_testing

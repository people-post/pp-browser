#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pbr::live_testing {

/** One thing that happened in a simulation: when (ms since it began), to whom, and what. */
struct SimTraceLine {
  int64_t at_ms = 0;
  std::string who;
  std::string what;
  bool operator==(const SimTraceLine& other) const {
    return at_ms == other.at_ms && who == other.who && what == other.what;
  }
};

/**
 * A simulation's record, at the level its golden traces compare (DESIGN § The fake-network simulator: the events the
 * paths report up, frames delivered per participant, drops by cause — never logs). The simulator's parts add what they
 * see (a frame delivered, a link going down, a relay refusing); a test adds the events its components report. Lines
 * stay in the order they happened.
 */
class SimTrace {
public:
  void Add(int64_t at_ms, std::string who, std::string what);
  const std::vector<SimTraceLine>& Lines() const { return lines_; }
  /** The lines of `who` only. */
  std::vector<SimTraceLine> Of(const std::string& who) const;
  /** Lines of `who` (any, when empty) whose `what` starts with `prefix`. */
  size_t Count(const std::string& who, const std::string& prefix) const;
  /** One line each: `+<ms> <who> <what>` — what a golden file holds. */
  std::string Text() const;
  /** Text() of the lines whose `what` starts with none of `skip` (e.g. drop per-frame lines for a coarser trace). */
  std::string TextWithout(const std::vector<std::string>& skip) const;
  /**
   * What a golden trace holds: `TextWithout(skip)` with the lines of each millisecond in a fixed order (by who, then
   * what) instead of the order they ran in — two things that happen at the same manual time are one step apart on the
   * owner, and which ran first is not behaviour (DESIGN § Risks and pins: traces not too tight).
   */
  std::string GoldenText(const std::vector<std::string>& skip) const;
  void Clear() { lines_.clear(); }

private:
  std::vector<SimTraceLine> lines_;
};

} // namespace pbr::live_testing

#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pbr {

/**
 * Who is speaking in a group call: the loudest peer that has spoken for a moment becomes `Current()`, keeps it a few
 * seconds, and gives it up only once quiet while someone else speaks — no flicker between two talking at once. When
 * everyone is quiet the last speaker stays. Since V069 the call's spotlight no longer follows it; the speaking
 * highlight (`Speaking()`) is what the screen shows.
 */
class CallActiveSpeaker {
public:
  /** A peer's smoothed audio level (MediaStreamHealth::peak_level, 0..1) at which it counts as speaking. */
  static constexpr float kSpeakingLevel = 0.08f;
  /** Speaking this long takes the spotlight. */
  static constexpr int64_t kSpeakForMs = 600;
  /** The spotlit speaker keeps it at least this long. */
  static constexpr int64_t kHoldMs = 3000;
  /** A peer still counts as speaking (its tile's ring) this long after its level last reached kSpeakingLevel. */
  static constexpr int64_t kSpeakingRingMs = 500;

  /** Each peer's stream_id and level now; returns the spotlit speaker's stream_id (empty: none yet). */
  const std::string& Update(const std::vector<std::pair<std::string, float>>& levels, const int64_t now_ms) {
    std::unordered_map<std::string, int64_t> speaking;
    std::string loudest;
    float loudest_level = 0.f;
    for (const auto& [stream, level] : levels) {
      if (level < kSpeakingLevel) {
        continue;
      }
      heard_ms_[stream] = now_ms;
      const auto it = speaking_since_.find(stream);
      const int64_t since = it != speaking_since_.end() ? it->second : now_ms;
      speaking.emplace(stream, since);
      if (now_ms - since >= kSpeakForMs && level > loudest_level) {
        loudest = stream;
        loudest_level = level;
      }
    }
    speaking_since_ = std::move(speaking);
    if (loudest.empty() || loudest == current_) {
      return current_;
    }
    const bool current_speaking = speaking_since_.count(current_) > 0;
    if (current_.empty() || (now_ms - current_since_ms_ >= kHoldMs && !current_speaking)) {
      current_ = loudest;
      current_since_ms_ = now_ms;
    }
    return current_;
  }

  const std::string& Current() const { return current_; }

  /**
   * Who is speaking now, for the ring on their tile (not the spotlight): heard at kSpeakingLevel within the last
   * kSpeakingRingMs, so the ring does not blink between words. Sorted stream_ids.
   */
  std::vector<std::string> Speaking(const int64_t now_ms) {
    std::vector<std::string> out;
    for (auto it = heard_ms_.begin(); it != heard_ms_.end();) {
      if (now_ms - it->second > kSpeakingRingMs) {
        it = heard_ms_.erase(it);
        continue;
      }
      out.push_back(it->first);
      ++it;
    }
    std::sort(out.begin(), out.end());
    return out;
  }

  void Reset() {
    heard_ms_.clear();
    speaking_since_.clear();
    current_.clear();
    current_since_ms_ = 0;
  }

private:
  std::unordered_map<std::string, int64_t> heard_ms_;
  std::unordered_map<std::string, int64_t> speaking_since_;
  std::string current_;
  int64_t current_since_ms_ = 0;
};

} // namespace pbr

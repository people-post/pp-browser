#include "lib/live/LivePathMobility.h"

#include <algorithm>
#include <chrono>
#include "common/PbrCompat.h"

namespace pbr {

namespace {

/** One live call at a time: older entries are history. */
constexpr size_t kRemoteKept = 32;

} // namespace

LivePathMobility::LivePathMobility() {
  redirectLogger("CallPathMobility");
}

bool LivePathMobility::OnAttachment(const MobilityAttachment& attachment, const bool changed,
                                    const Clock::time_point now) {
  local_.OnAttachment(attachment, changed, now);
  return Reevaluate(now);
}

bool LivePathMobility::OnObservedAddressChanged(const Clock::time_point now) {
  local_.OnObservedAddressChanged(now);
  return Reevaluate(now);
}

bool LivePathMobility::SetOverride(const std::optional<MobilityClass> pinned, const Clock::time_point now) {
  local_.SetOverride(pinned);
  if (pinned) {
    log().info << "mobility pinned to " << MobilityClassWire(*pinned);
  }
  return Reevaluate(now);
}

bool LivePathMobility::Reevaluate(const Clock::time_point now) {
  const MobilityClass before = published_.load(std::memory_order_acquire);
  const MobilityClass after = local_.Evaluate(now);
  published_.store(after, std::memory_order_release);
  if (after == before) {
    return false;
  }
  log().info << "mobility " << MobilityClassWire(before) << " -> " << MobilityClassWire(after);
  return true;
}

bool LivePathMobility::NoteRemote(const std::string& session_id, const std::string& participant,
                                  const MobilityClass mobility) {
  if (session_id.empty() || participant.empty()) {
    return false;
  }
  const auto key = std::make_pair(session_id, participant);
  if (remote_.size() > kRemoteKept && !remote_.contains(key)) {
    remote_.clear();
  }
  auto [it, inserted] = remote_.try_emplace(key, mobility);
  if (!inserted && it->second == mobility) {
    return false;
  }
  it->second = mobility;
  return true;
}

MobilityClass LivePathMobility::RemoteClass(const std::string& session_id, const std::string& participant) const {
  const auto it = remote_.find(std::make_pair(session_id, participant));
  return it == remote_.end() ? MobilityClass::Unknown : it->second;
}

} // namespace pbr

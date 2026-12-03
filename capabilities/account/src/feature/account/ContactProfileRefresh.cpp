#include "feature/account/ContactProfileRefresh.h"

#include "core/people/ContactIdentity.h"

#include "common/Logger.h"

namespace pbr {

ContactProfileRefresh::ContactProfileRefresh(ContactsStore& contacts, mesh::IDirectoryClient& directory)
    : contacts_(contacts), directory_(directory) {}

bool ContactProfileRefresh::Due(const Contact& contact, const int64_t now_ms, const int64_t mono_ms,
                                const bool force) const {
  if (!ContactAccountId(contact)) {
    return false;
  }
  {
    // A lookup made lately (answered or not) is not repeated until `kStaleMs` has passed.
    std::lock_guard lock(mutex_);
    const auto attempt = last_attempt_ms_.find(contact.id);
    if (attempt != last_attempt_ms_.end() && mono_ms - attempt->second < kStaleMs) {
      return false;
    }
  }
  return force || now_ms - contact.remote.fetched_at >= kStaleMs;
}

bool ContactProfileRefresh::NeedsRefresh(const std::string& contact_id, const int64_t now_ms, const int64_t mono_ms,
                                         const bool force) const {
  auto found = contacts_.Get(contact_id);
  if (!found || !found->has_value()) {
    return false;
  }
  return Due(**found, now_ms, mono_ms, force);
}

ContactProfileRefresh::Result ContactProfileRefresh::RefreshIfStale(const std::string& contact_id, const int64_t now_ms,
                                                                    const int64_t mono_ms, const bool force) {
  Result result;
  auto found = contacts_.Get(contact_id);
  if (!found || !found->has_value() || !Due(**found, now_ms, mono_ms, force)) {
    return result;
  }
  const auto account_id = ContactAccountId(**found);
  if (!account_id) {
    return result;
  }
  {
    std::lock_guard lock(mutex_);
    if (!in_flight_.insert(contact_id).second) {
      return result;
    }
    last_attempt_ms_[contact_id] = mono_ms; // recorded as the lookup starts, answered or not
  }
  result.looked_up = true;
  auto hit = directory_.LookupByAccount(*account_id);
  if (hit) {
    // Nickname and photo are updated (never its devices, addresses or ids).
    auto applied = contacts_.ApplyProfileRefresh(contact_id, *hit, now_ms, account_id);
    if (applied) {
      result.updated = std::move(*applied);
    } else {
      // No ids or names in the log line: the reason is all that is needed.
      logging::getLogger("ContactProfileRefresh").warning << "profile refresh skipped: " << applied.error().message;
    }
  }
  std::lock_guard lock(mutex_);
  in_flight_.erase(contact_id);
  return result;
}

} // namespace pbr

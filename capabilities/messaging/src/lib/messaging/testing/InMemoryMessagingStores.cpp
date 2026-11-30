#include "lib/messaging/testing/InMemoryMessagingStores.h"

#include <algorithm>

namespace pbr {

namespace {

bool IsDefault(const ThreadLocalPrefs& prefs) {
  return prefs.pinned_at == 0 && prefs.muted_until == 0 && !prefs.archived && !prefs.marked_unread &&
         !prefs.mute_mentions && !prefs.share_ai_confirmed;
}

} // namespace

Roe<std::vector<ThreadLocalPrefs>> InMemoryThreadLocalPrefsStore::List() const {
  std::lock_guard lock(mutex_);
  std::vector<ThreadLocalPrefs> rows;
  for (const auto& [thread_id, prefs] : prefs_) {
    rows.push_back(prefs);
  }
  return rows;
}

Roe<ThreadLocalPrefs> InMemoryThreadLocalPrefsStore::Get(const std::string& thread_id) const {
  std::lock_guard lock(mutex_);
  auto prefs = prefs_.find(thread_id);
  if (prefs != prefs_.end()) {
    return prefs->second;
  }
  ThreadLocalPrefs defaults;
  defaults.thread_id = thread_id;
  return defaults;
}

Roe<void> InMemoryThreadLocalPrefsStore::Set(const ThreadLocalPrefs& prefs) const {
  std::lock_guard lock(mutex_);
  if (IsDefault(prefs)) {
    prefs_.erase(prefs.thread_id); // a thread back at the defaults keeps no row
  } else {
    prefs_[prefs.thread_id] = prefs;
  }
  return {};
}

Roe<void> InMemoryThreadLocalPrefsStore::Delete(const std::string& thread_id) const {
  std::lock_guard lock(mutex_);
  prefs_.erase(thread_id);
  return {};
}

Roe<void> InMemoryThreadMentionsStore::Add(const std::string& thread_id, const std::string& message_id,
                                           int64_t created_at) const {
  std::lock_guard lock(mutex_);
  auto& thread = mentions_[thread_id];
  const bool known = std::any_of(thread.begin(), thread.end(), [&](const auto& m) { return m.second == message_id; });
  if (!known) { // as SQLite's INSERT OR IGNORE: a message is mentioned once
    thread.insert({created_at, message_id});
  }
  return {};
}

Roe<void> InMemoryThreadMentionsStore::MarkThreadRead(const std::string& thread_id) const {
  std::lock_guard lock(mutex_);
  auto thread = mentions_.find(thread_id);
  if (thread == mentions_.end()) {
    return {};
  }
  if (!thread->second.empty()) {
    const auto& newest = *thread->second.rbegin();
    auto [kept, inserted] = read_.try_emplace(thread_id, newest);
    if (!inserted && kept->second < newest) {
      kept->second = newest;
    }
  }
  mentions_.erase(thread);
  return {};
}

Roe<void> InMemoryThreadMentionsStore::DropThread(const std::string& thread_id) const {
  std::lock_guard lock(mutex_);
  mentions_.erase(thread_id);
  read_.erase(thread_id);
  return {};
}

Roe<void> InMemoryThreadMentionsStore::DropMessage(const std::string& thread_id, const std::string& message_id) const {
  std::lock_guard lock(mutex_);
  if (auto read = read_.find(thread_id); read != read_.end() && read->second.second == message_id) {
    read_.erase(read);
  }
  if (auto thread = mentions_.find(thread_id); thread != mentions_.end()) {
    std::erase_if(thread->second, [&](const auto& m) { return m.second == message_id; });
    if (thread->second.empty()) {
      mentions_.erase(thread);
    }
  }
  return {};
}

Roe<std::set<std::string>> InMemoryThreadMentionsStore::Threads() const {
  std::lock_guard lock(mutex_);
  std::set<std::string> threads;
  for (const auto& [thread_id, mentions] : mentions_) {
    if (!mentions.empty()) {
      threads.insert(thread_id);
    }
  }
  return threads;
}

Roe<std::map<std::string, int>> InMemoryThreadMentionsStore::Counts() const {
  std::lock_guard lock(mutex_);
  std::map<std::string, int> counts;
  for (const auto& [thread_id, mentions] : mentions_) {
    if (!mentions.empty()) {
      counts[thread_id] = static_cast<int>(mentions.size());
    }
  }
  return counts;
}

Roe<std::optional<std::string>> InMemoryThreadMentionsStore::Oldest(const std::string& thread_id) const {
  std::lock_guard lock(mutex_);
  auto thread = mentions_.find(thread_id);
  if (thread == mentions_.end() || thread->second.empty()) {
    return std::optional<std::string>();
  }
  return std::optional<std::string>(thread->second.begin()->second); // by created_at, then message id
}

Roe<std::optional<IThreadMentionsStore::Mention>> InMemoryThreadMentionsStore::Latest() const {
  std::lock_guard lock(mutex_);
  std::optional<Mention> latest;
  const auto consider = [&latest](const std::string& thread_id, const std::pair<int64_t, std::string>& at) {
    if (!latest || at.first > latest->created_at ||
        (at.first == latest->created_at && at.second > latest->message_id)) {
      latest = Mention{.thread_id = thread_id, .message_id = at.second, .created_at = at.first};
    }
  };
  for (const auto& [thread_id, mentions] : mentions_) {
    if (!mentions.empty()) {
      consider(thread_id, *mentions.rbegin());
    }
  }
  for (const auto& [thread_id, newest] : read_) {
    consider(thread_id, newest);
  }
  return latest;
}

} // namespace pbr

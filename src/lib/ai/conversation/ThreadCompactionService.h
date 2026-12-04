#pragma once

#include "common/Module.h"
#include "common/thread/IThreadCatalog.h"
#include "common/thread/IThreadMemory.h"
#include "common/thread/IThreadTranscript.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include "common/PbrCompat.h"

namespace pbr {

class LlmClient;

/**
 * Async AI transcript compaction (D040). Owned through a shared_ptr (std::make_shared): a compaction it queues on the
 * app's workers holds the service, and through it `llm`, until it has run, so the owner may drop or replace it at any
 * time (an AI session closing or reconfiguring) without waiting. The stores must outlive the queued work (the app's
 * teardown gate drains it before they close).
 */
class ThreadCompactionService : public Module, public std::enable_shared_from_this<ThreadCompactionService> {
public:
  ThreadCompactionService(IThreadCatalog& catalog, IThreadTranscript& transcript, IThreadMemory& memory,
                          std::shared_ptr<LlmClient> llm);

  void MaybeCompactAsync(const std::string& thread_id);

private:
  void RunCompaction(const std::string& thread_id);

  IThreadCatalog& catalog_;
  IThreadTranscript& transcript_;
  IThreadMemory& memory_;
  const std::shared_ptr<LlmClient> llm_;
  std::mutex pending_mutex_;
  std::unordered_set<std::string> pending_threads_;
  std::atomic<bool> running_{false};
};

} // namespace pbr

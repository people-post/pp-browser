#pragma once

#include "common/thread/IThreadCatalog.h"
#include "common/thread/IThreadMemory.h"
#include "common/thread/IThreadSync.h"
#include "common/thread/IThreadTranscript.h"

#include <optional>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/** Full thread store seam — prefers role ports (catalog/transcript/memory/sync) at call sites. */
class IThreadStore : public IThreadCatalog, public IThreadTranscript, public IThreadMemory, public IThreadSync {
public:
  ~IThreadStore() override = default;
  virtual void Flush() = 0;

  /** IThreadKeyState: the thread's peer and channel, from its catalog row. */
  Roe<std::optional<ThreadChatTarget>> GetThreadChatTarget(const std::string& thread_id) const override {
    auto thread = GetThread(thread_id);
    if (!thread) {
      return thread.error();
    }
    if (!thread->has_value()) {
      return std::optional<ThreadChatTarget>();
    }
    return std::optional<ThreadChatTarget>(
        ThreadChatTarget{(*thread)->kind == ThreadKind::Direct, DirectChatTargetOf(**thread)});
  }
};

} // namespace pbr

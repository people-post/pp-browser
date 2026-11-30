#pragma once

#include "common/Error.h"
#include "common/chat/MessageRecordTypes.h"

#include <cstdint>
#include <optional>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/** A thread's peer and channel, as delivery keys the thread's session by them. */
struct ThreadChatTarget {
  /** A 1:1 chat. A group's and an AI chat's peer is empty. */
  bool direct = false;
  /** The peer and the channel, as the thread holds them. */
  DirectChatTarget target;
};

/**
 * A thread's chat target as delivery uses it (CR029 move 3, step 3a): the peer and channel its session is under, the
 * numbering of our sends (sender seq, session epoch) and the session's epoch kept in step with its key (D056: a thread
 * id is local; the session is the peer's). The conversation's sync port is this and more; the app's thread store fills
 * both, a direct thread and its account-level session being one row (CR024).
 */
class IChatTargets {
public:
  virtual ~IChatTargets() = default;

  /** nullopt: no such thread. */
  virtual Roe<std::optional<ThreadChatTarget>> GetThreadChatTarget(const std::string& thread_id) const = 0;
  virtual Roe<uint64_t> AllocateSenderSeq(const std::string& thread_id) = 0;
  virtual Roe<uint32_t> GetChatTargetSessionEpoch(const std::string& thread_id) const = 0;
  virtual Roe<void> CancelOldEpochPending(const std::string& thread_id, uint32_t old_session_epoch) = 0;
  virtual Roe<void> AdoptChatTargetEpoch(const std::string& thread_id, uint32_t new_session_epoch) = 0;
};

} // namespace pbr

#pragma once

#include "common/Error.h"
#include "common/chat/IChatTargets.h"
#include "common/chat/MessageRecordTypes.h"

#include <cstdint>
#include <optional>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/** A thread's peer and channel, as its key state is kept under them (the pairwise session it is under). */
struct ThreadChatTarget {
  /** A 1:1 chat. A group's and an AI chat's peer is empty. */
  bool direct = false;
  /** The peer and the channel, as the thread holds them. */
  DirectChatTarget target;
};

/**
 * A thread's key state (CR029 move 3, step 3c): the pairwise session it is under, and its session epoch moved with
 * the key — a rotate or an imported bundle cancels the old epoch's unsent rows and adopts the new epoch (E020, D068),
 * Start new secure chat bumps the epoch alone (D014). What a send needs of it, its numbering, is delivery's
 * IChatTargets, which this extends. PskSessionCoordinator and PublicPskLockCoordinator work on it; the sync port
 * (IThreadSync) extends it, and the app's thread store fills it (CR024), a direct thread and its account-level session
 * being one `chat_targets` row.
 */
class IThreadKeyState : public IChatTargets {
public:
  ~IThreadKeyState() override = default;

  // IChatTargets (delivery's): AllocateSenderSeq, GetChatTargetSessionEpoch.

  /** The thread's peer and channel (IThreadStore answers from its catalog). nullopt: no such thread. */
  virtual Roe<std::optional<ThreadChatTarget>> GetThreadChatTarget(const std::string& thread_id) const = 0;
  virtual Roe<void> CancelOldEpochPending(const std::string& thread_id, uint32_t old_session_epoch) = 0;
  virtual Roe<void> AdoptChatTargetEpoch(const std::string& thread_id, uint32_t new_session_epoch) = 0;
  virtual Roe<uint32_t> BumpLocalChatTargetEpoch(const std::string& thread_id) = 0;
};

} // namespace pbr

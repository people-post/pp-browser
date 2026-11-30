#pragma once

#include "common/Error.h"

#include <cstdint>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * A thread's chat target as delivery uses it (CR029 move 3, step 3a): the numbering of our sends, the sender seq and
 * the session epoch a send goes out under (D056: a thread id is local; the session is the peer's). The thread's key
 * state — the session it is under, its epoch moved with the key — is the conversation's (step 3c: IThreadKeyState,
 * which extends this); the app's thread store fills both, a direct thread and its account-level session being one row
 * (CR024).
 */
class IChatTargets {
public:
  virtual ~IChatTargets() = default;

  virtual Roe<uint64_t> AllocateSenderSeq(const std::string& thread_id) = 0;
  virtual Roe<uint32_t> GetChatTargetSessionEpoch(const std::string& thread_id) const = 0;
};

} // namespace pbr

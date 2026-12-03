#pragma once

#include "lib/live/LiveIds.h"
#include "common/runtime/OwnerOutbox.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/** A key wait's next look is due: round `round` of wait `wait` (a newer wait, or none, makes it stale). */
namespace live_key_event {
struct PollDue {
  uint64_t wait = 0;
  int round = 0;
};
} // namespace live_key_event

/**
 * A pair leg waiting for the session's key before it starts (live-sessions S5, from calls' 1:1 path; V015: the answerer's
 * key comes from the offerer, the product mints and sends keys — settled question 1). The mechanism: one wait at a time
 * for one participant, a look every `round` for at most `rounds` looks, then the wait gives up. What a look reads (the
 * product's key store) and what each outcome means (start, ask the inbox again, fail the call) are the owner's.
 * Passive (LS006): its looks are delayed events through its owner's outbox, handed back (`OnPollDue`). Owner only.
 */
class LiveKeyWait {
public:
  /** What a look came to. */
  enum class Look {
    /** Not the current wait's (the key came, the session stopped, a newer wait began): nothing to do. */
    Stale,
    /** The key is there: the owner starts (and ends the wait). */
    Ready,
    /** Not yet: the next look is armed (the owner may ask its carrier again). */
    Again,
    /** The looks are spent: the owner gives up (and ends the wait). */
    GaveUp,
  };

  LiveKeyWait(int rounds, std::chrono::milliseconds round) : rounds_(rounds), round_(round) {}

  void SetOutbox(OwnerOutbox<live_key_event::PollDue> outbox) { outbox_ = std::move(outbox); }
  /** The looks a wait makes (tests: 0 looks once, at once, and gives up). */
  void SetRounds(int rounds) { rounds_ = rounds < 0 ? 0 : rounds; }

  /**
   * Wait for the key for `who`: the first look is due after a round, or at once (as the next event) when the wait
   * makes no rounds. True: a round runs first (the owner may ask its carrier for the key meanwhile).
   */
  bool Begin(LiveParticipantId who);
  /** The look `due` came: `key_present` is asked only when a look may still find it. */
  Look OnPollDue(const live_key_event::PollDue& due, const std::function<bool()>& key_present);
  /** The wait is over (the key came, it gave up, the session stopped): later looks are stale. */
  void End();
  bool Waiting() const { return waiting_; }
  /** Whom the wait is for (empty: no one named). */
  const LiveParticipantId& Who() const { return who_; }

private:
  int rounds_;
  const std::chrono::milliseconds round_;
  OwnerOutbox<live_key_event::PollDue> outbox_;
  bool waiting_ = false;
  LiveParticipantId who_;
  uint64_t wait_ = 0;
};

} // namespace pbr

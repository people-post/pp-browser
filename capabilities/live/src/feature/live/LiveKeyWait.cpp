#include "feature/live/LiveKeyWait.h"

#include <utility>

namespace pbr {

bool LiveKeyWait::Begin(LiveParticipantId who) {
  waiting_ = true;
  who_ = std::move(who);
  const uint64_t wait = ++wait_;
  if (rounds_ <= 0) {
    outbox_.Emit(live_key_event::PollDue{wait, 0});
    return false;
  }
  (void)outbox_.After(round_, live_key_event::PollDue{wait, 0});
  return true;
}

LiveKeyWait::Look LiveKeyWait::OnPollDue(const live_key_event::PollDue& due, const std::function<bool()>& key_present) {
  if (wait_ != due.wait) {
    return Look::Stale; // the key came, the session stopped, or a newer wait
  }
  if (due.round < rounds_ && key_present()) {
    return Look::Ready;
  }
  if (due.round + 1 < rounds_) {
    (void)outbox_.After(round_, live_key_event::PollDue{due.wait, due.round + 1});
    return Look::Again;
  }
  return Look::GaveUp;
}

void LiveKeyWait::End() {
  waiting_ = false;
  ++wait_;
  who_.clear();
}

} // namespace pbr

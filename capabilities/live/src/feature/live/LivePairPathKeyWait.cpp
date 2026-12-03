#include "feature/live/LivePairPath.h"

#include <utility>

namespace pbr {

bool LivePairPath::BeginKeyWait(LiveParticipantId who) {
  key_waiting_ = true;
  key_who_ = std::move(who);
  const uint64_t wait = ++key_wait_;
  if (key_rounds_ <= 0) {
    outbox_.Emit(live_pair_path_event::KeyPollDue{wait, 0});
    return false;
  }
  (void)outbox_.After(key_round_, live_pair_path_event::KeyPollDue{wait, 0});
  return true;
}

LivePairPath::KeyLook LivePairPath::OnKeyPollDue(const live_pair_path_event::KeyPollDue& due,
                                                 const std::function<bool()>& key_present) {
  if (key_wait_ != due.wait) {
    return KeyLook::Stale; // the key came, the session stopped, or a newer wait
  }
  if (due.round < key_rounds_ && key_present()) {
    return KeyLook::Ready;
  }
  if (due.round + 1 < key_rounds_) {
    (void)outbox_.After(key_round_, live_pair_path_event::KeyPollDue{due.wait, due.round + 1});
    return KeyLook::Again;
  }
  return KeyLook::GaveUp;
}

void LivePairPath::EndKeyWait() {
  key_waiting_ = false;
  ++key_wait_;
  key_who_.clear();
}

} // namespace pbr

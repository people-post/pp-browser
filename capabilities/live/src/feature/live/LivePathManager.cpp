#include "feature/live/LivePathManager.h"

#include <algorithm>
#include <utility>
#include "common/PbrCompat.h"

namespace pbr {

LivePathManager::LivePathManager(LiveSessionId session, const ILivePolicy& policy, ILiveSignals& signals,
                                 const pp::adp::Clock& clock)
    : session_(std::move(session)), policy_(policy), signals_(signals), clock_(clock) {}

// --- The migrate flight -----------------------------------------------------------------------------------------------

uint64_t LivePathManager::ClaimFlight() {
  const uint64_t gen = generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
  ClaimFlightAt(gen);
  return gen;
}

void LivePathManager::ClaimFlightAt(const uint64_t gen) {
  flight_gen_ = gen;
  in_flight_ = true;
}

void LivePathManager::LeaveRelay() {
  attached_relay_.clear();
  attaching_relay_.clear();
}

std::string LivePathManager::TakePendingMove() {
  std::string relay = std::move(pending_move_);
  pending_move_.clear();
  return relay;
}

// --- The attach wait --------------------------------------------------------------------------------------------------

void LivePathManager::BeginAttachWait() {
  attach_waiting_ = true;
  attach_deadline_ms_ = clock_.NowMs() + policy_.AttachWait(session_).count();
  ArmAttachWaitTimer();
}

void LivePathManager::ClearAttachWait() {
  CancelAttachWaitTimer();
  attach_waiting_ = false;
  attach_deadline_ms_ = 0;
}

void LivePathManager::CancelAttachWaitTimer() {
  ++attach_armed_; // a deadline already queued is stale
  outbox_.Cancel(attach_timer_);
}

void LivePathManager::ArmAttachWaitTimer() {
  CancelAttachWaitTimer();
  if (attach_deadline_ms_ <= 0) {
    return;
  }
  const int64_t delay = std::max<int64_t>(0, attach_deadline_ms_ - clock_.NowMs());
  attach_timer_ = outbox_.After(std::chrono::milliseconds(delay), live_path_event::AttachWaitDue{++attach_armed_});
}

bool LivePathManager::OnAttachWaitDue(const live_path_event::AttachWaitDue& due) {
  if (due.armed != attach_armed_) {
    return false;
  }
  attach_timer_ = 0;
  return true;
}

// --- The seat's recovery ----------------------------------------------------------------------------------------------

bool LivePathManager::QuickAttemptsSpent() const {
  return attempts_ >= SeatRecovery().quick_attempts;
}

int LivePathManager::BeginAttempt() {
  ++attempts_;
  attempt_in_flight_ = true;
  return attempts_;
}

LiveRetryAfterFailure LivePathManager::AttemptFailed(const int attempt) {
  const LiveRecovery recovery = SeatRecovery();
  if (attempts_ >= recovery.quick_attempts) {
    return LiveRetryAfterFailure::SteadyPace;
  }
  (void)outbox_.After(recovery.BackoffAfter(attempt), live_path_event::RetryDue{.steady = false});
  return LiveRetryAfterFailure::Backoff;
}

std::chrono::milliseconds LivePathManager::SteadyRetry() const {
  return SeatRecovery().steady_retry;
}

void LivePathManager::ScheduleSteadyRetry() {
  steady_pending_ = outbox_.After(SteadyRetry(), live_path_event::RetryDue{.steady = true}) != 0;
}

bool LivePathManager::OnRetryDue(const live_path_event::RetryDue& due) {
  if (due.steady) {
    steady_pending_ = false;
  }
  return due.steady;
}

bool LivePathManager::OnNetworkMoved() {
  const bool stopped = QuickAttemptsSpent() && !attempt_in_flight_;
  attempts_ = 0;
  return stopped;
}

void LivePathManager::ResetRecovery() {
  attempts_ = 0;
  attempt_in_flight_ = false;
}

// --- The seat's announce ----------------------------------------------------------------------------------------------

void LivePathManager::Announce(const LiveSeatNotice& notice) {
  signals_.Send(session_, {}, notice);
  (void)outbox_.After(kLiveSeatAnnounceRepeat, live_path_event::AnnounceDue{notice});
}

void LivePathManager::OnAnnounceDue(const live_path_event::AnnounceDue& due, const bool seated,
                                    const uint32_t local_stream) {
  // The session may have moved since (another relay, a later joiner's re-pick, V050): never announce the old seat.
  if (!seated || attached_relay_ != due.notice.relay_peer_id || local_stream != due.notice.stream_id) {
    return;
  }
  signals_.Send(session_, {}, due.notice);
}

} // namespace pbr

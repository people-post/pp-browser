#pragma once

#include "domain/transport/ILiveTransport.h"

#include <atomic>
#include <utility>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * An inbound hello and its answer, travelling as an event: answered exactly once — by its handler,
 * or NACKed when the last holder drops it unanswered (the path that would decide went away), so the
 * offerer retries at once instead of waiting out the leg timeout.
 */
class LiveInboundReply {
public:
  LiveInboundReply(LivePairConnectParams params, LiveInboundAnswer answer)
      : params_(std::move(params)), answer_(std::move(answer)) {}
  ~LiveInboundReply() { Answer({}, /*accept=*/false); }

  LiveInboundReply(const LiveInboundReply&) = delete;
  LiveInboundReply& operator=(const LiveInboundReply&) = delete;

  LivePairConnectParams& Params() { return params_; }
  /** Accept with `params` (its media key filled) and the bundle's callbacks. */
  void Accept(LivePairCallbacks cbs) { Answer(std::move(cbs), /*accept=*/true); }
  /** NACK (an empty media key): the offerer retries. */
  void Reject() { Answer({}, /*accept=*/false); }

private:
  void Answer(LivePairCallbacks cbs, const bool accept) {
    if (answered_.exchange(true) || !answer_) {
      return;
    }
    if (!accept) {
      params_.media_key.clear();
    }
    answer_(std::move(params_), std::move(cbs));
  }

  LivePairConnectParams params_;
  LiveInboundAnswer answer_;
  std::atomic<bool> answered_{false};
};

} // namespace pbr

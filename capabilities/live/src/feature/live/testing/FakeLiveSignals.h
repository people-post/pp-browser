#pragma once

#include "feature/live/ILiveSignals.h"

#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr::live_testing {

/** A product's signal carrier as a test writes it (ILiveSignals): every send recorded, in order, nothing carried. */
class FakeLiveSignals final : public ILiveSignals {
public:
  struct Sent {
    LiveSessionId session;
    std::vector<LiveParticipantId> to;
    LiveSignal signal;
  };
  std::vector<Sent> sent;

  void Send(const LiveSessionId& session, const std::vector<LiveParticipantId>& to, LiveSignal signal) override {
    sent.push_back(Sent{session, to, std::move(signal)});
  }
};

} // namespace pbr::live_testing

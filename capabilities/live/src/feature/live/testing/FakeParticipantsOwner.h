#pragma once

#include "feature/live/LiveParticipant.h"

namespace pbr::live_testing {

/**
 * A session's participants as a test plays the session (their one writer): the test admits and removes in `table`, a
 * path's reports are applied as the session applies them, and each is counted.
 */
class FakeParticipantsOwner final : public ILiveParticipantsOwner {
public:
  const LiveParticipants& Participants() const override { return table; }
  void OnLivenessStepped(const ParticipantLivenessStep& step) override {
    ++steps;
    table.ApplyLivenessStep(step);
  }
  void OnStreamDropped(const LiveParticipantId& who) override {
    ++dropped;
    table.Forget(who);
  }
  void OnClocksReset() override {
    ++resets;
    table.ResetClocks();
  }

  LiveParticipants table;
  int steps = 0;
  int dropped = 0;
  int resets = 0;
};

} // namespace pbr::live_testing

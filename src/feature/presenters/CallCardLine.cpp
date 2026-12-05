#include "feature/presenters/CallCardLine.h"

#include <algorithm>

namespace pbr {

CallCardLine DecideCallCardLine(const CallCardLineFacts& facts) {
  CallCardLine line;
  line.note_is_hint = facts.hint;
  if (facts.connecting) {
    line.kind = CallCardLineKind::Step;
    return line;
  }
  if (facts.on_hold || facts.reconnecting) {
    line.kind = CallCardLineKind::Reason;
    line.dim = true;
    line.note_key = facts.reconnecting && !facts.on_hold ? "call.card.reconnecting_note" : "";
    return line;
  }
  using LineKind = CallStatusLine::Kind;
  // Our video held back by the network takes the second line from the line's usual sentence.
  const char* paused = facts.video_paused ? "call.card.video_paused" : nullptr;
  if (facts.line == LineKind::Participants) {
    line.kind = CallCardLineKind::Live;
    line.note_key = paused ? paused : "call.story.event.group_encrypted";
    return line;
  }
  if (facts.line == LineKind::Timer) {
    line.kind = CallCardLineKind::Live;
    line.status_key = facts.video ? "call.card.video" : "call.card.connected";
    line.note_key = paused        ? paused
                    : facts.group ? "call.story.event.group_encrypted"
                                  : CallRouteResultKey(facts.route);
    return line;
  }
  line.kind = CallCardLineKind::Reason;
  return line;
}

CallCardSteps DecideCallCardSteps(const int count, const int shown) {
  const int total = std::max(count, 1);
  const int rows = std::min(3, total);
  const int at = std::clamp(shown, 0, total);
  CallCardSteps steps;
  steps.first = std::clamp(at - 2, 0, total - rows);
  steps.current = std::min(at - steps.first, rows);
  return steps;
}

} // namespace pbr

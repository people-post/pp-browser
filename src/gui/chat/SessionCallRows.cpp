#include "gui/chat/SessionCallRows.h"

#include "foundation/i18n/LocalizationService.h"
#include "gui/shell/DataModelHost.h"

namespace pbr {
namespace {

struct Mark {
  int state = kSessionCallNone;
  std::string text;
};

// A ring wins over a call on the same chat (the same person calls again while we talk to them).
Mark MarkFor(const std::string& id, const SessionCallInputs& in) {
  Mark mark;
  if (!in.wide || id.empty()) {
    return mark;
  }
  if (id == in.ring_thread) {
    mark.state = kSessionCallRinging;
    mark.text = Tr(in.ring_video ? "sidebar.call.incoming_video" : "sidebar.call.incoming_voice");
  } else if (id == in.call_thread) {
    mark.state = kSessionCallInCall;
    mark.text = in.call_elapsed.empty() ? Tr("call.chat.in_call")
                                        : Tr("sidebar.call.in_call_timed", {{"elapsed", in.call_elapsed}});
  }
  return mark;
}

} // namespace

void MarkSessionCall(SessionDisplayRow& row, const SessionCallInputs& inputs) {
  const Mark mark = MarkFor(row.id.c_str(), inputs);
  row.call_state = mark.state;
  row.call_text = mark.text.c_str();
}

SessionCallChange UpdateSessionCalls(std::vector<SessionDisplayRow>& rows, const SessionCallInputs& inputs) {
  SessionCallChange change;
  for (size_t i = 0; i < rows.size(); ++i) {
    SessionDisplayRow& row = rows[i];
    const Mark mark = MarkFor(row.id.c_str(), inputs);
    const bool text_differs = mark.text != row.call_text.c_str();
    if (mark.state == kSessionCallInCall) {
      change.in_call_text = mark.text;
    }
    if (row.call_state != mark.state || (mark.state == kSessionCallRinging && text_differs)) {
      row.call_state = mark.state;
      row.call_text = mark.text.c_str();
      change.state_rows.push_back(i);
    } else if (mark.state == kSessionCallInCall && text_differs) {
      row.call_text = mark.text.c_str(); // the clock only
      change.clock_changed = true;
    }
  }
  return change;
}

bool ApplySessionCallClock(ui::String& call_row_text, const SessionCallInputs& inputs) {
  if (!inputs.wide || inputs.call_thread.empty() || call_row_text.empty()) {
    return false; // no call row on screen: nothing shows the clock (the next walk writes it)
  }
  const Mark mark = MarkFor(inputs.call_thread, inputs);
  if (mark.state != kSessionCallInCall || mark.text == call_row_text.c_str()) {
    return false;
  }
  call_row_text = mark.text.c_str();
  DataModelHost::Instance().Dirty("shell", "call_row_text");
  return true;
}

SessionCallChange ApplySessionCalls(std::vector<SessionDisplayRow>& rows, ui::String& call_row_text,
                                    const SessionCallInputs& inputs, const bool dirty_list) {
  SessionCallChange change = UpdateSessionCalls(rows, inputs);
  if (change.in_call_text != call_row_text.c_str()) {
    call_row_text = change.in_call_text.c_str();
    DataModelHost::Instance().Dirty("shell", "call_row_text");
  }
  if (dirty_list && !change.state_rows.empty()) {
    DataModelHost::Instance().Dirty("shell", "sessions");
  }
  return change;
}

} // namespace pbr

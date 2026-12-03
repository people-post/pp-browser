#pragma once

#include "lib/ui/ChatWidgetTypes.h"

#include <cstddef>
#include <string>
#include <vector>

namespace pbr {

/** SessionDisplayRow::call_state. */
inline constexpr int kSessionCallNone = 0;
inline constexpr int kSessionCallRinging = 1;
inline constexpr int kSessionCallInCall = 2;

/**
 * What the Chats list needs to know about the call (DEV/PLAN-desktop-call-ui.md step E): the chats a ring and a call
 * belong to, read from the shell through ShellChromeSnapshot (the chat layer does not see the shell's state itself).
 * Only the wide layout marks rows; the phone's list never changes.
 */
struct SessionCallInputs {
  bool wide = false;
  /** The chat an incoming call rings for; "" none (no ring, or a group call the device has no chat for). */
  std::string ring_thread;
  bool ring_video = false;
  /** The chat the call in progress belongs to; "" none. */
  std::string call_thread;
  /** The call's running time as the in-call card shows it ("02:14"); "" before it starts. */
  std::string call_elapsed;
};

/** What changed in a list after UpdateSessionCalls. */
struct SessionCallChange {
  /** Rows whose mark appeared, went, or changed its words (a ring turning video): the list's bindings need a dirty. */
  std::vector<size_t> state_rows;
  /** Only the running time of the call's row changed: dirty `in_call_text` alone. */
  bool clock_changed = false;
  /** The call row's text ("In call 02:14"), "" when no row is in a call. */
  std::string in_call_text;
};

/** The row's own mark from its chat id (a fresh row of a list being built). */
void MarkSessionCall(SessionDisplayRow& row, const SessionCallInputs& inputs);

/**
 * Brings every row's mark up to date, rewriting only the rows that differ (the old call's row and the new one's).
 * A tick of the clock rewrites the call row's text field in place and reports `clock_changed`, not a state row.
 */
SessionCallChange UpdateSessionCalls(std::vector<SessionDisplayRow>& rows, const SessionCallInputs& inputs);

/**
 * UpdateSessionCalls, and the "shell" model told what changed and nothing more: `call_row_text` when the call row's words
 * changed (a tick of the clock dirties this one text alone), and `sessions` when a row's mark appeared, went or changed
 * and `dirty_list` is set (the list's size is the same, so its rows stay; a list being rebuilt anyway passes false).
 */
SessionCallChange ApplySessionCalls(std::vector<SessionDisplayRow>& rows, ui::String& call_row_text,
                                    const SessionCallInputs& inputs, bool dirty_list);

/**
 * The call's clock ticked (review F6(e)): `call_row_text` rewritten from `inputs` and dirtied alone when it changed; no
 * row is walked (which rows are marked has not changed: ShellHost tells that apart). True when it changed.
 */
bool ApplySessionCallClock(ui::String& call_row_text, const SessionCallInputs& inputs);

} // namespace pbr

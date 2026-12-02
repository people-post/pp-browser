#pragma once

#include <string>

namespace pbr {

/**
 * What the desktop status bar says about a call (DEV/PLAN-desktop-call-ui.md step E): one plain sentence while an
 * incoming call rings or a call is on, "" otherwise. No technical words; the name is the person's or the group's as the
 * call card shows it. The running time is appended while it is known.
 */
struct CallStatusInputs {
  bool ringing = false;
  bool ring_video = false;
  bool ring_group = false;
  /** Answering the ring would end the call in progress. */
  bool ring_conflict = false;
  std::string ring_name;
  bool in_call = false;
  bool call_video = false;
  std::string call_name;
  std::string call_elapsed;
};

std::string CallStatusLine(const CallStatusInputs& inputs);

} // namespace pbr

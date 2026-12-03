#pragma once

#include "feature/presenters/CallConnectStory.h"
#include "feature/presenters/CallMediaFrame.h"

namespace pbr {

/**
 * The wide layout's in-call card (DEV/PLAN-desktop-call-ui.md C-1): one status line and one plain sentence under it.
 * Step: before connect, the current connection step (the story's words). Live: connected, "Connected · 02:14" (a 1:1
 * call; "Video call · 02:14" with video) or the status line's own words (a group: "3 people · 02:14"). Reason: on hold,
 * reconnecting or any other words the status line says (they replace the line), the avatar dimmed while the call waits.
 * Decided here (no GUI); CallController words it. Never a technical word (no path, relay or codec names).
 */
enum class CallCardLineKind { Step, Live, Reason };

struct CallCardLineFacts {
  /** The connection story's steps are up (CallStoryView::connecting). */
  bool connecting = false;
  /** The status line's kind as CallMediaFrame decided it. */
  CallStatusLine::Kind line = CallStatusLine::Kind::Words;
  bool on_hold = false;
  /** The line is down and being brought back (the reconnect capsule shows "Reconnecting…" or "They may be offline"). */
  bool reconnecting = false;
  bool video = false;
  bool group = false;
  CallRoute route = CallRoute::Unknown;
  /** A hint the person can act on (no microphone, can't hear them): it takes the second line. */
  bool hint = false;
  /** The network holds our video back while the camera is on (CallMediaDecision::video_send_paused). */
  bool video_paused = false;
};

struct CallCardLine {
  CallCardLineKind kind = CallCardLineKind::Live;
  /** Live, 1:1: the line's key, with {elapsed}; "": the status line's own words (or, for Step, the step's). */
  const char* status_key = "";
  /** The second line's key ("" none); ignored when `note_is_hint` (the hint's own words go there). */
  const char* note_key = "";
  bool note_is_hint = false;
  /** The avatar is dimmed: the call waits (on hold, reconnecting). */
  bool dim = false;
};

CallCardLine DecideCallCardLine(const CallCardLineFacts& facts);

/**
 * The taller card before connect (mockup call-desktop-2026-12-02, "接通中") shows three rows of the connection story's
 * `count` steps (CallStoryLines: 3 for a group, 4 for a device that answered, 5 for the one that called). `shown` is
 * the story's current step (== count once every step is done). The rows run from `first`; the current step is the last
 * row once two steps are behind it, so the two above it read as done. `current` is its row (0..2; 3: all done).
 */
struct CallCardSteps {
  int first = 0;
  int current = 0;
};
CallCardSteps DecideCallCardSteps(int count, int shown);

} // namespace pbr

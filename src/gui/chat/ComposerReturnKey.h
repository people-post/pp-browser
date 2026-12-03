#pragma once

#include "lib/ui/InputCoordinator.h"

#include <functional>
#include <string>

namespace ui {
class Context;
}

namespace pbr {

/** What the Return / Enter key does in a multi-line message box. */
enum class ComposerReturn {
  Send,    // the message goes out (the key is taken)
  Newline, // the key reaches the text field, which adds the line break
  Ignore,  // the key is not ours: an input method is confirming its candidate
};

/**
 * Decided by the input method, not by the layout or the OS name: Return on the on-screen keyboard is a line break (the
 * send button sends); Enter on a hardware keyboard sends and Shift+Enter is a line break. An Enter that confirms an IME
 * composition (Chinese / Japanese candidates) is neither.
 */
constexpr ComposerReturn DecideComposerReturn(bool soft_keyboard_showing, bool shift_held, bool ime_composing) {
  if (ime_composing) {
    return ComposerReturn::Ignore;
  }
  return (soft_keyboard_showing || shift_held) ? ComposerReturn::Newline : ComposerReturn::Send;
}

struct ComposerReturnPorts {
  /** The system's on-screen keyboard is up (not a hardware keyboard's shortcut bar, not a hidden keyboard). */
  std::function<bool()> soft_keyboard_showing;
  /** An input method has an unconfirmed composition in the focused field. */
  std::function<bool(ui::Context*)> ime_composing;
  /** Sends what the box holds. */
  std::function<void()> send;
  /** The box is the one in focus (an element id check, plus whatever else must hold). */
  std::function<bool(ui::Context*)> in_box;
};

/** True while the IME composition shown in `context`'s focused field is unconfirmed (reads the engine's handler). */
bool ImeIsComposing(ui::Context* context);

/**
 * The Enter-to-send binding of a message box for `key` (Return or the keypad's Enter). It takes the key only when
 * DecideComposerReturn says Send; Shift+Enter, the on-screen keyboard's Return and an IME confirmation go on to the
 * field untouched (the field's own handling adds the line break or confirms the candidate).
 */
KeyBinding ComposerReturnBinding(int key, ComposerReturnPorts ports, int priority = 50);

} // namespace pbr

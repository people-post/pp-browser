#include "gui/chat/ComposerReturnKey.h"

#include <ui/base/Input.h>
#include <ui/base/TextInputMethodEditor.h>
#include <ui/base/Traits.h>
#include <ui/dom/Context.h>

#include <utility>

namespace pbr {

bool ImeIsComposing(ui::Context* context) {
  auto* editor = context ? ui_dynamic_cast<ui::TextInputMethodEditor*>(context->GetTextInputHandler()) : nullptr;
  return editor && editor->IsComposing();
}

KeyBinding ComposerReturnBinding(int key, ComposerReturnPorts ports, int priority) {
  KeyBinding binding;
  binding.key = static_cast<ui::Input::KeyIdentifier>(key);
  // Shift is read by the binding's own filter (forbidden), so the decision here never sees it held.
  binding.forbidden_modifiers = ui::Input::KM_SHIFT;
  binding.when = [ports](ui::Context* context) {
    if (!context || (ports.in_box && !ports.in_box(context))) {
      return false;
    }
    const bool soft = ports.soft_keyboard_showing && ports.soft_keyboard_showing();
    const bool composing = ports.ime_composing && ports.ime_composing(context);
    return DecideComposerReturn(soft, /*shift_held=*/false, composing) == ComposerReturn::Send;
  };
  binding.action = [ports]() {
    if (ports.send) {
      ports.send();
    }
    return false;
  };
  binding.priority = priority;
  return binding;
}

} // namespace pbr

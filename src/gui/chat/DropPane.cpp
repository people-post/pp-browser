#include "gui/chat/DropPane.h"

#include <ui/dom/Element.h>
#include <ui/dom/ElementDocument.h>

namespace pbr {

bool DropPaneContains(ui::ElementDocument* document, const LayoutMode layout_mode, const DropUiPoint point) {
  if (!document) {
    return false;
  }
  // The wide layout's open conversation, or its AI home page (the AI tab with no conversation yet, a picture goes to
  // the assistant there); the phone's chat overlay.
  ui::Element* pane = nullptr;
  if (layout_mode == LayoutMode::Expanded) {
    pane = document->GetElementById("pane-chat");
    if (!pane || !pane->IsVisible()) {
      pane = document->GetElementById("pane-home");
    }
  } else {
    pane = document->GetElementById("shell-chat-overlay");
  }
  if (!pane || !pane->IsVisible()) {
    return false;
  }
  const ui::Vector2f origin = pane->GetAbsoluteOffset(ui::BoxArea::Border);
  const ui::Vector2f size = pane->GetBox().GetSize(ui::BoxArea::Border);
  const float x = static_cast<float>(point.x);
  const float y = static_cast<float>(point.y);
  return x >= origin.x && x < origin.x + size.x && y >= origin.y && y < origin.y + size.y;
}

} // namespace pbr

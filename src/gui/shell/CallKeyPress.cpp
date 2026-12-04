#include "gui/shell/CallKeyPress.h"

#include <ui/dom/Context.h>
#include <ui/dom/Element.h>
#include <ui/dom/ElementDocument.h>
#include <ui/dom/Event.h>

#include <cmath>

namespace pbr {
namespace {

/** The call key `element` is on: a button with a "call-" id and a click action; nullptr if none. */
ui::Element* CallKeyOf(ui::Element* element) {
  for (ui::Element* up = element; up; up = up->GetParentNode()) {
    if (up->GetTagName() == "button") {
      const ui::String& id = up->GetId();
      return id.rfind("call-", 0) == 0 && up->HasAttribute("data-event-click") ? up : nullptr;
    }
  }
  return nullptr;
}

} // namespace

CallKeyPress::CallKeyPress(std::function<Clock::time_point()> now,
                           std::function<std::string(const std::string&)> card_of)
    : now_(std::move(now)), card_of_(std::move(card_of)) {}

CallKeyPress::~CallKeyPress() {
  Detach();
}

void CallKeyPress::Attach(ui::ElementDocument* document) {
  if (document == document_) {
    return;
  }
  Detach();
  document_ = document;
  if (!document_) {
    return;
  }
  document_->AddEventListener(ui::EventId::Mousedown, this, true);
  document_->AddEventListener(ui::EventId::Mouseup, this, true);
  document_->AddEventListener(ui::EventId::Click, this, true);
}

void CallKeyPress::Detach() {
  Forget();
  if (!document_) {
    return;
  }
  ui::ElementDocument* document = document_;
  document_ = nullptr;
  removing_ = true;
  document->RemoveEventListener(ui::EventId::Mousedown, this, true);
  document->RemoveEventListener(ui::EventId::Mouseup, this, true);
  document->RemoveEventListener(ui::EventId::Click, this, true);
  removing_ = false;
}

void CallKeyPress::Forget() {
  if (pressed_) {
    ui::Element* pressed = pressed_;
    pressed_ = nullptr;
    removing_ = true;
    pressed->RemoveEventListener(ui::EventId::Mouseover, this);
    removing_ = false;
  }
  pressed_gone_ = false;
  pressed_id_.clear();
}

void CallKeyPress::EndRelease() {
  clicked_id_.clear();
  if (press_released_) {
    press_key_.clear();
    press_card_.clear();
    press_released_ = false;
  }
}

std::optional<CallKeyPress::Clock::time_point> CallKeyPress::PressedAt() const {
  if (press_key_.empty()) {
    return std::nullopt;
  }
  return press_began_;
}

bool CallKeyPress::CardChanged(const std::string& key_id) const {
  return !press_key_.empty() && press_key_ == key_id && card_of_ && card_of_(key_id) != press_card_;
}

void CallKeyPress::OnDetach(ui::Element* element) {
  if (removing_) {
    return;
  }
  if (element == pressed_) {
    pressed_ = nullptr;
    pressed_gone_ = true; // rebuilt under the press: the engine will not click it
  } else if (element == document_) {
    document_ = nullptr;
  }
}

void CallKeyPress::ProcessEvent(ui::Event& event) {
  if (event.GetCurrentElement() != document_) {
    return; // the ride on the pressed key is only to hear it go
  }
  const float x = event.GetParameter<float>("mouse_x", 0.f);
  const float y = event.GetParameter<float>("mouse_y", 0.f);
  switch (event.GetId()) {
    case ui::EventId::Mousedown: {
      Forget();
      clicked_id_.clear();
      press_key_.clear();
      press_card_.clear();
      press_released_ = false;
      ui::Element* key = CallKeyOf(event.GetTargetElement());
      if (!key || event.GetParameter<int>("button", 0) != 0) {
        break;
      }
      pressed_ = key;
      pressed_id_ = key->GetId().c_str();
      pressed_x_ = x;
      pressed_y_ = y;
      pressed_at_ = now_();
      press_key_ = pressed_id_;
      press_began_ = pressed_at_;
      press_card_ = card_of_ ? card_of_(press_key_) : std::string();
      key->AddEventListener(ui::EventId::Mouseover, this); // OnDetach tells when it is destroyed
      break;
    }
    case ui::EventId::Mouseup: {
      if (event.GetParameter<int>("button", 0) != 0) {
        Forget(); // only the left button's release completes a press
        break;
      }
      press_released_ = true; // its click (the engine's or ours) comes in this release; EndRelease forgets it after
      // Destroyed, or taken out of the document and not destroyed yet (the engine drops a press on either).
      bool in_document = false;
      for (ui::Element* up = pressed_; up && !in_document; up = up->GetParentNode()) {
        in_document = up == document_;
      }
      pressed_gone_ = pressed_gone_ || (pressed_ && !in_document);
      if (!pressed_gone_ || pressed_id_.empty()) {
        Forget();
        break;
      }
      const std::string id = pressed_id_;
      ui::Context* context = document_ ? document_->GetContext() : nullptr;
      const float ratio = context && context->GetDensityIndependentPixelRatio() > 0.f
                              ? context->GetDensityIndependentPixelRatio()
                              : 1.f;
      const bool near = std::hypot(x - pressed_x_, y - pressed_y_) <= kSlopDp * ratio;
      const bool soon = now_() - pressed_at_ <= kMaxPress;
      Forget();
      ui::Element* key = CallKeyOf(event.GetTargetElement());
      if (!key || id != key->GetId().c_str() || !near || !soon) {
        break; // released elsewhere: no click, as without a rebuild
      }
      if (CardChanged(id)) {
        break; // the key is on another ring or call now (review item 4)
      }
      clicked_id_ = id;
      clicking_ = true;
      key->Click();
      clicking_ = false;
      break;
    }
    case ui::EventId::Click: {
      if (clicking_) {
        break;
      }
      ui::Element* key = CallKeyOf(event.GetTargetElement());
      const std::string key_id = key ? key->GetId().c_str() : "";
      if (!clicked_id_.empty()) {
        const bool duplicate = key && clicked_id_ == key_id;
        clicked_id_.clear();
        if (duplicate) {
          event.StopImmediatePropagation(); // the engine's own click for the press already clicked
          break;
        }
      }
      if (key && CardChanged(key_id)) {
        event.StopImmediatePropagation(); // pressed on one ring or call, released on the next in its place
      }
      break;
    }
    default:
      break;
  }
}

} // namespace pbr

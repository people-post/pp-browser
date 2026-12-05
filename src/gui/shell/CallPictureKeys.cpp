#include "gui/shell/CallPictureKeys.h"

#include "gui/shell/ShellCallChromeRml.h"

#include <ui/dom/Context.h>
#include <ui/dom/Element.h>
#include <ui/dom/ElementDocument.h>
#include <ui/dom/Event.h>

#include <algorithm>

namespace pbr {
namespace {

constexpr const char* kIdleClass = "call-picture--idle";

bool IsPicture(const ui::Element* element) {
  const ui::String& id = element->GetId();
  return id == "call-picture" || id == "call-window-picture";
}

/** `element` is inside a picture (the chat's or the full window's). */
bool InPicture(ui::Element* element) {
  for (ui::Element* up = element; up; up = up->GetParentNode()) {
    if (IsPicture(up)) {
      return true;
    }
  }
  return false;
}

/** `element` is on one of the picture's keys or toggles (its bar's key pill, its toggles row). */
bool OnKeys(ui::Element* element) {
  bool keys = false;
  for (ui::Element* up = element; up; up = up->GetParentNode()) {
    if (up->IsClassSet("call-live-keys") || up->IsClassSet("call-picture-toggles")) {
      keys = true;
    }
    if (IsPicture(up)) {
      return keys;
    }
  }
  return false;
}

/** `element` is on the hang-up key, which never fades and always works (the red line). */
bool OnHangUp(ui::Element* element) {
  for (ui::Element* up = element; up; up = up->GetParentNode()) {
    if (up->IsClassSet("call-live-btn--end")) {
      return true;
    }
    if (IsPicture(up)) {
      return false;
    }
  }
  return false;
}

} // namespace

CallPictureKeys::CallPictureKeys(std::function<Clock::time_point()> now, std::function<ui::Context*()> context)
    : now_(std::move(now)), context_(std::move(context)) {}

CallPictureKeys::~CallPictureKeys() {
  Detach();
}

void CallPictureKeys::Attach(ui::ElementDocument* document) {
  if (document == document_) {
    return;
  }
  Detach();
  document_ = document;
  if (!document_) {
    return;
  }
  document_->AddEventListener(ui::EventId::Mousemove, this);
  document_->AddEventListener(ui::EventId::Keydown, this, true);
  document_->AddEventListener(ui::EventId::Mousedown, this, true);
  document_->AddEventListener(ui::EventId::Click, this, true);
}

void CallPictureKeys::Detach() {
  if (!document_) {
    return;
  }
  ui::ElementDocument* document = document_;
  document_ = nullptr;
  document->RemoveEventListener(ui::EventId::Mousemove, this);
  document->RemoveEventListener(ui::EventId::Keydown, this, true);
  document->RemoveEventListener(ui::EventId::Mousedown, this, true);
  document->RemoveEventListener(ui::EventId::Click, this, true);
}

void CallPictureKeys::OnDetach(ui::Element* element) {
  if (element == document_) {
    document_ = nullptr; // the document is going: nothing to remove later
  }
}

void CallPictureKeys::Remounted(const bool on_screen) {
  on_screen_ = on_screen;
  // Shown again - also on a picture the remount left in place with its idle class (the same markup): SetIdle writes
  // the class with the state, so the two never part (review F3: invisible keys that acted).
  SetIdle(false);
  swallow_click_ = false;
  woke_ = false;
  due_ = now_() + kCallPictureKeysIdle;
}

void CallPictureKeys::SetAttention(const bool attention) {
  if (attention && !attention_) {
    Wake(false);
  }
  attention_ = attention;
}

void CallPictureKeys::Wake(const bool from_event) {
  const Clock::time_point now = now_();
  due_ = now + kCallPictureKeysIdle;
  if (!idle_) {
    return;
  }
  if (from_event) {
    woke_ = true;
    // The same instant as `now`, taken back from due_: gcc 13 reports -Wdangling-pointer when the local itself is
    // copied into a member here (std::function's return slot), and the Linux build treats that as an error.
    woke_at_ = due_ - kCallPictureKeysIdle;
  }
  SetIdle(false);
}

void CallPictureKeys::Tick() {
  if (!on_screen_ || idle_) {
    return;
  }
  const Clock::time_point now = now_();
  if (now < due_) {
    return;
  }
  if (attention_ || PointerOverKeys()) {
    due_ = now + kCallPictureKeysIdle;
    return;
  }
  SetIdle(true);
}

std::optional<double> CallPictureKeys::SecondsUntilDue() const {
  if (!on_screen_ || idle_) {
    return std::nullopt;
  }
  return std::max(0.0, std::chrono::duration<double>(due_ - now_()).count());
}

bool CallPictureKeys::PointerOverKeys() const {
  ui::Context* context = context_ ? context_() : nullptr;
  ui::Element* hover = context ? context->GetHoverElement() : nullptr;
  return hover && OnKeys(hover);
}

void CallPictureKeys::SetIdle(const bool idle) {
  idle_ = idle;
  if (!document_) {
    return;
  }
  for (const char* id : {"call-picture", "call-window-picture"}) {
    if (ui::Element* picture = document_->GetElementById(id)) {
      if (picture->IsClassSet(kIdleClass) != idle_) {
        picture->SetClass(kIdleClass, idle_);
      }
    }
  }
}

void CallPictureKeys::ProcessEvent(ui::Event& event) {
  if (!on_screen_) {
    return;
  }
  ui::Element* target = event.GetTargetElement();
  switch (event.GetId()) {
    case ui::EventId::Mousemove:
      if (target && InPicture(target)) {
        Wake(true);
      }
      break;
    case ui::EventId::Keydown:
      Wake(false);
      break;
    case ui::EventId::Mousedown: {
      swallow_click_ = false;
      if (!target || !OnKeys(target) || OnHangUp(target)) {
        break;
      }
      const bool just_woke = woke_ && now_() - woke_at_ < kCallPictureKeysWakeGuard;
      if (idle_ || just_woke) {
        Wake(true);
        swallow_click_ = true;
        event.StopImmediatePropagation();
      }
      break;
    }
    case ui::EventId::Click:
      if (swallow_click_) {
        swallow_click_ = false;
        event.StopImmediatePropagation();
      }
      break;
    default:
      break;
  }
}

} // namespace pbr

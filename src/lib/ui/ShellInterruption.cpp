#include "lib/ui/ShellInterruption.h"

#include "lib/ui/ShellLayout.h"

namespace pbr {

InterruptionKind ShellInterruption::Top(const ShellState& state) {
  if (state.pin_gate.active) {
    return InterruptionKind::PinGate;
  }
  if (state.call_ring.active) {
    return InterruptionKind::CallRing;
  }
  // The failure page kept with no call behind it is a page, not a call going on (its back is Try later: ShellHost).
  // The wide layout's call lives in its card and its chat's picture (DEV/PLAN-desktop-call-ui.md C): it covers the
  // window only while its picture fills it (with the call's chat strip beside it the chat is usable: not covered), and
  // a dialog or a layer opened over that is the top.
  const bool wide_call_covers = state.layout_mode == LayoutMode::Compact ||
                                (state.call_picture == CallPicture::FillWindow && !state.call_strip_shown &&
                                 !state.dialog.active && state.overlay_stack.empty());
  if (state.call_in_progress.active && !state.call_in_progress.failed_kept && wide_call_covers) {
    return InterruptionKind::LiveSessionOn;
  }
  if (state.dialog.active) {
    return InterruptionKind::Dialog;
  }
  if (!state.overlay_stack.empty()) {
    return InterruptionKind::OverlayLayer;
  }
  if (!state.transient_stack.empty()) {
    return InterruptionKind::Transient;
  }
  if (state.layout_mode == LayoutMode::Compact && state.auxiliary_open) {
    return InterruptionKind::AuxiliarySheet;
  }
  // Under a hidden tab's page (phone Me / Contacts) the chat overlay waits: that page is on top, not the overlay.
  if (state.layout_mode == LayoutMode::Compact && state.compact_chat_open && !ShellLayout::HiddenTabShown(state)) {
    return InterruptionKind::CompactChatOverlay;
  }
  return InterruptionKind::None;
}

CompactChromeFrost ShellInterruption::ResolveFrost(const ShellState& state) {
  using Surface = CompactChromeFrostSurface;
  if (state.layout_mode != LayoutMode::Compact) {
    // The wide layout: the conversation column's header strip and composer strip, the phone chat's top and bottom
    // positions, two blurs. Anything over the base (a pushed page, a sheet, a dialog, a call) leaves them solid.
    if (Top(state) == InterruptionKind::None) {
      return {.top = Surface::WidePaneHeader, .bottom = Surface::WideComposer};
    }
    return {};
  }
  switch (Top(state)) {
    case InterruptionKind::PinGate:
    case InterruptionKind::CallRing:
    case InterruptionKind::Dialog:
    case InterruptionKind::OverlayLayer:
      return {};
    case InterruptionKind::LiveSessionOn:
      // Compact call bar sits above chrome without a full-screen frost.
      return {};
    case InterruptionKind::Transient:
      // A page pushed from Settings keeps the tab bar under it: that bottom position is the bar's, the top the page's.
      if (ShellLayout::SettingsTabBarShown(state)) {
        return {.top = Surface::TransientHeader, .bottom = Surface::BottomNav};
      }
      return {.top = Surface::TransientHeader};
    case InterruptionKind::AuxiliarySheet:
      return {.top = Surface::AuxiliarySheetChrome};
    case InterruptionKind::CompactChatOverlay:
      // The chat view floats a header over the transcript: one blur. Its composer is a floating pill and two round buttons
      // on a clear bar (TODO #202): no bottom frost.
      return {.top = Surface::ChatOverlayHeader};
    case InterruptionKind::None:
      return {.top = Surface::BottomNav, .bottom = Surface::BottomNav};
  }
  return {};
}

CompactChromeFrostSurface ShellInterruption::ResolveFrostSurface(const ShellState& state) {
  return ResolveFrost(state).top;
}

bool ShellInterruption::DismissTop(ShellState& state) {
  switch (Top(state)) {
    case InterruptionKind::PinGate:
      // Handled in ShellHost::HandleDismiss (create cancels; unlock blocks).
      return false;
    case InterruptionKind::CallRing:
      // Decline is explicit; Escape does not silently dismiss a ring.
      return false;
    case InterruptionKind::LiveSessionOn:
      return false;
    case InterruptionKind::Dialog:
      state.dialog = {};
      state.transient_active = !state.transient_stack.empty();
      return true;
    case InterruptionKind::OverlayLayer:
      state.overlay_stack.pop_back();
      return true;
    case InterruptionKind::Transient:
      state.transient_stack.pop_back();
      state.transient_active = !state.transient_stack.empty();
      return true;
    case InterruptionKind::AuxiliarySheet:
      state.auxiliary_open = false;
      return true;
    case InterruptionKind::CompactChatOverlay:
      state.compact_chat_open = false;
      return true;
    case InterruptionKind::None:
      return false;
  }
  return false;
}

} // namespace pbr

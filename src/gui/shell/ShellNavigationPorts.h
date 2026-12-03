#pragma once

#include "lib/ui/ShellInterruption.h"
#include "lib/ui/ShellLayout.h"
#include "lib/ui/ShellTypes.h"

#include <functional>
#include <string>

namespace pbr {

/** Read-only shell chrome fields settings (and other surfaces) need without ShellHost. */
struct ShellChromeSnapshot {
  LayoutMode layout_mode = LayoutMode::Expanded;
  NavTab nav_tab = NavTab::Home;
  /** Top transient pane is `settings_detail`. */
  bool settings_detail_transient = false;
  /** Expanded Me primary pane shows settings detail. */
  bool settings_detail_primary = false;
  /** Top transient pane is `contact_detail`. */
  bool contact_detail_transient = false;
  /** Expanded Contacts primary pane shows contact detail. */
  bool contact_detail_primary = false;
  std::string primary_pane_key;
  NavBadgeState nav_badges{};
  std::string banner_message;
  bool auxiliary_open = false;
  /** Compact layout: the chat page is open over the list (false = the list or another page shows). */
  bool compact_chat_open = false;
  /** A ring or a call screen (any mode, the minimised chip too) is up. */
  bool call_shown = false;
  /** A call is on (answered or placed): its screen or bar sits in the call chrome, below the full-screen layers. */
  bool call_in_progress = false;
  /** The chats an incoming call rings for / a call in progress belongs to ("" none), and the call's running time as the
   *  in-call card shows it: the Chats list marks those rows (SessionCallRows.h). Read-only, never logged. */
  std::string call_ring_thread;
  bool call_ring_video = false;
  std::string call_thread;
  std::string call_elapsed;
  /**
   * Something is over the chat (or, in a narrow window, the chat waits under a tab's page): a dialog, a pushed page,
   * a sheet, the PIN gate, a ring, a call's page. Read-only; the chat's own page and a minimised call chip are not it.
   * Files are not taken into the chat while it is true (AttachState::layer_above).
   */
  bool layer_over_chat = false;
};

/**
 * A send from the AI page's own composer (the PP 助手 list, no conversation open over it) starts a new AI
 * conversation; once one is open over that page, the same tab sends into it (text and pictures alike).
 */
/**
 * The wide layout's AI tab with a conversation open in the right column, beside the AI list (there is no phone-style
 * overlay: `compact_chat_open` is never set there; the open conversation is the primary pane "chat").
 */
inline bool AiConversationOpenBesideList(const ShellChromeSnapshot& chrome) {
  return chrome.layout_mode == LayoutMode::Expanded && chrome.nav_tab == NavTab::Home &&
         chrome.primary_pane_key == "chat";
}

inline bool SendStartsHomeConversation(const ShellChromeSnapshot& chrome) {
  return chrome.nav_tab == NavTab::Home && !chrome.compact_chat_open && !AiConversationOpenBesideList(chrome);
}

inline ShellChromeSnapshot ProjectShellChromeSnapshot(const ShellState& state) {
  ShellChromeSnapshot snap;
  snap.layout_mode = state.layout_mode;
  snap.nav_tab = state.nav_tab;
  snap.settings_detail_transient =
      !state.transient_stack.empty() && state.transient_stack.back().spec.key == "settings_detail";
  snap.settings_detail_primary = state.primary_pane_key == "settings_detail";
  snap.contact_detail_transient =
      !state.transient_stack.empty() && state.transient_stack.back().spec.key == "contact_detail";
  snap.contact_detail_primary = state.primary_pane_key == "contact_detail";
  snap.primary_pane_key = state.primary_pane_key.c_str();
  snap.nav_badges = state.nav_badges;
  snap.banner_message = state.banner_message.c_str();
  snap.auxiliary_open = state.auxiliary_open;
  // Under a hidden tab's page (phone Me / Contacts) the chat overlay is open but not on screen.
  snap.compact_chat_open = state.compact_chat_open && !ShellLayout::HiddenTabShown(state);
  snap.call_shown = state.call_ring.active || state.call_in_progress.active;
  snap.call_in_progress = state.call_in_progress.active;
  if (state.call_ring.active) {
    snap.call_ring_thread = state.call_ring.thread_id.c_str();
    snap.call_ring_video = state.call_ring.video_allowed;
  }
  if (state.call_in_progress.active) {
    snap.call_thread = state.call_in_progress.thread_id.c_str();
    snap.call_elapsed = state.call_in_progress.elapsed.c_str();
  }
  InterruptionKind top = ShellInterruption::Top(state);
  if (top == InterruptionKind::LiveSessionOn && state.call_in_progress.mode == CallChromeMode::Minimized) {
    // Only the chip: what is over the chat is whatever the call was hiding in the order of layers.
    ShellState without_call = state;
    without_call.call_in_progress.active = false;
    top = ShellInterruption::Top(without_call);
  }
  snap.layer_over_chat =
      (top != InterruptionKind::None && top != InterruptionKind::CompactChatOverlay) ||
      (state.layout_mode == LayoutMode::Compact && state.compact_chat_open && ShellLayout::HiddenTabShown(state));
  return snap;
}

/**
 * Shell navigation / layout ports for settings and other UI surfaces.
 * Declared here (consumer); Application fills from ShellHost. Not a singleton.
 */
struct ShellNavigationPorts {
  std::function<ShellChromeSnapshot()> snapshot;

  std::function<void(const std::string& id)> clear_local_back;
  std::function<void(const std::string& id, std::function<void()> commit)> push_local_back;
  std::function<bool(const std::string& id)> has_local_back;
  /** Settings (phone): a secret page is open over a section, so the tab bar is off (ShellHost::SetSecretPageOpen). */
  std::function<void(bool open)> set_secret_page_open;

  std::function<void(NavTab tab)> select_nav_tab;
  std::function<void()> clear_primary_pane;
  std::function<void(const std::string& key)> set_primary_pane;
  std::function<void(const PaneSpec& spec)> push_transient;
  std::function<void()> pop_transient;
  std::function<void()> open_compact_chat;
  std::function<void()> close_compact_chat;
  /** Instant dismiss (Escape / local-back commit). Returns true when consumed. */
  std::function<bool()> request_dismiss_instant;
  std::function<void()> refresh_dismiss_gestures;
  std::function<void()> request_remount_nav_rail;
  std::function<void(bool visible, const ui::String& message)> set_activity;
  std::function<void(bool restore_focus_after, const char* reason)> request_sync_layout;
  /** Bootstrap / deferred font load — UI-owned chrome readiness flag (apply / read-only). */
  std::function<void(bool)> set_fonts_ready;
  std::function<bool()> fonts_ready;
  /** After deferred unlock decision — drop first-paint arm on the brand cover. */
  std::function<void()> settle_startup_cover;
  std::function<void(const NavBadgeState& badges)> set_nav_badges;
  std::function<void(bool available)> set_auxiliary_available;
  std::function<void()> open_auxiliary;
  std::function<void()> close_auxiliary;
  /** The wide chat's ask-AI side panel (ShellHost::OpenAskSide); `changed` runs after it opens or closes, by any path. */
  /** True when it opened (the wide layout, a chat shown). */
  std::function<bool()> open_ask_side;
  std::function<void(bool by_user)> close_ask_side;
  std::function<void(std::function<void(bool open)> changed)> set_on_ask_side_changed;
  std::function<int(const PaneSpec& spec)> push_layer;
  std::function<void(int layer_id)> close_layer;
  /** The layer push_layer returned is still open (a sheet stacked over others learns it was closed). */
  std::function<bool(int layer_id)> has_layer;
  /** `closed` runs once when layer `layer_id` is gone, by any path (X, scrim, swipe, tab switch, a tapped chat's
   *  clear-out, code); not when the layer was already gone. Lets an owner tie a resource to the layer's lifetime. */
  std::function<void(int layer_id, std::function<void()> closed)> watch_layer_closed;
  /** Closes every page sheet at once (a button in a sheet stacked over others leaves for another page). */
  std::function<void()> close_page_sheets;
  /** A notification tap opens its chat: what is over it goes (ShellHost::ClearForTappedChat). */
  std::function<void()> clear_for_tapped_chat;
  /** The tapped chat (or the chat list) is open: the tap's cover goes (ShellHost::ReleaseTapCover). */
  std::function<void()> release_tap_cover;
  /** The tap's cover is armed (ShellHost::TapCoverArmed); unset = never. */
  std::function<bool()> tap_cover_armed;
  /** The chat about to open is the tapped one (ShellHost::SetTappedChatOpening): its page does not slide in. */
  std::function<void(bool opening)> tapped_chat_opening;
  /**
   * Mobile / compact IME-replacement bottom panel (latch height, no scrim, remount-only).
   * set_bottom_chrome returns false when that presentation is unavailable (expanded desktop).
   */
  std::function<bool(const BottomChromeSpec& spec)> set_bottom_chrome;
  std::function<void()> clear_bottom_chrome;
  std::function<bool()> bottom_chrome_open;
  std::function<bool()> uses_bottom_chrome;
};

class ShellHost;

/** App composition helper — fills all navigation ports from ShellHost. */
ShellNavigationPorts MakeShellNavigationPorts(ShellHost& shell);

} // namespace pbr

#include "gui/shell/ShellNavigationPorts.h"

#include "gui/shell/ShellHost.h"

namespace pbr {

ShellNavigationPorts MakeShellNavigationPorts(ShellHost& shell) {
  ShellNavigationPorts navigation;
  navigation.snapshot = [&shell]() { return ProjectShellChromeSnapshot(shell.State()); };
  navigation.clear_local_back = [&shell](const std::string& id) { shell.ClearLocalBack(id); };
  navigation.push_local_back = [&shell](const std::string& id, std::function<void()> commit) {
    shell.PushLocalBack(id, std::move(commit));
  };
  navigation.has_local_back = [&shell](const std::string& id) { return shell.HasLocalBack(id); };
  navigation.set_secret_page_open = [&shell](const bool open) { shell.SetSecretPageOpen(open); };
  navigation.select_nav_tab = [&shell](const NavTab tab) { shell.SelectNavTab(tab); };
  navigation.clear_primary_pane = [&shell]() { shell.ClearPrimaryPane(); };
  navigation.set_primary_pane = [&shell](const std::string& key) { shell.SetPrimaryPane(key); };
  navigation.push_transient = [&shell](const PaneSpec& spec) { shell.PushTransient(spec); };
  navigation.pop_transient = [&shell]() { shell.PopTransient(); };
  navigation.open_compact_chat = [&shell]() { shell.OpenCompactChat(); };
  navigation.close_compact_chat = [&shell]() { shell.CloseCompactChat(); };
  navigation.request_dismiss_instant = [&shell]() { return shell.RequestDismiss(DismissStyle::Instant); };
  navigation.refresh_dismiss_gestures = [&shell]() { shell.RefreshDismissGestures(); };
  navigation.request_remount_nav_rail = [&shell]() { shell.RequestRemountNavRail(); };
  navigation.set_activity = [&shell](const bool visible, const ui::String& message) {
    shell.SetActivity(visible, message);
  };
  navigation.request_sync_layout = [&shell](const bool restore, const char* reason) {
    shell.RequestSyncLayout(restore, reason);
  };
  navigation.set_fonts_ready = [&shell](const bool ready) { shell.State().fonts_ready = ready; };
  navigation.fonts_ready = [&shell]() { return shell.State().fonts_ready; };
  navigation.settle_startup_cover = [&shell]() { shell.SettleStartupCoverArm(); };
  navigation.set_nav_badges = [&shell](const NavBadgeState& badges) {
    const bool call_dot = shell.State().nav_badges.sessions_call; // the shell's own, not the aggregator's
    shell.State().nav_badges = badges;
    shell.State().nav_badges.sessions_call = call_dot;
    shell.DirtyNavChrome();
  };
  navigation.set_auxiliary_available = [&shell](const bool available) { shell.SetAuxiliaryAvailable(available); };
  navigation.open_auxiliary = [&shell]() { shell.OpenAuxiliary(); };
  navigation.close_auxiliary = [&shell]() { shell.CloseAuxiliary(); };
  navigation.open_ask_side = [&shell]() { return shell.OpenAskSide(); };
  navigation.set_on_ask_side_changed = [&shell](std::function<void(bool)> changed) {
    shell.SetOnAskSideChanged(std::move(changed));
  };
  navigation.close_ask_side = [&shell](const bool by_user) { shell.CloseAskSide(by_user); };
  navigation.push_layer = [&shell](const PaneSpec& spec) { return shell.PushLayer(spec); };
  navigation.close_layer = [&shell](const int layer_id) { shell.CloseLayer(layer_id); };
  navigation.has_layer = [&shell](const int layer_id) { return shell.HasLayer(layer_id); };
  navigation.watch_layer_closed = [&shell](const int layer_id, std::function<void()> closed) {
    shell.WatchLayerClosed(layer_id, std::move(closed));
  };
  navigation.close_page_sheets = [&shell]() { shell.ClosePageSheets(); };
  navigation.clear_for_tapped_chat = [&shell]() { shell.ClearForTappedChat(); };
  navigation.release_tap_cover = [&shell]() { shell.ReleaseTapCover(); };
  navigation.tap_cover_armed = [&shell]() { return shell.TapCoverArmed(); };
  navigation.tapped_chat_opening = [&shell](const bool opening) { shell.SetTappedChatOpening(opening); };
  navigation.set_bottom_chrome = [&shell](const BottomChromeSpec& spec) { return shell.SetBottomChrome(spec); };
  navigation.clear_bottom_chrome = [&shell]() { shell.ClearBottomChrome(); };
  navigation.bottom_chrome_open = [&shell]() { return shell.BottomChromeOpen(); };
  navigation.uses_bottom_chrome = [&shell]() { return shell.UsesBottomChromePresentation(); };
  return navigation;
}

} // namespace pbr

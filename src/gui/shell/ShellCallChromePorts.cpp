#include "gui/shell/ShellCallChromePorts.h"

#include "gui/shell/ShellHost.h"

namespace pbr {

ShellCallChromePorts MakeShellCallChromePorts(ShellHost& shell) {
  ShellCallChromePorts ports;
  ports.apply_snapshot = [&shell](const CallChromeSnapshot& snapshot, CallChromeUpdate update) {
    shell.ApplyCallChromeSnapshot(snapshot, update);
  };
  ports.phone_layout = [&shell]() { return shell.State().layout_mode == LayoutMode::Compact; };
  ports.call_page_height_dp = [&shell]() { return shell.CallPageHeightDp(); };
  ports.close_all_layers = [&shell]() {
    shell.CloseAllLayers();
    // The pushed pages too (review F1): on the wide layout one fills the window over the chat about to open.
    while (!shell.State().transient_stack.empty()) {
      shell.PopTransient();
    }
  };
  ports.call_picture_on_screen = [&shell]() { return shell.CallPictureOnScreen(); };
  ports.call_visible_peer_streams = [&shell]() { return shell.CallVisiblePeerStreams(); };
  return ports;
}

} // namespace pbr

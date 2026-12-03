#pragma once

#include "lib/ui/ShellTypes.h"
#include "gui/CallChromeSync.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace pbr {

/** Presenter-owned call chrome copied into ShellHost::State on apply. */
struct CallChromeSnapshot {
  CallRingState ring;
  CallInProgressState in_progress;
};

/**
 * Call ring / in-call chrome ports. Application fills from ShellHost.
 * Clear via BindShellCallChrome({}).
 *
 * CallController owns local ring / in-call snapshots, classifies updates, and
 * pushes apply_snapshot — ports must not return mutable ShellHost::State refs.
 */
struct ShellCallChromePorts {
  /** Copy snapshot into ShellHost::State and apply Remount/Dirty from update. */
  std::function<void(const CallChromeSnapshot& snapshot, CallChromeUpdate update)> apply_snapshot;
  /** The shell is in its phone layout (the full-screen call page, ShellCallChromeRml). Unset: false. */
  std::function<bool()> phone_layout;
  /** Window height in dp less the status bar and the bottom inset: the height of the call page's content. 0: unknown. */
  std::function<int()> call_page_height_dp;
  /** Closes every open overlay layer (ShellHost::CloseAllLayers) and pops every pushed page: what a call answered on
   *  the desktop does before it opens the call's chat (nothing left over it). */
  std::function<void()> close_all_layers;
  /** The call's picture is on screen (ShellHost::CallPictureOnScreen; the phone: always). Unset: true. Frames are copied
   *  and uploaded only then (DEV/PLAN-desktop-call-ui.md C-2). */
  std::function<bool()> call_picture_on_screen;
  /** The group tiles in view (ShellHost::CallVisiblePeerStreams): only their frames are copied (step D). Unset / nullopt:
   *  every stream. */
  std::function<std::optional<std::vector<uint32_t>>()> call_visible_peer_streams;
};

class ShellHost;

ShellCallChromePorts MakeShellCallChromePorts(ShellHost& shell);

} // namespace pbr

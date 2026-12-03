#pragma once

#include <functional>
#include <string>

namespace pbr {

/**
 * Starts reporting the on-screen keyboard on platforms whose safe area does not include it (iOS).
 * Returns false elsewhere (Android publishes the keyboard through the safe area; desktops have none), and
 * `on_change` is then never called. `on_change` runs on the UI thread each time the height changes.
 */
bool WatchScreenKeyboard(std::function<void()> on_change);

/** Height the on-screen keyboard covers at the bottom of our window, in window points; 0 when hidden or floating. */
int ScreenKeyboardHeight();

/**
 * True while the system's on-screen (software) keyboard is up, so a Return arriving now came from its key: iOS from the
 * keyboard frame (a hardware keyboard's shortcut bar is too short to count), Android from the height it publishes;
 * false elsewhere, where Enter comes from a hardware keyboard. Not the same as ScreenKeyboardHeight(): a floating iPad
 * keyboard covers nothing of the window and still counts.
 */
bool SoftKeyboardShowing();

/** iPad: the keyboard notifications seen since the last call, comma-separated (for one log line each time); "" when
 *  none and on other devices. */
std::string TakeScreenKeyboardEvents();

/** One line for the log: the keyboard frame as reported, as placed in our window, and our window (iOS); "" elsewhere. */
std::string DescribeScreenKeyboard();

} // namespace pbr

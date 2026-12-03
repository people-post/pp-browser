#include "foundation/platform/ScreenKeyboard.h"

namespace pbr {

bool WatchScreenKeyboard(std::function<void()> /*on_change*/) {
  return false;
}

int ScreenKeyboardHeight() {
  return 0;
}

bool SoftKeyboardShowing() {
  return false;
}

std::string TakeScreenKeyboardEvents() {
  return {};
}

std::string DescribeScreenKeyboard() {
  return {};
}

} // namespace pbr

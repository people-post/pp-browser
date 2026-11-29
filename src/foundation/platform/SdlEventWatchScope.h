#pragma once

namespace pbr {

/**
 * Marks the calling thread as inside one of SDL's event watches (AppLifecycleWatch, LiveResizeEventWatch,
 * TitlebarEventWatch) for the scope's lifetime. SDL holds its watch lock there, and the mesh's io lane posts to the UI,
 * which needs that lock: code here must never wait for the io lane's lock (#816). Application installs the mesh's lock
 * probe with Inside(), so a wait here is reported — and stops a Debug build at the call.
 */
class SdlEventWatchScope {
public:
  SdlEventWatchScope() { ++Depth(); }
  ~SdlEventWatchScope() { --Depth(); }
  SdlEventWatchScope(const SdlEventWatchScope&) = delete;
  SdlEventWatchScope& operator=(const SdlEventWatchScope&) = delete;

  /** This thread is inside an SDL event watch now. */
  static bool Inside() { return Depth() > 0; }

private:
  static int& Depth() {
    thread_local int depth = 0; // a watch can run inside another's dispatch (SDL_PushEvent from a watch)
    return depth;
  }
};

} // namespace pbr

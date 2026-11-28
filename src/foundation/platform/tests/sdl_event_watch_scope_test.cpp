// SdlEventWatchScope marks a thread as inside an SDL event watch (#816); the mesh's lock probe asks it at every io-lane
// lock (sdl_watch_lane_guard_wiring_test.cpp checks that pairing, where the mesh is linked).
#include "foundation/platform/SdlEventWatchScope.h"

#include <gtest/gtest.h>

#include <thread>

namespace pbr {
namespace {

TEST(SdlEventWatchScopeTest, MarksThisThreadForItsLifetimeAndNests) {
  EXPECT_FALSE(SdlEventWatchScope::Inside());
  {
    const SdlEventWatchScope outer;
    EXPECT_TRUE(SdlEventWatchScope::Inside());
    {
      const SdlEventWatchScope inner; // a watch run inside another's dispatch
      EXPECT_TRUE(SdlEventWatchScope::Inside());
    }
    EXPECT_TRUE(SdlEventWatchScope::Inside()) << "still inside the outer watch";
    bool other_thread_inside = true;
    std::thread([&] { other_thread_inside = SdlEventWatchScope::Inside(); }).join();
    EXPECT_FALSE(other_thread_inside) << "per thread";
  }
  EXPECT_FALSE(SdlEventWatchScope::Inside());
}

} // namespace
} // namespace pbr

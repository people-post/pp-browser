// Every SDL event watch marks its thread (SdlEventWatchScope), and the app installs the mesh's lock probe with it, so a
// wait for the io lane from inside a watch is reported and stops a Debug build (#816). Read from source, as the other
// wiring tests do: a new watch without the scope, or the probe taken out, fails here.
#include "amp/link/IoLaneMutex.h"
#include "foundation/platform/SdlEventWatchScope.h"

#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>

namespace pbr {
namespace {

std::atomic<int> g_reported{0};
void CountReport() {
  g_reported.fetch_add(1);
}

TEST(SdlWatchLaneGuardWiringTest, TheIoLaneLockInsideAWatchIsReportedAndOutsideItIsNot) {
  g_reported.store(0);
  pp::amp::IoLaneMutex::SetLockProbe(&SdlEventWatchScope::Inside, &CountReport);
  pp::amp::IoLaneMutex lane;
  lane.lock();
  lane.unlock();
  EXPECT_EQ(g_reported.load(), 0);
  {
    const SdlEventWatchScope in_watch;
    lane.lock();
    lane.unlock();
  }
  EXPECT_EQ(g_reported.load(), 1);
  pp::amp::IoLaneMutex::SetLockProbe(nullptr, nullptr);
}

/** A source file's text with LF line ends: Windows CI checks sources out with CRLF (core.autocrlf). */
std::string ReadFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  std::string text = out.str();
  std::erase(text, '\r');
  return text;
}

/** The first lines of `function`'s body in `file` (under src/foundation/platform). */
std::string Opening(const std::string& file, const std::string& function) {
  const std::string source = ReadFile(std::string(PP_SOURCE_DIR) + "/src/foundation/platform/" + file);
  const size_t at = source.find(function);
  return at == std::string::npos ? std::string() : source.substr(at, 400);
}

TEST(SdlWatchLaneGuardWiringTest, EveryWatchMarksItsThread) {
  for (const auto& [file, watch] : {std::pair<const char*, const char*>{"PlatformEarlyInit.cpp", "AppLifecycleWatch("},
                                    {"ui/host/BrowserHost.cpp", "LiveResizeEventWatch(void*"},
                                    {"ui/DesktopWindowChrome.cpp", "TitlebarEventWatch(void*"}}) {
    const std::string opening = Opening(file, std::string("bool SDLCALL ") + watch);
    ASSERT_FALSE(opening.empty()) << watch << " not found in " << file;
    EXPECT_NE(opening.find("SdlEventWatchScope in_watch;"), std::string::npos) << watch << " marks its thread first";
  }
}

TEST(SdlWatchLaneGuardWiringTest, EveryWatchTheAppAddsIsOneOfThem) {
  // Every SDL_AddEventWatch in the app's sources (tests aside): a new watch needs its scope, and a line above.
  int watches = 0;
  for (const char* root : {"/src", "/capabilities"}) {
    for (const auto& entry : std::filesystem::recursive_directory_iterator(std::string(PP_SOURCE_DIR) + root)) {
      const std::string path = entry.path().generic_string();
      const std::string ext = entry.path().extension().string();
      if (!entry.is_regular_file() || (ext != ".cpp" && ext != ".mm") || path.find("/tests/") != std::string::npos) {
        continue;
      }
      const std::string source = ReadFile(path);
      for (size_t at = source.find("SDL_AddEventWatch("); at != std::string::npos;
           at = source.find("SDL_AddEventWatch(", at + 1)) {
        ++watches;
      }
    }
  }
  EXPECT_EQ(watches, 3)
      << "a new SDL event watch: open SdlEventWatchScope in it and list it in EveryWatchMarksItsThread";
}

TEST(SdlWatchLaneGuardWiringTest, TheAppInstallsTheLockProbe) {
  const std::string source = ReadFile(std::string(PP_SOURCE_DIR) + "/src/app/Application.cpp");
  EXPECT_NE(source.find("IoLaneMutex::SetLockProbe(&SdlEventWatchScope::Inside, &ReportIoLockInSdlWatch)"),
            std::string::npos);
  EXPECT_NE(source.find("std::abort();"), std::string::npos) << "a Debug build stops at the call";
}

} // namespace
} // namespace pbr

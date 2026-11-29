// BrowserHost's LiveResizeEventWatch draws a whole UI frame from inside SDL's event watch, on whatever thread pushed the
// event. On Android a surface change comes from the Java UI thread (SDLSurface.surfaceChanged → onNativeResize →
// SDL_SendWindowEvent): a frame drawn there raced the main loop and had no GL context. The watch must hand anything off
// SDL's main thread to the main loop before it can reach the redraw. Read from source, as the other wiring tests do.
#include <gtest/gtest.h>

#include <fstream>
#include <sstream>
#include <string>

namespace pbr {
namespace {

/** A source file's text with LF line ends: Windows CI checks sources out with CRLF (core.autocrlf). */
std::string ReadFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  std::string text = out.str();
  std::erase(text, '\r');
  return text;
}

TEST(LiveResizeThreadWiringTest, OnlySdlsMainThreadDrawsFromTheResizeWatch) {
  const std::string source = ReadFile(std::string(PP_SOURCE_DIR) + "/src/foundation/platform/ui/host/BrowserHost.cpp");
  const size_t watch = source.find("static bool SDLCALL LiveResizeEventWatch(");
  ASSERT_NE(watch, std::string::npos) << "LiveResizeEventWatch not found";
  const std::string body = source.substr(watch, source.find("\n}\n", watch) - watch);
  const size_t guard = body.find("if (!SDL_IsMainThread()) {");
  ASSERT_NE(guard, std::string::npos) << "the watch hands other threads' events to the main loop";
  const size_t redraw = body.find("g_live_resize_redraw(g_live_resize_context)");
  ASSERT_NE(redraw, std::string::npos);
  EXPECT_LT(guard, redraw) << "checked before any redraw";
  EXPECT_NE(body.find("Backend::RequestForceFrame();", guard), std::string::npos)
      << "off the main thread it asks the main loop for a frame";
}

} // namespace
} // namespace pbr

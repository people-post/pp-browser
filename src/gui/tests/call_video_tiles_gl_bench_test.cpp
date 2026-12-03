// A virtual stress test of the remote video tiles with the GPU in it: N streams of 640x360 RGBA, a new frame per stream
// every 66 ms (15 fps), a 60 Hz UI loop. Per tick it measures the fetch (SubmitCallRosterTiles: the engine's read and the
// hand-over), the upload (the REAL CallVideoTileRenderer::RenderTile path: glTexSubImage2D per new frame, then glFinish
// so the driver's deferred copy is counted) and the draw of every tile as a textured quad, then the swap.
//
// Run by hand, never in CI (DISABLED_ tests do not run, and the build's ctest list skips them):
//   pp_browser_gui_test --gtest_also_run_disabled_tests --gtest_filter='CallVideoTilesGlBench*'
// It opens its own small hidden SDL window with an OpenGL 3.3 core context (the attributes the app's window uses, from
// MobileGlLifecycle::ConfigureSdlGlAttributes) and loads GL with RmlGL3::Initialize like the app. It reads no config or
// profile and uses no audio, camera or network.
//
// What is real and what is mirrored: the upload is the app's own code. RenderTile(Peer, nullptr, stream) runs
// CallVideoTileRenderer::UploadIfNeeded (glGenTextures / glTexSubImage2D(GL_RGBA, GL_UNSIGNED_BYTE) on a persistent
// texture per stream) and then returns at once (DrawTile ignores a null element). The renderer's textures are private and
// its draw needs an ui::Element in a live document, so the DRAW here mirrors it: one persistent 640x360 texture per tile
// (uploaded once, not per tick) drawn as a quad with GL_LINEAR, the way DrawTile's quad is. The draw is therefore a
// lower bound of the app's (no document, no other widgets).
#include "gui/CallVideoTiles.h"

#include <gtest/gtest.h>

#include <SDL3/SDL.h>

#include "Include_GL3.h"
#include "MobileGlLifecycle.h"
#include <ui/render/Renderer_GL3.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

namespace pbr {
namespace {

using Clock = std::chrono::steady_clock;
using FrameRead = IMediaView::FrameRead;

constexpr int kWidth = 640;
constexpr int kHeight = 360;
constexpr size_t kFrameBytes = static_cast<size_t>(kWidth) * kHeight * 4;
constexpr double kTickMs = 1000.0 / 60.0;
constexpr double kFramePeriodMs = 66.0;
constexpr double kWarmupS = 3.0;
constexpr double kMeasureS = 30.0;
constexpr uint32_t kFirstStream = 100;

/** The engine's reads for N streams: a new read allocates and copies a frame-sized buffer. */
struct GlBenchMedia {
  std::vector<std::vector<uint8_t>> source;
  std::vector<uint64_t> seq;
  int64_t copied = 0;

  explicit GlBenchMedia(const int streams)
      : source(static_cast<size_t>(streams), std::vector<uint8_t>(kFrameBytes, 0x30)),
        seq(static_cast<size_t>(streams), 1) {}

  /** A new picture from stream `i`: other bytes, so no driver or copy can treat it as the one it has. */
  void NewPicture(const size_t i) {
    ++seq[i];
    std::vector<uint8_t>& pixels = source[i];
    for (size_t k = 0; k < pixels.size(); k += 64) {
      pixels[k] = static_cast<uint8_t>(seq[i] * 7 + k);
    }
  }

  FrameRead CopyRemoteVideoFrameForStreamIfNew(const uint32_t stream, const uint64_t last_seq,
                                               IMediaView::VideoTileFrame& out) {
    const size_t i = stream - kFirstStream;
    if (last_seq == seq[i]) {
      return FrameRead::Same;
    }
    out.width = kWidth;
    out.height = kHeight;
    out.seq = seq[i];
    out.rgba = source[i];
    copied += static_cast<int64_t>(out.rgba.size());
    return FrameRead::New;
  }
  bool HasRemoteVideoForStream(uint32_t) const { return true; }
};

struct Rect {
  float x, y, w, h;
};

/** `n` tiles in a 960x540 area at (160, 130): a grid (2x2, 4x2, 4x3), or one large tile over a strip of the others. */
std::vector<Rect> Layout(const int n, const bool spotlight) {
  constexpr float kAreaX = 160.f;
  constexpr float kAreaY = 130.f;
  constexpr float kAreaW = 960.f;
  constexpr float kAreaH = 540.f;
  std::vector<Rect> rects;
  if (spotlight) {
    const float large_h = kAreaH * 0.72f;
    rects.push_back({kAreaX, kAreaY, kAreaW, large_h});
    const int strip = n - 1;
    const float cell_w = kAreaW / static_cast<float>(strip);
    for (int i = 0; i < strip; ++i) {
      rects.push_back({kAreaX + cell_w * static_cast<float>(i), kAreaY + large_h, cell_w, kAreaH - large_h});
    }
    return rects;
  }
  const int cols = n <= 4 ? 2 : 4;
  const int rows = (n + cols - 1) / cols;
  const float cell_w = kAreaW / static_cast<float>(cols);
  const float cell_h = kAreaH / static_cast<float>(rows);
  for (int i = 0; i < n; ++i) {
    rects.push_back({kAreaX + cell_w * static_cast<float>(i % cols), kAreaY + cell_h * static_cast<float>(i / cols),
                     cell_w, cell_h});
  }
  return rects;
}

/** A textured-quad drawer: one unit quad, the rectangle and the viewport as uniforms. */
class QuadDrawer {
public:
  bool Init(const std::string& vs_source, const std::string& fs_source) {
    const GLuint vs = Compile(GL_VERTEX_SHADER, vs_source);
    const GLuint fs = Compile(GL_FRAGMENT_SHADER, fs_source);
    if (!vs || !fs) {
      return false;
    }
    program_ = glCreateProgram();
    glAttachShader(program_, vs);
    glAttachShader(program_, fs);
    glLinkProgram(program_);
    GLint ok = 0;
    glGetProgramiv(program_, GL_LINK_STATUS, &ok);
    glDeleteShader(vs);
    glDeleteShader(fs);
    if (!ok) {
      return false;
    }
    u_rect_ = glGetUniformLocation(program_, "u_rect");
    u_viewport_ = glGetUniformLocation(program_, "u_viewport");
    glGenVertexArrays(1, &vao_);
    glBindVertexArray(vao_);
    const float quad[8] = {0.f, 0.f, 1.f, 0.f, 0.f, 1.f, 1.f, 1.f};
    glGenBuffers(1, &vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glBindVertexArray(0);
    return true;
  }

  void Begin(const int viewport_w, const int viewport_h) {
    glViewport(0, 0, viewport_w, viewport_h);
    glClearColor(0.1f, 0.1f, 0.12f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(program_);
    glUniform2f(u_viewport_, static_cast<float>(viewport_w), static_cast<float>(viewport_h));
    glBindVertexArray(vao_);
  }

  void Draw(const GLuint texture, const Rect& r) {
    glBindTexture(GL_TEXTURE_2D, texture);
    glUniform4f(u_rect_, r.x, r.y, r.w, r.h);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }

  void End() {
    glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);
  }

  void Release() {
    if (vbo_) {
      glDeleteBuffers(1, &vbo_);
    }
    if (vao_) {
      glDeleteVertexArrays(1, &vao_);
    }
    if (program_) {
      glDeleteProgram(program_);
    }
    vbo_ = vao_ = program_ = 0;
  }

private:
  static GLuint Compile(const GLenum type, const std::string& source) {
    const GLuint shader = glCreateShader(type);
    const char* text = source.c_str();
    glShaderSource(shader, 1, &text, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
      char log[512] = {};
      glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
      std::printf("GLBENCH shader error: %s\n", log);
      glDeleteShader(shader);
      return 0;
    }
    return shader;
  }

  GLuint program_ = 0;
  GLuint vao_ = 0;
  GLuint vbo_ = 0;
  GLint u_rect_ = -1;
  GLint u_viewport_ = -1;
};

double Percentile(std::vector<double> values, const double fraction) {
  if (values.empty()) {
    return 0.0;
  }
  std::sort(values.begin(), values.end());
  const size_t index = std::min(values.size() - 1, static_cast<size_t>(static_cast<double>(values.size()) * fraction));
  return values[index];
}

double Ms(const Clock::time_point a, const Clock::time_point b) {
  return std::chrono::duration<double, std::milli>(b - a).count();
}

// std::clock so the file builds everywhere. It is process CPU time on POSIX; on MSVC it is wall time, so the
// "cpu" column means nothing there.
double ProcessCpuSeconds() {
  return static_cast<double>(std::clock()) / static_cast<double>(CLOCKS_PER_SEC);
}

class CallVideoTilesGlBenchTest : public testing::Test {
protected:
  void SetUp() override {
    if (!SDL_Init(SDL_INIT_VIDEO)) {
      skip_reason_ = std::string("SDL_Init(VIDEO) failed: ") + SDL_GetError();
      return;
    }
    sdl_up_ = true;
    MobileGlLifecycle::ConfigureSdlGlAttributes(); // the app's: core profile 3.3 on the desktop
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    window_ = SDL_CreateWindow("call-video-tiles-gl-bench", 1280, 800, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    if (!window_) {
      skip_reason_ = std::string("SDL_CreateWindow failed: ") + SDL_GetError();
      return;
    }
    context_ = SDL_GL_CreateContext(window_);
    if (!context_ || !SDL_GL_MakeCurrent(window_, context_)) {
      skip_reason_ = std::string("SDL_GL_CreateContext / MakeCurrent failed: ") + SDL_GetError();
      return;
    }
    SDL_GL_SetSwapInterval(0); // the bench paces itself at 60 Hz; no vsync wait in the numbers
    ui::String message;
    if (!RmlGL3::Initialize(&message)) {
      skip_reason_ = "RmlGL3::Initialize failed: " + std::string(message.c_str());
      return;
    }
    gl_loaded_ = true;
    std::printf("GLBENCH GL: %s | %s | %s\n", reinterpret_cast<const char*>(glGetString(GL_VERSION)),
                reinterpret_cast<const char*>(glGetString(GL_RENDERER)),
                reinterpret_cast<const char*>(glGetString(GL_VENDOR)));
    ok_ = drawer_.Init(
        "#version 330 core\n"
        "layout(location = 0) in vec2 a_pos;\n"
        "uniform vec4 u_rect;\n"
        "uniform vec2 u_viewport;\n"
        "out vec2 v_uv;\n"
        "void main() {\n"
        "  vec2 px = u_rect.xy + a_pos * u_rect.zw;\n"
        "  gl_Position = vec4(px.x / u_viewport.x * 2.0 - 1.0, 1.0 - px.y / u_viewport.y * 2.0, 0.0, 1.0);\n"
        "  v_uv = a_pos;\n"
        "}\n",
        "#version 330 core\n"
        "in vec2 v_uv;\n"
        "uniform sampler2D u_tex;\n"
        "out vec4 o_color;\n"
        "void main() { o_color = texture(u_tex, v_uv); }\n");
    if (!ok_) {
      skip_reason_ = "the bench's quad shader did not build";
    }
  }

  void TearDown() override {
    CallVideoTileRenderer::Instance().Clear();
    if (ok_) {
      drawer_.Release();
    }
    if (gl_loaded_) {
      RmlGL3::Shutdown();
    }
    if (context_) {
      SDL_GL_DestroyContext(context_);
    }
    if (window_) {
      SDL_DestroyWindow(window_);
    }
    if (sdl_up_) {
      SDL_Quit();
    }
  }

  struct Result {
    double fetch_median = 0, upload_median = 0;
    double median = 0, p95 = 0, p99 = 0, max = 0;
    int over8 = 0, over16 = 0, ticks = 0;
    double mb_per_s = 0, tiles_per_s = 0, cpu_percent = 0, draw_median = 0, draw_p95 = 0;
    bool pass = false;
  };

  /** One scenario: `streams` pictures, `aligned` (every stream's new frame on the same tick) or spread over the period. */
  Result Run(const int streams, const bool spotlight, const bool aligned) {
    CallVideoTileRenderer& tiles = CallVideoTileRenderer::Instance();
    tiles.Clear();
    GlBenchMedia media(streams);
    std::vector<CallRosterParticipantState> roster;
    CallRosterParticipantState local;
    local.is_local = true;
    roster.push_back(local);
    for (int i = 0; i < streams; ++i) {
      CallRosterParticipantState row;
      row.stream_id = std::to_string(kFirstStream + static_cast<uint32_t>(i)).c_str();
      roster.push_back(row);
    }
    // The draw's own textures (persistent, uploaded once): see the file's comment.
    std::vector<GLuint> draw_textures(static_cast<size_t>(streams), 0);
    glGenTextures(streams, draw_textures.data());
    for (const GLuint texture : draw_textures) {
      glBindTexture(GL_TEXTURE_2D, texture);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kWidth, kHeight, 0, GL_RGBA, GL_UNSIGNED_BYTE, media.source[0].data());
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    const std::vector<Rect> rects = Layout(streams, spotlight);
    int viewport_w = 0;
    int viewport_h = 0;
    SDL_GetWindowSizeInPixels(window_, &viewport_w, &viewport_h);

    std::vector<Clock::time_point> due(static_cast<size_t>(streams));
    const Clock::time_point begin = Clock::now();
    for (int i = 0; i < streams; ++i) {
      const double phase = aligned ? 0.0 : kFramePeriodMs * static_cast<double>(i) / static_cast<double>(streams);
      due[static_cast<size_t>(i)] =
          begin + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(phase));
    }

    std::vector<double> fetch, upload, total, draw;
    int64_t frames = 0;
    int64_t uploaded_bytes = 0;
    double cpu_start = 0;
    Clock::time_point measure_start{};
    bool measuring = false;
    Clock::time_point next_tick = begin;
    for (;;) {
      std::this_thread::sleep_until(next_tick);
      const Clock::time_point now = Clock::now();
      next_tick += std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(kTickMs));
      const double elapsed_s = std::chrono::duration<double>(now - begin).count();
      if (!measuring && elapsed_s >= kWarmupS) {
        measuring = true;
        measure_start = now;
        cpu_start = ProcessCpuSeconds();
      }
      if (measuring && elapsed_s >= kWarmupS + kMeasureS) {
        break;
      }
      // The engine side (not timed): the streams whose next frame is due have a new picture.
      int fresh = 0;
      for (int i = 0; i < streams; ++i) {
        if (now >= due[static_cast<size_t>(i)]) {
          media.NewPicture(static_cast<size_t>(i));
          due[static_cast<size_t>(i)] +=
              std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(kFramePeriodMs));
          if (due[static_cast<size_t>(i)] < now) {
            due[static_cast<size_t>(i)] = now;
          }
          ++fresh;
        }
      }
      // The UI tick: fetch, upload (the real path) + glFinish, draw, swap.
      const Clock::time_point t0 = Clock::now();
      (void)SubmitCallRosterTiles(media, tiles, roster, true, nullptr);
      const Clock::time_point t1 = Clock::now();
      for (int i = 0; i < streams; ++i) {
        tiles.RenderTile(CallVideoTileKind::Peer, nullptr, kFirstStream + static_cast<uint32_t>(i));
      }
      if (fresh > 0) {
        glFinish();
      }
      const Clock::time_point t2 = Clock::now();
      drawer_.Begin(viewport_w, viewport_h);
      for (size_t i = 0; i < rects.size(); ++i) {
        drawer_.Draw(draw_textures[i], rects[i]);
      }
      drawer_.End();
      SDL_GL_SwapWindow(window_);
      const Clock::time_point t3 = Clock::now();
      if (measuring) {
        fetch.push_back(Ms(t0, t1));
        upload.push_back(Ms(t1, t2));
        total.push_back(Ms(t0, t2));
        draw.push_back(Ms(t2, t3));
        frames += fresh;
        uploaded_bytes += static_cast<int64_t>(fresh) * static_cast<int64_t>(kFrameBytes);
      }
    }
    const double wall_s = std::chrono::duration<double>(Clock::now() - measure_start).count();
    const double cpu_s = ProcessCpuSeconds() - cpu_start;
    glDeleteTextures(streams, draw_textures.data());
    tiles.Clear();

    Result r;
    r.ticks = static_cast<int>(total.size());
    r.fetch_median = Percentile(fetch, 0.5);
    r.upload_median = Percentile(upload, 0.5);
    r.median = Percentile(total, 0.5);
    r.p95 = Percentile(total, 0.95);
    r.p99 = Percentile(total, 0.99);
    r.max = total.empty() ? 0.0 : *std::max_element(total.begin(), total.end());
    r.draw_median = Percentile(draw, 0.5);
    r.draw_p95 = Percentile(draw, 0.95);
    for (const double ms : total) {
      r.over8 += ms > 8.0 ? 1 : 0;
      r.over16 += ms > 16.0 ? 1 : 0;
    }
    r.mb_per_s = static_cast<double>(uploaded_bytes) / wall_s / 1e6;
    r.tiles_per_s = static_cast<double>(frames) / wall_s;
    r.cpu_percent = cpu_s / wall_s * 100.0;
    r.pass = r.median <= 8.0 && r.p95 <= 16.0 && r.max < 100.0;
    return r;
  }

  void Report(const char* name, const int streams, const bool spotlight, const bool aligned) {
    const Result r = Run(streams, spotlight, aligned);
    std::printf(
        "GLBENCH %-22s streams=%2d %-9s %-9s ticks=%d | fetch+upload ms: median %.3f p95 %.3f p99 %.3f max %.3f "
        "(fetch med %.3f, upload+finish med %.3f) | >8ms %d, >16ms %d | %.1f MB/s, %.1f tiles/s | draw+swap "
        "med %.3f p95 %.3f | cpu %.0f%% of a core | %s\n",
        name, streams, spotlight ? "spotlight" : "grid", aligned ? "aligned" : "staggered", r.ticks, r.median, r.p95,
        r.p99, r.max, r.fetch_median, r.upload_median, r.over8, r.over16, r.mb_per_s, r.tiles_per_s, r.draw_median,
        r.draw_p95, r.cpu_percent,
        r.pass ? "PASS (median<=8, p95<=16, max<100)" : "FAIL (median<=8, p95<=16, max<100)");
    std::fflush(stdout);
  }

  SDL_Window* window_ = nullptr;
  SDL_GLContext context_ = nullptr;
  bool sdl_up_ = false;
  bool gl_loaded_ = false;
  bool ok_ = false;
  std::string skip_reason_;
  QuadDrawer drawer_;
};

TEST_F(CallVideoTilesGlBenchTest, DISABLED_FourEightTwelveStreamsUploadAndDraw) {
  if (!skip_reason_.empty()) {
    GTEST_SKIP() << skip_reason_;
  }
  Report("control (today's limit)", 4, false, false);
  Report("control (today's limit)", 4, true, false);
  Report("target", 8, false, false);
  Report("target", 8, true, false);
  Report("target, worst case", 8, false, true);
  Report("stress", 12, false, false);
  Report("stress", 12, true, false);
}

} // namespace
} // namespace pbr

#include "foundation/platform/ui/RmlUi_Backend.h"
#include "foundation/platform/MobileOrientation.h"
#include "foundation/platform/ScreenAwake.h"
#include "foundation/platform/ScreenKeyboard.h"
#include "foundation/platform/SdlEventWatchScope.h"
#include "foundation/platform/UikitWindowGeometry.h"
#include "common/runtime/AppRuntime.h"
#include "common/PbrCompat.h"
#include "foundation/runtime/FramePacing.h"
#include "foundation/platform/ImageEncode.h"
#include "common/Logger.h"
#include <ui/platform/Platform_SDL.h>
#include <ui/render/Renderer_GL3.h>
#include "TextLoupeRenderer.h"
#include "CallVideoTileRenderer.h"
#include "TouchSimOverlay.h"
#include "EventLoopWake.h"
#include <ui/render/GlBackend.h>
#include "MobileGlLifecycle.h"
#include <ui/dom/Context.h>
#include <ui/Core.h>
#include <ui/base/FileInterface.h>
#include <ui/base/Log.h>
#include <ui/base/Profiling.h>

#include <atomic>
#include <chrono>
#include <utility>
#include <cmath>
#include <cstdio>
#include <string>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if SDL_MAJOR_VERSION >= 3
#include <SDL3_image/SDL_image.h>
#include <SDL3/SDL.h>
#else
#include <SDL_image.h>
#endif

#if defined UI_PLATFORM_EMSCRIPTEN
#include <emscripten.h>
#elif SDL_MAJOR_VERSION == 2 && !(SDL_VIDEO_RENDER_OGL)
#error "Only the OpenGL SDL backend is supported."
#endif

/**
    Custom render interface example for the SDL/GL3 backend.

    Overloads the OpenGL3 render interface to load textures through SDL_image's built-in texture loading functionality.
 */
class RenderInterface_GL3_SDL : public RenderInterface_GL3 {
public:
  RenderInterface_GL3_SDL() {}

  ui::TextureHandle LoadTexture(ui::Vector2i& texture_dimensions, const ui::String& source) override {
    const auto load_started = std::chrono::steady_clock::now();
    ui::FileInterface* file_interface = ui::GetFileInterface();
    ui::FileHandle file_handle = file_interface->Open(source);
    if (!file_handle)
      return {};

    file_interface->Seek(file_handle, 0, SEEK_END);
    const size_t buffer_size = file_interface->Tell(file_handle);
    file_interface->Seek(file_handle, 0, SEEK_SET);

    using ui::byte;
    ui::UniquePtr<byte[]> buffer(new byte[buffer_size]);
    file_interface->Read(buffer.get(), buffer_size, file_handle);
    file_interface->Close(file_handle);

    const size_t i_ext = source.rfind('.');
    ui::String extension = (i_ext == ui::String::npos ? ui::String() : source.substr(i_ext + 1));

#if SDL_MAJOR_VERSION >= 3
    // A phone's portrait photo stands up (EXIF orientation) in a chat bubble and in the picture preview.
    auto CreateSurface = [&]() {
      return pbr::DecodeImageUpright(reinterpret_cast<const uint8_t*>(buffer.get()), buffer_size, extension.c_str());
    };
    auto GetSurfaceFormat = [](SDL_Surface* surface) { return surface->format; };
    auto ConvertSurface = [](SDL_Surface* surface, SDL_PixelFormat format) {
      return SDL_ConvertSurface(surface, format);
    };
    auto DestroySurface = [](SDL_Surface* surface) { SDL_DestroySurface(surface); };
#else
    auto CreateSurface = [&]() {
      return IMG_LoadTyped_RW(SDL_RWFromMem(buffer.get(), int(buffer_size)), 1, extension.c_str());
    };
    auto GetSurfaceFormat = [](SDL_Surface* surface) { return surface->format->format; };
    auto ConvertSurface = [](SDL_Surface* surface, Uint32 format) {
      return SDL_ConvertSurfaceFormat(surface, format, 0);
    };
    auto DestroySurface = [](SDL_Surface* surface) { SDL_FreeSurface(surface); };
#endif

    const auto decode_started = std::chrono::steady_clock::now();
    SDL_Surface* surface = CreateSurface();
    if (!surface)
      return {};
    const auto decode_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - decode_started)
            .count();

    texture_dimensions = {surface->w, surface->h};

    if (GetSurfaceFormat(surface) != SDL_PIXELFORMAT_RGBA32) {
      // Ensure correct format for premultiplied alpha conversion and GenerateTexture below.
      SDL_Surface* converted_surface = ConvertSurface(surface, SDL_PIXELFORMAT_RGBA32);
      DestroySurface(surface);
      if (!converted_surface)
        return {};

      surface = converted_surface;
    }

    // Convert colors to premultiplied alpha, which is necessary for correct alpha compositing.
    const size_t pixels_byte_size = surface->w * surface->h * 4;
    byte* pixels = static_cast<byte*>(surface->pixels);
    for (size_t i = 0; i < pixels_byte_size; i += 4) {
      const byte alpha = pixels[i + 3];
      for (size_t j = 0; j < 3; ++j)
        pixels[i + j] = byte(int(pixels[i + j]) * int(alpha) / 255);
    }

    ui::TextureHandle texture_handle =
        RenderInterface_GL3::GenerateTexture({pixels, pixels_byte_size}, texture_dimensions);

    DestroySurface(surface);

    // Pictures only (interface icons come through here too): size, file bytes and the time it took. No path or name.
    if (texture_dimensions.x >= 400 || texture_dimensions.y >= 400) {
      const auto total_ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - load_started)
              .count();
      ::pp::logging::getLogger("Texture").info << "texture loaded w=" << texture_dimensions.x
                                               << " h=" << texture_dimensions.y << " file_bytes=" << buffer_size
                                               << " decode_ms=" << decode_ms << " total_ms=" << total_ms;
    }

    return texture_handle;
  }
};

/**
    Global data used by this backend.

    Lifetime governed by the calls to Backend::Initialize() and Backend::Shutdown().
 */
struct BackendData {
  SystemInterface_SDL system_interface;
  RenderInterface_GL3_SDL render_interface;

  SDL_Window* window = nullptr;
  SDL_GLContext glcontext = nullptr;
  unsigned int uikit_framebuffer = 0;
  unsigned int uikit_renderbuffer = 0;

  bool running = true;
};
static ui::UniquePtr<BackendData> data;
#if SDL_MAJOR_VERSION >= 3
static PreProcessEventCallback g_pre_process_event = nullptr;
static LiveResizeRedrawCallback g_live_resize_redraw = nullptr;
static ui::Context* g_live_resize_context = nullptr;
static bool g_in_live_resize_redraw = false;
static int g_live_resize_last_pixel_w = 0;
static int g_live_resize_last_pixel_h = 0;

// PollEvent/WaitEvent block during interactive resize on several OSes; SDL still
// delivers events to watches. Redraw from here so the compositor does not stretch
// the last frame (see SDL wiki AppFreezeDuringDrag).
static bool SDLCALL LiveResizeEventWatch(void* /*userdata*/, SDL_Event* event) {
  const pbr::SdlEventWatchScope in_watch; // no io-lane lock from here, the frame drawn included (#816)
  if (!data || !g_live_resize_redraw || !g_live_resize_context || !event || g_in_live_resize_redraw)
    return true;

  switch (event->type) {
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
    case SDL_EVENT_WINDOW_SAFE_AREA_CHANGED:
    case SDL_EVENT_WINDOW_EXPOSED:
      if (event->window.windowID != SDL_GetWindowID(data->window))
        return true;
      break;
    default:
      return true;
  }

  // Only the thread that runs the UI draws (SDL's video thread). Android delivers a surface change (rotation, split
  // screen, a multi-window resize) from the Java UI thread — SDLSurface.surfaceChanged → onNativeResize →
  // SDL_SendWindowEvent — and SDL runs this watch on that thread: a frame drawn there raced the main loop over the
  // shell and had no GL context (as the safe-area case below found the hard way). The main loop draws it instead.
  if (!SDL_IsMainThread()) {
    Backend::RequestForceFrame();
    return true;
  }

  bool size_may_have_changed = false;
  bool live_expose = false;
  bool safe_area_only = false;
  switch (event->type) {
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
      size_may_have_changed = true;
      break;
    case SDL_EVENT_WINDOW_SAFE_AREA_CHANGED:
      // Android publishes IME insets from the Java UI thread via JNI → PushEvent →
      // this watch. Running a full SyncContext/Update here nests Rml layout inside
      // FlexFormattingContext and has crashed (SIGSEGV) when the OSK toggles with
      // the emoji panel. Only force a main-loop frame; ProcessEvents handles the event.
      safe_area_only = true;
      break;
    case SDL_EVENT_WINDOW_EXPOSED:
      // data1 == 1: live-resize expose while the modal resize/drag loop is active.
      live_expose = (event->window.data1 == 1);
      break;
    default:
      break;
  }

  if (safe_area_only) {
    Backend::RequestForceFrame();
    return true;
  }

  if (!size_may_have_changed && !live_expose)
    return true;
  // iOS: SDL gave its view a frame that is not the window's (the keyboard-time width/height swap on iPadOS 27,
  // UikitViewFillsWindow). Drawing it would lay the shell out for a window shape that does not exist (the wide layout
  // flashed to compact and dropped the focused input); ProcessEvents puts the view back first.
  if (size_may_have_changed && !pbr::UikitViewFillsWindow(data->window))
    return true;

  int pixel_w = 0;
  int pixel_h = 0;
  SDL_GetWindowSizeInPixels(data->window, &pixel_w, &pixel_h);
  const bool same_pixels = (pixel_w == g_live_resize_last_pixel_w && pixel_h == g_live_resize_last_pixel_h);
  // Coalesce RESIZED + PIXEL_SIZE_CHANGED + follow-up EXPOSED for the same size.
  // Still redraw on display-scale / safe-area when pixels are unchanged.
  if (same_pixels) {
    if (live_expose)
      return true;
    if (event->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED || event->type == SDL_EVENT_WINDOW_RESIZED)
      return true;
  }

  g_in_live_resize_redraw = true;
  g_live_resize_redraw(g_live_resize_context);
  g_live_resize_last_pixel_w = pixel_w;
  g_live_resize_last_pixel_h = pixel_h;
  g_in_live_resize_redraw = false;
  return true;
}
#endif
// The wake flag, its SDL user event and the idle wait live in EventLoopWake (testable without a window).

bool Backend::Initialize(const char* window_name, int width, int height, bool allow_resize, bool borderless) {
  UI_ASSERT(!data);

  // Mobile: the phone stays in portrait so rotation does not reshape the shell mid-call (and in-call video avoids
  // orientation-related crashes); an iPad rotates (the layout follows the width). Must be set before SDL_Init.
  // Desktop window resize is unaffected (no hint).
  if (const char* orientations = pbr::MobileOrientationsHint())
    SDL_SetHint(SDL_HINT_ORIENTATIONS, orientations);

  // SDL turns the OS's screen sleep off at video init unless told otherwise (B215: PP kept a charging phone lit all
  // night). Platform::EarlyInit sets the hint before any SDL init; the explicit enable below does not depend on who
  // started video first.

#if SDL_MAJOR_VERSION >= 3
  // Audio is initialized on demand by MediaEngine (a2); do not fail window
  // bring-up if Pulse/ALSA is missing on a headless or minimal host.
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
    ui::Log::Message(ui::Log::LT_ERROR, "SDL_Init failed: %s", SDL_GetError());
    return false;
  }
#else
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_TIMER) != 0) {
    ui::Log::Message(ui::Log::LT_ERROR, "SDL_Init failed: %s", SDL_GetError());
    return false;
  }
#endif

  // Video is up: let the OS sleep the screen whatever started video and whether the hint was read (a video call
  // holds it on itself). Logs allowed_by_os, the evidence; ScreenAwakeSync starts from this "off" state.
  pbr::ScreenAwake::SetKeepScreenOn(false, "startup");

  EventLoopWake::Start();

  // Submit click events when focusing the window.
  SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
  // Touch events are handled natively, no need to generate synthetic mouse events for touch devices.
  SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");

#if defined UI_BACKEND_SIMULATE_TOUCH
  // Simulate touch events from mouse events for testing touch behavior on a desktop machine.
  SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "1");
#endif

  MobileGlLifecycle::ConfigureSdlGlAttributes();
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

#if SDL_MAJOR_VERSION >= 3
  const float window_size_scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
  SDL_PropertiesID props = SDL_CreateProperties();
  SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, window_name);
  SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED);
  SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED);
  SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, int(width * window_size_scale));
  SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, int(height * window_size_scale));
  SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_OPENGL_BOOLEAN, true);
  SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, allow_resize);
  SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
  SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_BORDERLESS_BOOLEAN, borderless);
  // macOS desktop: transparent buffer so CALayer-rounded corners composite to the
  // desktop instead of opaque black (see DesktopWindowChrome::RefreshAppearance).
#if defined(__APPLE__) && !TARGET_OS_IPHONE
  if (borderless) {
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_TRANSPARENT_BOOLEAN, true);
  }
#endif
  MobileGlLifecycle::SetMobileWindowCreateProperties(props);
  SDL_Window* window = SDL_CreateWindowWithProperties(props);
  SDL_DestroyProperties(props);
#else
  Uint32 window_flags = (SDL_WINDOW_OPENGL | (allow_resize ? SDL_WINDOW_RESIZABLE : 0));
  if (borderless) {
    window_flags |= SDL_WINDOW_BORDERLESS;
  }
  SDL_Window* window =
      SDL_CreateWindow(window_name, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, width, height, window_flags);
  // SDL2 implicitly activates text input on window creation. Turn it off for now, it will be activated again e.g. when focusing a text input field.
  SDL_StopTextInput();
#endif

  if (!window) {
    ui::Log::Message(ui::Log::LT_ERROR, "SDL error on create window: %s", SDL_GetError());
    return false;
  }

  SDL_GLContext glcontext = SDL_GL_CreateContext(window);
  if (!glcontext) {
    ui::Log::Message(ui::Log::LT_ERROR, "SDL error on create GL context: %s", SDL_GetError());
    SDL_DestroyWindow(window);
    return false;
  }
  if (!SDL_GL_MakeCurrent(window, glcontext)) {
    ui::Log::Message(ui::Log::LT_ERROR, "SDL error on MakeCurrent: %s", SDL_GetError());
    SDL_GL_DestroyContext(glcontext);
    SDL_DestroyWindow(window);
    return false;
  }
  SDL_GL_SetSwapInterval(1);

  if (!RmlGL3::Initialize()) {
    ui::Log::Message(ui::Log::LT_ERROR, "Failed to initialize OpenGL renderer");
    return false;
  }

  data = ui::MakeUnique<BackendData>();

  if (!data->render_interface) {
    data.reset();
    ui::Log::Message(ui::Log::LT_ERROR, "Failed to initialize OpenGL3 render interface");
    return false;
  }

  data->window = window;
  data->glcontext = glcontext;

  data->system_interface.SetWindow(window);
  // iOS: the shell lifts its own layout above the keyboard (ShellHost::ReadSafeAreaFromSdl), so SDL must
  // not also pan the view.
  if (pbr::WatchScreenKeyboard([] { Backend::RequestForceFrame(); }))
    data->system_interface.SetAppHandlesKeyboardInset(true);
  data->render_interface.SetViewport(width, height);

#if SDL_MAJOR_VERSION >= 3
  {
    int pixel_w = 0;
    int pixel_h = 0;
    SDL_GetWindowSizeInPixels(window, &pixel_w, &pixel_h);
    data->render_interface.SetViewport(pixel_w, pixel_h);
  }
  MobileGlLifecycle::InitIosDrawableFromWindow(window, data->uikit_framebuffer, data->uikit_renderbuffer);
  if (data->uikit_framebuffer != 0) {
    data->render_interface.SetOutputFramebuffer(data->uikit_framebuffer);
    ui::Log::Message(ui::Log::LT_ERROR, "iOS drawable FBO=%u RBO=%u", data->uikit_framebuffer,
                     data->uikit_renderbuffer);
  }
#endif

  TouchSimOverlay::Initialize(window);

#if SDL_MAJOR_VERSION >= 3
  SDL_AddEventWatch(LiveResizeEventWatch, nullptr);
#endif

  return true;
}

void Backend::SyncContext(ui::Context* context) {
  if (!data || !context)
    return;

#if SDL_MAJOR_VERSION >= 3
  int pixel_w = 0;
  int pixel_h = 0;
  SDL_GetWindowSizeInPixels(data->window, &pixel_w, &pixel_h);
  context->SetDimensions(ui::Vector2i(pixel_w, pixel_h));
  context->SetDensityIndependentPixelRatio(SDL_GetWindowDisplayScale(data->window));
  data->render_interface.SetViewport(pixel_w, pixel_h);
  EventLoopWake::MarkFrame();
  // One line per new size (iPad windows resize and rotate): the sizes the context took and, on iOS, UIKit's view.
  static int s_logged_w = -1;
  static int s_logged_h = -1;
  static float s_logged_scale = -1.f;
  const float scale = SDL_GetWindowDisplayScale(data->window);
  if (pixel_w != s_logged_w || pixel_h != s_logged_h || scale != s_logged_scale) {
    s_logged_w = pixel_w;
    s_logged_h = pixel_h;
    s_logged_scale = scale;
    int win_w = 0;
    int win_h = 0;
    SDL_GetWindowSize(data->window, &win_w, &win_h);
    ::pp::logging::getLogger("Window").info << "context px=" << pixel_w << "x" << pixel_h << " scale=" << scale
                                            << " sdl_window=" << win_w << "x" << win_h << " "
                                            << pbr::DescribeUikitWindowGeometry(data->window);
  }
#else
  (void)context;
#endif
}

#if SDL_MAJOR_VERSION >= 3
void Backend::SetPreProcessEventHandler(PreProcessEventCallback callback) {
  g_pre_process_event = callback;
}

void Backend::SetLiveResizeHandler(ui::Context* context, LiveResizeRedrawCallback callback) {
  g_live_resize_context = context;
  g_live_resize_redraw = std::move(callback);
  g_live_resize_last_pixel_w = 0;
  g_live_resize_last_pixel_h = 0;
}

SDL_Window* Backend::GetWindow() {
  return data ? data->window : nullptr;
}

void Backend::RecoverAfterDeviceReset(ui::Context* context) {
  if (!data)
    return;

  SDL_GLContext current = SDL_GL_GetCurrentContext();
  if (current)
    data->glcontext = current;
  else if (data->glcontext)
    SDL_GL_MakeCurrent(data->window, data->glcontext);

  ui::Log::Message(ui::Log::LT_WARNING, "Recovering GPU resources after RENDER_DEVICE_RESET");

  // Drop RmlUi-owned GPU caches first (stale GL names), then rebuild renderer objects.
  ui::ReleaseTextures(&data->render_interface);
  ui::ReleaseCompiledGeometry(&data->render_interface);
  ui::ReleaseFontResources();

  TextLoupeRenderer::ReleaseGpuResources();
  pbr::CallVideoTileRenderer::Instance().ReleaseGpuResources();
  data->render_interface.RecoverGpuResources();

  MobileGlLifecycle::UpdateIosDrawableFromWindow(data->window, data->uikit_framebuffer, data->uikit_renderbuffer);
  if (data->uikit_framebuffer != 0) {
    data->render_interface.SetOutputFramebuffer(data->uikit_framebuffer);
  }

  if (context)
    SyncContext(context);

  EventLoopWake::MarkFrame();
}
#endif

bool Backend::CanRender() {
  if (!data || !data->window || !data->glcontext)
    return false;

#if SDL_MAJOR_VERSION >= 3
  // iOS/Android can drop the current context across lifecycle events.
  if (SDL_GL_GetCurrentContext() != data->glcontext) {
    if (!SDL_GL_MakeCurrent(data->window, data->glcontext))
      return false;
  }

  int pixel_w = 0;
  int pixel_h = 0;
  SDL_GetWindowSizeInPixels(data->window, &pixel_w, &pixel_h);
  return pixel_w > 0 && pixel_h > 0;
#else
  return true;
#endif
}

void Backend::Shutdown() {
  UI_ASSERT(data);

  TouchSimOverlay::Shutdown();

#if SDL_MAJOR_VERSION >= 3
  SDL_RemoveEventWatch(LiveResizeEventWatch, nullptr);
  g_live_resize_redraw = nullptr;
  g_live_resize_context = nullptr;
  g_pre_process_event = nullptr;

  SDL_GL_MakeCurrent(data->window, nullptr);
  SDL_GL_DestroyContext(data->glcontext);
#else
  SDL_GL_DeleteContext(data->glcontext);
#endif

  SDL_DestroyWindow(data->window);

  data.reset();
  EventLoopWake::Stop();

  SDL_Quit();
}

ui::SystemInterface* Backend::GetSystemInterface() {
  UI_ASSERT(data);
  return &data->system_interface;
}

ui::RenderInterface* Backend::GetRenderInterface() {
  UI_ASSERT(data);
  return &data->render_interface;
}

bool Backend::ProcessEvents(ui::Context* context, KeyDownCallback key_down_callback, bool power_save) {
  UI_ASSERT(data && context);

#if defined UI_PLATFORM_EMSCRIPTEN

  // Ideally we would hand over control of the main loop to emscripten:
  //
  //  // Hand over control of the main loop to the WebAssembly runtime.
  //  emscripten_set_main_loop_arg(EventLoopIteration, (void*)user_data_handle, 0, true);
  //
  // The above is the recommended approach. However, as we don't control the main loop here we have to make due with another approach. Instead, use
  // Asyncify to yield by sleeping.
  // Important: Must be linked with option -sASYNCIFY
  emscripten_sleep(1);

#endif

#if SDL_MAJOR_VERSION >= 3
#define RMLSDL_WINDOW_EVENTS_BEGIN
#define RMLSDL_WINDOW_EVENTS_END
  auto GetKey = [](const SDL_Event& event) { return event.key.key; };
  auto GetDisplayScale = []() { return SDL_GetWindowDisplayScale(data->window); };
  constexpr auto event_quit = SDL_EVENT_QUIT;
  constexpr auto event_key_down = SDL_EVENT_KEY_DOWN;
  constexpr auto event_window_size_changed = SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED;
  bool has_event = false;
#else
#define RMLSDL_WINDOW_EVENTS_BEGIN \
  case SDL_WINDOWEVENT: {          \
    switch (ev.window.event) {
#define RMLSDL_WINDOW_EVENTS_END \
  }                              \
  }                              \
  break;
  auto GetKey = [](const SDL_Event& event) { return event.key.keysym.sym; };
  auto GetDisplayScale = []() { return 1.f; };
  constexpr auto event_quit = SDL_QUIT;
  constexpr auto event_key_down = SDL_KEYDOWN;
  constexpr auto event_window_size_changed = SDL_WINDOWEVENT_SIZE_CHANGED;
  int has_event = 0;
#endif

  // Exit without blocking in power-save wait — RequestExit / quit must feel instant.
  if (!data->running) {
    return false;
  }

  bool result = true;

  SDL_Event ev;
  int timeout_ms = 0;
  if (power_save) {
    constexpr double k_max_power_save_wait_sec = pbr::kIdleFrameMaxWaitSec;
    double delay_sec = context->GetNextUpdateDelay();
    if (!std::isfinite(delay_sec) || delay_sec > k_max_power_save_wait_sec) {
      delay_sec = k_max_power_save_wait_sec;
    }
    if (delay_sec < 0.0) {
      delay_sec = 0.0;
    }
    timeout_ms = static_cast<int>(delay_sec * 1000.0);
  }
#if SDL_MAJOR_VERSION >= 3
  // iOS: keep SDL's view and drawable the size and scale of the window before waiting (the resize events it
  // causes are then handled below). A no-op elsewhere.
  const pbr::UikitGeometryFix geometry_fix = pbr::SyncUikitWindowGeometry(data->window);
  if (geometry_fix.Any()) {
    ::pp::logging::getLogger("Window").info << "view resynced to window resize=" << geometry_fix.resize_view
                                            << " rescale=" << geometry_fix.rescale_view;
    timeout_ms = 0;
  }
#endif
  // One wake (flag + its wake event) ends one wait: both are taken here together (EventLoopWake.h).
  has_event = EventLoopWake::TakeFirstEvent(&ev, power_save, timeout_ms);

  while (has_event) {
    bool propagate_event = true;
    if (EventLoopWake::SwallowIfWake(ev)) {
      has_event = SDL_PollEvent(&ev);
      continue;
    }
#if SDL_MAJOR_VERSION >= 3
    if (g_pre_process_event && g_pre_process_event(context, ev, propagate_event)) {
      has_event = SDL_PollEvent(&ev);
      continue;
    }
#endif
    switch (ev.type) {
      case event_quit: {
        propagate_event = false;
        result = false;
        data->running = false;
      } break;
      case event_key_down: {
        propagate_event = false;
#if SDL_MAJOR_VERSION >= 3
        if (GetKey(ev) == SDLK_ESCAPE || GetKey(ev) == SDLK_AC_BACK) {
          if (g_pre_process_event && g_pre_process_event(context, ev, propagate_event)) {
            break;
          }
        }
#endif
        const ui::Input::KeyIdentifier key = RmlSDL::ConvertKey(GetKey(ev));
        const int key_modifier = RmlSDL::GetKeyModifierState();
        const float native_dp_ratio = GetDisplayScale();

        // See if we have any global shortcuts that take priority over the context.
        if (key_down_callback && !key_down_callback(context, key, key_modifier, native_dp_ratio, true))
          break;
        // Otherwise, hand the event over to the context by calling the input handler as normal.
        if (!RmlSDL::InputEventHandler(context, data->window, ev))
          break;
        // The key was not consumed by the context either, try keyboard shortcuts of lower priority.
        if (key_down_callback && !key_down_callback(context, key, key_modifier, native_dp_ratio, false))
          break;
      } break;

#if SDL_MAJOR_VERSION >= 3
      case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
      case SDL_EVENT_WINDOW_SAFE_AREA_CHANGED:
        // iOS: a view SDL resized away from its window (keyboard show / hide) is put back before its size is read.
        pbr::SyncUikitWindowGeometry(data->window);
        SyncContext(context);
        propagate_event = false;
        break;
      case SDL_EVENT_RENDER_DEVICE_RESET:
        RecoverAfterDeviceReset(context);
        propagate_event = false;
        break;
      case SDL_EVENT_WILL_ENTER_BACKGROUND:
      case SDL_EVENT_DID_ENTER_FOREGROUND:
      case SDL_EVENT_LOW_MEMORY:
        if (g_pre_process_event) {
          g_pre_process_event(context, ev, propagate_event);
        }
        propagate_event = false;
        break;
#endif

        RMLSDL_WINDOW_EVENTS_BEGIN

      case event_window_size_changed:
#if SDL_MAJOR_VERSION >= 3
        pbr::SyncUikitWindowGeometry(data->window);
#endif
        SyncContext(context);
        propagate_event = false;
        break;

        RMLSDL_WINDOW_EVENTS_END

      default:
        break;
    }

    if (propagate_event)
      RmlSDL::InputEventHandler(context, data->window, ev);

    has_event = SDL_PollEvent(&ev);
  }

  return result && data->running;
}

void Backend::RequestExit() {
  UI_ASSERT(data);

  data->running = false;
  // Close feel: hide before Application::Shutdown joins mesh/runtime (can take hundreds of ms).
  HideWindow();
  // Arm quit deadline / watchdog as soon as the user closes (Application::Shutdown is idempotent).
  pbr::AppRuntime::BeginShutdown();
  // Unblock SDL_WaitEventTimeout in ProcessEvents so titlebar close is not capped
  // by the power-save idle wait (up to 2s).
  WakeEventLoop();
}

void Backend::HideWindow() {
  if (!data || !data->window) {
    return;
  }
  SDL_HideWindow(data->window);
}

void Backend::WakeEventLoop() {
  if (!data)
    return;
  // The idle wait goes by the wake flag, so a wake event alone would be ignored: this is a full wake.
  EventLoopWake::Request();
}

static std::atomic<long long> g_force_frame_requests{0};

long long Backend::TakeForceFrameRequests() {
  return g_force_frame_requests.exchange(0, std::memory_order_relaxed);
}

Backend::ProcessEventsCounts Backend::TakeProcessEventsCounts() {
  const EventLoopWake::Counts c = EventLoopWake::TakeCounts();
  return {c.flag, c.event_first, c.event_waited, c.timeout, c.flag_waited, c.wake_swallowed};
}

void Backend::RequestForceFrame() {
  g_force_frame_requests.fetch_add(1, std::memory_order_relaxed);
  if (!data)
    return;
  EventLoopWake::Request();
}

void Backend::BeginFrame() {
  UI_ASSERT(data);
#if SDL_MAJOR_VERSION >= 3
  if (data->glcontext && SDL_GL_GetCurrentContext() != data->glcontext)
    SDL_GL_MakeCurrent(data->window, data->glcontext);
#endif

  data->render_interface.Clear();
  data->render_interface.BeginFrame();
}

void Backend::PresentFrame() {
  UI_ASSERT(data);

  data->render_interface.EndFrame();

#if SDL_MAJOR_VERSION >= 3
  {
    int pixel_w = 0;
    int pixel_h = 0;
    SDL_GetWindowSizeInPixels(data->window, &pixel_w, &pixel_h);
    TouchSimOverlay::Draw(data->window, pixel_w, pixel_h);
  }
#endif

  MobileGlLifecycle::BindIosPresentTargets(data->uikit_framebuffer, data->uikit_renderbuffer);

  SDL_GL_SwapWindow(data->window);

  // Optional, used to mark frames during performance profiling.
  UI_FrameMark;
}

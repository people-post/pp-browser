#pragma once

#include "gui/shell/HomeMascotModel.h"
#include "gui/shell/MascotPack.h"

#include <ui/dom/EventListener.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace ui {
class Context;
class Element;
class Event;
} // namespace ui

namespace pbr {

/**
 * One picture of the Christmas snow cap (assets/icons/mascot): its size in pixels and the composer box drawn into it
 * (its left and right x and its top edge's y, in the same pixels). ShellHomeMascot scales it uniformly so that box lies
 * on the real composer. The numbers belong to the files: change them together.
 */
struct SnowCapPicture {
  const char* css_class;
  const char* file;
  float width, height;
  float box_left, box_right, box_top;
};

/**
 * The AI Home's logo (#home-logo in home.rml, the phone's minimal Home; Kenneth 2026-11-09): by default the static app
 * icon in the markup; with Me → AI assistant → Animated home logo on, the AI dot's figure drawn large, in the look
 * of the day (LookForDate). A tap plays the poke and then one random action (HomeMascotModel); between taps nothing
 * animates and nothing asks for a frame (the Christmas look excepted: its still scene runs endless keyframes). It
 * only animates: it never opens the drawer or the ask panel. DOM only; the decisions are HomeMascotModel's and
 * MascotPack.h's. UI thread.
 *
 * A look with the sleigh act (kSleighAct: the Christmas look `h`, DEV/PLAN-mascot-look-packs.md P0) is a still scene
 * instead: while the Home is the page on
 * screen (SetOnScreen) the logo holds a glow behind the mascot and falling snow round it, the composer's mount a snow
 * cap on the composer's edge (CapRml), and the scene runs on endless keyframes (components.rcss, home-logo--xmas: the
 * mascot floats and blinks, its hat sways and its tail wags, the flakes fall); the moment the Home
 * is not on screen those elements and the live class are taken out of the DOM (not hidden: data-if keeps hidden
 * elements' bindings and animations), so nothing animates. The keyboard does not take the scene away; only when the
 * phone's column squeezes the logo so far that the mascot would stand over the field is the mascot hidden and its glow
 * and snow left out, the snow cap staying on the composer. Only the sleigh act needs a tap: it plays
 * once (ActBackRml / ActFrontRml, components.rcss home-logo--act, 18.5 s); taps while it plays are ignored, and when
 * it ends, or the Home goes off screen, or the app was away, its elements and classes are removed and the still scene is
 * what is left.
 */
class ShellHomeMascot : public ui::EventListener {
public:
  ShellHomeMascot() = default;
  ~ShellHomeMascot() override { Detach(); }
  ShellHomeMascot(const ShellHomeMascot&) = delete;
  ShellHomeMascot& operator=(const ShellHomeMascot&) = delete;

  /** Me → AI assistant → Animated home logo. */
  void SetAnimated(bool animated) { animated_ = animated; }
  bool Animated() const { return animated_; }

  /** Whether the Home is on screen with nothing over it and the app in front: only then does it move by itself. */
  void SetActive(bool active) { active_ = active; }

  /**
   * Whether the Home is the page on screen with nothing over it and the app in front, on any layout (SetActive is the
   * phone's only): the Christmas scene is in the DOM only then.
   */
  void SetOnScreen(bool on_screen) { on_screen_ = on_screen; }

  /**
   * What SetOnScreen is fed: the Home tab, nothing over the page (the dot's scene less its own settings, any layout) and
   * the app in front. The keyboard and the emoji panel do not count: the scene stays while typing.
   */
  static bool SceneOnScreen(bool home_tab, AiDotScene scene, bool foreground) {
    scene.enabled = true;
    scene.phone = true;
    scene.keyboard_up = false;
    return home_tab && foreground && AiDotModel::Shown(scene);
  }

  /**
   * PP_DEBUG_MASCOT_ACT (a development aid, CONFIGURATION.md): play the sleigh act once, as if the mascot were tapped,
   * `ms` after the Christmas scene is first on screen (a simulator cannot be tapped); -1: off. No-op on other looks.
   */
  void SetDebugActDelayMs(int64_t ms) { debug_act_delay_ms_ = ms; }

  /** The sleigh act plays now. */
  bool ActPlaying() const { return act_playing_; }

  /** Me -> AI assistant -> Look: `auto` (the day's look) or a look's id; the same pref the floating dot follows. */
  void SetLookPref(const std::string& pref);
  /** Tests: the date to take the look from instead of the clock. */
  void SetDateForTest(int year, int month, int day);
  /** Tests: the steady clock's milliseconds for the act and the actions instead of the real clock. */
  void SetNowForTest(int64_t ms) { test_now_ms_ = ms; }

  /** Each frame, before Context::Update. */
  void Update(ui::Context* context);
  /** Milliseconds until the running action ends (the app draws one more frame then); nullopt: nothing runs. */
  std::optional<int64_t> MsUntilNext() const;

  void ProcessEvent(ui::Event& event) override;
  void OnDetach(ui::Element* element) override;

  /**
   * The RML put in #home-logo for `look` (a look's id): the figure in a dot box with the look's classes; for the sleigh
   * act's look with `scene`, also the glow and the snow round it and the mascot's live class (`squeezed`: the mascot
   * hidden, no glow or snow). Public for the markup tests.
   */
  static std::string MascotRml(std::string_view look, bool scene = false, bool squeezed = false);
  /** The sleigh act's stage behind the mascot (stars, reindeer, sleigh, the riding mascot: `look`'s figure, dressed the
   * same) and the one in front of the snow cap (flash, sparkles, gifts). Public for the markup tests. */
  static std::string ActBackRml(std::string_view look);
  /** The snow cap, put into the composer's mount (#home-composer-mount) while the scene is on: the phone's picture and
   * the desktop's, one shown by width (components.rcss, wide.rcss). Public for the markup tests. */
  static std::string CapRml();
  /** The snow cap's pictures: the phone's, and the desktop's (drawn for its 560dp composer). */
  static constexpr SnowCapPicture kCapPhone{"home-xmas-cap-phone", "h-snowcap.png", 1034.f, 640.f, 125.f, 934.f, 343.f};
  static constexpr SnowCapPicture kCapWide{
      "home-xmas-cap-wide", "h-snowcap-wide.png", 1632.f, 640.f, 125.f, 1532.f, 343.f};
  static std::string ActFrontRml();
  /** The act's length, and the spans while the team runs and the hooves throw snow (the sleigh comes in; it leaves),
   * from the tap. */
  static constexpr int64_t kActMs = 18500;
  static constexpr int64_t kRunUntilMs = 6740;
  static constexpr int64_t kRunAgainMs = 12865;
  static constexpr int64_t kRunEndMs = 16600;
  /** The RML of the static logo, as home.rml has it. */
  static const char* StaticRml();

private:
  void Attach(ui::Element* logo);
  void Detach();
  /** Puts the mascot or the static logo in and the running action's class on. */
  void Sync(bool force_classes);
  const std::string& TodayLook();
  int64_t NowMs() const;
  /** Whether the mounted scene's mascot would stand over the field (its box reaches past the snow cap's line). */
  bool Squeezed();
  /** The composer's mount, and the snow cap in it (nullptr: none). */
  ui::Element* Mount() const;
  ui::Element* Cap() const;
  /** The cap in the composer's mount while the scene is mounted, out of it otherwise (and again after a remount). */
  void SyncCap();
  /** While the act plays, puts its stages on the composer column and their centre on the mascot (layout). */
  void PlaceScene();
  /** Sizes and places the cap's pictures on the composer (layout); true when they moved or are not laid out yet (one
   * more frame then). */
  bool PlaceCap();
  void StartAct(int64_t now);
  /** Takes the act's elements and class out (safe when nothing plays). */
  void StopAct();
  /** The run class on the back stage for this moment of the act. */
  void SyncActRun(int64_t now);

  bool animated_ = true;
  bool active_ = false;
  bool on_screen_ = false;
  std::string look_pref_ = "auto";
  ui::Element* logo_ = nullptr;
  /** What the element holds now: the static icon (""), or the mascot of this look. */
  std::string mounted_look_;
  /** The Christmas scene is in the element now. */
  bool mounted_scene_ = false;
  /** It is mounted squeezed: the mascot hidden, only the snow cap. */
  bool mounted_squeezed_ = false;
  bool act_playing_ = false;
  int64_t act_start_ms_ = 0;
  /** When Update last ran while the act played: a long gap means the app was away and the act stops. */
  int64_t act_seen_ms_ = 0;
  bool act_run_ = false;
  /** PlaceCap moved the pictures this frame: one more frame lays them out and checks again. */
  bool cap_moved_ = false;
  /** PP_DEBUG_MASCOT_ACT's delay (-1: off or done) and when the scene was first on screen (-1: not yet). */
  int64_t debug_act_delay_ms_ = -1;
  int64_t debug_act_from_ms_ = -1;
  ui::Element* act_back_ = nullptr;
  ui::Element* act_front_ = nullptr;
  std::string applied_class_;
  bool removing_ = false;
  HomeMascotModel model_;
  uint32_t seed_ = 0x9e3779b9u;
  int64_t look_checked_ms_ = -1;
  /** The looks in use (ActiveMascotPackGeneration) when the look was resolved, and when the mascot was mounted. */
  uint64_t look_generation_ = 0;
  uint64_t mounted_generation_ = 0;
  std::string look_ = std::string(kDefaultLook);
  struct Date {
    int year, month, day;
  };
  std::optional<Date> test_date_;
  std::optional<int64_t> test_now_ms_;
};

} // namespace pbr

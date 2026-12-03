#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace pbr {

/** One SVG layer of the mascot's figure and the looks (letters `a`–`h`) it is drawn in. */
struct MascotLayer {
  int part;            ///< 0 back bubble, 1 front bubble, 2 over both.
  const char* classes; ///< After `ai-dot-layer`.
  const char* src;     ///< File in assets/icons/mascot/.
  const char* looks;
  /** When set, the layer is drawn inside a `<div class="ai-dot-layer <group>">` with its neighbours of the same group
   * (one box that moves as a whole, each layer in it free to move on its own: the Christmas hat and its tail). */
  const char* group = nullptr;
};

std::span<const MascotLayer> MascotLayers();

/**
 * The figure of the AI dot for the artwork `parts` (a letter of MascotLayers; PartsFor maps a day's look to one), as
 * RML for `ai-dot-figure`'s place inside an element with class `ai-dot`: the same layers and classes as the shell's dot,
 * so the dot's keyframes (`ai-dot--<action>` on that element) move it. Used by the AI Home's mascot.
 */
std::string MascotFigureRml(char parts);

/** A calendar date for the mascot's look. */
struct MascotDate {
  int year = 2000;
  int month = 1;
  int day = 1;
};

/** `YYYY-MM-DD` (a real Gregorian date), else nullopt. */
std::optional<MascotDate> ParseMascotDate(std::string_view iso);

/**
 * The config file's `dev_mascot_date` ("pretend today is this day" for the mascot's look, to see a holiday look before
 * its day): honoured only in a developer build (`dev_build`: kDevToolsBuild, i.e. PP_BROWSER_DEV_TOOLS or a baked-in
 * PIN) or a test build with `build_default` (CMake PP_DEV_MASCOT_DATE, baked in; never set for release, TestFlight or
 * store builds). The config key wins; else the baked-in date. Pure.
 */
std::optional<MascotDate> MascotDateOverride(std::string_view config_value, bool dev_build,
                                             std::string_view build_default = {});

/** The date the look is taken from instead of the clock from now on (nullopt: the clock again). UI thread. */
void SetMascotDateOverride(std::optional<MascotDate> date);

/** Today for the mascot's look: the override, else the local date. */
MascotDate MascotToday();

/** ResolveLook (MascotLook.h) for `pref` on MascotToday(). */
char ResolveLookToday(std::string_view pref);

} // namespace pbr

#pragma once

#include "gui/shell/MascotPack.h"

#include <optional>
#include <string>
#include <string_view>

namespace pbr {

/**
 * The figure of the AI dot for the look `look` names (MascotPack.h; the default look when none), as RML for
 * `ai-dot-figure`'s place inside an element with class `ai-dot`: its layers in drawing order, so the dot's keyframes
 * (`ai-dot--<action>` on that element) move it. The shell's floating dot (ShellAiDot) and the AI Home's mascot both draw
 * it.
 */
std::string MascotFigureRml(std::string_view look);

/** `text` for a double-quoted RML attribute (`&`, `"`, `<`, `>` escaped): a pack's folder is a path on the device. */
std::string MascotAttributeText(const std::string& text);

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

/** ResolveLook (MascotPack.h) for `pref` on MascotToday(). */
std::string ResolveLookToday(std::string_view pref);

} // namespace pbr

#pragma once

#include "gui/shell/AiDotModel.h"

#include <string>
#include <string_view>
#include <vector>

namespace pbr {

/** A calendar date for the mascot's look. */
struct MascotDate {
  int year = 2000;
  int month = 1;
  int day = 1;
};

/** One SVG layer of a look's figure. */
struct MascotPackLayer {
  int part = 0;        ///< 0 back bubble, 1 front bubble, 2 over both.
  std::string classes; ///< After `ai-dot-layer`: the dot's keyframes move the layers by these.
  std::string src;     ///< File in assets/icons/mascot/.
  /** When set, the layer is drawn inside a `<div class="ai-dot-layer <group>">` with its neighbours of the same group
   * (one box that moves as a whole, each layer in it free to move on its own: the Christmas hat and its tail). */
  std::string group;
};

/** The days a holiday look shows, both ends included. Year 0 on both ends: every year, within one year. */
struct MascotDays {
  MascotDate from;
  MascotDate to;
};

/**
 * One look of the mascot (DEV/PLAN-mascot-look-packs.md, "装扮包"): everything that draws and moves it, for the floating
 * AI dot and the AI Home's logo alike. The looks that ship with the app are one pack compiled in (BuiltInMascotPack); a
 * downloaded pack (step P2) is parsed into the same structures.
 */
struct MascotPackLook {
  /** `a`-`h` built in; a pack's ids are `[a-z0-9-]{1,32}`. The look pref (Me -> AI assistant -> Look) stores it. */
  std::string id;
  /** The look's button in Settings: its name (a locale key) and its picture (a file in assets/icons/mascot/). */
  std::string name_key;
  std::string icon;
  std::vector<MascotPackLayer> layers; ///< In drawing order.
  /** Classes on the `ai-dot` element (the shell's dot and the Home's mascot): the look's own styles and keyframes. */
  std::string classes;
  /** The look's style rules; empty for the built-in looks (theirs ship in components.rcss). */
  std::string rcss;
  /** The idle actions it plays and how fast. */
  AiDotMotion motion;
  /**
   * Auto shows the look on these days instead of the weekday's: a holiday look, which Settings never offers (Kenneth
   * 2026-12-02: holiday looks only under auto).
   */
  std::vector<MascotDays> days;
  /** Auto shows it on this weekday (0 Sunday ... 6 Saturday, std::tm::tm_wday); -1 on none. */
  int weekday = -1;
  /** The AI Home's still scene and the act a tap plays (kSleighAct, ShellHomeMascot); empty: a tap pokes it and plays
   * one idle action. */
  std::string act;
};

/** A set of looks, in the order Settings lists them and the date rules are read. */
struct MascotPack {
  std::vector<MascotPackLook> looks;
};

/** The Christmas look's act: a still scene with snow round the mascot, the sleigh act on a tap (ShellHomeMascot). */
inline constexpr std::string_view kSleighAct = "xmas-sleigh";
/** The look drawn for an id that names none (two eyes). */
inline constexpr std::string_view kDefaultLook = "b";

/**
 * The looks that ship with the app (Kenneth 2026-11-09: one look setting for the floating AI dot and the AI Home's logo;
 * "auto" changes it with the weekday): `a`-`d` the four looks of Me -> AI assistant (one eye, two eyes, cool, plain),
 * `e`-`g` the weekend looks (Friday sunglasses, Saturday cap, Sunday nightcap), `h` Christmas (December 20-26 under auto
 * only, DEV/PLAN-mascot-look-packs.md P0).
 */
const MascotPack& BuiltInMascotPack();

/** The look `id` names in `pack`; nullptr when none. */
const MascotPackLook* FindLook(std::string_view id, const MascotPack& pack = BuiltInMascotPack());

/** The look `id` names, else the default look. */
const MascotPackLook& LookOrDefault(std::string_view id, const MascotPack& pack = BuiltInMascotPack());

/** A look the user may pick in Settings: any but a holiday look. */
inline bool IsPickable(const MascotPackLook& look) {
  return look.days.empty();
}

/** Me -> AI assistant -> Look: `auto` (the default: the day's look) or a pickable look's id. */
bool IsLookPref(std::string_view pref, const MascotPack& pack = BuiltInMascotPack());

/** The weekday (0 Sunday ... 6 Saturday) of a Gregorian date (Sakamoto's method). */
int WeekdayOf(int year, int month, int day);

/** The look auto shows on a date: a look whose days hold it (the first in the pack), else the weekday's. Pure. */
std::string LookForDate(int year, int month, int day, const MascotPack& pack = BuiltInMascotPack());

/** The look to draw for the pref on a date (the dot and the home mascot both use this): a picked look, else auto's. */
std::string ResolveLook(std::string_view pref, int year, int month, int day,
                        const MascotPack& pack = BuiltInMascotPack());

} // namespace pbr

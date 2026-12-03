#pragma once

#include "gui/shell/AiDotModel.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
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
  std::string src;     ///< File in assets/icons/mascot/, or in the look's files_dir (a downloaded pack's).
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
  /** A downloaded look's names by language tag (`en`, `zh-Hans`; name_key is empty then). */
  std::map<std::string, std::string> names;
  /**
   * Where `src` and `icon` are: empty for the built-in looks (assets/icons/mascot/), else the absolute folder of a
   * downloaded pack's files ({data_dir}/mascot/<version>/), joined when the pack is loaded (never stored: an iOS
   * container moves on an update).
   */
  std::string files_dir;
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
  /** The style rules of a downloaded pack's looks, put into the shell document while the pack is the active one. */
  std::string rcss;
  /** The downloaded pack's version (0: the built-in looks alone). */
  int64_t version = 0;
};

/** One entry of a downloaded pack's date table: auto shows `look` on these days (year-specific dates). */
struct MascotPackSchedule {
  std::string look;
  MascotDays days;
};

/**
 * A downloaded look pack after its checks (docs/contracts/MASCOT_PACKS.md): its looks (ids `[a-z0-9-]{1,32}`, none a
 * built-in id; layers and icon named by file within files_dir), its date table and the built-in everyday looks it
 * replaces (built-in id -> its look's id).
 */
struct DownloadedMascotPack {
  int64_t version = 0;
  std::vector<MascotPackLook> looks;
  std::vector<MascotPackSchedule> schedule;
  std::map<std::string, std::string> replace;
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

/**
 * The looks in use: the built-in pack, or it joined with a downloaded pack (MergeMascotPack). UI thread. The functions
 * below read it unless given a pack.
 */
const MascotPack& ActiveMascotPack();
/** Makes `pack` the looks in use (nullptr: the built-in pack again) and moves ActiveMascotPackGeneration on. UI thread. */
void SetActiveMascotPack(std::shared_ptr<const MascotPack> pack);
/** Changes each time SetActiveMascotPack is called: what draws a look draws it again when this moved. */
uint64_t ActiveMascotPackGeneration();

/**
 * The built-in looks joined with a downloaded pack: the everyday looks first (a replaced one keeps its id, weekday and
 * Settings place and takes the pack look's drawing, motion and names), then the pack's other unscheduled looks (Settings
 * lists them), then its scheduled looks (auto only, holiday looks), then the built-in holiday looks; so on a day both
 * date tables hold, the pack's look wins (docs/contracts/MASCOT_PACKS.md), and the built-in Christmas look
 * stays the fallback for the days the pack does not cover. A date in the pack's table wins over `replace` because the
 * date rules are read before the weekday. A pack look's classes are `ai-dot--pack ai-dot--pack-<id>` (its rcss is
 * scoped to them). Pure.
 */
MascotPack MergeMascotPack(const MascotPack& built_in, const DownloadedMascotPack& pack);

/** Whether `look` came from a downloaded pack. */
inline bool IsPackLook(const MascotPackLook& look) {
  return !look.files_dir.empty();
}

/** The look `id` names in `pack`; nullptr when none. */
const MascotPackLook* FindLook(std::string_view id, const MascotPack& pack = ActiveMascotPack());

/** The look `id` names, else the default look. */
const MascotPackLook& LookOrDefault(std::string_view id, const MascotPack& pack = ActiveMascotPack());

/** A layer's or the look's picture as an image `src`: assets/icons/mascot/ relative to the views, or the pack's file. */
std::string LookFileSrc(const MascotPackLook& look, const std::string& file);

/** A downloaded look's name for the language `language` (its exact tag, then its primary subtag, then `en`, then any). */
std::string LookName(const MascotPackLook& look, const std::string& language);

/**
 * Something that draws looks reports what it puts on screen (the crash guard of a downloaded pack, MascotPackController:
 * a pack look drawn or its act started arms it, the act's end and the next frame disarm it). UI thread.
 */
enum class MascotDrawEvent { LookDrawn, ActStarted, ActEnded };
void SetMascotDrawObserver(std::function<void(MascotDrawEvent, const MascotPackLook&)> observer);
void NoteMascotDraw(MascotDrawEvent event, const MascotPackLook& look);

/** A look the user may pick in Settings: any but a holiday look. */
inline bool IsPickable(const MascotPackLook& look) {
  return look.days.empty();
}

/** Me -> AI assistant -> Look: `auto` (the default: the day's look) or a pickable look's id. */
bool IsLookPref(std::string_view pref, const MascotPack& pack = ActiveMascotPack());

/**
 * What the look pref may hold on disk (ConfigJson keeps the same rule): `auto` or an id of the form `[a-z0-9-]{1,32}`,
 * whether or not a pack in use knows it (prefs are read before any pack is loaded; an id no pack names draws auto's
 * look, docs/contracts/MASCOT_PACKS.md § The look pref).
 */
bool IsStorableLookPref(std::string_view pref);
/** A downloaded look's id: `[a-z0-9-]{1,32}`. */
bool IsPackLookId(std::string_view id);

/** The weekday (0 Sunday ... 6 Saturday) of a Gregorian date (Sakamoto's method). */
int WeekdayOf(int year, int month, int day);

/** The look auto shows on a date: a look whose days hold it (the first in the pack), else the weekday's. Pure. */
std::string LookForDate(int year, int month, int day, const MascotPack& pack = ActiveMascotPack());

/** The look to draw for the pref on a date (the dot and the home mascot both use this): a picked look, else auto's. */
std::string ResolveLook(std::string_view pref, int year, int month, int day,
                        const MascotPack& pack = ActiveMascotPack());

} // namespace pbr

// The AI Home's animated mascot (Kenneth 2026-11-09): one look pref for the floating dot and the Home logo, "auto"
// changing it with the weekday; a tap only animates; the same figure and keyframes as the dot.
#include "foundation/data/ConfigJson.h"
#include "foundation/i18n/LocalizationService.h"
#include "gui/SettingsController.h"
#include "gui/shell/HomeMascotModel.h"
#include "gui/shell/MascotFigure.h"
#include "gui/shell/MascotPack.h"
#include "gui/shell/ShellAiDot.h"
#include "gui/shell/ShellHomeMascot.h"
#include "gui/shell/ShellHost.h"
#include "gui/shell/ShellLayoutRml.h"
#include "foundation/platform/ImageEncode.h"
#include "lib/ui/ShellTypes.h"

#include <ui/base/Animation.h>
#include <ui/base/SystemInterface.h>
#include <ui/core/Core.h>
#include <ui/dom/Context.h>
#include <ui/dom/Element.h>
#include <ui/dom/ElementDocument.h>
#include <ui/paint/RenderInterface.h>
#include <ui/style/ComputedValues.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace pbr {
namespace {

const AiDotMotion& Motion(const char* look) {
  return LookOrDefault(look).motion;
}

std::string ReadAsset(const std::string& relative) {
  std::ifstream in(std::string(PP_BROWSER_ASSETS_DIR) + "/" + relative);
  std::stringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

TEST(MascotLookTest, EachWeekdayHasItsLook) {
  // 2026-11-09 is a Monday.
  EXPECT_EQ(WeekdayOf(2026, 11, 9), 1);
  const char* const expected[7] = {"a", "b", "c", "d", "e", "f", "g"}; // Mon … Sun
  for (int i = 0; i < 7; ++i) {
    const int day = 9 + i;
    EXPECT_EQ(LookForDate(2026, 11, day), expected[i]) << "Nov " << day;
  }
  EXPECT_EQ(WeekdayOf(2024, 2, 29), 4) << "a leap day (Thursday)";
  EXPECT_EQ(WeekdayOf(2000, 1, 1), 6);
}

MascotPackLook& Edit(MascotPack& pack, const std::string& id) {
  for (MascotPackLook& look : pack.looks) {
    if (look.id == id) {
      return look;
    }
  }
  ADD_FAILURE() << "no look " << id;
  return pack.looks.front();
}

MascotPack WithoutHolidays() {
  MascotPack pack = BuiltInMascotPack();
  for (MascotPackLook& look : pack.looks) {
    look.days.clear();
  }
  return pack;
}

TEST(MascotLookTest, ADateOverrideBeatsTheWeekday) {
  MascotPack pack = WithoutHolidays();
  // Dec 25 2026 is a Friday (e); the days say g. Dec 27 is outside the range: the weekday (Sunday, g) shows.
  EXPECT_EQ(LookForDate(2026, 12, 25, pack), "e") << "no holiday: the weekday";
  Edit(pack, "g").days.push_back({{0, 12, 24}, {0, 12, 26}});
  Edit(pack, "e").days.push_back({{0, 1, 1}, {0, 1, 1}});
  EXPECT_EQ(LookForDate(2026, 12, 24, pack), "g");
  EXPECT_EQ(LookForDate(2026, 12, 26, pack), "g");
  EXPECT_EQ(LookForDate(2026, 12, 28, pack), "a") << "Monday again";
  EXPECT_EQ(LookForDate(2027, 1, 1, pack), "e");
  EXPECT_EQ(LookForDate(2030, 12, 25, pack), "g") << "year 0: every year";
  Edit(pack, "e").days.clear();
  Edit(pack, "g").days = {{{2026, 12, 30}, {2027, 1, 2}}};
  EXPECT_EQ(LookForDate(2027, 1, 1, pack), "g") << "a dated range may cross the year's end";
  EXPECT_EQ(LookForDate(2026, 12, 30, pack), "g");
  EXPECT_NE(LookForDate(2027, 12, 31, pack), "g") << "and holds only in its own year";
}

TEST(MascotLookTest, ChristmasShowsDecemberTwentiethToTwentySixthOnlyForAuto) {
  // DEV/PLAN-mascot-look-packs.md P0: the built-in pack holds Christmas, and only its days pick it.
  int holidays = 0;
  for (const MascotPackLook& look : BuiltInMascotPack().looks) {
    holidays += look.days.empty() ? 0 : 1;
  }
  EXPECT_EQ(holidays, 1);
  const MascotPackLook* christmas = FindLook("h");
  ASSERT_NE(christmas, nullptr);
  ASSERT_EQ(christmas->days.size(), 1u);
  EXPECT_EQ(christmas->days[0].from.year, 0) << "every year";
  EXPECT_EQ(christmas->days[0].from.month, 12);
  EXPECT_EQ(christmas->days[0].from.day, 20);
  EXPECT_EQ(christmas->days[0].to.month, 12);
  EXPECT_EQ(christmas->days[0].to.day, 26);
  EXPECT_EQ(christmas->act, kSleighAct) << "the still scene and the sleigh act on a tap";
  EXPECT_FALSE(IsPickable(*christmas));
  for (int day = 20; day <= 26; ++day) {
    EXPECT_EQ(LookForDate(2026, 12, day), "h") << "Dec " << day;
    EXPECT_EQ(ResolveLook("auto", 2026, 12, day), "h") << "Dec " << day;
    EXPECT_EQ(ResolveLook("auto", 2027, 12, day), "h") << "every year";
    for (const char* fixed : {"a", "b", "c", "d", "e", "f", "g"}) {
      EXPECT_EQ(ResolveLook(fixed, 2026, 12, day), fixed) << "a picked look never turns into Christmas";
    }
  }
  // Dec 19 2026 is a Saturday (f), Dec 27 a Sunday (g); November and January 20-26 are plain weekdays too.
  EXPECT_EQ(LookForDate(2026, 12, 19), "f");
  EXPECT_EQ(LookForDate(2026, 12, 27), "g");
  for (const int month : {1, 11}) {
    for (int day = 20; day <= 26; ++day) {
      EXPECT_NE(ResolveLook("auto", 2026, month, day), "h") << month << "/" << day;
    }
  }
  EXPECT_FALSE(IsLookPref("h")) << "Christmas is not a look the user can pick";
  EXPECT_EQ(ResolveLook("h", 2026, 11, 10), "b") << "a saved 'h' is auto: Tuesday's look";
}

TEST(MascotLookTest, EveryLookIsDrawnWithItsOwnPartsAndMovesAtItsOwnPace) {
  for (const char* id : {"a", "b", "c", "d", "e", "f", "g", "h"}) {
    const MascotPackLook* look = FindLook(id);
    ASSERT_NE(look, nullptr) << id;
    EXPECT_FALSE(look->layers.empty()) << id;
    EXPECT_EQ(&LookOrDefault(id), look);
    EXPECT_TRUE(look->rcss.empty()) << id << ": the built-in looks' styles ship in components.rcss";
  }
  EXPECT_EQ(BuiltInMascotPack().looks.size(), 8u);
  EXPECT_EQ(LookOrDefault("z").id, "b") << "anything else is the default look";
  EXPECT_EQ(LookOrDefault("").id, "b");
  EXPECT_EQ(FindLook("z"), nullptr);
  EXPECT_EQ(LookOrDefault("c").motion.tempo, AiDotTempo::Calm);
  EXPECT_EQ(LookOrDefault("d").motion.tempo, AiDotTempo::Calm);
  EXPECT_EQ(LookOrDefault("g").motion.tempo, AiDotTempo::Slow);
  for (const char* id : {"a", "b", "e", "f", "h"}) {
    EXPECT_EQ(LookOrDefault(id).motion.tempo, AiDotTempo::Normal) << id;
  }
  EXPECT_EQ(LookOrDefault("h").act, kSleighAct);
  for (const char* id : {"a", "b", "c", "d", "e", "f", "g"}) {
    EXPECT_TRUE(LookOrDefault(id).act.empty()) << id;
  }
}

TEST(MascotLookTest, AutoFollowsTheDateAndAFixedLookStays) {
  // The floating dot and the Home mascot resolve their look with this.
  EXPECT_EQ(ResolveLook("auto", 2026, 11, 9), "a");  // Monday
  EXPECT_EQ(ResolveLook("auto", 2026, 11, 12), "d"); // Thursday
  EXPECT_EQ(ResolveLook("auto", 2026, 11, 15), "g"); // Sunday
  for (int day = 9; day < 16; ++day) {
    EXPECT_EQ(ResolveLook("c", 2026, 11, day), "c") << "a picked look does not change with the day";
    EXPECT_EQ(ResolveLook("a", 2026, 11, day), "a");
  }
  EXPECT_EQ(ResolveLook("z", 2026, 11, 10), "b") << "an unknown pref is auto";
  MascotPack pack = BuiltInMascotPack();
  Edit(pack, "h").days.push_back({{0, 11, 10}, {0, 11, 10}});
  EXPECT_EQ(ResolveLook("auto", 2026, 11, 10, pack), "h") << "auto consults the holiday days";
  EXPECT_EQ(ResolveLook("a", 2026, 11, 10, pack), "a") << "a picked look ignores them";
  EXPECT_TRUE(IsLookPref("auto"));
  for (const char* pref : {"a", "b", "c", "d", "e", "f", "g"}) {
    EXPECT_TRUE(IsLookPref(pref)) << pref;
  }
  EXPECT_FALSE(IsLookPref("h"));
  EXPECT_FALSE(IsLookPref("ab"));
  EXPECT_FALSE(IsLookPref(""));
  const std::string today = ResolveLookToday("auto");
  EXPECT_NE(FindLook(today), nullptr) << today;
  EXPECT_EQ(ResolveLookToday("d"), "d");
}

TEST(MascotLookTest, TheConfigDateOverrideIsReadOnlyInDeveloperBuilds) {
  ASSERT_TRUE(ParseMascotDate("2026-12-21").has_value());
  EXPECT_EQ(ParseMascotDate("2026-12-21")->year, 2026);
  EXPECT_EQ(ParseMascotDate("2026-12-21")->month, 12);
  EXPECT_EQ(ParseMascotDate("2026-12-21")->day, 21);
  EXPECT_TRUE(ParseMascotDate("2024-02-29").has_value()) << "a leap day";
  for (const char* bad : {"", "2026-12-2", "2026/12/21", "2026-13-01", "2026-00-10", "2026-04-31", "2025-02-29",
                          "20a6-12-21", "2026-12-21 "}) {
    EXPECT_FALSE(ParseMascotDate(bad).has_value()) << bad;
  }
  EXPECT_FALSE(MascotDateOverride("2026-12-21", false).has_value()) << "a release build ignores the key";
  ASSERT_TRUE(MascotDateOverride("2026-12-21", true).has_value());
  EXPECT_FALSE(MascotDateOverride("soon", true).has_value());

  SetMascotDateOverride(MascotDateOverride("2026-12-21", true));
  EXPECT_EQ(MascotToday().day, 21);
  EXPECT_EQ(ResolveLookToday("auto"), "h") << "the dot and the Home both resolve their look with this";
  EXPECT_EQ(ResolveLookToday("c"), "c");
  SetMascotDateOverride(MascotDateOverride("2026-12-21", false));
  EXPECT_FALSE(MascotDateOverride("2026-12-21", false).has_value());
  SetMascotDateOverride(std::nullopt);
}

TEST(MascotLookTest, ABakedInTestDateEnablesTheOverrideAndTheConfigKeyStillWins) {
  // CMake PP_DEV_MASCOT_DATE: a test build without the developer pages still gets the override.
  ASSERT_TRUE(MascotDateOverride("", false, "2026-12-21").has_value());
  EXPECT_EQ(MascotDateOverride("", false, "2026-12-21")->day, 21);
  ASSERT_TRUE(MascotDateOverride("2026-12-24", false, "2026-12-21").has_value());
  EXPECT_EQ(MascotDateOverride("2026-12-24", false, "2026-12-21")->day, 24) << "the config key wins";
  EXPECT_EQ(MascotDateOverride("soon", true, "2026-12-21")->day, 21) << "a bad key falls back to the baked-in date";
  EXPECT_FALSE(MascotDateOverride("2026-12-24", false, "").has_value()) << "nothing baked in: a release build";
  EXPECT_FALSE(MascotDateOverride("", true, "").has_value());
}

TEST(HomeMascotModelTest, ItIsStillUntilTappedThenPokesAndPlaysOneRandomActionAndStops) {
  HomeMascotModel model;
  EXPECT_EQ(model.Idle(), AiDotIdle::None);
  EXPECT_FALSE(model.MsUntilNext(0).has_value()) << "nothing runs between taps";
  EXPECT_FALSE(model.Advance(100000, Motion("b"), 0));

  ASSERT_TRUE(model.Tap(1000, Motion("b"), 7));
  EXPECT_EQ(model.Idle(), AiDotIdle::Poke);
  EXPECT_FALSE(model.Tap(1100, Motion("b"), 9)) << "a tap while it moves is ignored";
  const int64_t poke_end = 1000 + AiDotModel::kPokeMs + AiDotModel::kIdleTailMs;
  EXPECT_EQ(model.MsUntilNext(1000), poke_end - 1000);
  EXPECT_FALSE(model.Advance(poke_end - 1, Motion("b"), 0));
  ASSERT_TRUE(model.Advance(poke_end, Motion("b"), 0));
  const AiDotIdle action = model.Idle();
  EXPECT_NE(action, AiDotIdle::None);
  const auto rotation = Motion("b").idle;
  EXPECT_NE(std::find(rotation.begin(), rotation.end(), action), rotation.end()) << "one of the dot's face actions";
  const int64_t end = poke_end + AiDotModel::IdleLengthMs(action, AiDotTempo::Normal) + AiDotModel::kIdleTailMs;
  ASSERT_TRUE(model.Advance(end, Motion("b"), 0));
  EXPECT_EQ(model.Idle(), AiDotIdle::None);
  EXPECT_FALSE(model.MsUntilNext(end).has_value());
  EXPECT_TRUE(model.Tap(end + 10, Motion("b"), 1)) << "tappable again";
}

TEST(HomeMascotModelTest, WhileActiveItMovesByItselfEveryTenToTwentySecondsAndOtherwiseNeverWakesTheApp) {
  HomeMascotModel model;
  EXPECT_FALSE(model.MsUntilNext(0).has_value()) << "not active: nothing planned";
  model.SetActive(0, true, 5000);
  const int64_t due = HomeMascotModel::IdleDelayMs(5000);
  EXPECT_EQ(due, 15000);
  EXPECT_EQ(model.MsUntilNext(0), due) << "the one wake is the next action";
  EXPECT_EQ(HomeMascotModel::IdleDelayMs(0), HomeMascotModel::kIdleMinMs);
  EXPECT_EQ(HomeMascotModel::IdleDelayMs(10000), HomeMascotModel::kIdleMaxMs);
  EXPECT_LE(HomeMascotModel::IdleDelayMs(123456789u), HomeMascotModel::kIdleMaxMs);
  EXPECT_FALSE(model.Advance(due - 1, Motion("b"), 3));
  ASSERT_TRUE(model.Advance(due, Motion("b"), 3));
  const AiDotIdle action = model.Idle();
  EXPECT_NE(action, AiDotIdle::None);
  EXPECT_NE(action, AiDotIdle::Poke) << "by itself: one action of the rotation, no poke";
  const int64_t end = due + AiDotModel::IdleLengthMs(action, AiDotTempo::Normal) + AiDotModel::kIdleTailMs;
  EXPECT_EQ(model.MsUntilNext(due), end - due);
  ASSERT_TRUE(model.Advance(end, Motion("b"), 0));
  EXPECT_EQ(model.Idle(), AiDotIdle::None);
  EXPECT_EQ(model.MsUntilNext(end), HomeMascotModel::IdleDelayMs(0)) << "then the wait starts again";

  model.SetActive(end + 1, false, 0);
  EXPECT_FALSE(model.MsUntilNext(end + 1).has_value()) << "a layer, the keyboard, another tab: nothing planned";
  EXPECT_FALSE(model.Advance(end + 100000, Motion("b"), 0));
}

TEST(HomeMascotModelTest, ATapResetsTheWaitAndAMissedActionIsNotPlayedLate) {
  HomeMascotModel model;
  model.SetActive(0, true, 0); // due at 10000
  ASSERT_TRUE(model.Tap(9000, Motion("b"), 7));
  const int64_t poke_end = 9000 + AiDotModel::kPokeMs + AiDotModel::kIdleTailMs;
  ASSERT_TRUE(model.Advance(poke_end, Motion("b"), 0));
  const AiDotIdle action = model.Idle();
  const int64_t end = poke_end + AiDotModel::IdleLengthMs(action, AiDotTempo::Normal) + AiDotModel::kIdleTailMs;
  ASSERT_TRUE(model.Advance(end, Motion("b"), 0));
  EXPECT_EQ(model.MsUntilNext(end), HomeMascotModel::kIdleMinMs) << "ten seconds after the tap's action, not at 10000";

  // The app slept past the planned time (background): it waits again instead of moving the moment it wakes.
  HomeMascotModel slept;
  slept.SetActive(0, true, 0);
  EXPECT_FALSE(slept.Advance(10000 + HomeMascotModel::kMissedMs + 1, Motion("b"), 0));
  EXPECT_EQ(slept.Idle(), AiDotIdle::None);
  EXPECT_TRUE(slept.MsUntilNext(10000 + HomeMascotModel::kMissedMs + 1).has_value());
}

TEST(HomeMascotModelTest, DifferentRollsPlayDifferentActions) {
  std::set<AiDotIdle> seen;
  for (uint32_t roll = 0; roll < 24; ++roll) {
    HomeMascotModel model;
    model.Tap(0, Motion("d"), roll);
    model.Advance(AiDotModel::kPokeCalmMs + AiDotModel::kIdleTailMs, Motion("d"), 0);
    seen.insert(model.Idle());
  }
  EXPECT_GT(seen.size(), 3u);
  EXPECT_EQ(seen.count(AiDotIdle::Blink), 0u) << "the plain look has no eyes to blink";
}

TEST(AiDotActionLengthTest, EveryActionIsAboutThirtyPercentLongerThanBefore) {
  // Kenneth 2026-11-09: "动作再长一点点" (the values before were 1200, 500, 2000, … and the RCSS seconds follow: the
  // keyframes test in ai_dot_model_test ties each model length to its animation).
  EXPECT_EQ(AiDotModel::kSwayMs, 1560);
  EXPECT_EQ(AiDotModel::kBlinkMs, 650);
  EXPECT_EQ(AiDotModel::kLookMs, 2600);
  EXPECT_EQ(AiDotModel::kTalkMs, 2184);
  EXPECT_EQ(AiDotModel::kShyMs, 2080);
  EXPECT_EQ(AiDotModel::kWaveMs, 2080);
  EXPECT_EQ(AiDotModel::kWaveCalmMs, 2860);
  EXPECT_EQ(AiDotModel::kListenMs, 3120);
  EXPECT_EQ(AiDotModel::kThinkMs, 3120);
  EXPECT_EQ(AiDotModel::kFiveMs, 1950);
  EXPECT_EQ(AiDotModel::kHappyMs, 2340);
  EXPECT_EQ(AiDotModel::kPrivateMs, 2600);
  EXPECT_EQ(AiDotModel::kSleepMs, 5200);
  EXPECT_EQ(AiDotModel::kPokeMs, 780);
  EXPECT_EQ(AiDotModel::kPokeCalmMs, 585);
  EXPECT_EQ(AiDotModel::kPopMs, 910);
  EXPECT_EQ(AiDotModel::kFloatMs, 3250);
  EXPECT_EQ(AiDotModel::kIdleMinMs, 3000) << "the pause between actions is unchanged";
  EXPECT_EQ(AiDotModel::kIdleMaxMs, 6000);
  EXPECT_EQ(AiDotModel::kSleepAfterMs, 120000);
}

TEST(MascotFigureTest, EveryLayerShipsAndTheShellDrawsTheFigureFromThePack) {
  for (const MascotPackLook& look : BuiltInMascotPack().looks) {
    for (const MascotPackLayer& layer : look.layers) {
      EXPECT_TRUE(std::ifstream(std::string(PP_BROWSER_ASSETS_DIR) + "/icons/mascot/" + layer.src).good())
          << look.id << ": " << layer.src;
      EXPECT_FALSE(layer.src.empty()) << look.id;
    }
    const std::string rml = MascotFigureRml(look.id);
    EXPECT_NE(rml.find("ai-dot-figure"), std::string::npos);
    EXPECT_NE(rml.find("ai-dot-back"), std::string::npos);
    if (!look.icon.empty()) {
      EXPECT_TRUE(std::ifstream(std::string(PP_BROWSER_ASSETS_DIR) + "/icons/mascot/" + look.icon).good()) << look.icon;
    }
  }
  // Grouped layers (the hat's tail and body) sit in one ai-dot-hat box, the tail first.
  EXPECT_NE(
      MascotFigureRml("h").find("<div class=\"ai-dot-layer ai-dot-hat\"><svg class=\"ai-dot-layer ai-dot-hat-tail\""),
      std::string::npos);
  // The shell's dot carries no per-look markup any more: ShellAiDot puts the look's figure and classes in.
  const std::string shell = ReadAsset("samples/window_shell.rml");
  ASSERT_NE(shell.find("id=\"shell-ai-dot\""), std::string::npos);
  EXPECT_EQ(shell.find("ai-dot-layer"), std::string::npos);
  EXPECT_EQ(shell.find("ai_dot_look"), std::string::npos);
  EXPECT_EQ(shell.find("icons/mascot/"), std::string::npos);
}

// The built-in pack must draw and move every look exactly as the hard-coded looks did. The golden file was written by
// the code before the pack (src/gui/tests/data/mascot_builtin_golden.txt, sections "[name]" then their lines).
std::map<std::string, std::string> Golden() {
  std::ifstream in(std::string(PP_SOURCE_DIR) + "/src/gui/tests/data/mascot_builtin_golden.txt");
  std::map<std::string, std::string> sections;
  std::string line;
  std::string current;
  while (std::getline(in, line)) {
    if (line.size() > 2 && line.front() == '[' && line.back() == ']') {
      current = line.substr(1, line.size() - 2);
      sections[current];
      continue;
    }
    sections[current] += line + "\n";
  }
  return sections;
}

const char* const kGoldenPrefs[] = {"auto", "a", "b",  "c", "d",    "e",     "f", "g", "h",  "i",
                                    "z",    "",  "ab", "A", "Auto", "auto ", "0", "-", "b ", "xmas"};

TEST(MascotPackGoldenTest, EveryLookDrawsAsBefore) {
  const auto golden = Golden();
  ASSERT_FALSE(golden.empty());
  const std::regex layer(R"re(<svg class="ai-dot-layer ?([^"]*)" src="\.\./icons/mascot/([^"]+)")re");
  for (const char* look : {"a", "b", "c", "d", "e", "f", "g", "h"}) {
    const std::string l = look;
    EXPECT_EQ(MascotFigureRml(look) + "\n", golden.at("figure " + l)) << look;
    EXPECT_EQ(ShellHomeMascot::MascotRml(look) + "\n", golden.at("home " + l)) << look;
    EXPECT_EQ(ShellHomeMascot::MascotRml(look, true) + "\n", golden.at("home-scene " + l)) << look;
    EXPECT_EQ(ShellHomeMascot::MascotRml(look, true, true) + "\n", golden.at("home-squeezed " + l)) << look;
    // The shell's dot (ShellAiDot mounts MascotFigureRml): the layers window_shell.rml showed for the look, in order...
    std::string layers;
    const std::string figure = MascotFigureRml(look);
    for (auto it = std::sregex_iterator(figure.begin(), figure.end(), layer); it != std::sregex_iterator(); ++it) {
      layers += std::string((*it)[1]) + "|" + std::string((*it)[2]) + "\n";
    }
    EXPECT_EQ(layers, golden.at("shell-layers " + l)) << look;
    // ...and the classes its data-class bindings put on the dot.
    std::string classes;
    std::istringstream words(LookOrDefault(look).classes);
    for (std::string word; words >> word;) {
      classes += word + "\n";
    }
    EXPECT_EQ(classes, golden.at("shell-classes " + l)) << look;
  }
  EXPECT_EQ(ShellHomeMascot::ActBackRml("h") + "\n", golden.at("act-back"));
  EXPECT_EQ(ShellHomeMascot::ActFrontRml() + "\n", golden.at("act-front"));
  EXPECT_EQ(ShellHomeMascot::CapRml() + "\n", golden.at("cap"));
}

TEST(MascotPackGoldenTest, EveryLookMovesAsBefore) {
  const auto golden = Golden();
  for (const char* look : {"a", "b", "c", "d", "e", "f", "g", "h"}) {
    const std::string l = look;
    std::string idle;
    for (const AiDotIdle action : Motion(look).idle) {
      idle += std::string(AiDotModel::IdleName(action)) + "\n";
    }
    EXPECT_EQ(idle, golden.at("idle " + l)) << look;
    std::string lengths;
    for (int i = 0; i <= static_cast<int>(AiDotIdle::Float); ++i) {
      const auto action = static_cast<AiDotIdle>(i);
      lengths += std::string(AiDotModel::IdleName(action)) + "=" +
                 std::to_string(AiDotModel::IdleLengthMs(action, Motion(look).tempo)) + "\n";
    }
    EXPECT_EQ(lengths, golden.at("lengths " + l)) << look;
  }
}

TEST(MascotPackGoldenTest, EveryPrefResolvesAsBeforeOnEveryDayOfThreeYears) {
  const auto golden = Golden();
  static constexpr int kDays[12] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  for (const char* pref : kGoldenPrefs) {
    std::string days;
    for (int year = 2026; year <= 2028; ++year) {
      for (int month = 1; month <= 12; ++month) {
        const int count = month == 2 && year % 4 != 0 ? 28 : kDays[month - 1];
        for (int day = 1; day <= count; ++day) {
          days += ResolveLook(pref, year, month, day);
        }
        days += "\n";
      }
    }
    EXPECT_EQ(days, golden.at("resolve '" + std::string(pref) + "'")) << "'" << pref << "'";
  }
  std::string prefs;
  for (const char* pref : kGoldenPrefs) {
    prefs += "'" + std::string(pref) + "'=" + (IsLookPref(pref) ? "1" : "0") + "\n";
  }
  EXPECT_EQ(prefs, golden.at("is-look-pref"));
}

TEST(MascotPackGoldenTest, ThePreferencesFileKeepsAutoAndTheEverydayLooksAsBeforeAndNowAnyLookId) {
  // ConfigJson (foundation, below the gui) keeps its own check of the stored value. Step P2 widened it (a format
  // addition, release-compatibility INVENTORY S6): auto and the everyday looks a-g stay as before; any other id of the
  // form [a-z0-9-]{1,32} is now kept too (a downloaded look's: the pack loads after the prefs); anything else is auto.
  const auto golden = Golden();
  const auto stored_as = [](const std::string& pref) {
    pp::common::Object object;
    object.set("ai_dot_look", pref);
    ProfilePreferences prefs;
    prefs.ai_dot_look = "zzz";
    ProfilePrefsFromObject(object, prefs);
    return prefs.ai_dot_look;
  };
  for (const char* pref : kGoldenPrefs) {
    const std::string line = "'" + std::string(pref) + "'=" + stored_as(pref) + "\n";
    if (IsLookPref(pref)) {
      EXPECT_NE(golden.at("config-json").find(line), std::string::npos) << "as before: " << line;
    }
    EXPECT_EQ(stored_as(pref), IsStorableLookPref(pref) ? std::string(pref) : std::string("auto"))
        << "'" << pref << "'";
  }
  for (const MascotPackLook& look : BuiltInMascotPack().looks) {
    EXPECT_EQ(stored_as(look.id), look.id) << look.id;
  }
  EXPECT_EQ(stored_as("h"), "h") << "kept; it draws auto's look (not pickable)";
  EXPECT_EQ(ResolveLook("h", 2026, 11, 10), "b");
}

TEST(MascotPackGoldenTest, TheSettingsPickerListsThePickableLooksAsBefore) {
  const auto golden = Golden();
  // "Auto" stays a fixed button in the markup; the looks after it come from the pack (ai_look_options).
  const std::string settings = ReadAsset("views/settings_section_appearance.rml");
  std::string rows;
  const std::regex fixed(
      R"re(data-event-click="set_ai_dot_look\('([a-z]+)'\)">\s*<span class="ai-look-art[^"]*"><svg src="([^"]+)"></svg></span>\s*<span class="ai-look-name">\{\{i18n:([a-z_.]+)\}\}</span>)re");
  for (auto it = std::sregex_iterator(settings.begin(), settings.end(), fixed); it != std::sregex_iterator(); ++it) {
    rows += std::string((*it)[1]) + "|" + std::string((*it)[2]) + "|" + std::string((*it)[3]) + "\n";
  }
  EXPECT_EQ(rows, "auto|../icons/v2/sparkle.svg|settings.ai_dot.look_auto\n") << "only Auto is written out";
  EXPECT_NE(settings.find("data-for=\"look : ai_look_options\""), std::string::npos);
  std::vector<std::string> keys;
  for (const SettingsController::AiLookOption& option : SettingsController::AiLookOptions()) {
    const MascotPackLook* look = FindLook(option.id.c_str());
    ASSERT_NE(look, nullptr) << option.id;
    EXPECT_TRUE(IsPickable(*look));
    EXPECT_EQ(std::string(option.name.c_str()), Tr(look->name_key)) << option.id;
    rows += std::string(option.id.c_str()) + "|" + option.icon.c_str() + "|" + look->name_key + "\n";
  }
  EXPECT_EQ(rows, golden.at("settings"));
}

TEST(HomeMarkupTest, TheLogoStartsAsTheStaticIconAndTheMascotIsTheDotsFigure) {
  const std::string home = ReadAsset("views/home.rml");
  EXPECT_NE(home.find("<div class=\"home-logo\" id=\"home-logo\"><img src=\"../branding/app-icon.png\""),
            std::string::npos)
      << "off (and before the mascot mounts) it is the static icon";
  EXPECT_NE(ShellHomeMascot::StaticRml(), nullptr);
  EXPECT_NE(std::string(ShellHomeMascot::StaticRml()).find("app-icon.png"), std::string::npos);
  const std::string two_eyes = ShellHomeMascot::MascotRml("b");
  EXPECT_NE(two_eyes.find("id=\"home-mascot\""), std::string::npos);
  EXPECT_NE(two_eyes.find("b-eyes-front.svg"), std::string::npos);
  EXPECT_EQ(two_eyes.find("ai-dot--calm"), std::string::npos);
  const std::string saturday = ShellHomeMascot::MascotRml("f");
  EXPECT_NE(saturday.find("f-eyes-front.svg"), std::string::npos);
  EXPECT_NE(saturday.find("f-cap.svg"), std::string::npos);
  EXPECT_NE(saturday.find("ai-dot--look-f"), std::string::npos);
  EXPECT_NE(ShellHomeMascot::MascotRml("e").find("e-glasses-front.svg"), std::string::npos);
  EXPECT_NE(ShellHomeMascot::MascotRml("g").find("g-mug.svg"), std::string::npos);
  const std::string plain = ShellHomeMascot::MascotRml("d");
  EXPECT_NE(plain.find("ai-dot--calm"), std::string::npos);
  EXPECT_NE(plain.find("ai-dot--plain"), std::string::npos);
}

TEST(HomeMarkupTest, ChristmasIsTheTwoEyedMascotInASantaHatAndItsSceneComesOnlyWhenAsked) {
  const std::string still = ShellHomeMascot::MascotRml("h");
  EXPECT_NE(still.find("b-eyes-front.svg"), std::string::npos) << "look B's artwork";
  // The hat is two images in one box: its tail behind its body (the tail swings on its own in the still scene).
  EXPECT_NE(still.find("<div class=\"ai-dot-layer ai-dot-hat\"><svg class=\"ai-dot-layer ai-dot-hat-tail\" "
                       "src=\"../icons/mascot/h-hat-tail.svg\"></svg><svg class=\"ai-dot-layer ai-dot-hat-body\" "
                       "src=\"../icons/mascot/h-hat-body.svg\"></svg></div>"),
            std::string::npos)
      << still;
  EXPECT_EQ(still.find("h-hat.svg"), std::string::npos) << "the whole-hat picture is only the parts' source";
  EXPECT_NE(still.find("ai-dot--look-h"), std::string::npos);
  for (const char* scene_part : {"home-mascot--live", "home-xmas-glow", "home-xmas-snow", "h-flake.svg", "h-snowcap"}) {
    EXPECT_EQ(still.find(scene_part), std::string::npos) << scene_part;
  }
  const std::string scene = ShellHomeMascot::MascotRml("h", true);
  EXPECT_NE(scene.find("home-mascot--live"), std::string::npos);
  EXPECT_LT(scene.find("home-xmas-glow"), scene.find("id=\"home-mascot\"")) << "the glow is behind the mascot";
  EXPECT_GT(scene.find("home-xmas-snow"), scene.find("id=\"home-mascot\"")) << "the snow in front of it";
  EXPECT_EQ(scene.find("h-snowcap"), std::string::npos) << "the snow cap is the composer's, not the logo's";
  const std::string cap = ShellHomeMascot::CapRml();
  for (const SnowCapPicture* picture : {&ShellHomeMascot::kCapPhone, &ShellHomeMascot::kCapWide}) {
    EXPECT_NE(cap.find(std::string("<img class=\"") + picture->css_class + "\" src=\"../icons/mascot/" + picture->file),
              std::string::npos)
        << picture->file;
    EXPECT_TRUE(std::ifstream(std::string(PP_BROWSER_ASSETS_DIR) + "/icons/mascot/" + picture->file).good())
        << picture->file;
  }
  EXPECT_EQ(cap.find(".svg"), std::string::npos) << "pictures, not drawings";
  EXPECT_EQ(cap.find("h-cap-"), std::string::npos) << "one whole image, not pieces";
  size_t flakes = 0;
  for (size_t at = scene.find("h-flake.svg"); at != std::string::npos; at = scene.find("h-flake.svg", at + 1)) {
    ++flakes;
  }
  EXPECT_EQ(flakes, 9u) << "about nine flakes";
  EXPECT_EQ(ShellHomeMascot::MascotRml("b", true).find("home-xmas"), std::string::npos) << "only Christmas has a scene";
  EXPECT_NE(ReadAsset("themes/components.rcss").find(".home-xmas-flake-9 {"), std::string::npos)
      << "every flake has its place and timing";
}

// The DOM side, over the real stylesheets.
class NullRender : public ui::RenderInterface {
public:
  ui::CompiledGeometryHandle CompileGeometry(ui::Span<const ui::Vertex>, ui::Span<const int>) override { return 1; }
  void RenderGeometry(ui::CompiledGeometryHandle, ui::Vector2f, ui::TextureHandle) override {}
  void ReleaseGeometry(ui::CompiledGeometryHandle) override {}
  ui::TextureHandle LoadTexture(ui::Vector2i& dimensions, const ui::String& source) override {
    loaded.push_back(source);
    dimensions = {64, 64};
    return 2;
  }
  ui::TextureHandle GenerateTexture(ui::Span<const ui::byte>, ui::Vector2i) override { return 1; }
  void ReleaseTexture(ui::TextureHandle) override {}
  void EnableScissorRegion(bool) override {}
  void SetScissorRegion(ui::Rectanglei) override {}

  /** The files the engine decoded (it loads a file only when an element using it is laid out or drawn). */
  std::vector<std::string> loaded;
};

class FakeClock : public ui::SystemInterface {
public:
  double GetElapsedTime() override { return now; }
  double now = 100.0;
};

class ShellHomeMascotTest : public testing::Test {
protected:
  void SetUp() override {
    ui::SetRenderInterface(&render);
    ui::SetSystemInterface(&clock);
    initialized = ui::Initialise();
    ASSERT_TRUE(initialized);
    context = ui::CreateContext("home-mascot-test", {400, 800});
    ASSERT_NE(context, nullptr);
    const std::string rml =
        "<rml><head><link type=\"text/rcss\" href=\"components.rcss\"/></head><body>"
        "<div id=\"outer\" class=\"shell-layer-compact\"><div class=\"home-landing--minimal\">"
        "<div class=\"home-logo\" id=\"home-logo\">" +
        std::string(ShellHomeMascot::StaticRml()) +
        "</div><div class=\"home-composer-mount\" id=\"home-composer-mount\"></div></div></div></body></rml>";
    document =
        context->LoadDocumentFromMemory(rml, std::string(PP_BROWSER_ASSETS_DIR) + "/themes/home_mascot_test.rml");
    ASSERT_NE(document, nullptr);
    document->Show();
    context->Update();
  }
  void TearDown() override {
    if (context) {
      ui::RemoveContext("home-mascot-test");
    }
    if (initialized) {
      ui::Shutdown();
    }
    ui::SetSystemInterface(nullptr);
    ui::SetRenderInterface(nullptr);
  }

  NullRender render;
  FakeClock clock;
  bool initialized = false;
  ui::Context* context = nullptr;
  ui::ElementDocument* document = nullptr;
};

TEST_F(ShellHomeMascotTest, OnItReplacesTheIconWithTodaysFigureAndOffBringsTheIconBack) {
  ShellHomeMascot mascot;
  mascot.SetDateForTest(2026, 11, 10); // a Tuesday: b
  mascot.Update(context);
  ui::Element* logo = document->GetElementById("home-logo");
  ASSERT_NE(logo, nullptr);
  ui::Element* figure = document->GetElementById("home-mascot");
  ASSERT_NE(figure, nullptr) << "the mascot is mounted";
  EXPECT_TRUE(logo->IsClassSet("home-logo--mascot"));
  EXPECT_TRUE(figure->IsClassSet("ai-dot"));
  EXPECT_NE(logo->GetInnerRML().find("b-eyes-front.svg"), std::string::npos);
  EXPECT_FALSE(mascot.MsUntilNext().has_value()) << "nothing animates until a tap";

  mascot.SetAnimated(false);
  mascot.Update(context);
  EXPECT_EQ(document->GetElementById("home-mascot"), nullptr);
  EXPECT_FALSE(logo->IsClassSet("home-logo--mascot"));
  EXPECT_NE(logo->GetInnerRML().find("app-icon.png"), std::string::npos) << "off: the static icon";
  EXPECT_FALSE(mascot.MsUntilNext().has_value());
}

TEST_F(ShellHomeMascotTest, TheSwitchTakesEffectAtOnceBothWays) {
  ShellHomeMascot mascot;
  mascot.SetDateForTest(2026, 11, 10);
  mascot.Update(context);
  ui::Element* logo = document->GetElementById("home-logo");
  ASSERT_NE(document->GetElementById("home-mascot"), nullptr);
  for (int round = 0; round < 2; ++round) {
    mascot.SetAnimated(false);
    mascot.Update(context);
    EXPECT_EQ(document->GetElementById("home-mascot"), nullptr) << "off: the plain icon, no eyes";
    EXPECT_NE(logo->GetInnerRML().find("../branding/app-icon.png"), std::string::npos);
    mascot.SetAnimated(true);
    mascot.Update(context);
    EXPECT_NE(document->GetElementById("home-mascot"), nullptr) << "on: the mascot is back";
    EXPECT_EQ(logo->GetInnerRML().find("app-icon.png"), std::string::npos);
  }
  EXPECT_TRUE(std::ifstream(std::string(PP_BROWSER_ASSETS_DIR) + "/branding/app-icon.png").good())
      << "the static icon the markup points at ships in assets/";
}

TEST(ShellHostChromeTest, TheHomeLogoSwitchIsAChangeTheShellMustApply) {
  ShellHost::ChromePrefs before;
  ShellHost::ChromePrefs after = before;
  EXPECT_FALSE(ShellHost::NeedsApply(after, &before));
  after.home_animated_logo = !before.home_animated_logo;
  EXPECT_TRUE(ShellHost::NeedsApply(after, &before)) << "this was the bug: the switch never reached the shell";
  after = before;
  after.ai_dot_look = "g";
  EXPECT_TRUE(ShellHost::NeedsApply(after, &before));
  EXPECT_TRUE(ShellHost::NeedsApply(before, nullptr));
}

TEST_F(ShellHomeMascotTest, ItMovesByItselfOnlyWhileActiveAndNeverWhenOff) {
  // The phone's minimal Home shows the logo (the fixture); anywhere else .home-logo is display: none and it stays still.
  ShellHomeMascot mascot;
  mascot.SetDateForTest(2026, 11, 10);
  mascot.Update(context);
  EXPECT_FALSE(mascot.MsUntilNext().has_value()) << "not active: still";
  mascot.SetActive(true);
  context->Update();
  mascot.Update(context);
  const auto wait = mascot.MsUntilNext();
  ASSERT_TRUE(wait.has_value());
  EXPECT_GE(*wait, HomeMascotModel::kIdleMinMs - 100);
  EXPECT_LE(*wait, HomeMascotModel::kIdleMaxMs);
  mascot.SetActive(false);
  mascot.Update(context);
  EXPECT_FALSE(mascot.MsUntilNext().has_value()) << "a layer opened: nothing planned";
  mascot.SetActive(true);
  mascot.SetAnimated(false);
  mascot.Update(context);
  EXPECT_FALSE(mascot.MsUntilNext().has_value()) << "off: the static icon never moves";
}

TEST_F(ShellHomeMascotTest, TheLookFollowsThePrefAndTheDate) {
  ShellHomeMascot mascot;
  mascot.SetDateForTest(2026, 11, 9); // Monday: a
  mascot.SetLookPref("auto");
  mascot.Update(context);
  ui::Element* logo = document->GetElementById("home-logo");
  EXPECT_NE(logo->GetInnerRML().find("a-eyes-front.svg"), std::string::npos);
  mascot.SetDateForTest(2026, 11, 11); // Wednesday: c
  mascot.Update(context);
  EXPECT_NE(logo->GetInnerRML().find("c-eyes-front.svg"), std::string::npos) << "auto: the day turned over";
  mascot.SetLookPref("d");
  mascot.Update(context);
  EXPECT_NE(logo->GetInnerRML().find("d-line-1.svg"), std::string::npos) << "a picked look wins";
  mascot.SetDateForTest(2026, 11, 12);
  mascot.SetLookPref("b");
  mascot.Update(context);
  EXPECT_NE(logo->GetInnerRML().find("b-eyes-front.svg"), std::string::npos);
}

TEST_F(ShellHomeMascotTest, ATapPlaysAnActionAndIsTakenByTheLogoAlone) {
  ShellHomeMascot mascot;
  mascot.SetDateForTest(2026, 11, 10);
  mascot.Update(context);
  ui::Element* outer = document->GetElementById("outer");
  struct Spy : ui::EventListener {
    void ProcessEvent(ui::Event&) override { ++clicks; }
    int clicks = 0;
  } spy;
  outer->AddEventListener(ui::EventId::Click, &spy); // the home page, the drawer's gestures: must not see the tap
  ui::Element* logo = document->GetElementById("home-logo");
  logo->DispatchEvent(ui::EventId::Click, {});
  EXPECT_EQ(spy.clicks, 0) << "the tap stops at the logo: no drawer, no ask panel";
  EXPECT_TRUE(document->GetElementById("home-mascot")->IsClassSet("ai-dot--poke")) << "it pokes first";
  EXPECT_TRUE(mascot.MsUntilNext().has_value()) << "one frame is asked for when the action ends";
  outer->RemoveEventListener(ui::EventId::Click, &spy);
}

TEST_F(ShellHomeMascotTest, ATapOnTheStaticIconDoesNothing) {
  ShellHomeMascot mascot;
  mascot.SetAnimated(false);
  mascot.Update(context);
  document->GetElementById("home-logo")->DispatchEvent(ui::EventId::Click, {});
  EXPECT_FALSE(mascot.MsUntilNext().has_value());
}

// The floating dot (window_shell.rml's #shell-ai-dot): ShellAiDot puts the look's figure and classes in from the pack and
// swaps them when the look changes, leaving the classes its bindings own alone; the Christmas hat rocks only in its Sway.
TEST_F(ShellHomeMascotTest, TheFloatingDotDrawsThePacksLookAndSwapsItWhenTheLookChanges) {
  const std::string rml =
      "<rml><head><link type=\"text/rcss\" href=\"components.rcss\"/></head><body>"
      "<div id=\"shell-ai-dot-mount\" class=\"shell-ai-dot-mount\"><div id=\"shell-ai-dot\" class=\"ai-dot "
      "ai-dot--shown\"></div></div></body></rml>";
  ui::Context* dot_context = ui::CreateContext("floating-dot-test", {400, 800});
  ASSERT_NE(dot_context, nullptr);
  ui::ElementDocument* dot_document =
      dot_context->LoadDocumentFromMemory(rml, std::string(PP_BROWSER_ASSETS_DIR) + "/themes/floating_dot_test.rml");
  ASSERT_NE(dot_document, nullptr);
  dot_document->Show();
  dot_context->Update();
  // The layers drawn (class|src), and the ones MascotFigureRml writes for a look, sorted (the element walk is not in
  // document order; where each one sits is checked through the selectors below and the golden figure).
  const auto drawn = [](ui::Element* dot) {
    ui::ElementList svgs;
    dot->GetElementsByTagName(svgs, "svg");
    std::vector<std::string> out;
    for (ui::Element* svg : svgs) {
      out.push_back(svg->GetAttribute<ui::String>("class", "") + "|" + svg->GetAttribute<ui::String>("src", ""));
    }
    std::sort(out.begin(), out.end());
    return out;
  };
  const auto written = [](const char* look) {
    const std::string rml = MascotFigureRml(look);
    const std::regex svg(R"re(<svg class="([^"]*)" src="([^"]*)")re");
    std::vector<std::string> out;
    for (auto it = std::sregex_iterator(rml.begin(), rml.end(), svg); it != std::sregex_iterator(); ++it) {
      out.push_back(std::string((*it)[1]) + "|" + std::string((*it)[2]));
    }
    std::sort(out.begin(), out.end());
    return out;
  };
  ShellState state;
  state.ai_dot_look = "h";
  {
    ShellAiDot shell_dot(state);
    shell_dot.Update(dot_context, AiDotScene{});
    ui::Element* dot = dot_document->GetElementById("shell-ai-dot");
    ASSERT_NE(dot, nullptr);
    EXPECT_EQ(drawn(dot), written("h"));
    EXPECT_FALSE(written("h").empty());
    EXPECT_NE(dot->QuerySelector(".ai-dot-figure > .ai-dot-part.ai-dot-front > .ai-dot-hat > .ai-dot-hat-tail"),
              nullptr);
    EXPECT_TRUE(dot->IsClassSet("ai-dot--look-h"));
    EXPECT_TRUE(dot->IsClassSet("ai-dot--shown")) << "the bound classes stay";
    const auto animations = [](ui::Element* element) {
      std::string names;
      if (const ui::AnimationList* list = element->GetComputedValues().animation()) {
        for (const ui::Animation& animation : *list) {
          names += (names.empty() ? "" : ",") + animation.name;
        }
      }
      return names;
    };
    dot->SetClass("ai-dot--blink", true);
    dot_context->Update();
    ui::Element* hat = dot->QuerySelector(".ai-dot-hat");
    ASSERT_NE(hat, nullptr);
    EXPECT_EQ(animations(hat), "") << "the dot's hat holds still while it blinks";
    dot->SetClass("ai-dot--blink", false);
    dot->SetClass("ai-dot--sway", true);
    dot_context->Update();
    EXPECT_EQ(animations(hat), "ai-dot-hat-sway-h") << "and rocks during its Sway";
    EXPECT_EQ(animations(dot->QuerySelector(".ai-dot-hat-tail")), "ai-dot-hat-tail-h");
    dot->SetClass("ai-dot--sway", false);

    state.ai_dot_look = "d";
    shell_dot.Update(dot_context, AiDotScene{});
    EXPECT_EQ(drawn(dot), written("d"));
    EXPECT_NE(dot->QuerySelector(".ai-dot-figure > .ai-dot-part.ai-dot-front > .ai-dot-line-1"), nullptr);
    EXPECT_NE(dot->QuerySelector(".ai-dot-figure > .ai-dot-spark"), nullptr);
    EXPECT_FALSE(dot->IsClassSet("ai-dot--look-h")) << "the last look's classes go";
    EXPECT_TRUE(dot->IsClassSet("ai-dot--calm"));
    EXPECT_TRUE(dot->IsClassSet("ai-dot--plain"));
    EXPECT_TRUE(dot->IsClassSet("ai-dot--shown"));

    state.ai_dot_look = "b";
    shell_dot.Update(dot_context, AiDotScene{});
    EXPECT_EQ(drawn(dot), written("b"));
    EXPECT_FALSE(dot->IsClassSet("ai-dot--calm"));
    EXPECT_FALSE(dot->IsClassSet("ai-dot--plain"));
    ui::RemoveContext("floating-dot-test"); // while the dot's listener is still alive (it hears the elements go)
  }
}

// The Christmas scene (DEV/PLAN-mascot-look-packs.md P0): on the Home on screen the glow, nine flakes and the snow cap
// are in the logo and the mascot loops its blink and wiggle; off screen all of it is gone from the DOM and the context
// asks for no frames.
TEST_F(ShellHomeMascotTest, ChristmasOnTheHomeOnScreenSnowsAndBlinksAndLeavingTakesItAllAway) {
  ShellHomeMascot mascot;
  mascot.SetDateForTest(2026, 12, 21);
  mascot.SetOnScreen(true);
  mascot.Update(context);
  ui::Element* logo = document->GetElementById("home-logo");
  ui::Element* figure = document->GetElementById("home-mascot");
  ASSERT_NE(figure, nullptr);
  EXPECT_NE(logo->GetInnerRML().find("h-hat-body.svg"), std::string::npos) << "the hat";
  EXPECT_TRUE(logo->IsClassSet("home-logo--xmas"));
  EXPECT_TRUE(figure->IsClassSet("home-mascot--live"));
  ui::ElementList flakes;
  document->GetElementsByClassName(flakes, "home-xmas-flake");
  EXPECT_EQ(flakes.size(), 9u);
  ui::ElementList glow;
  document->GetElementsByClassName(glow, "home-xmas-glow");
  EXPECT_EQ(glow.size(), 1u);
  ui::ElementList cap;
  document->GetElementsByClassName(cap, "home-xmas-cap");
  EXPECT_EQ(cap.size(), 1u);
  EXPECT_FALSE(mascot.MsUntilNext().has_value()) << "no timed action: the scene's own keyframes run";
  context->Update();
  EXPECT_EQ(context->GetNextUpdateDelay(), 0.0) << "snowing: the context draws every frame";

  // No random action on the Christmas look; nothing plays until a tap.
  EXPECT_FALSE(mascot.ActPlaying());
  EXPECT_FALSE(document->GetElementById("home-mascot")->IsClassSet("ai-dot--poke"));

  // Another tab, a sheet or the background: the scene leaves the DOM; the hat stays on.
  mascot.SetOnScreen(false);
  mascot.Update(context);
  flakes.clear();
  document->GetElementsByClassName(flakes, "home-xmas-flake");
  EXPECT_TRUE(flakes.empty()) << "removed, not hidden";
  glow.clear();
  document->GetElementsByClassName(glow, "home-xmas-glow");
  EXPECT_TRUE(glow.empty());
  cap.clear();
  document->GetElementsByClassName(cap, "home-xmas-cap");
  EXPECT_TRUE(cap.empty());
  EXPECT_FALSE(logo->IsClassSet("home-logo--xmas"));
  ASSERT_NE(document->GetElementById("home-mascot"), nullptr);
  EXPECT_FALSE(document->GetElementById("home-mascot")->IsClassSet("home-mascot--live")) << "no animation class";
  EXPECT_NE(logo->GetInnerRML().find("h-hat-body.svg"), std::string::npos);
  context->Update();
  context->Update();
  EXPECT_TRUE(std::isinf(context->GetNextUpdateDelay())) << "nothing animates: no frames are asked for";
  mascot.Update(context);
  EXPECT_FALSE(mascot.MsUntilNext().has_value()) << "and no action is planned either";

  // Back on the Home: the scene starts again from the still picture.
  mascot.SetOnScreen(true);
  mascot.Update(context);
  flakes.clear();
  document->GetElementsByClassName(flakes, "home-xmas-flake");
  EXPECT_EQ(flakes.size(), 9u);
}

// The fixture's page has no height of its own, so its flex column squeezes the logo to nothing; on the app's page it
// keeps its height unless the keyboard takes the room. These tests keep it unless a test takes it away.
void GivePageHeight(ui::ElementDocument* document) {
  document->GetElementById("home-logo")->SetProperty("flex-shrink", "0");
}

int CountClass(ui::ElementDocument* document, const char* name) {
  ui::ElementList found;
  document->GetElementsByClassName(found, name);
  return static_cast<int>(found.size());
}

std::string TransformOf(ui::Element* element) {
  const ui::Property* transform = element->GetProperty("transform");
  return transform ? transform->ToString() : std::string();
}

// The painted reindeer's moving pieces (gen_xmas_act.py): each part's swing and each reindeer's bob.
std::vector<ui::Element*> ReindeerMovers(ui::ElementDocument* document) {
  std::vector<ui::Element*> movers;
  for (const char* name : {"xmas-reindeer-head", "xmas-reindeer-hind", "xmas-reindeer-front", "xmas-reindeer-bob"}) {
    ui::ElementList found;
    document->GetElementsByClassName(found, name);
    movers.insert(movers.end(), found.begin(), found.end());
  }
  return movers;
}

// The sleigh act (phase 2): a tap plays it once; it never starts by itself; taps while it plays are ignored; it ends
// on the still scene and can be played again.
TEST_F(ShellHomeMascotTest, ChristmasTapPlaysTheSleighActOnceAndItEndsOnTheStillScene) {
  GivePageHeight(document);
  context->Update();
  ShellHomeMascot mascot;
  mascot.SetDateForTest(2026, 12, 21);
  mascot.SetNowForTest(1000);
  mascot.SetOnScreen(true);
  for (int i = 0; i < 3; ++i) {
    context->Update();
    mascot.Update(context);
  }
  ui::Element* logo = document->GetElementById("home-logo");
  EXPECT_FALSE(mascot.ActPlaying()) << "no autoplay on opening the AI Home";
  EXPECT_EQ(CountClass(document, "home-xmas-act"), 0);
  EXPECT_EQ(CountClass(document, "xmas-reindeer-part"), 0) << "no reindeer, so nothing of theirs animates";
  EXPECT_FALSE(logo->IsClassSet("home-logo--act"));

  logo->DispatchEvent(ui::EventId::Click, {});
  EXPECT_TRUE(mascot.ActPlaying());
  EXPECT_TRUE(logo->IsClassSet("home-logo--act"));
  EXPECT_EQ(CountClass(document, "home-xmas-act"), 2) << "the stage behind the mascot and the one in front";
  EXPECT_EQ(CountClass(document, "xmas-reindeer"), 2);
  for (const char* part : {"xmas-reindeer-head", "xmas-reindeer-hind", "xmas-reindeer-front", "xmas-reindeer-body"}) {
    EXPECT_EQ(CountClass(document, part), 2) << part;
  }
  EXPECT_EQ(CountClass(document, "xmas-reindeer-part"), 8) << "four painted parts each";
  for (const char* old : {"xmas-deer", "xmas-deer-body", "xmas-deer-head", "xmas-deer-tail", "xmas-deer-shadow",
                          "xmas-bone", "xmas-thigh-hind", "xmas-thigh-front", "xmas-shin-hind", "xmas-shin-front"}) {
    EXPECT_EQ(CountClass(document, old), 0) << "the old reindeer's pieces are gone: " << old;
  }
  EXPECT_EQ(CountClass(document, "xmas-rider"), 1);
  EXPECT_EQ(CountClass(document, "xmas-gift"), 7);
  EXPECT_EQ(CountClass(document, "home-xmas-flake"), 9) << "the snow keeps falling";
  ASSERT_NE(document->GetElementById("home-mascot"), nullptr);
  EXPECT_TRUE(document->GetElementById("home-mascot")->IsClassSet("home-mascot--live"));
  ui::ElementList backs;
  document->GetElementsByClassName(backs, "home-xmas-act--back");
  ASSERT_EQ(backs.size(), 1u);
  EXPECT_EQ(backs[0]->GetNextSibling(), document->GetElementById("home-mascot")) << "the team is behind the mascot";
  EXPECT_TRUE(backs[0]->IsClassSet("home-xmas-act--run")) << "the hooves throw snow";
  EXPECT_EQ(logo->GetLastChild()->IsClassSet("home-xmas-act--front"), true) << "the gifts are over the snow cap";
  const auto next = mascot.MsUntilNext();
  ASSERT_TRUE(next.has_value());
  EXPECT_EQ(*next, ShellHomeMascot::kRunUntilMs);
  context->Update();
  EXPECT_EQ(context->GetNextUpdateDelay(), 0.0) << "playing: the context draws every frame";

  // The keyframes parse and run (RmlUi advances at most 0.1 s per update): 3 s in, the rider is in the sleigh, the team
  // is on its way in, and the logo's mascot is gone (it vanished; it comes back leaping from the sleigh).
  for (int i = 0; i < 30; ++i) {
    clock.now += 0.1;
    context->Update();
  }
  ui::ElementList riders;
  document->GetElementsByClassName(riders, "xmas-rider");
  ASSERT_EQ(riders.size(), 1u);
  EXPECT_GT(riders[0]->GetProperty<float>("opacity"), 0.9f);
  EXPECT_LT(document->GetElementById("home-mascot")->GetProperty<float>("opacity"), 0.1f);
  ui::ElementList teams;
  document->GetElementsByClassName(teams, "xmas-team-x");
  ASSERT_EQ(teams.size(), 1u);
  EXPECT_NE(teams[0]->GetProperty("transform")->ToString().find("translateX"), std::string::npos);

  // A second tap while it plays changes nothing.
  logo->DispatchEvent(ui::EventId::Click, {});
  EXPECT_EQ(CountClass(document, "home-xmas-act"), 2);
  EXPECT_EQ(CountClass(document, "xmas-rider"), 1);

  // The reindeer leap all through the act (each part and each bob moves), the stretch where the sleigh waits included;
  // the hooves throw snow only while the sleigh comes in and while it leaves.
  const int64_t at[] = {3000, 7000, 13000, 17000, 18000};
  const bool runs[] = {true, false, true, false, false};
  for (int i = 0; i < 5; ++i) {
    for (int64_t t = 1000; t <= 1000 + at[i]; t += 500) { // frames keep coming while it plays
      mascot.SetNowForTest(t);
      mascot.Update(context);
    }
    ui::ElementList stages;
    document->GetElementsByClassName(stages, "home-xmas-act--back");
    ASSERT_EQ(stages.size(), 1u);
    EXPECT_EQ(stages[0]->IsClassSet("home-xmas-act--run"), runs[i]) << at[i];
    context->Update(); // the class change takes effect
    const std::vector<ui::Element*> movers = ReindeerMovers(document);
    ASSERT_EQ(movers.size(), 8u);
    std::vector<std::string> before;
    for (ui::Element* mover : movers) {
      before.push_back(TransformOf(mover));
    }
    // Two steps: a swing passes the same angle twice a period, so one pair of moments can match by chance.
    std::vector<std::string> mid;
    clock.now += 0.1;
    context->Update();
    for (ui::Element* mover : movers) {
      mid.push_back(TransformOf(mover));
    }
    clock.now += 0.1;
    context->Update();
    for (size_t m = 0; m < movers.size(); ++m) {
      EXPECT_FALSE(before[m].empty()) << at[i] << " " << movers[m]->GetClassNames();
      EXPECT_TRUE(mid[m] != before[m] || TransformOf(movers[m]) != mid[m])
          << at[i] << " " << movers[m]->GetClassNames() << " stays at " << before[m];
    }
  }

  // At its end: no act element or class is left, the still scene is.
  for (int64_t t = 19000; t < 1000 + ShellHomeMascot::kActMs + 500; t += 500) {
    mascot.SetNowForTest(t);
    mascot.Update(context);
  }
  EXPECT_FALSE(mascot.ActPlaying());
  EXPECT_EQ(CountClass(document, "home-xmas-act"), 0);
  EXPECT_EQ(CountClass(document, "xmas-rider"), 0);
  EXPECT_EQ(CountClass(document, "xmas-reindeer-part"), 0)
      << "the reindeer go with the act: nothing of theirs animates";
  EXPECT_FALSE(logo->IsClassSet("home-logo--act"));
  EXPECT_TRUE(logo->IsClassSet("home-logo--xmas"));
  EXPECT_EQ(CountClass(document, "home-xmas-flake"), 9);
  EXPECT_EQ(CountClass(document, "home-xmas-cap"), 1);
  EXPECT_FALSE(mascot.MsUntilNext().has_value());

  // Another tap plays it again.
  logo->DispatchEvent(ui::EventId::Click, {});
  EXPECT_TRUE(mascot.ActPlaying());
  EXPECT_EQ(CountClass(document, "home-xmas-act"), 2);
}

TEST_F(ShellHomeMascotTest, LeavingTheHomeMidActResetsItAndALaterTapReplays) {
  GivePageHeight(document);
  context->Update();
  ShellHomeMascot mascot;
  mascot.SetDateForTest(2026, 12, 22);
  mascot.SetNowForTest(5000);
  mascot.SetOnScreen(true);
  mascot.Update(context);
  ui::Element* logo = document->GetElementById("home-logo");
  logo->DispatchEvent(ui::EventId::Click, {});
  ASSERT_TRUE(mascot.ActPlaying());
  mascot.SetNowForTest(8000);
  mascot.Update(context);

  mascot.SetOnScreen(false); // another tab, a sheet, or the app sent to the background
  mascot.Update(context);
  EXPECT_FALSE(mascot.ActPlaying()) << "the playing flag is cleared";
  EXPECT_EQ(CountClass(document, "home-xmas-act"), 0);
  EXPECT_EQ(CountClass(document, "xmas-gift"), 0);
  EXPECT_FALSE(logo->IsClassSet("home-logo--act"));
  context->Update();
  context->Update();
  EXPECT_TRUE(std::isinf(context->GetNextUpdateDelay())) << "nothing animates off the Home";

  mascot.SetOnScreen(true);
  mascot.SetNowForTest(9000);
  mascot.Update(context);
  EXPECT_FALSE(mascot.ActPlaying()) << "back on the Home: the still scene, no replay by itself";
  EXPECT_EQ(CountClass(document, "home-xmas-act"), 0);
  EXPECT_EQ(CountClass(document, "home-xmas-flake"), 9);
  document->GetElementById("home-logo")->DispatchEvent(ui::EventId::Click, {});
  EXPECT_TRUE(mascot.ActPlaying()) << "a tap plays it again from the start";
  EXPECT_EQ(CountClass(document, "home-xmas-act"), 2);
}

TEST_F(ShellHomeMascotTest, AnActInterruptedByTheAppGoingAwayIsNotResumed) {
  GivePageHeight(document);
  context->Update();
  // A suspended app runs no Update: the first frame after a long gap stops the act instead of carrying on mid-way.
  ShellHomeMascot mascot;
  mascot.SetDateForTest(2026, 12, 23);
  mascot.SetNowForTest(1000);
  mascot.SetOnScreen(true);
  mascot.Update(context);
  document->GetElementById("home-logo")->DispatchEvent(ui::EventId::Click, {});
  ASSERT_TRUE(mascot.ActPlaying());
  mascot.SetNowForTest(3000); // a 2 s hitch on the main thread does not stop it
  mascot.Update(context);
  EXPECT_TRUE(mascot.ActPlaying());
  mascot.SetNowForTest(7000);
  mascot.Update(context);
  EXPECT_FALSE(mascot.ActPlaying());
  EXPECT_EQ(CountClass(document, "home-xmas-act"), 0);
  EXPECT_EQ(CountClass(document, "home-xmas-flake"), 9) << "the still scene is back";
}

// PP_DEBUG_MASCOT_ACT (a development aid): the act plays once, N ms after the Christmas scene is first on screen; on
// another look it never does.
TEST_F(ShellHomeMascotTest, TheDebugActPlaysOnceAfterItsDelayOnlyOnChristmas) {
  GivePageHeight(document);
  context->Update();
  ShellHomeMascot mascot;
  mascot.SetDateForTest(2026, 12, 21);
  mascot.SetDebugActDelayMs(3000);
  mascot.SetOnScreen(true);
  mascot.SetNowForTest(1000);
  mascot.Update(context); // the scene is on screen from here
  ASSERT_TRUE(mascot.MsUntilNext().has_value());
  EXPECT_EQ(*mascot.MsUntilNext(), 3000) << "a frame is asked for when it is due";
  mascot.SetNowForTest(3999);
  mascot.Update(context);
  EXPECT_FALSE(mascot.ActPlaying());
  mascot.SetNowForTest(4000);
  mascot.Update(context);
  EXPECT_TRUE(mascot.ActPlaying()) << "as if tapped";
  EXPECT_EQ(CountClass(document, "home-xmas-act"), 2);
  for (int64_t t = 4500; t < 4000 + ShellHomeMascot::kActMs + 5000; t += 500) {
    mascot.SetNowForTest(t);
    mascot.Update(context);
  }
  EXPECT_FALSE(mascot.ActPlaying()) << "once: it does not play again by itself";
  EXPECT_EQ(CountClass(document, "home-xmas-act"), 0);

  ShellHomeMascot plain;
  plain.SetDateForTest(2026, 11, 10); // look b
  plain.SetDebugActDelayMs(0);
  plain.SetOnScreen(true);
  plain.SetNowForTest(1000);
  for (int i = 0; i < 3; ++i) {
    plain.Update(context);
  }
  EXPECT_FALSE(plain.ActPlaying()) << "no act on another look";
  EXPECT_EQ(CountClass(document, "home-xmas-act"), 0);
}

TEST(HomeSceneTest, TheKeyboardKeepsTheChristmasSceneAndOnlyPagesSheetsAndTheBackgroundTakeIt) {
  AiDotScene scene;
  scene.enabled = false; // the floating dot's own settings do not matter
  scene.phone = false;   // any layout
  EXPECT_TRUE(ShellHomeMascot::SceneOnScreen(true, scene, true));
  scene.keyboard_up = true;
  EXPECT_TRUE(ShellHomeMascot::SceneOnScreen(true, scene, true)) << "typing in the composer keeps the scene";
  EXPECT_FALSE(ShellHomeMascot::SceneOnScreen(false, scene, true)) << "another page";
  EXPECT_FALSE(ShellHomeMascot::SceneOnScreen(true, scene, false)) << "the app in the background";
  AiDotScene sheet;
  sheet.layer_open = true;
  EXPECT_FALSE(ShellHomeMascot::SceneOnScreen(true, sheet, true)) << "a sheet over the Home";
  AiDotScene cover;
  cover.cover = true;
  EXPECT_FALSE(ShellHomeMascot::SceneOnScreen(true, cover, true));
}

TEST_F(ShellHomeMascotTest, AColumnSqueezedByTheKeyboardHidesTheMascotButKeepsTheSnowCap) {
  GivePageHeight(document);
  context->Update();
  ShellHomeMascot mascot;
  mascot.SetDateForTest(2026, 12, 24);
  mascot.SetNowForTest(1000);
  mascot.SetOnScreen(true);
  mascot.Update(context);
  context->Update();
  mascot.Update(context);
  ui::Element* logo = document->GetElementById("home-logo");
  EXPECT_EQ(CountClass(document, "home-xmas-flake"), 9) << "room enough: the whole scene";
  EXPECT_FALSE(document->GetElementById("home-mascot")->IsClassSet("home-mascot--hidden"));

  logo->SetProperty("height", "40dp"); // the keyboard took the height: the logo box shrinks (flex)
  for (int i = 0; i < 3; ++i) {
    context->Update();
    mascot.Update(context);
  }
  EXPECT_TRUE(logo->IsClassSet("home-logo--xmas"));
  EXPECT_EQ(CountClass(document, "home-xmas-cap"), 1) << "the snow cap stays on the composer";
  EXPECT_EQ(CountClass(document, "home-xmas-flake"), 0) << "the hidden mascot's snow goes";
  EXPECT_EQ(CountClass(document, "home-xmas-glow"), 0) << "and its glow";
  ASSERT_NE(document->GetElementById("home-mascot"), nullptr);
  EXPECT_TRUE(document->GetElementById("home-mascot")->IsClassSet("home-mascot--hidden"));
  EXPECT_FALSE(document->GetElementById("home-mascot")->IsClassSet("home-mascot--live"));
  logo->DispatchEvent(ui::EventId::Click, {});
  EXPECT_FALSE(mascot.ActPlaying()) << "no act for a hidden mascot";

  logo->RemoveProperty("height"); // the keyboard went down
  for (int i = 0; i < 3; ++i) {
    context->Update();
    mascot.Update(context);
  }
  EXPECT_EQ(CountClass(document, "home-xmas-flake"), 9);
  EXPECT_EQ(CountClass(document, "home-xmas-glow"), 1);
  EXPECT_TRUE(document->GetElementById("home-mascot")->IsClassSet("home-mascot--live"));
}

TEST(HomeMarkupTest, TheSleighActsPiecesAllShipAndAreStyled) {
  const std::string back = ShellHomeMascot::ActBackRml("h");
  const std::string front = ShellHomeMascot::ActFrontRml();
  EXPECT_EQ(back.find("id=\""), std::string::npos) << "the rider is a copy: no second #home-mascot";
  EXPECT_NE(back.find("h-hat-body.svg"), std::string::npos) << "the rider wears the hat";
  EXPECT_LT(back.find("xmas-sleigh-back"), back.find("xmas-rider")) << "the rider sits behind the front panel";
  EXPECT_LT(back.find("xmas-rider"), back.find("xmas-sleigh-front"));
  const std::regex src("src=\"\\.\\./(icons/mascot/[a-z0-9-]+\\.svg)\"");
  std::set<std::string> files;
  for (const std::string& rml : {back, front}) {
    for (std::sregex_iterator it(rml.begin(), rml.end(), src), end; it != end; ++it) {
      files.insert((*it)[1].str());
    }
  }
  EXPECT_GE(files.size(), 25u);
  for (const std::string& file : files) {
    EXPECT_TRUE(std::ifstream(std::string(PP_BROWSER_ASSETS_DIR) + "/" + file).good()) << file;
  }
  const std::string rcss = ReadAsset("themes/components.rcss");
  for (const char* rule :
       {".home-xmas-act {", "@keyframes xmas-act-team-x", "@keyframes xmas-act-pp", ".xmas-gift-5 {",
        ".xmas-spark-10 {", ".xmas-puff-5 {", ".xmas-reindeer-2 {", "@keyframes xmas-act-reindeer-1-head",
        "@keyframes xmas-act-reindeer-2-front", ".xmas-reindeer-1 .xmas-reindeer-hind {"}) {
    EXPECT_NE(rcss.find(rule), std::string::npos) << rule;
  }
  // The painted reindeer replace the old ones: their four part files ship, the old pieces' files and rules are gone.
  for (const char* part : {"head", "hind", "front", "body"}) {
    EXPECT_NE(back.find(std::string("h-act-reindeer-") + part + ".svg"), std::string::npos) << part;
  }
  for (const char* old : {"h-act-deer-", "thigh", "shin-", "xmas-deer", "xmas-bone"}) {
    EXPECT_EQ(back.find(old), std::string::npos) << old;
    EXPECT_EQ(rcss.find(old), std::string::npos) << old;
  }
  for (const char* old : {"h-act-deer-body.svg", "h-act-hind-thigh.svg", "h-act-front-shin-far.svg"}) {
    EXPECT_FALSE(std::ifstream(std::string(PP_BROWSER_ASSETS_DIR) + "/icons/mascot/" + old).good()) << old;
  }
  // The reindeer's swings only run on the act's own elements (made for the act and removed after it).
  const std::regex reindeer_rule("([^{}]*)\\{[^}]*xmas-act-reindeer-");
  int reindeer_rules = 0;
  for (std::sregex_iterator it(rcss.begin(), rcss.end(), reindeer_rule), end; it != end; ++it) {
    const std::string selector = (*it)[1].str();
    if (selector.find("@keyframes") != std::string::npos) {
      continue;
    }
    ++reindeer_rules;
    EXPECT_EQ(selector.find_first_not_of(" \n"), selector.find(".xmas-reindeer-")) << selector;
  }
  EXPECT_EQ(reindeer_rules, 8) << "head, hind legs, front legs and bob of each reindeer";
  EXPECT_NE(ReadAsset("themes/wide.rcss").find(".shell-body--wide .home-logo--xmas .home-xmas-act {"),
            std::string::npos)
      << "the desktop's stage is its column";
  // No percentage in a translate: RmlUi fixes a transform's percentages when the animation starts, and the act's
  // elements (and a freshly mounted mascot) have no size then, so -50% came out as 0 (seen on the simulator).
  const size_t begin = rcss.find("/* BEGIN xmas act");
  const size_t end = rcss.find("/* END xmas act */");
  ASSERT_NE(begin, std::string::npos);
  ASSERT_NE(end, std::string::npos);
  const std::string act = rcss.substr(begin, end - begin);
  const std::regex percent_translate("translate[XY]?\\([^)]*%");
  EXPECT_FALSE(std::regex_search(act, percent_translate)) << "the act's keyframes";
  const size_t wait = rcss.find("@keyframes home-xmas-wait {");
  ASSERT_NE(wait, std::string::npos);
  EXPECT_FALSE(std::regex_search(rcss.substr(wait, rcss.find('}', rcss.find("100%", wait)) - wait), percent_translate))
      << "the still scene's hop";
  // The act's length in C++ is the keyframes' (18.5 s in the generated rules): the lock on taps ends with the motion.
  EXPECT_NE(rcss.find("18.5s sine-in-out xmas-act-pp"), std::string::npos);
  EXPECT_EQ(ShellHomeMascot::kActMs, 18500);
}

// The snow cap and the act's stages in the real shell: ShellLayoutRml's root (the phone's or the desktop's, with its
// rail and conversation list) over the real stylesheets, home.rml in the Home pane (its data bindings and the dynamic
// widgets' block left out; a plain composer box stands in for composer.rml, which ShellHost mounts into
// #home-composer-mount). At a phone width (a tall and a short screen) and two desktop widths: the mascot stands where
// the everyday one does, its glow and flakes round it; the cap's strip spans exactly the composer, with the layout's own
// picture (the phone's or the desktop's, the other hidden and never decoded) scaled uniformly so the composer drawn into
// it lies on the real one, the mascot standing on its heap; the act's stages span the composer column with their centre
// on the mascot, and the hat sways in the still scene only.
class XmasCapLayoutTest : public testing::Test {
protected:
  void TearDown() override {
    mascot.reset();
    if (context) {
      ui::RemoveContext("xmas-cap-layout-test");
    }
    if (initialized) {
      ui::Shutdown();
    }
    ui::SetSystemInterface(nullptr);
    ui::SetRenderInterface(nullptr);
  }

  struct Box {
    float left, top, right, bottom;
    float CentreX() const { return (left + right) / 2.f; }
    float CentreY() const { return (top + bottom) / 2.f; }
  };
  static Box BoxOf(ui::Element* element) {
    const ui::Vector2f at = element->GetAbsoluteOffset(ui::BoxArea::Border);
    const ui::Vector2f size = element->GetBox().GetSize(ui::BoxArea::Border);
    return {at.x, at.y, at.x + size.x, at.y + size.y};
  }
  ui::Element* First(const char* selector) const { return document->QuerySelector(selector); }

  void Load(const bool wide, const int width, const int height = 860) {
    ui::SetRenderInterface(&render);
    ui::SetSystemInterface(&clock);
    initialized = ui::Initialise();
    ASSERT_TRUE(initialized);
    context = ui::CreateContext("xmas-cap-layout-test", {width, height});
    ASSERT_NE(context, nullptr);
    ShellState state;
    state.layout_mode = wide ? LayoutMode::Expanded : LayoutMode::Compact;
    state.nav_tab = NavTab::Home;
    PaneState home_pane;
    home_pane.spec.key = "home";
    state.panes.push_back(home_pane);
    const std::string root = ShellLayoutRml(state, false, "").ShellRoot();
    const std::string rml = std::string(
                                "<rml><head><link type=\"text/rcss\" href=\"../themes/foundation.rcss\"/>"
                                "<link type=\"text/rcss\" href=\"../themes/components.rcss\"/>"
                                "<link type=\"text/rcss\" href=\"../themes/wide.rcss\"/>"
                                "<link type=\"text/rcss\" href=\"../themes/colors-light.rcss\"/></head>"
                                "<body class=\"shell-body ") +
                            (wide ? "shell-body--wide" : "shell-body--compact") +
                            "\"><div id=\"shell-root\" class=\"shell-root\">" + root + "</div></body></rml>";
    document = context->LoadDocumentFromMemory(rml, std::string(PP_BROWSER_ASSETS_DIR) + "/views/xmas_cap_test.rml");
    ASSERT_NE(document, nullptr);
    ui::Element* pane = document->GetElementById("pane-body-home");
    ASSERT_NE(pane, nullptr) << "the Home pane in the shell's root";
    // home.rml without the dynamic widgets' block (data-if'd off by default), its bindings and comments.
    std::string home = ReadAsset("views/home.rml");
    const size_t dynamic = home.find("<div class=\"home-scroll");
    const size_t landing = home.find("<div class=\"home-landing\"");
    ASSERT_NE(dynamic, std::string::npos);
    ASSERT_NE(landing, std::string::npos);
    home.erase(dynamic, landing - dynamic);
    home = std::regex_replace(home, std::regex("<!--[^]*?-->"), "");
    home = std::regex_replace(home, std::regex(" data-[a-z-]+=\"[^\"]*\""), "");
    home = std::regex_replace(home, std::regex("<div class=\"home-landing\""),
                              "<div class=\"home-landing home-landing--minimal\"");
    const std::string mount = "<div class=\"home-composer-mount\" id=\"home-composer-mount\"></div>";
    const size_t at = home.find(mount);
    ASSERT_NE(at, std::string::npos) << "home.rml's composer mount";
    home.replace(at, mount.size(),
                 "<div class=\"home-composer-mount\" id=\"home-composer-mount\"><div class=\"prompt-composer\">"
                 "<div class=\"prompt-composer-pill\" style=\"height: 106dp;\"></div></div></div>");
    pane->SetInnerRML(home);
    document->Show();
    context->Update();
    mascot = std::make_unique<ShellHomeMascot>();
    mascot->SetDateForTest(2026, 12, 21);
    mascot->SetOnScreen(true);
    mascot->SetNowForTest(1000);
    Settle();
  }

  void Settle() {
    for (int i = 0; i < 3; ++i) {
      mascot->Update(context);
      context->Update();
    }
  }

  /** The everyday mascot's box in this layout (a December day before Christmas), then back to Christmas. */
  Box EverydayMascot() {
    mascot->SetDateForTest(2026, 12, 1);
    Settle();
    ui::Element* figure = document->GetElementById("home-mascot");
    const Box box = figure ? BoxOf(figure) : Box{};
    EXPECT_FALSE(First("#home-logo.home-logo--xmas")) << "an everyday look";
    mascot->SetDateForTest(2026, 12, 21);
    Settle();
    return box;
  }

  /** The first row of the picture whose pixel in column `x` is mostly opaque: the snow's top there (-1: none). */
  static int SnowTopAt(const char* file, const int x) {
    std::ifstream in(std::string(PP_BROWSER_ASSETS_DIR) + "/icons/mascot/" + file, std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    SDL_Surface* surface = DecodeImageUpright(bytes.data(), bytes.size(), "png");
    if (!surface) {
      return -1;
    }
    SDL_Surface* rgba = SDL_ConvertSurface(surface, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(surface);
    int row = -1;
    if (rgba && x >= 0 && x < rgba->w) {
      for (int y = 0; y < rgba->h && row < 0; ++y) {
        if (static_cast<const uint8_t*>(rgba->pixels)[static_cast<size_t>(y) * rgba->pitch + x * 4 + 3] > 128) {
          row = y;
        }
      }
    }
    SDL_DestroySurface(rgba);
    return row;
  }

  /** The names of the animations the stylesheet gives `element` (comma-separated; empty: none). */
  static std::string AnimationsOf(ui::Element* element) {
    std::string names;
    if (const ui::AnimationList* list = element->GetComputedValues().animation()) {
      for (const ui::Animation& animation : *list) {
        names += (names.empty() ? "" : ",") + animation.name;
      }
    }
    return names;
  }

  /** `glow_over_middle`: how far over the mascot's middle its glow and flakes are centred (dp; less for the short
   * screens' smaller mascot, as before). */
  void ExpectSceneOnTheComposer(const char* where, const bool wide, const float glow_over_middle = 38.f) {
    const Box everyday = EverydayMascot();
    ui::Element* composer = First("#home-composer-mount .prompt-composer");
    ui::Element* cap = First("#home-composer-mount .home-xmas-cap");
    ui::Element* figure = document->GetElementById("home-mascot");
    ASSERT_NE(composer, nullptr) << where;
    ASSERT_NE(cap, nullptr) << where << ": the cap is in the composer's mount";
    ASSERT_NE(figure, nullptr) << where;
    ui::Element* shown = cap->QuerySelector(wide ? ".home-xmas-cap-wide" : ".home-xmas-cap-phone");
    ui::Element* hidden = cap->QuerySelector(wide ? ".home-xmas-cap-phone" : ".home-xmas-cap-wide");
    ASSERT_NE(shown, nullptr) << where;
    ASSERT_NE(hidden, nullptr) << where;
    const SnowCapPicture& picture = wide ? ShellHomeMascot::kCapWide : ShellHomeMascot::kCapPhone;
    const SnowCapPicture& other = wide ? ShellHomeMascot::kCapPhone : ShellHomeMascot::kCapWide;
    EXPECT_EQ(shown->GetAttribute<std::string>("src", ""), std::string("../icons/mascot/") + picture.file) << where;
    EXPECT_TRUE(shown->IsVisible()) << where << ": this layout's picture";
    EXPECT_FALSE(hidden->IsVisible()) << where << ": the other layout's picture is hidden";
    const auto decoded = [this](const char* file) {
      return std::any_of(render.loaded.begin(), render.loaded.end(), [file](const std::string& source) {
        return source.size() >= std::strlen(file) + 1 &&
               source.compare(source.size() - std::strlen(file) - 1, std::string::npos, std::string("/") + file) == 0;
      });
    };
    EXPECT_TRUE(decoded(picture.file)) << where << ": this layout's picture is loaded";
    EXPECT_FALSE(decoded(other.file)) << where << ": the other one never is";
    EXPECT_FALSE(figure->IsClassSet("home-mascot--hidden")) << where << ": room enough, the whole scene";

    // The mascot stands where the everyday one stands; its glow and flakes are centred over its middle.
    const Box m = BoxOf(figure);
    EXPECT_GT(everyday.bottom - everyday.top, 50.f) << where;
    EXPECT_NEAR(m.top, everyday.top, 0.5f) << where << ": the everyday mascot's place";
    EXPECT_NEAR(m.left, everyday.left, 0.5f) << where;
    EXPECT_NEAR(m.bottom - m.top, everyday.bottom - everyday.top, 0.5f) << where << ": and size";
    for (const char* round : {"#home-logo .home-xmas-glow", "#home-logo .home-xmas-snow"}) {
      ui::Element* element = First(round);
      ASSERT_NE(element, nullptr) << where << round;
      EXPECT_NEAR(BoxOf(element).CentreX(), m.CentreX(), 1.f) << where << round;
      EXPECT_NEAR(BoxOf(element).CentreY(), m.CentreY() - glow_over_middle, 1.f) << where << round;
    }

    // The cap's strip spans the composer round its top edge; the picture, scaled uniformly, puts its composer box on
    // the real composer.
    const Box c = BoxOf(composer);
    const Box k = BoxOf(cap);
    const Box image = BoxOf(shown);
    EXPECT_GT(c.right - c.left, 200.f) << where;
    EXPECT_NEAR(k.left, c.left, 1.f) << where;
    EXPECT_NEAR(k.right, c.right, 1.f) << where;
    EXPECT_NEAR(k.top + 20.f, c.top, 1.f) << where << ": the strip starts 20dp over the composer's top edge";
    const float scale = (c.right - c.left) / (picture.box_right - picture.box_left);
    EXPECT_NEAR(image.right - image.left, picture.width * scale, 0.5f) << where;
    EXPECT_NEAR(image.bottom - image.top, picture.height * scale, 0.5f) << where;
    EXPECT_NEAR((image.right - image.left) / (image.bottom - image.top), picture.width / picture.height, 0.005f)
        << where << ": uniformly scaled, never stretched";
    EXPECT_NEAR(image.left + picture.box_left * scale, c.left, 1.f) << where << ": the drawn composer's left edge";
    EXPECT_NEAR(image.left + picture.box_right * scale, c.right, 1.f) << where << ": its right edge";
    EXPECT_NEAR(image.top + picture.box_top * scale, c.top, 1.f) << where << ": its top edge";
    EXPECT_FALSE(mascot->MsUntilNext().has_value()) << where << ": placed, it asks for no more frames";
    // The picture's clear margins spill past the composer's sides: nothing round it grows wider for that (no box can
    // scroll sideways).
    for (ui::Element* up = cap->GetParentNode(); up; up = up->GetParentNode()) {
      EXPECT_LE(up->GetScrollWidth(), up->GetClientWidth() + 0.5f) << where << ": " << up->GetAddress();
    }

    // The mascot stands on the heap: its visible bottom (12% up its box) at or a little under the snow's top in the
    // picture's column under its middle. The phone heap was lowered at the owner's request (2026-12-03), who accepted
    // the mascot hovering a little over the snow on short phones, so up to 4dp of air is fine.
    const float feet = m.bottom - 0.12f * (m.bottom - m.top);
    const int snow_row = SnowTopAt(picture.file, static_cast<int>((m.CentreX() - image.left) / scale));
    ASSERT_GE(snow_row, 0) << where << ": the picture decodes and has snow under the mascot";
    const float sink = feet - (image.top + static_cast<float>(snow_row) * scale);
    std::printf("[ %s ] mascot top %.1f, composer top %.1f, heap top %.1f, feet %.1f: sunk %.1fdp into the snow\n",
                where, m.top, c.top, image.top + static_cast<float>(snow_row) * scale, feet, sink);
    EXPECT_GE(sink, -4.f) << where << ": the feet hover at most a little over the snow";
    EXPECT_LE(sink, 16.f) << where << ": nor sink deep into it";

    // A tap where the picture lies over the mascot's feet still reaches the logo (the picture takes no taps).
    ui::Element* hit = context->GetElementAtPoint({m.CentreX(), feet - 2.f});
    ui::Element* logo = document->GetElementById("home-logo");
    while (hit && hit != logo) {
      hit = hit->GetParentNode();
    }
    EXPECT_EQ(hit, logo) << where;

    // The hat sways in the still scene; the floating dot's hat (the same figure without home-mascot--live) does not.
    ui::Element* hat = figure->QuerySelector(".ai-dot-hat");
    ASSERT_NE(hat, nullptr) << where;
    EXPECT_EQ(AnimationsOf(hat), "home-xmas-hat-sway") << where;
    ui::Element* tail = figure->QuerySelector(".ai-dot-hat .ai-dot-hat-tail");
    ASSERT_NE(tail, nullptr) << where;
    EXPECT_EQ(AnimationsOf(tail), "home-xmas-hat-tail") << where << ": the tail swings on its own, riding on the sway";
    ASSERT_NE(figure->QuerySelector(".ai-dot-hat .ai-dot-hat-body"), nullptr) << where;
    EXPECT_EQ(AnimationsOf(figure->QuerySelector(".ai-dot-hat .ai-dot-hat-body")), "") << where;
    ui::ElementPtr dot = document->CreateElement("div");
    dot->SetAttribute("class", "ai-dot ai-dot--shown ai-dot--look-h ai-dot--blink floating-dot-stand-in");
    dot->SetInnerRML(MascotFigureRml("h"));
    document->AppendChild(std::move(dot)); // (the document is the body)
    context->Update();
    ui::Element* dot_hat = First(".floating-dot-stand-in .ai-dot-hat");
    ASSERT_NE(dot_hat, nullptr) << where;
    EXPECT_EQ(AnimationsOf(dot_hat), "") << where << ": the floating dot only blinks and wiggles";
    ui::Element* dot_tail = First(".floating-dot-stand-in .ai-dot-hat-tail");
    ASSERT_NE(dot_tail, nullptr) << where;
    EXPECT_EQ(AnimationsOf(dot_tail), "") << where << ": nor does its hat's tail swing";
    // Only while its own Sway action runs do the dot's hat and tail move.
    First(".floating-dot-stand-in")
        ->SetAttribute("class", "ai-dot ai-dot--shown ai-dot--look-h ai-dot--sway floating-dot-stand-in");
    context->Update();
    EXPECT_EQ(AnimationsOf(dot_hat), "ai-dot-hat-sway-h") << where << ": the hat rocks during the dot's Sway";
    EXPECT_EQ(AnimationsOf(dot_tail), "ai-dot-hat-tail-h") << where << ": and its tail swings";
    First(".floating-dot-stand-in")
        ->SetAttribute("class", "ai-dot ai-dot--shown ai-dot--look-h ai-dot--blink floating-dot-stand-in");
    context->Update();
    EXPECT_EQ(AnimationsOf(dot_hat), "") << where << ": and stops when the action is over";
    EXPECT_EQ(AnimationsOf(dot_tail), "") << where;

    // The act: its stages span the composer column, their centre on the mascot's middle.
    document->GetElementById("home-logo")->DispatchEvent(ui::EventId::Click, {});
    ASSERT_TRUE(mascot->ActPlaying()) << where;
    for (int i = 0; i < 3; ++i) {
      mascot->Update(context);
      context->Update();
    }
    ui::ElementList stages;
    document->GetElementsByClassName(stages, "home-xmas-act");
    ASSERT_EQ(stages.size(), 2u) << where;
    for (ui::Element* stage : stages) {
      const Box s = BoxOf(stage);
      EXPECT_NEAR(s.left, c.left, 1.f) << where << ": the stage starts at the composer's left edge";
      EXPECT_NEAR(s.right, c.right, 1.f) << where << ": and ends at its right edge";
      EXPECT_NEAR(s.bottom, k.bottom, 1.f) << where << ": down to the cap's bottom";
      EXPECT_NEAR(s.top, BoxOf(figure).top - 230.f, 1.f) << where;
      ui::Element* centre = stage->QuerySelector(".xmas-centre");
      ASSERT_NE(centre, nullptr) << where;
      EXPECT_NEAR(BoxOf(centre).left, BoxOf(figure).CentreX(), 2.f) << where << ": the act's centre is the mascot";
    }
    EXPECT_EQ(AnimationsOf(hat), "xmas-act-hat") << where << ": during the act its own hat motion, no sway";
    EXPECT_EQ(AnimationsOf(tail), "") << where << ": and no tail swing";
  }

  NullRender render;
  FakeClock clock;
  bool initialized = false;
  ui::Context* context = nullptr;
  ui::ElementDocument* document = nullptr;
  std::unique_ptr<ShellHomeMascot> mascot;
};

TEST_F(XmasCapLayoutTest, OnAPhoneThePhonesCapAndTheStageSpanTheComposerAndTheHatSways) {
  Load(false, 402);
  ExpectSceneOnTheComposer("phone 402dp", false);
}

TEST_F(XmasCapLayoutTest, OnAShortPhoneScreenTooTheMascotStandsWhereItDoesEveryDay) {
  Load(false, 375, 560);
  ExpectSceneOnTheComposer("phone 375x560dp", false, 30.f);
}

TEST_F(XmasCapLayoutTest, WhenTheComposerWidensThePictureFollowsItAndThenAsksForNoMoreFrames) {
  Load(false, 375);
  context->SetDimensions({430, 860});
  context->Update();
  mascot->Update(context);
  EXPECT_EQ(mascot->MsUntilNext(), 0) << "moved: one more frame lays the picture out";
  Settle();
  EXPECT_FALSE(mascot->MsUntilNext().has_value());
  const Box c = BoxOf(First("#home-composer-mount .prompt-composer"));
  const Box image = BoxOf(First("#home-composer-mount .home-xmas-cap-phone"));
  const SnowCapPicture& picture = ShellHomeMascot::kCapPhone;
  const float scale = (c.right - c.left) / (picture.box_right - picture.box_left);
  EXPECT_NEAR(c.right - c.left, 430.f - 80.f, 1.f) << "the wider phone's composer";
  EXPECT_NEAR(image.left + picture.box_left * scale, c.left, 1.f);
  EXPECT_NEAR(image.left + picture.box_right * scale, c.right, 1.f);
  EXPECT_NEAR(image.top + picture.box_top * scale, c.top, 1.f);
  EXPECT_NEAR(image.bottom - image.top, picture.height * scale, 0.5f);
}

TEST_F(XmasCapLayoutTest, OnTheDesktopTheDesktopsCapAndTheStageSpanTheComposer) {
  Load(true, 1100);
  ExpectSceneOnTheComposer("desktop window 1100dp", true);
}

TEST_F(XmasCapLayoutTest, OnAWideDesktopWindowTooTheDesktopsCapAndTheStageSpanTheComposer) {
  Load(true, 1600);
  ExpectSceneOnTheComposer("desktop window 1600dp", true);
}

TEST_F(XmasCapLayoutTest, OffTheHomePageTheHatSwayStopsWithTheScene) {
  Load(false, 402);
  ui::Element* hat = First("#home-mascot .ai-dot-hat");
  ASSERT_NE(hat, nullptr);
  EXPECT_EQ(AnimationsOf(hat), "home-xmas-hat-sway");
  mascot->SetOnScreen(false);
  mascot->Update(context);
  context->Update();
  hat = First("#home-mascot .ai-dot-hat");
  ASSERT_NE(hat, nullptr) << "the hat stays on";
  EXPECT_EQ(AnimationsOf(hat), "") << "the still scene's class is gone, and the sway with it";
  ui::Element* tail = First("#home-mascot .ai-dot-hat-tail");
  ASSERT_NE(tail, nullptr);
  EXPECT_EQ(AnimationsOf(tail), "") << "and the tail's swing";
}

TEST_F(ShellHomeMascotTest, ChristmasNeedsTheMascotAutoAndTheHomeVisible) {
  ShellHomeMascot mascot;
  mascot.SetDateForTest(2026, 12, 24);
  mascot.SetOnScreen(true);
  mascot.SetLookPref("c");
  mascot.Update(context);
  ui::Element* logo = document->GetElementById("home-logo");
  EXPECT_NE(logo->GetInnerRML().find("c-eyes-front.svg"), std::string::npos) << "a picked look: no Christmas";
  EXPECT_FALSE(logo->IsClassSet("home-logo--xmas"));

  mascot.SetLookPref("auto");
  mascot.SetAnimated(false);
  mascot.Update(context);
  EXPECT_NE(logo->GetInnerRML().find("app-icon.png"), std::string::npos) << "the plain icon has no scene";
  EXPECT_FALSE(logo->IsClassSet("home-logo--xmas"));

  // The logo hidden (the phone's widget Home, the desktop with a conversation open): no scene.
  mascot.SetAnimated(true);
  document->GetElementById("outer")->SetClass("shell-layer-compact", false); // .home-logo is display: none then
  context->Update();
  mascot.Update(context);
  EXPECT_NE(logo->GetInnerRML().find("h-hat-body.svg"), std::string::npos);
  EXPECT_FALSE(logo->IsClassSet("home-logo--xmas"));
  ui::ElementList flakes;
  document->GetElementsByClassName(flakes, "home-xmas-flake");
  EXPECT_TRUE(flakes.empty());
}

} // namespace
} // namespace pbr

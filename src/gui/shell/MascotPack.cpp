#include "gui/shell/MascotPack.h"

#include <span>
#include <utility>

namespace pbr {

namespace {

// The built-in looks' artwork: one row per layer with the looks (letters) it is drawn in, in the order the figure draws
// them (part 0 the back bubble, 1 the front bubble, 2 the particles over both). BuiltInMascotPack gives each look its
// own rows.
struct BuiltInLayer {
  int part;
  const char* classes;
  const char* src;
  const char* looks;
  const char* group = nullptr;
};

constexpr BuiltInLayer kLayers[] = {
    {0, "", "body-back.svg", "abdh"},
    {0, "", "body-back-c.svg", "c"},
    {0, "", "body-back-e.svg", "e"},
    {0, "", "body-back-f.svg", "f"},
    {0, "", "body-back-g.svg", "g"},
    {0, "ai-dot-eyes-back ai-dot-open", "a-eyes-back.svg", "a"},
    {0, "ai-dot-eyes-back ai-dot-hap", "a-hap-back.svg", "a"},
    {0, "ai-dot-eyes-back ai-dot-shut", "a-shut-back.svg", "a"},
    {0, "ai-dot-eyes-back ai-dot-open", "b-eyes-back.svg", "bh"},
    {0, "ai-dot-eyes-back ai-dot-hap", "b-hap-back.svg", "bh"},
    {0, "ai-dot-eyes-back ai-dot-shut", "b-shut-back.svg", "bh"},
    {0, "ai-dot-eyes-back ai-dot-open", "c-eyes-back.svg", "c"},
    {0, "ai-dot-eyes-back ai-dot-hap", "c-hap-back.svg", "c"},
    {0, "ai-dot-eyes-back ai-dot-shut", "c-shut-back.svg", "c"},
    {0, "ai-dot-eyes-back ai-dot-open", "e-eyes-back.svg", "e"},
    {0, "ai-dot-eyes-back ai-dot-hap", "e-hap-back.svg", "e"},
    {0, "ai-dot-eyes-back ai-dot-shut", "e-shut-back.svg", "e"},
    {0, "ai-dot-eyes-back ai-dot-glasses", "e-glasses-back.svg", "e"},
    {0, "ai-dot-eyes-back ai-dot-open", "f-eyes-back.svg", "f"},
    {0, "ai-dot-eyes-back ai-dot-hap", "f-hap-back.svg", "f"},
    {0, "ai-dot-eyes-back ai-dot-shut", "f-shut-back.svg", "f"},
    {0, "ai-dot-eyes-back ai-dot-open", "g-eyes-back.svg", "g"},
    {0, "ai-dot-eyes-back ai-dot-hap", "g-hap-back.svg", "g"},
    {0, "ai-dot-eyes-back ai-dot-shut", "g-shut-back.svg", "g"},
    {0, "ai-dot-arc ai-dot-arc-1", "arc-1.svg", "abefgh"},
    {0, "ai-dot-arc ai-dot-arc-2", "arc-2.svg", "abefgh"},
    {0, "ai-dot-arc ai-dot-arc-3", "arc-3.svg", "abefgh"},
    {0, "ai-dot-arc ai-dot-arc-1", "arc-c-1.svg", "c"},
    {0, "ai-dot-arc ai-dot-arc-2", "arc-c-2.svg", "c"},
    {0, "ai-dot-arc ai-dot-arc-3", "arc-c-3.svg", "c"},
    {1, "", "body-front.svg", "abdh"},
    {1, "", "body-front-c.svg", "c"},
    {1, "", "body-front-e.svg", "e"},
    {1, "", "body-front-f.svg", "f"},
    {1, "", "body-front-g.svg", "g"},
    {1, "ai-dot-blush", "a-blush.svg", "a"},
    {1, "ai-dot-blush", "b-blush.svg", "bh"},
    {1, "ai-dot-blush", "e-blush.svg", "e"},
    {1, "ai-dot-blush", "f-blush.svg", "f"},
    {1, "ai-dot-blush", "g-blush.svg", "g"},
    {1, "ai-dot-eyes-front ai-dot-open", "a-eyes-front.svg", "a"},
    {1, "ai-dot-eyes-front ai-dot-hap", "a-hap-front.svg", "a"},
    {1, "ai-dot-eyes-front ai-dot-shut", "a-shut-front.svg", "a"},
    {1, "ai-dot-eyes-front ai-dot-open", "b-eyes-front.svg", "bh"},
    {1, "ai-dot-eyes-front ai-dot-hap", "b-hap-front.svg", "bh"},
    {1, "ai-dot-eyes-front ai-dot-shut", "b-shut-front.svg", "bh"},
    {1, "ai-dot-eyes-front ai-dot-open", "c-eyes-front.svg", "c"},
    {1, "ai-dot-eyes-front ai-dot-hap", "c-hap-front.svg", "c"},
    {1, "ai-dot-eyes-front ai-dot-shut", "c-shut-front.svg", "c"},
    {1, "ai-dot-eyes-front ai-dot-open", "e-eyes-front.svg", "e"},
    {1, "ai-dot-eyes-front ai-dot-hap", "e-hap-front.svg", "e"},
    {1, "ai-dot-eyes-front ai-dot-shut", "e-shut-front.svg", "e"},
    {1, "ai-dot-eyes-front ai-dot-glasses", "e-glasses-front.svg", "e"},
    {1, "ai-dot-eyes-front ai-dot-open", "f-eyes-front.svg", "f"},
    {1, "ai-dot-eyes-front ai-dot-hap", "f-hap-front.svg", "f"},
    {1, "ai-dot-eyes-front ai-dot-shut", "f-shut-front.svg", "f"},
    {1, "ai-dot-eyes-front ai-dot-open", "g-eyes-front.svg", "g"},
    {1, "ai-dot-eyes-front ai-dot-hap", "g-hap-front.svg", "g"},
    {1, "ai-dot-eyes-front ai-dot-shut", "g-shut-front.svg", "g"},
    {1, "ai-dot-mouth", "a-mouth.svg", "a"},
    {1, "ai-dot-mouth", "b-mouth.svg", "bh"},
    {1, "ai-dot-mouth", "e-mouth.svg", "e"},
    {1, "ai-dot-mouth", "f-mouth.svg", "f"},
    {1, "ai-dot-mouth", "g-mouth.svg", "g"},
    {1, "ai-dot-cap", "f-cap.svg", "f"},
    {1, "ai-dot-nightcap", "g-nightcap.svg", "g"},
    {1, "ai-dot-pom", "g-pom.svg", "g"},
    {1, "ai-dot-hat-tail", "h-hat-tail.svg", "h", "ai-dot-hat"}, // behind the body, its root under the crown
    {1, "ai-dot-hat-body", "h-hat-body.svg", "h", "ai-dot-hat"},
    {1, "ai-dot-eq ai-dot-eq-1", "c-eq-1.svg", "c"},
    {1, "ai-dot-eq ai-dot-eq-2", "c-eq-2.svg", "c"},
    {1, "ai-dot-eq ai-dot-eq-3", "c-eq-3.svg", "c"},
    {1, "ai-dot-line ai-dot-line-1", "d-line-1.svg", "d"},
    {1, "ai-dot-line ai-dot-line-2", "d-line-2.svg", "d"},
    {1, "ai-dot-line ai-dot-line-3", "d-line-3.svg", "d"},
    {1, "ai-dot-bar ai-dot-bar-1", "d-bar-1.svg", "d"},
    {1, "ai-dot-bar ai-dot-bar-2", "d-bar-2.svg", "d"},
    {1, "ai-dot-bar ai-dot-bar-3", "d-bar-3.svg", "d"},
    {1, "ai-dot-bar ai-dot-bar-4", "d-bar-4.svg", "d"},
    {1, "ai-dot-bar ai-dot-bar-5", "d-bar-5.svg", "d"},
    {1, "ai-dot-ddot ai-dot-ddot-1", "d-dot-1.svg", "d"},
    {1, "ai-dot-ddot ai-dot-ddot-2", "d-dot-2.svg", "d"},
    {1, "ai-dot-ddot ai-dot-ddot-3", "d-dot-3.svg", "d"},
    {1, "ai-dot-check", "d-check.svg", "d"},
    {1, "ai-dot-dlock", "d-lock.svg", "d"},
    {2, "ai-dot-bubble", "bubble.svg", "abefgh"},
    {2, "ai-dot-bubble", "bubble-c.svg", "c"},
    {2, "ai-dot-tdot ai-dot-tdot-1", "dot-1.svg", "abefgh"},
    {2, "ai-dot-tdot ai-dot-tdot-2", "dot-2.svg", "abefgh"},
    {2, "ai-dot-tdot ai-dot-tdot-3", "dot-3.svg", "abefgh"},
    {2, "ai-dot-tdot ai-dot-tdot-1", "dot-c-1.svg", "c"},
    {2, "ai-dot-tdot ai-dot-tdot-2", "dot-c-2.svg", "c"},
    {2, "ai-dot-tdot ai-dot-tdot-3", "dot-c-3.svg", "c"},
    {2, "ai-dot-star", "star.svg", "abefgh"},
    {2, "ai-dot-spark", "spark-c.svg", "c"},
    {2, "ai-dot-spark", "spark-d.svg", "d"},
    {2, "ai-dot-heart ai-dot-heart-1", "heart-1.svg", "abefgh"},
    {2, "ai-dot-heart ai-dot-heart-2", "heart-2.svg", "abefgh"},
    {2, "ai-dot-z ai-dot-z-1", "z-1.svg", "abefgh"},
    {2, "ai-dot-z ai-dot-z-2", "z-2.svg", "abefgh"},
    {2, "ai-dot-z ai-dot-z-3", "z-3.svg", "abefgh"},
    {2, "ai-dot-lock", "lock.svg", "abefgh"},
    {2, "ai-dot-lock", "lock-c.svg", "c"},
    {2, "ai-dot-mug", "g-mug.svg", "g"},
    {2, "ai-dot-steam ai-dot-steam-1", "g-steam-1.svg", "g"},
    {2, "ai-dot-steam ai-dot-steam-2", "g-steam-2.svg", "g"},
};

// The random rotations: every mockup action but Sleep, Poke and Pop; the plain look has no eyes, so no blink and no
// glance (its talk, listen, think, happy and private show symbols in its bubble instead). Christmas has only the still
// scene's two motions (Kenneth 2026-12-02: they replace the usual actions): its Blink is a double blink and its Sway the
// mockup's wiggle with a hop (components.rcss, ai-dot--look-h).
constexpr AiDotIdle kFace[] = {AiDotIdle::Sway, AiDotIdle::Blink, AiDotIdle::Look,    AiDotIdle::Talk,
                               AiDotIdle::Shy,  AiDotIdle::Wave,  AiDotIdle::Listen,  AiDotIdle::Think,
                               AiDotIdle::Five, AiDotIdle::Happy, AiDotIdle::Private, AiDotIdle::Float};
constexpr AiDotIdle kPlain[] = {AiDotIdle::Sway,    AiDotIdle::Talk,  AiDotIdle::Shy,  AiDotIdle::Wave,
                                AiDotIdle::Listen,  AiDotIdle::Think, AiDotIdle::Five, AiDotIdle::Happy,
                                AiDotIdle::Private, AiDotIdle::Float};
constexpr AiDotIdle kChristmas[] = {AiDotIdle::Blink, AiDotIdle::Sway};

struct BuiltInLook {
  const char* id;
  /** The weekend and holiday looks' own motions, the calm looks' slower ones (components.rcss). */
  const char* classes;
  AiDotTempo tempo; ///< C and D move less and more slowly (DESIGN-pp-ui §8.14); G more slowly (its weekend mockup).
  std::span<const AiDotIdle> idle;
  int weekday; ///< Mon a, Tue b, Wed c, Thu d, Fri e, Sat f, Sun g.
  bool christmas = false;
};

constexpr BuiltInLook kLooks[] = {
    {"a", "", AiDotTempo::Normal, kFace, 1},
    {"b", "", AiDotTempo::Normal, kFace, 2},
    {"c", "ai-dot--calm", AiDotTempo::Calm, kFace, 3},
    {"d", "ai-dot--calm ai-dot--plain", AiDotTempo::Calm, kPlain, 4},
    {"e", "ai-dot--look-e", AiDotTempo::Normal, kFace, 5},
    {"f", "ai-dot--look-f", AiDotTempo::Normal, kFace, 6},
    {"g", "ai-dot--look-g", AiDotTempo::Slow, kFace, 0},
    {"h", "ai-dot--look-h", AiDotTempo::Normal, kChristmas, -1, true},
};

MascotPack MakeBuiltInPack() {
  MascotPack pack;
  for (const BuiltInLook& row : kLooks) {
    MascotPackLook look;
    look.id = row.id;
    look.classes = row.classes;
    look.motion.tempo = row.tempo;
    look.motion.idle.assign(row.idle.begin(), row.idle.end());
    look.weekday = row.weekday;
    if (row.christmas) {
      look.days.push_back({{0, 12, 20}, {0, 12, 26}});
      look.act = kSleighAct;
    } else {
      look.name_key = std::string("settings.ai_dot.look_") + row.id;
      look.icon = std::string(row.id) + ".svg";
    }
    for (const BuiltInLayer& layer : kLayers) {
      if (std::string_view(layer.looks).find(row.id[0]) != std::string_view::npos) {
        look.layers.push_back({layer.part, layer.classes, layer.src, layer.group ? layer.group : ""});
      }
    }
    pack.looks.push_back(std::move(look));
  }
  return pack;
}

bool Holds(const MascotDays& days, const int year, const int month, const int day) {
  const auto key = [](const int y, const int m, const int d) { return (static_cast<long>(y) * 100 + m) * 100 + d; };
  const long today = key(days.from.year == 0 ? 0 : year, month, day);
  return key(days.from.year, days.from.month, days.from.day) <= today &&
         today <= key(days.to.year, days.to.month, days.to.day);
}

std::shared_ptr<const MascotPack>& ActiveSlot() {
  static std::shared_ptr<const MascotPack> active;
  return active;
}
uint64_t g_active_generation = 0;
std::function<void(MascotDrawEvent, const MascotPackLook&)> g_draw_observer;

/** `look`'s drawing, motion and act under `id` (a built-in look the pack replaces keeps its id and Settings place). */
void TakeDrawing(MascotPackLook& into, const MascotPackLook& from) {
  into.icon = from.icon; // empty: the built-in picture is not in the pack's folder, Settings draws a default one
  into.files_dir = from.files_dir;
  into.layers = from.layers;
  into.classes = from.classes;
  into.motion = from.motion;
  into.act = from.act;
  if (!from.names.empty()) {
    into.names = from.names;
    into.name_key.clear();
  }
}

} // namespace

const MascotPack& BuiltInMascotPack() {
  static const MascotPack pack = MakeBuiltInPack();
  return pack;
}

const MascotPack& ActiveMascotPack() {
  const std::shared_ptr<const MascotPack>& active = ActiveSlot();
  return active ? *active : BuiltInMascotPack();
}

void SetActiveMascotPack(std::shared_ptr<const MascotPack> pack) {
  ActiveSlot() = std::move(pack);
  ++g_active_generation;
}

uint64_t ActiveMascotPackGeneration() {
  return g_active_generation;
}

MascotPack MergeMascotPack(const MascotPack& built_in, const DownloadedMascotPack& pack) {
  MascotPack merged;
  merged.version = pack.version;
  std::map<std::string, std::vector<MascotDays>> days;
  for (const MascotPackSchedule& entry : pack.schedule) {
    days[entry.look].push_back(entry.days);
  }
  std::map<std::string, const MascotPackLook*> by_id;
  for (const MascotPackLook& look : pack.looks) {
    by_id[look.id] = &look;
    merged.rcss += look.rcss;
    if (!look.rcss.empty() && look.rcss.back() != '\n') {
      merged.rcss += '\n';
    }
  }
  std::map<std::string, bool> replacing;
  for (const MascotPackLook& look : built_in.looks) {
    if (!IsPickable(look)) {
      continue;
    }
    MascotPackLook copy = look;
    if (const auto it = pack.replace.find(look.id); it != pack.replace.end() && by_id.count(it->second) != 0) {
      TakeDrawing(copy, *by_id[it->second]);
      replacing[it->second] = true;
    }
    merged.looks.push_back(std::move(copy));
  }
  for (const MascotPackLook& look : pack.looks) {
    if (days.count(look.id) == 0 && replacing.count(look.id) == 0) {
      merged.looks.push_back(look);
    }
  }
  for (const MascotPackLook& look : pack.looks) {
    if (const auto it = days.find(look.id); it != days.end()) {
      MascotPackLook holiday = look;
      holiday.days = it->second;
      holiday.weekday = -1;
      merged.looks.push_back(std::move(holiday));
    }
  }
  for (const MascotPackLook& look : built_in.looks) {
    if (!IsPickable(look)) {
      merged.looks.push_back(look);
    }
  }
  return merged;
}

std::string LookFileSrc(const MascotPackLook& look, const std::string& file) {
  if (look.files_dir.empty()) {
    return "../icons/mascot/" + file;
  }
  return look.files_dir + "/" + file;
}

std::string LookName(const MascotPackLook& look, const std::string& language) {
  if (look.names.empty()) {
    return {};
  }
  if (const auto it = look.names.find(language); it != look.names.end()) {
    return it->second;
  }
  const std::string primary = language.substr(0, language.find('-'));
  for (const auto& [tag, name] : look.names) {
    if (tag.substr(0, tag.find('-')) == primary) {
      return name;
    }
  }
  if (const auto it = look.names.find("en"); it != look.names.end()) {
    return it->second;
  }
  return look.names.begin()->second;
}

void SetMascotDrawObserver(std::function<void(MascotDrawEvent, const MascotPackLook&)> observer) {
  g_draw_observer = std::move(observer);
}

void NoteMascotDraw(const MascotDrawEvent event, const MascotPackLook& look) {
  if (g_draw_observer) {
    g_draw_observer(event, look);
  }
}

bool IsPackLookId(const std::string_view id) {
  if (id.empty() || id.size() > 32) {
    return false;
  }
  for (const char c : id) {
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
      return false;
    }
  }
  return true;
}

bool IsStorableLookPref(const std::string_view pref) {
  return pref == "auto" || IsPackLookId(pref);
}

const MascotPackLook* FindLook(const std::string_view id, const MascotPack& pack) {
  for (const MascotPackLook& look : pack.looks) {
    if (look.id == id) {
      return &look;
    }
  }
  return nullptr;
}

const MascotPackLook& LookOrDefault(const std::string_view id, const MascotPack& pack) {
  if (const MascotPackLook* look = FindLook(id, pack)) {
    return *look;
  }
  if (const MascotPackLook* look = FindLook(kDefaultLook, pack)) {
    return *look;
  }
  return *FindLook(kDefaultLook, BuiltInMascotPack());
}

bool IsLookPref(const std::string_view pref, const MascotPack& pack) {
  if (pref == "auto") {
    return true;
  }
  const MascotPackLook* look = FindLook(pref, pack);
  return look != nullptr && IsPickable(*look);
}

int WeekdayOf(const int year, const int month, const int day) {
  static constexpr int kOffset[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  const int y = month < 3 ? year - 1 : year;
  return (y + y / 4 - y / 100 + y / 400 + kOffset[((month - 1) % 12 + 12) % 12] + day) % 7;
}

std::string LookForDate(const int year, const int month, const int day, const MascotPack& pack) {
  for (const MascotPackLook& look : pack.looks) {
    for (const MascotDays& days : look.days) {
      if (Holds(days, year, month, day)) {
        return look.id;
      }
    }
  }
  const int weekday = WeekdayOf(year, month, day);
  for (const MascotPackLook& look : pack.looks) {
    if (look.weekday == weekday) {
      return look.id;
    }
  }
  return LookOrDefault(kDefaultLook, pack).id;
}

std::string ResolveLook(const std::string_view pref, const int year, const int month, const int day,
                        const MascotPack& pack) {
  if (pref != "auto" && IsLookPref(pref, pack)) {
    return std::string(pref);
  }
  return LookForDate(year, month, day, pack);
}

} // namespace pbr

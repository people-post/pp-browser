#include "gui/shell/MascotFigure.h"

#include "gui/shell/MascotLook.h"
#include "lib/ui/CalendarHelper.h"

#include <string>

namespace pbr {

namespace {

// The layers of the AI dot's figure (assets/samples/window_shell.rml, #shell-ai-dot), in the order the shell draws them:
// part 0 the back bubble, 1 the front bubble, 2 the particles over both. ai_dot_model_test compares this list with the
// shell's markup look by look, so the two cannot drift apart.
constexpr MascotLayer kLayers[] = {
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

} // namespace

std::span<const MascotLayer> MascotLayers() {
  return kLayers;
}

std::string MascotFigureRml(const char parts) {
  std::string part_rml[3];
  std::string open_group[3]; // the group whose div is open in each part ("" none)
  for (const MascotLayer& layer : kLayers) {
    bool used = false;
    for (const char* look = layer.looks; *look != '\0'; ++look) {
      used = used || *look == parts;
    }
    if (!used) {
      continue;
    }
    std::string& out = part_rml[layer.part];
    const std::string group = layer.group ? layer.group : "";
    if (group != open_group[layer.part]) {
      if (!open_group[layer.part].empty()) {
        out += "</div>";
      }
      if (!group.empty()) {
        out += "<div class=\"ai-dot-layer " + group + "\">";
      }
      open_group[layer.part] = group;
    }
    out += "<svg class=\"ai-dot-layer";
    if (layer.classes[0] != '\0') {
      out += ' ';
      out += layer.classes;
    }
    out += "\" src=\"../icons/mascot/";
    out += layer.src;
    out += "\"></svg>";
  }
  for (int part = 0; part < 3; ++part) {
    if (!open_group[part].empty()) {
      part_rml[part] += "</div>";
    }
  }
  return "<div class=\"ai-dot-figure\"><div class=\"ai-dot-part ai-dot-back\">" + part_rml[0] +
         "</div><div class=\"ai-dot-part ai-dot-front\">" + part_rml[1] + "</div>" + part_rml[2] + "</div>";
}

namespace {
std::optional<MascotDate> g_date_override;
} // namespace

std::optional<MascotDate> ParseMascotDate(const std::string_view iso) {
  if (iso.size() != 10 || iso[4] != '-' || iso[7] != '-') {
    return std::nullopt;
  }
  int fields[3] = {0, 0, 0};
  const size_t starts[3] = {0, 5, 8};
  const size_t lengths[3] = {4, 2, 2};
  for (int i = 0; i < 3; ++i) {
    for (size_t k = starts[i]; k < starts[i] + lengths[i]; ++k) {
      if (iso[k] < '0' || iso[k] > '9') {
        return std::nullopt;
      }
      fields[i] = fields[i] * 10 + (iso[k] - '0');
    }
  }
  const int year = fields[0];
  const int month = fields[1];
  const int day = fields[2];
  static constexpr int kDays[12] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
  if (year < 1 || month < 1 || month > 12 || day < 1 || day > kDays[month - 1] || (month == 2 && day == 29 && !leap)) {
    return std::nullopt;
  }
  return MascotDate{year, month, day};
}

std::optional<MascotDate> MascotDateOverride(const std::string_view config_value, const bool dev_build,
                                             const std::string_view build_default) {
  if (!dev_build && build_default.empty()) {
    return std::nullopt;
  }
  if (std::optional<MascotDate> date = ParseMascotDate(config_value)) {
    return date;
  }
  return ParseMascotDate(build_default);
}

void SetMascotDateOverride(const std::optional<MascotDate> date) {
  g_date_override = date;
}

MascotDate MascotToday() {
  if (g_date_override) {
    return *g_date_override;
  }
  const TodayYmd today = TodayLocalDate();
  return {today.year, today.month, today.day};
}

char ResolveLookToday(const std::string_view pref) {
  const MascotDate today = MascotToday();
  return ResolveLook(pref, today.year, today.month, today.day);
}

} // namespace pbr

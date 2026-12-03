#include "gui/shell/MascotFigure.h"

#include "lib/ui/CalendarHelper.h"

#include <string>

namespace pbr {

namespace {
/** `text` for a double-quoted RML attribute (a pack's folder is a path on the device: it may hold `&`). */
std::string AttributeText(const std::string& text) {
  std::string out;
  for (const char c : text) {
    switch (c) {
      case '&':
        out += "&amp;";
        break;
      case '"':
        out += "&quot;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      default:
        out += c;
    }
  }
  return out;
}
} // namespace

std::string MascotFigureRml(const std::string_view look) {
  std::string part_rml[3];
  std::string open_group[3]; // the group whose div is open in each part ("" none)
  const MascotPackLook& drawn = LookOrDefault(look);
  for (const MascotPackLayer& layer : drawn.layers) {
    std::string& out = part_rml[layer.part];
    const std::string& group = layer.group;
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
    if (!layer.classes.empty()) {
      out += ' ';
      out += layer.classes;
    }
    out += "\" src=\"";
    out += AttributeText(LookFileSrc(drawn, layer.src));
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

std::string ResolveLookToday(const std::string_view pref) {
  const MascotDate today = MascotToday();
  return ResolveLook(pref, today.year, today.month, today.day);
}

} // namespace pbr

#include "gui/shell/MascotPackRules.h"

#include "gui/shell/AiDotModel.h"
#include "gui/shell/MascotPack.h"

#include <cctype>
#include <map>
#include <optional>
#include <cstdlib>
#include <sstream>
#include <vector>

namespace pbr {

namespace {

/** The figure's own boxes (MascotFigureRml): a step may name them too. */
constexpr const char* kFigureClasses[] = {"ai-dot-layer", "ai-dot-figure", "ai-dot-part", "ai-dot-back",
                                          "ai-dot-front"};

std::string Lower(std::string_view text) {
  std::string out(text);
  for (char& c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

std::string Trim(std::string_view text) {
  size_t a = 0;
  size_t b = text.size();
  while (a < b && std::isspace(static_cast<unsigned char>(text[a]))) {
    ++a;
  }
  while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1]))) {
    --b;
  }
  return std::string(text.substr(a, b - a));
}

std::vector<std::string> Split(std::string_view text, const char by) {
  std::vector<std::string> parts;
  size_t start = 0;
  for (size_t i = 0; i <= text.size(); ++i) {
    if (i == text.size() || text[i] == by) {
      parts.push_back(Trim(text.substr(start, i - start)));
      start = i + 1;
    }
  }
  return parts;
}

std::vector<std::string> Words(std::string_view text) {
  std::vector<std::string> words;
  std::istringstream in{std::string(text)};
  for (std::string word; in >> word;) {
    words.push_back(word);
  }
  return words;
}

bool IsIdent(std::string_view s) {
  if (s.empty()) {
    return false;
  }
  for (const char c : s) {
    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_')) {
      return false;
    }
  }
  return true;
}

/** A number with an optional unit; false when `token` is not one. */
bool ParseNumber(const std::string& token, double& value, std::string& unit) {
  if (token.empty()) {
    return false;
  }
  char* end = nullptr;
  value = std::strtod(token.c_str(), &end);
  if (end == token.c_str()) {
    return false;
  }
  unit = std::string(end);
  for (const char c : unit) {
    if (!(std::isalpha(static_cast<unsigned char>(c)) || c == '%')) {
      return false;
    }
  }
  // strtod also reads "inf", "nan" and hex: only plain decimals.
  for (const char* p = token.c_str(); p != end; ++p) {
    if (!(std::isdigit(static_cast<unsigned char>(*p)) || *p == '.' || *p == '-' || *p == '+')) {
      return false;
    }
  }
  return true;
}

bool IsTime(const std::string& token) {
  double value = 0;
  std::string unit;
  return ParseNumber(token, value, unit) && value >= 0 && (unit == "s" || unit == "ms");
}

/** A time in milliseconds (IsTime first). */
double TimeMs(const std::string& token) {
  double value = 0;
  std::string unit;
  ParseNumber(token, value, unit);
  return unit == "s" ? value * 1000 : value;
}

/** The shortest animation or transition a pack may run (shorter ones would ask for frames for nothing). */
constexpr double kMinDurationMs = 100;
/** Per look: style rules, @keyframes, stops in one @keyframes, animation and transition declarations. */
constexpr int kMaxRules = 64;
constexpr int kMaxKeyframes = 16;
constexpr int kMaxStops = 32;
constexpr int kMaxAnimations = 32;

bool IsTweening(const std::string& word) {
  static const std::set<std::string> kCss = {"linear", "ease", "ease-in", "ease-out", "ease-in-out"};
  if (kCss.count(word) != 0) {
    return true;
  }
  static const char* const kFamilies[] = {"back",   "bounce",    "circular", "cubic",   "elastic", "exponential",
                                          "linear", "quadratic", "quartic",  "quintic", "sine"};
  for (const char* family : kFamilies) {
    for (const char* way : {"-in", "-out", "-in-out"}) {
      if (word == std::string(family) + way) {
        return true;
      }
    }
  }
  return false;
}

bool IsAnimationKeyword(const std::string& word) {
  static const std::set<std::string> kWords = {"infinite", "normal",   "reverse",   "alternate", "alternate-reverse",
                                               "none",     "forwards", "backwards", "both",      "running",
                                               "paused"};
  return kWords.count(word) != 0 || IsTweening(word);
}

/** `prefix` (`pack-<id>-`) and more of `[a-z0-9-]`. */
bool IsPackName(const std::string& word, const std::string& prefix) {
  if (word.size() <= prefix.size() || word.compare(0, prefix.size(), prefix) != 0 || word.size() > 96) {
    return false;
  }
  for (const char c : word) {
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
      return false;
    }
  }
  return true;
}

/** `durations_only`: animation-duration / transition-duration (every time is a duration); else the shorthand, whose
 * first time is the duration (the second, a delay, may be 0). */
std::string CheckDurations(const std::string& item, const bool durations_only) {
  bool first = true;
  for (const std::string& word : Words(item)) {
    if (!IsTime(word)) {
      continue;
    }
    if ((durations_only || first) && TimeMs(word) < kMinDurationMs) {
      return "an animation or transition shorter than 100 ms";
    }
    first = false;
  }
  return {};
}

std::string CheckAnimation(const std::string& value, const std::string& name_prefix, const std::string& property) {
  for (const std::string& item : Split(value, ',')) {
    if (item.empty()) {
      return "an empty animation";
    }
    if (property == "animation" || property == "animation-duration") {
      if (std::string problem = CheckDurations(item, property == "animation-duration"); !problem.empty()) {
        return problem;
      }
    }
    for (const std::string& word : Words(item)) {
      double number = 0;
      std::string unit;
      if (IsTime(word) || (ParseNumber(word, number, unit) && unit.empty() && number >= 0) ||
          IsAnimationKeyword(word) || IsPackName(word, name_prefix)) {
        continue;
      }
      return "an animation word that is neither a time, a keyword nor a " + name_prefix + "… name";
    }
  }
  return {};
}

std::string CheckTransition(const std::string& value, const std::string& property) {
  static const std::set<std::string> kProperties = {"transform", "transform-origin", "opacity", "visibility", "all",
                                                    "none"};
  for (const std::string& item : Split(value, ',')) {
    if (item.empty()) {
      return "an empty transition";
    }
    if (property == "transition" || property == "transition-duration") {
      if (std::string problem = CheckDurations(item, property == "transition-duration"); !problem.empty()) {
        return problem;
      }
    }
    for (const std::string& word : Words(item)) {
      if (IsTime(word) || IsTweening(word) || kProperties.count(word) != 0) {
        continue;
      }
      return "a transition word that is neither a time, a tweening nor an allowed property";
    }
  }
  return {};
}

/** One transform function's arguments (comma or space separated). */
std::vector<std::string> Arguments(const std::string& inside) {
  std::string spaced = inside;
  for (char& c : spaced) {
    if (c == ',') {
      c = ' ';
    }
  }
  return Words(spaced);
}

std::string CheckTransform(const std::string& value) {
  if (value == "none") {
    return {};
  }
  size_t i = 0;
  bool any = false;
  while (i < value.size()) {
    while (i < value.size() && std::isspace(static_cast<unsigned char>(value[i]))) {
      ++i;
    }
    if (i == value.size()) {
      break;
    }
    const size_t open = value.find('(', i);
    const size_t close = value.find(')', i);
    if (open == std::string::npos || close == std::string::npos || close < open) {
      return "a transform that is not a list of functions";
    }
    const std::string name = Trim(std::string_view(value).substr(i, open - i));
    const std::vector<std::string> args = Arguments(value.substr(open + 1, close - open - 1));
    if (args.empty() || args.size() > 2) {
      return "a transform function with no or too many arguments";
    }
    for (const std::string& arg : args) {
      double number = 0;
      std::string unit;
      if (!ParseNumber(arg, number, unit)) {
        return "a transform argument that is not a number";
      }
      if (name == "rotate" || name == "rotateZ") {
        if (args.size() != 1 || !(unit == "deg" || unit == "rad" || unit == "turn" || (unit.empty() && number == 0))) {
          return "a rotate that is not one angle";
        }
      } else if (name == "scale" || name == "scaleX" || name == "scaleY") {
        if (!unit.empty() || number < 0.5 || number > 1.5 || (name != "scale" && args.size() != 1)) {
          return "a scale outside 0.5-1.5";
        }
      } else if (name == "translate" || name == "translateX" || name == "translateY") {
        const bool zero = number == 0 && (unit.empty() || unit == "%" || unit == "dp" || unit == "px");
        if (!zero && (unit != "%" || number < -50 || number > 50)) {
          return "a translate beyond half the mascot's box (percent only, at most 50)";
        }
        if (name != "translate" && args.size() != 1) {
          return "a translate with too many arguments";
        }
      } else {
        return "a transform function other than rotate, scale and translate";
      }
    }
    any = true;
    i = close + 1;
  }
  return any ? std::string() : std::string("an empty transform");
}

std::string CheckTransformOrigin(const std::string& value) {
  static const std::set<std::string> kWords = {"left", "center", "right", "top", "bottom"};
  const std::vector<std::string> words = Words(value);
  if (words.empty() || words.size() > 3) {
    return "a transform-origin of no or too many values";
  }
  for (size_t k = 0; k < words.size(); ++k) {
    double number = 0;
    std::string unit;
    if (kWords.count(words[k]) != 0 && k < 2) {
      continue;
    }
    if (ParseNumber(words[k], number, unit) &&
        ((unit == "%" && number >= 0 && number <= 100 && k < 2) || (number == 0 && unit != "%"))) {
      continue;
    }
    return "a transform-origin outside the mascot's box";
  }
  return {};
}

std::string CheckDeclarations(const std::string& block, const std::string& name_prefix, int& animations) {
  for (const std::string& declaration : Split(block, ';')) {
    if (declaration.empty()) {
      continue;
    }
    const size_t colon = declaration.find(':');
    if (colon == std::string::npos) {
      return "a declaration without a colon";
    }
    const std::string property = Lower(Trim(std::string_view(declaration).substr(0, colon)));
    const std::string value = Trim(std::string_view(declaration).substr(colon + 1));
    if (value.empty()) {
      return "an empty value for " + property;
    }
    std::string problem;
    if (property == "transform") {
      problem = CheckTransform(value);
    } else if (property == "transform-origin") {
      problem = CheckTransformOrigin(value);
    } else if (property == "opacity") {
      double number = 0;
      std::string unit;
      if (!ParseNumber(value, number, unit) || !unit.empty() || number < 0 || number > 1) {
        problem = "an opacity outside 0-1";
      }
    } else if (property == "visibility") {
      if (value != "visible" && value != "hidden") {
        problem = "a visibility other than visible or hidden";
      }
    } else if (property == "animation" || property == "animation-name" || property == "animation-duration" ||
               property == "animation-delay" || property == "animation-iteration-count" ||
               property == "animation-direction" || property == "animation-fill-mode" ||
               property == "animation-timing-function" || property == "animation-play-state") {
      problem = CheckAnimation(value, name_prefix, property);
      if (++animations > kMaxAnimations) {
        problem = "more than 32 animation and transition declarations in one look";
      }
    } else if (property == "transition" || property == "transition-property" || property == "transition-duration" ||
               property == "transition-delay" || property == "transition-timing-function") {
      problem = CheckTransition(value, property);
      if (++animations > kMaxAnimations) {
        problem = "more than 32 animation and transition declarations in one look";
      }
    } else {
      problem = "the property " + property + " (not on the list)";
    }
    if (!problem.empty()) {
      return problem;
    }
  }
  return {};
}

std::string CheckSelector(const std::string& selector, const std::string& root_class) {
  for (const char c : selector) {
    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' || c == '>' ||
          std::isspace(static_cast<unsigned char>(c)))) {
      return "a selector with a character other than classes, spaces and '>'";
    }
  }
  // Steps: compounds of classes, joined by spaces (descendant) or '>' (child).
  std::string spaced;
  for (const char c : selector) {
    spaced += c == '>' ? ' ' : c;
  }
  const std::vector<std::string> compounds = Words(spaced);
  if (compounds.size() < 2) {
    return "a selector that styles the mascot's own element (it must name a part inside it)";
  }
  static const std::set<std::string> kState = [] {
    std::set<std::string> state = {"ai-dot--shown", "ai-dot--pack"};
    for (int idle = static_cast<int>(AiDotIdle::Sway); idle <= static_cast<int>(AiDotIdle::Float); ++idle) {
      state.insert(std::string("ai-dot--") + AiDotModel::IdleName(static_cast<AiDotIdle>(idle)));
    }
    return state;
  }();
  for (size_t k = 0; k < compounds.size(); ++k) {
    const std::string& compound = compounds[k];
    if (compound.empty() || compound[0] != '.') {
      return "a selector step that is not a class";
    }
    const std::vector<std::string> classes = Split(std::string_view(compound).substr(1), '.');
    for (size_t j = 0; j < classes.size(); ++j) {
      const std::string& name = classes[j];
      if (!IsIdent(name)) {
        return "a selector with an empty or odd class";
      }
      if (k == 0) {
        if (j == 0 ? name != root_class : kState.count(name) == 0) {
          return j == 0 ? "a selector that does not start ." + root_class
                        : "a class on the mascot's element that is not a state class";
        }
        continue;
      }
      bool known = MascotLayerClassWhitelist().count(name) != 0;
      for (const char* figure : kFigureClasses) {
        known = known || name == figure;
      }
      if (!known) {
        return "a selector class that is not one of the mascot's parts";
      }
    }
  }
  return {};
}

std::string CheckKeyframeSelectors(const std::string& selectors) {
  for (const std::string& stop : Split(selectors, ',')) {
    double number = 0;
    std::string unit;
    if (stop == "from" || stop == "to" ||
        (ParseNumber(stop, number, unit) && unit == "%" && number >= 0 && number <= 100)) {
      continue;
    }
    return "a keyframe stop that is not from, to or a percentage";
  }
  return {};
}

/** A tag's attributes (name -> value; names lower case), after its name. Malformed text gives what it could read. */
std::map<std::string, std::string> Attributes(std::string_view text) {
  std::map<std::string, std::string> out;
  size_t i = 0;
  while (i < text.size()) {
    while (i < text.size() && (std::isspace(static_cast<unsigned char>(text[i])) || text[i] == '/')) {
      ++i;
    }
    const size_t name_start = i;
    while (i < text.size() && text[i] != '=' && !std::isspace(static_cast<unsigned char>(text[i])) && text[i] != '/') {
      ++i;
    }
    const std::string name = Lower(text.substr(name_start, i - name_start));
    while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) {
      ++i;
    }
    if (i >= text.size() || text[i] != '=') {
      if (!name.empty()) {
        out[name] = "";
      }
      continue;
    }
    ++i;
    while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) {
      ++i;
    }
    if (i >= text.size() || (text[i] != '"' && text[i] != '\'')) {
      break;
    }
    const char quote = text[i++];
    const size_t end = text.find(quote, i);
    if (end == std::string_view::npos) {
      break;
    }
    out[name] = std::string(text.substr(i, end - i));
    i = end + 1;
  }
  return out;
}

/** Limits on one picture: elements, nesting, and `<use>` (each only to an element with no `<use>` in it). */
constexpr int kMaxSvgElements = 2000;
constexpr size_t kMaxSvgDepth = 32;
constexpr int kMaxSvgUses = 16;

/** The text from `i` up to the next `stop`, which must come before any of `bad`; npos when none. */
size_t Until(const std::string& text, const size_t i, const char stop, const char* bad) {
  for (size_t k = i; k < text.size(); ++k) {
    if (text[k] == stop) {
      return k;
    }
    for (const char* b = bad; *b; ++b) {
      if (text[k] == *b) {
        return std::string::npos;
      }
    }
  }
  return std::string::npos;
}

} // namespace

const std::set<std::string>& MascotLayerClassWhitelist() {
  static const std::set<std::string> whitelist = [] {
    std::set<std::string> names;
    for (const MascotPackLook& look : BuiltInMascotPack().looks) {
      for (const MascotPackLayer& layer : look.layers) {
        for (const std::string& name : Words(layer.classes)) {
          names.insert(name);
        }
        if (!layer.group.empty()) {
          names.insert(layer.group);
        }
      }
    }
    return names;
  }();
  return whitelist;
}

std::string CheckLayerClasses(const std::string_view classes) {
  for (const std::string& name : Words(classes)) {
    if (MascotLayerClassWhitelist().count(name) == 0) {
      return "a layer class that is not one of the built-in looks' ai-dot- classes";
    }
  }
  return {};
}

std::optional<std::string> StripRcssComments(const std::string_view rcss) {
  std::string text;
  for (size_t i = 0; i < rcss.size(); ++i) {
    if (rcss.compare(i, 2, "/*") == 0) {
      const size_t end = rcss.find("*/", i + 2);
      if (end == std::string_view::npos) {
        return std::nullopt;
      }
      text += ' ';
      i = end + 1;
      continue;
    }
    text += rcss[i];
  }
  return text;
}

std::string CheckLookRcss(const std::string_view rcss, const std::string_view look_id) {
  // Comments out first (an unclosed one refuses the whole text). ReadMascotPackFile keeps this stripped text, so the
  // text checked is the text put into the document.
  const std::optional<std::string> stripped = StripRcssComments(rcss);
  if (!stripped) {
    return "an unclosed comment";
  }
  const std::string& text = *stripped;
  for (const char c : text) {
    const auto u = static_cast<unsigned char>(c);
    if (c == '"' || c == '\'' || c == '\\' || c == '!' || c == '<' || u == 0x7f ||
        (u < 0x20 && c != '\t' && c != '\n' && c != '\r')) {
      return "a string, escape, !important or control character";
    }
  }
  if (Lower(text).find("url(") != std::string::npos) {
    return "a url()";
  }
  const std::string root_class = "ai-dot--pack-" + std::string(look_id);
  const std::string name_prefix = "pack-" + std::string(look_id) + "-";
  int rules = 0;
  int keyframes = 0;
  int animations = 0;
  size_t i = 0;
  while (true) {
    while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) {
      ++i;
    }
    if (i >= text.size()) {
      return {};
    }
    if (text[i] == '@') {
      const size_t brace = Until(text, i, '{', "};");
      if (brace == std::string::npos) {
        return "an at-rule without a block";
      }
      const std::vector<std::string> head = Words(std::string_view(text).substr(i + 1, brace - i - 1));
      if (head.size() != 2 || Lower(head[0]) != "keyframes") {
        return "an at-rule other than @keyframes";
      }
      if (!IsPackName(head[1], name_prefix)) {
        return "a @keyframes name that does not start " + name_prefix;
      }
      if (++keyframes > kMaxKeyframes) {
        return "more than 16 @keyframes in one look";
      }
      int stops = 0;
      i = brace + 1;
      while (true) {
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) {
          ++i;
        }
        if (i >= text.size()) {
          return "an unclosed @keyframes";
        }
        if (text[i] == '}') {
          ++i;
          break;
        }
        const size_t open = Until(text, i, '{', "};@");
        if (open == std::string::npos) {
          return "a keyframe without a block";
        }
        if (++stops > kMaxStops) {
          return "more than 32 stops in one @keyframes";
        }
        if (std::string problem = CheckKeyframeSelectors(Trim(std::string_view(text).substr(i, open - i)));
            !problem.empty()) {
          return problem;
        }
        const size_t close = Until(text, open + 1, '}', "{@");
        if (close == std::string::npos) {
          return "an unclosed keyframe";
        }
        if (std::string problem = CheckDeclarations(text.substr(open + 1, close - open - 1), name_prefix, animations);
            !problem.empty()) {
          return problem;
        }
        i = close + 1;
      }
      continue;
    }
    const size_t open = Until(text, i, '{', "};@");
    if (open == std::string::npos) {
      return "a rule without a block";
    }
    if (++rules > kMaxRules) {
      return "more than 64 style rules in one look";
    }
    for (const std::string& selector : Split(std::string_view(text).substr(i, open - i), ',')) {
      if (std::string problem = CheckSelector(selector, root_class); !problem.empty()) {
        return problem;
      }
    }
    const size_t close = Until(text, open + 1, '}', "{@");
    if (close == std::string::npos) {
      return "an unclosed rule";
    }
    if (std::string problem = CheckDeclarations(text.substr(open + 1, close - open - 1), name_prefix, animations);
        !problem.empty()) {
      return problem;
    }
    i = close + 1;
  }
}

std::string CheckMascotSvg(const std::string_view svg) {
  const std::string lower = Lower(svg);
  for (const char* banned :
       {"<!doctype", "<!entity", "<![cdata[", "<script", "<style", "<image", "<foreignobject", "<iframe", "<a ", "<a>",
        "<feimage", "<filter", "<mask", "<pattern", "<fe", "@import", "javascript:", "data:"}) {
    if (lower.find(banned) != std::string::npos) {
      return std::string("a picture with ") + banned;
    }
  }
  // References only inside the picture: url(#id) and href="#id".
  for (size_t at = lower.find("url("); at != std::string::npos; at = lower.find("url(", at + 4)) {
    size_t k = at + 4;
    while (k < lower.size() && (lower[k] == ' ' || lower[k] == '\'' || lower[k] == '"')) {
      ++k;
    }
    if (k >= lower.size() || lower[k] != '#') {
      return "a url() that leaves the picture";
    }
  }
  for (size_t at = lower.find("href"); at != std::string::npos; at = lower.find("href", at + 4)) {
    size_t k = at + 4;
    while (k < lower.size() && std::isspace(static_cast<unsigned char>(lower[k]))) {
      ++k;
    }
    if (k >= lower.size() || lower[k] != '=') {
      return "an href that is not an attribute";
    }
    ++k;
    while (k < lower.size() && std::isspace(static_cast<unsigned char>(lower[k]))) {
      ++k;
    }
    if (k + 1 >= lower.size() || (lower[k] != '"' && lower[k] != '\'') || lower[k + 1] != '#') {
      return "an href that leaves the picture";
    }
  }
  // Well formed: tags balance, one root <svg>, nothing after it.
  std::vector<std::string> open_tags;
  std::vector<std::string> open_ids;      // beside open_tags: each open element's id ("" none)
  std::vector<bool> open_has_use;         // beside open_tags: a <use> inside it so far
  std::map<std::string, bool> id_has_use; // every id seen: whether its element is or holds a <use>
  std::vector<std::string> use_targets;
  int elements = 0;
  bool root_seen = false;
  size_t i = 0;
  while (i < svg.size()) {
    const char c = svg[i];
    if (c != '<') {
      if (open_tags.empty() && !std::isspace(static_cast<unsigned char>(c))) {
        return "text outside the <svg> element";
      }
      ++i;
      continue;
    }
    if (svg.compare(i, 4, "<!--") == 0) {
      const size_t end = svg.find("-->", i + 4);
      if (end == std::string_view::npos) {
        return "an unclosed comment";
      }
      i = end + 3;
      continue;
    }
    if (svg.compare(i, 2, "<?") == 0) {
      const size_t end = svg.find("?>", i + 2);
      if (end == std::string_view::npos || root_seen) {
        return "a processing instruction out of place";
      }
      i = end + 2;
      continue;
    }
    // A tag: find its end outside quoted attribute values.
    size_t k = i + 1;
    char quote = 0;
    for (; k < svg.size(); ++k) {
      if (quote != 0) {
        if (svg[k] == quote) {
          quote = 0;
        } else if (svg[k] == '<') {
          return "a '<' inside an attribute";
        }
      } else if (svg[k] == '"' || svg[k] == '\'') {
        quote = svg[k];
      } else if (svg[k] == '<') {
        return "a '<' inside a tag";
      } else if (svg[k] == '>') {
        break;
      }
    }
    if (k >= svg.size()) {
      return "an unclosed tag";
    }
    const std::string_view inner = svg.substr(i + 1, k - i - 1);
    const bool closing = !inner.empty() && inner[0] == '/';
    const bool self_closing = !inner.empty() && inner.back() == '/';
    std::string_view rest = closing ? inner.substr(1) : inner;
    size_t name_end = 0;
    while (name_end < rest.size() && (std::isalnum(static_cast<unsigned char>(rest[name_end])) ||
                                      rest[name_end] == ':' || rest[name_end] == '-' || rest[name_end] == '_')) {
      ++name_end;
    }
    const std::string name = Lower(rest.substr(0, name_end));
    if (name.empty()) {
      return "a tag without a name";
    }
    if (!closing) {
      // Event attributes (onload=, onclick=, …).
      const std::string attributes = Lower(rest.substr(name_end));
      for (size_t at = attributes.find("on"); at != std::string::npos; at = attributes.find("on", at + 2)) {
        if (at > 0 && std::isspace(static_cast<unsigned char>(attributes[at - 1]))) {
          size_t e = at + 2;
          while (e < attributes.size() && std::isalpha(static_cast<unsigned char>(attributes[e]))) {
            ++e;
          }
          while (e < attributes.size() && std::isspace(static_cast<unsigned char>(attributes[e]))) {
            ++e;
          }
          if (e > at + 2 && e < attributes.size() && attributes[e] == '=') {
            return "an event attribute";
          }
        }
      }
    }
    if (closing) {
      if (open_tags.empty() || open_tags.back() != name) {
        return "tags that do not balance";
      }
      if (!open_ids.back().empty()) {
        id_has_use[open_ids.back()] = open_has_use.back();
      }
      const bool had_use = open_has_use.back();
      open_tags.pop_back();
      open_ids.pop_back();
      open_has_use.pop_back();
      if (had_use && !open_has_use.empty()) {
        open_has_use.back() = true;
      }
    } else {
      if (open_tags.empty()) {
        if (root_seen || name != "svg") {
          return "a root element other than one <svg>";
        }
        root_seen = true;
      }
      if (++elements > kMaxSvgElements) {
        return "a picture with more than 2000 elements";
      }
      const std::map<std::string, std::string> attributes = Attributes(rest.substr(name_end));
      const auto id = attributes.find("id");
      const std::string element_id = id != attributes.end() ? id->second : std::string();
      const bool is_use = name == "use";
      if (is_use) {
        if (static_cast<int>(use_targets.size()) >= kMaxSvgUses) {
          return "a picture with more than 16 <use>";
        }
        auto href = attributes.find("href");
        if (href == attributes.end()) {
          href = attributes.find("xlink:href");
        }
        if (href == attributes.end() || href->second.size() < 2 || href->second[0] != '#') {
          return "a <use> without an href to an element of the picture";
        }
        use_targets.push_back(href->second.substr(1));
        if (!open_has_use.empty()) {
          open_has_use.back() = true;
        }
      }
      if (!self_closing) {
        if (open_tags.size() >= kMaxSvgDepth) {
          return "a picture nested deeper than 32";
        }
        open_tags.push_back(name);
        open_ids.push_back(element_id);
        open_has_use.push_back(is_use);
      } else if (open_tags.empty()) {
        return "an empty <svg/>";
      } else if (!element_id.empty()) {
        id_has_use[element_id] = is_use;
      }
    }
    i = k + 1;
  }
  if (!root_seen) {
    return "no <svg> element";
  }
  if (!open_tags.empty()) {
    return "an unclosed element";
  }
  // A <use> repeats one element that holds no <use> itself (no chains, so no exponential drawing).
  for (const std::string& target : use_targets) {
    const auto found = id_has_use.find(target);
    if (found == id_has_use.end() || found->second) {
      return "a <use> of an element that is missing or holds a <use>";
    }
  }
  return {};
}

} // namespace pbr

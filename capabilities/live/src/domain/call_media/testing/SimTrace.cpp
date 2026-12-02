#include "domain/call_media/testing/SimTrace.h"

#include <utility>

namespace pbr::live_testing {
namespace {

bool StartsWith(const std::string& text, const std::string& prefix) {
  return text.compare(0, prefix.size(), prefix) == 0;
}

std::string LineText(const SimTraceLine& line) {
  return "+" + std::to_string(line.at_ms) + " " + line.who + " " + line.what + "\n";
}

} // namespace

void SimTrace::Add(int64_t at_ms, std::string who, std::string what) {
  lines_.push_back(SimTraceLine{at_ms, std::move(who), std::move(what)});
}

std::vector<SimTraceLine> SimTrace::Of(const std::string& who) const {
  std::vector<SimTraceLine> out;
  for (const SimTraceLine& line : lines_) {
    if (line.who == who) {
      out.push_back(line);
    }
  }
  return out;
}

size_t SimTrace::Count(const std::string& who, const std::string& prefix) const {
  size_t n = 0;
  for (const SimTraceLine& line : lines_) {
    if ((who.empty() || line.who == who) && StartsWith(line.what, prefix)) {
      ++n;
    }
  }
  return n;
}

std::string SimTrace::Text() const {
  return TextWithout({});
}

std::string SimTrace::TextWithout(const std::vector<std::string>& skip) const {
  std::string out;
  for (const SimTraceLine& line : lines_) {
    bool skipped = false;
    for (const std::string& prefix : skip) {
      skipped = skipped || StartsWith(line.what, prefix);
    }
    if (!skipped) {
      out += LineText(line);
    }
  }
  return out;
}

} // namespace pbr::live_testing

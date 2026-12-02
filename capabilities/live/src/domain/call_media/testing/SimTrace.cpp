#include "domain/call_media/testing/SimTrace.h"

#include <algorithm>
#include <tuple>
#include <utility>

namespace pbr::live_testing {
namespace {

bool Skipped(const std::string& what, const std::vector<std::string>& skip) {
  return std::any_of(skip.begin(), skip.end(),
                     [&](const std::string& prefix) { return what.compare(0, prefix.size(), prefix) == 0; });
}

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

std::string SimTrace::GoldenText(const std::vector<std::string>& skip) const {
  std::vector<SimTraceLine> kept;
  for (const SimTraceLine& line : lines_) {
    if (!Skipped(line.what, skip)) {
      kept.push_back(line);
    }
  }
  std::stable_sort(kept.begin(), kept.end(), [](const SimTraceLine& a, const SimTraceLine& b) {
    return std::tie(a.at_ms, a.who, a.what) < std::tie(b.at_ms, b.who, b.what);
  });
  std::string out;
  for (const SimTraceLine& line : kept) {
    out += LineText(line);
  }
  return out;
}

} // namespace pbr::live_testing

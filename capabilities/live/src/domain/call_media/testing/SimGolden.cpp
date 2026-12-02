#include "domain/call_media/testing/SimGolden.h"

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <vector>

namespace pbr::live_testing {
namespace {

std::vector<std::string> SplitLines(const std::string& text) {
  std::vector<std::string> lines;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    lines.push_back(line);
  }
  return lines;
}

} // namespace

bool UpdatingGoldenTraces() {
  const char* update = std::getenv("PP_UPDATE_LIVE_TRACES");
  return update != nullptr && std::string(update) == "1";
}

SimGoldenCheck CheckGoldenTrace(const std::string& path, const std::string& actual) {
  if (UpdatingGoldenTraces()) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << actual;
    out.close();
    if (!out) {
      return {false, "could not write " + path};
    }
    return {true, "wrote " + path};
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return {false, "no golden trace " + path + " (PP_UPDATE_LIVE_TRACES=1 writes it); the trace:\n" + actual};
  }
  std::ostringstream expected_text;
  expected_text << in.rdbuf();
  const std::string expected = expected_text.str();
  if (expected == actual) {
    return {true, {}};
  }
  const std::vector<std::string> want = SplitLines(expected);
  const std::vector<std::string> got = SplitLines(actual);
  size_t i = 0;
  while (i < want.size() && i < got.size() && want[i] == got[i]) {
    ++i;
  }
  std::string message = "the trace differs from " + path + " at line " + std::to_string(i + 1) +
                        ":\n  golden: " + (i < want.size() ? want[i] : std::string("(end)")) +
                        "\n  now:    " + (i < got.size() ? got[i] : std::string("(end)")) +
                        "\n(PP_UPDATE_LIVE_TRACES=1 rewrites it, for a change on purpose.) The trace now:\n" + actual;
  return {false, message};
}

} // namespace pbr::live_testing

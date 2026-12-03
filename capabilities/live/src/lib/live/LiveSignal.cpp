#include "lib/live/LiveSignal.h"

#include <iterator>

namespace pbr {

const char* LiveSignalName(const LiveSignal& signal) {
  static constexpr const char* kNames[] = {"seat_notice",      "seat_trouble",    "seat_refused", "punch",
                                           "gave_up_reaching", "keyframe_wanted", "caps"};
  static_assert(std::size(kNames) == std::variant_size_v<LiveSignal>, "a name per signal");
  return kNames[signal.index()];
}

} // namespace pbr

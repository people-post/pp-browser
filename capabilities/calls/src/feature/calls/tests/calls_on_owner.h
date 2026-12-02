#pragma once

#include "feature/live/testing/OnOwner.h"

#include <utility>

namespace pbr {

/** Run `run` on the calls owner (the media sessions' owner) and return its result. */
template <typename F>
auto OnCallsOwner(F&& run) -> decltype(run()) {
  return OnMediaSessionsOwner(std::forward<F>(run));
}

} // namespace pbr

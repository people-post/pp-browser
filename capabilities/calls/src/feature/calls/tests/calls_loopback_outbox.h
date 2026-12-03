#pragma once

#include "feature/live/testing/LoopbackOutbox.h"

namespace pbr {

/** Calls' tests' name for live's test loopback (renamed with the rest in S5, LS003). */
template <typename Event>
using CallsLoopbackOutbox = LoopbackOutbox<Event>;

} // namespace pbr

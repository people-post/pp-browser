#pragma once

#include "feature/live/LiveSendPort.h"
#include "lib/live/LiveKeyRing.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_set>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * What a path's data threads may read (live-sessions DESIGN § Threads rule 2): the owner builds it, publishes it whole
 * (`std::shared_ptr<const LivePathView>`) and swaps it on every change; a data thread loads it once per frame and never
 * holds owner state. Immutable once published.
 */
struct LivePathView {
  /** The session's key ring (one per session, rule 3), once a seat is live; null before (frames are dropped). */
  std::shared_ptr<LiveKeyRing> keys;
  /** The others' streams the session takes; a frame of any other is dropped. */
  std::unordered_set<uint32_t> wanted;
  /** This device's publisher stream (0: none). */
  uint32_t local_stream_id = 0;
  /** The product's AEAD context for the frames (e.g. calls' "call-media-sfu|<call id>"): live never spells it. */
  std::string frame_context;
  /** Where sealed frames go (null: no transport now; a closed port takes nothing). */
  std::shared_ptr<LiveSendPort> send;
};

} // namespace pbr

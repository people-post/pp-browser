#pragma once

#include <cstdint>
#include <functional>
#include <vector>

namespace pbr {

/**
 * An encoded media packet (the session's user carries it, e.g. as an N021 MediaDataFrame): what a media engine hands
 * its send function and is given back on receive. Neutral and headless (live-sessions S3): a live session's legs carry
 * it without the engine (MediaEngine::MediaPacket is this type).
 * channel: 0 = audio (reliable_ordered), 1 = video_lo (latest_lossy).
 */
struct MediaPacket {
  /** Publisher stream id (N021); 0 for 1:1 direct. */
  uint32_t stream_id = 0;
  uint16_t channel_id = 0;
  uint32_t seq = 0;
  uint8_t mark = 0;
  /**
   * Outbound: this engine's sender instance (random, never 0), with the seq counters it numbers: the media frame's
   * nonce takes it, so a restarted engine under the same key never repeats one (A029 H2). Inbound: the frame's, whose
   * clock `capture_ts` is on (another one is a restarted sender).
   */
  uint64_t instance = 0;
  /**
   * When the packet's first sample (audio) or its frame (video) was captured: ms since this sender's session started,
   * on its steady clock, wrapping at 2^32 (the media frame's capture_ts, V066). A capture gap shows as a jump; a
   * receiver schedules audio playout by it and compares it only within one instance.
   */
  uint32_t capture_ts = 0;
  std::vector<uint8_t> payload;
};

/** Where a running session's packets go: called on the engine's capture threads, one packet at a time. */
using MediaPacketSendFn = std::function<void(const MediaPacket&)>;

} // namespace pbr

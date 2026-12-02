#pragma once

#include <cstddef>

namespace pbr {

/**
 * How many remote video streams one media session decodes at once (one decoder each). A stream past it gets no
 * decoder and shows its avatar; its packets are dropped where the decoder would be found. A slot goes only when its
 * participant leaves (MediaEngine::ReleaseRemoteStream), its decoder cannot be made or stops responding, or the
 * session ends — a camera turned off keeps it.
 *
 * Per platform: phones (iOS, Android) 4, desktop (macOS, Windows, Linux) 8. Every remote stream decodes on one
 * thread, and a desktop has the CPU (and screen) for twice the phone's count; a phone keeps what it always had.
 * The media CMakeLists.txt checks each build registers the one file for its platform.
 */
size_t MaxRemoteVideoDecoders();

} // namespace pbr

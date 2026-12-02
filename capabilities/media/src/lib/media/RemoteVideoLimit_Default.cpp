#include "lib/media/RemoteVideoLimit.h"

namespace pbr {

// Desktop (macOS, Windows, Linux): a group call shows up to 8 others' video.
size_t MaxRemoteVideoDecoders() {
  return 8;
}

} // namespace pbr

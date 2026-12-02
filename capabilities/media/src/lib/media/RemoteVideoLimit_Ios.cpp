#include "lib/media/RemoteVideoLimit.h"

namespace pbr {

// iPhone / iPad: 4, as phones always had.
size_t MaxRemoteVideoDecoders() {
  return 4;
}

} // namespace pbr

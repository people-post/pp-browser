#include "lib/media/RemoteVideoLimit.h"

namespace pbr {

// Android phones: 4, as phones always had.
size_t MaxRemoteVideoDecoders() {
  return 4;
}

} // namespace pbr

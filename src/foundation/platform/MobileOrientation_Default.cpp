#include "foundation/platform/MobileOrientation.h"

#include "core/product/Platform.h"

namespace pbr {

const char* MobileOrientationsHint() {
  return Platform::IsMobile() ? PhoneOrientationsHint() : nullptr; // only Android is mobile here
}

} // namespace pbr

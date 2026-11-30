#pragma once

#include "foundation/data/BootstrapTypes.h"
#include "common/Error.h"
#include "feature/product/ProductStack.h"
#include "common/PbrCompat.h"

namespace pbr {

class ProfileSecretsEngine;

class Bootstrap {
public:
  /** Loads the config, picks the profile, opens it on `product` (its stores, then the hub) and may unlock it. */
  static Roe<BootstrapResult> Run(const BootstrapOptions& options, ProductStack& product,
                                  ProfileSecretsEngine& secrets);
};

} // namespace pbr

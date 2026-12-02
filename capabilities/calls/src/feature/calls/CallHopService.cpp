#include "feature/calls/CallHopService.h"

#include "common/PbrCompat.h"

namespace pbr {

CallHopService::CallHopService(const ICallSessionReader& sessions, const IContactBook& contacts, LiveDevice* device)
    : own_device_(device ? nullptr : std::make_unique<LiveDevice>()),
      device_(device ? device : own_device_.get()),
      ranking_(contacts),
      planning_(sessions, ranking_) {
  ranking_.SetMediaRelayDeps(&relay_deps_);
  planning_.SetMediaRelayDeps(&relay_deps_);
}

} // namespace pbr

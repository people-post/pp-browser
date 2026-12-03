#pragma once

#include "core/types/IPushDeviceRegistrar.h"
#include "common/PbrCompat.h"

namespace pbr {

class IosPushDeviceRegistrar final : public IPushDeviceRegistrar {
public:
  bool IsSupported() const override;
  Roe<std::string> GetPushToken() override;
  std::string PlatformName() const override { return "ios"; }
  std::string DeviceId() const override;
  std::string VoipPushToken() override;

  void SetCachedToken(std::string token);
};

/** Cache APNs device token (hex) and notify listeners. Safe from any thread. */
void SetIosCachedApnsToken(std::string token);

/** Anchors IosApnsAppDelegate.mm: nothing else references it, so the linker would drop it from the static library. */
void LinkIosApnsAppDelegate();

} // namespace pbr

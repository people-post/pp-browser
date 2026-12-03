#include "feature/settings/OwnDevices.h"

#include "core/base/DeviceName.h"
#include "foundation/i18n/LocalizationService.h"

#include <utility>

namespace pbr {

OwnDevicesView OwnDevicesViewFor(const std::vector<std::string>& peer_ids, const std::string& self_peer_id,
                                 const bool signed_out, const std::map<std::string, std::string>& names,
                                 const std::string& own_system_name, const OwnListPending pending) {
  OwnDevicesView view;
  view.signed_out = signed_out;
  view.pending = peer_ids.empty() ? pending : OwnListPending::None;
  // No list yet: this device's first card will start one with itself first (the backend lets it add a device) —
  // unless its list is still being got back (or was not found): nothing to manage until it is here.
  view.this_is_main =
      !signed_out && view.pending == OwnListPending::None && (peer_ids.empty() || peer_ids.front() == self_peer_id);
  view.devices.reserve(peer_ids.size());
  for (size_t i = 0; i < peer_ids.size(); ++i) {
    OwnDeviceView device;
    device.peer_id = peer_ids[i];
    device.is_this_device = !self_peer_id.empty() && peer_ids[i] == self_peer_id;
    device.is_main = i == 0;
    device.can_manage = view.this_is_main && !device.is_this_device;
    const auto given = names.find(device.peer_id);
    device.name = given == names.end() ? std::string() : NormalizeDeviceName(given->second);
    if (device.name.empty() && device.is_this_device) {
      device.name = NormalizeDeviceName(own_system_name);
    }
    device.named = !device.name.empty();
    if (!device.named) {
      device.name = Tr("settings.security.devices.unnamed");
    }
    view.devices.push_back(std::move(device));
  }
  return view;
}

} // namespace pbr

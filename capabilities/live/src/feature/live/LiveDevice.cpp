#include "feature/live/LiveDevice.h"

#include <utility>
#include "common/PbrCompat.h"

namespace pbr {

LiveDevice::LiveDevice() : relay_(std::make_shared<const LiveRelayView>()) {}

CallMediaDoorway& LiveDevice::BuildDoorway(ICallMediaTransport& transport, const pp::adp::Clock& clock) {
  doorway_ = std::make_unique<CallMediaDoorway>(transport, clock);
  return *doorway_;
}

void LiveDevice::SetRelay(const mesh::MediaRelayAttachPorts& ports) {
  const std::shared_ptr<const LiveRelayView> before = Relay();
  if (before->send) {
    before->send->Close(); // before the old client can go
  }
  auto view = std::make_shared<LiveRelayView>();
  view->ports = ports;
  view->send = ports.relay ? LiveSendPort::ToRelay(*ports.relay) : nullptr;
  std::shared_ptr<const LiveRelayView> published = std::move(view);
  std::lock_guard lock(relay_mu_);
  relay_.swap(published);
}

std::shared_ptr<const LiveRelayView> LiveDevice::Relay() const {
  std::lock_guard lock(relay_mu_);
  return relay_;
}

void LiveDevice::Reset() {
  doorway_.reset();
  SetRelay({});
  seat_ = std::make_unique<CallMediaSeat>();
}

} // namespace pbr

#include "feature/live/LiveSendPort.h"

#include <utility>
#include "common/PbrCompat.h"

namespace pbr {

std::shared_ptr<LiveSendPort> LiveSendPort::ToRelay(mesh::IMediaRelayClient& relay) {
  return std::make_shared<LiveSendPort>(
      [relay = &relay](const mesh::MediaDataFrame& frame) { return static_cast<bool>(relay->SendFrame(frame)); });
}

bool LiveSendPort::Send(const mesh::MediaDataFrame& frame) {
  std::lock_guard lock(mu_);
  return send_ && send_(frame);
}

bool LiveSendPort::IsOpen() const {
  std::lock_guard lock(mu_);
  return static_cast<bool>(send_);
}

void LiveSendPort::Close() {
  SendFn closed;
  {
    std::lock_guard lock(mu_);
    closed = std::move(send_);
    send_ = nullptr;
  }
}

} // namespace pbr

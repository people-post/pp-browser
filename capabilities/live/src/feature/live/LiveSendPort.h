#pragma once

#include "mesh/l4/media_relay/client/IMediaRelayClient.h"
#include "mesh/l4/shared/MediaFrame.h"

#include <functional>
#include <memory>
#include <mutex>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

/**
 * A leg's way to its transport from the data threads (live-sessions DESIGN § Threads rule 4): what the engine's
 * capture thread hands a sealed frame to, never the transport behind a reference. The owner opens one per transport
 * (a media relay client, a pair bundle) and closes it before that transport goes, in L015's order (detach dependents →
 * rewire → rebind): `Close` waits out a frame being handed over, and from then on `Send` takes nothing. Shared: a view
 * holds it, and a send in flight holds it. Any thread; a frame holds the lock only while the transport takes it (it
 * posts and returns).
 */
class LiveSendPort {
public:
  using SendFn = std::function<bool(const mesh::MediaDataFrame&)>;

  explicit LiveSendPort(SendFn send) : send_(std::move(send)) {}
  LiveSendPort(const LiveSendPort&) = delete;
  LiveSendPort& operator=(const LiveSendPort&) = delete;

  /** A port onto `relay` (its client session's frames); the owner closes it before the client goes. */
  static std::shared_ptr<LiveSendPort> ToRelay(mesh::IMediaRelayClient& relay);

  /** False: closed, or the transport did not take the frame. */
  bool Send(const mesh::MediaDataFrame& frame);
  bool IsOpen() const;
  /** No frame reaches the transport once this returns (one on its way is waited out). Idempotent. */
  void Close();

private:
  mutable std::mutex mu_;
  /** Empty once closed. */
  SendFn send_;
};

} // namespace pbr

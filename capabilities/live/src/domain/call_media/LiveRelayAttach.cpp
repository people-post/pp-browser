#include "domain/call_media/LiveRelayAttach.h"

namespace pbr {

mesh::MediaRelayAttachRequest ToMediaRelayAttachRequest(const LiveRelaySeatRequest& seat,
                                                        const std::string& hop_peer_id,
                                                        const std::string& hop_multiaddr) {
  mesh::MediaRelayAttachRequest request;
  request.hop_peer_id = hop_peer_id;
  request.hop_multiaddr = hop_multiaddr;
  request.session_id = seat.session_id;
  request.auth = seat.auth;
  request.quote.session_id = seat.session_id;
  request.quote.participants = seat.participants;
  request.quote.want_up_bps = seat.up_bps;
  request.quote.want_down_bps = seat.down_bps;
  return request;
}

} // namespace pbr

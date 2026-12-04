#pragma once

#include "lib/live/LiveRole.h"
#include "mesh/media_plane/MediaRelayAttach.h"

#include <string>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

/**
 * The mesh's attach request for a live seat at one relay (`relay_multiaddr`: the dial hint, empty when the mesh finds
 * its own way): the seat's session id, auth, participants and rates. The quote's video offer keeps the mesh's
 * defaults; a product that offers otherwise (a broadcaster's levels, a viewer's none) sets it after.
 */
mesh::MediaRelayAttachRequest ToMediaRelayAttachRequest(const LiveRelaySeatRequest& seat,
                                                        const std::string& relay_peer_id,
                                                        const std::string& relay_multiaddr);

} // namespace pbr

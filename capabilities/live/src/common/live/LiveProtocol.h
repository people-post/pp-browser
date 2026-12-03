#pragma once

#include "common/PbrCompat.h"
#include "core/types/ProtocolIds.h"

namespace pbr {

/**
 * pp-browser's call-media protocol (domain/transport; the wire id kRealtimeProtocolId is
 * common/ProtocolIds.h's), served on the mesh's links and advertised through MeshHost::SetAppProtocols.
 */
inline constexpr const char* kLivePairProtocolId = kRealtimeProtocolId;

} // namespace pbr

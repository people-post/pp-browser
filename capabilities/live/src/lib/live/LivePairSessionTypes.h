#pragma once

#include "core/crypto/CryptoTypes.h"

#include <cstdint>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * The vocabulary of a call's 1:1 media session (V033): its phases and events, the kind of link it
 * rides and what a connect names. The transport (domain/transport) runs it; the pure decisions
 * over it (LivePairSessionLogic, LiveBundleLogic) live beside it.
 */

/** Transport session phases for 1:1 call-media (V033). Product UX phases are the calls' projection (LiveCall::Phase). */
enum class LivePairSessionPhase {
  Idle = 0,
  Dialing,
  HelloOutbound,
  HelloInbound,
  Adopting,
  MediaReady,
  Detaching,
};

enum class LivePairSessionEvent {
  ConnectRequested = 0,
  OpenStreamOk,
  OpenStreamFail,
  InboundStream,
  HelloOk,
  HelloFail,
  AdoptWon,
  AdoptLost,
  DuplexStarted,
  DuplexEof,
  DuplexError,
  DetachRequested,
  ConnectTimeout,
  HandlerCleared,
  ConnectSuperseded,
};

struct LivePairConnectParams {
  std::string peer_key;
  std::string session_id;
  uint32_t media_epoch = 1;
  ByteVector media_key;
  /**
   * The product's seal context for the pair's frames (pp-cpp-mesh MediaFrame, A029 H2; calls: CallMediaPairContext):
   * the bundle seals and opens under it and never spells one itself (LS003). Empty: nothing opens.
   */
  std::string frame_context;
  bool offerer = true;
};

/** Kind of mesh link the active call-media channels are bound on (path label truth). */
enum class LiveLinkKind {
  Unknown,
  /** ADP association (dialed or punched). */
  Direct,
  /** Nested link over a relay circuit carrier. */
  Relayed,
};

} // namespace pbr

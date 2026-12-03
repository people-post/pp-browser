#pragma once

namespace pbr {

/**
 * Why live gave up on a session (live-sessions LS005, DESIGN § Ports: `live_event::GaveUp`): a code, never words —
 * the product that holds the session says it in its own (calls: its `call.error.*` sentences). The pair leg's own
 * connect and bundle failures carry their codes on the transport (`LiveTransportErr`, `domain/transport`).
 */
enum class LiveErrorCode {
  /** This device did not run for a whole gone window while in the session (asleep): the others took it as gone and
   * moved the key on without it (V067 6). */
  AwayTooLong,
  /** Frames come and none opens, and the asks to be let back in went unanswered (V067 8). */
  ShutOut,
  /** A seat on this device's own relay was asked for and the device does not host one (or it is not started). */
  LocalRelayUnavailable,
};

/** The code's name, for logs ("away_too_long", "shut_out"). */
const char* LiveErrorCodeName(LiveErrorCode code);

} // namespace pbr

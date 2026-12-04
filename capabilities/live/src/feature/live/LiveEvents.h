#pragma once

#include "lib/live/LiveErrorCode.h"
#include "lib/live/LiveIds.h"

#include <variant>
#include <vector>

namespace pbr {

/** Why a participant is out of a session. */
enum class LiveLeftWhy {
  /** No longer among the participants the product counts (a leave, a roster, a removal): its stream goes. */
  Departed,
  /** Nothing heard from them for the gone window (V067): take it as a leave. */
  Gone,
};

/**
 * What a live session tells the product that holds it (live-sessions DESIGN § Ports, `live_event`): events up, in
 * neutral words; the product decides what each means for it and says it in its own words. Each type arrives with its
 * first reader (S5: the participants' liveness on a relay seat, read by calls' group path).
 */
namespace live_event {
/** `who` is out of the session (`why`). */
struct Left {
  LiveParticipantId who;
  LiveLeftWhy why = LiveLeftWhy::Departed;
};
/** Who is quiet now (V067: their tiles read "Reconnecting…"), sorted; sent when it changed. */
struct Quiet {
  std::vector<LiveParticipantId> who;
};
/** V067 8: the session went quiet for this device (`on`), or is heard again (`!on`); nobody is taken as gone meanwhile. */
struct CutOff {
  bool on = false;
  /** Heard again with this device's side carrying the session (else its own recovery owns what the user reads). */
  bool carrying = false;
};
/** Cut off long enough that the others took this device as gone: the product asks to be let back in. */
struct TakenAsGone {};
/** Live gave up on the session for this device (`code`): the product leaves it, in its own words. */
struct GaveUp {
  LiveErrorCode code = LiveErrorCode::AwayTooLong;
};
/**
 * `who` may lack the session's key (the product mints and sends keys, settled question 1): a pair's offerer is about
 * to open its bundle to them, and their hello waits for the key (V011). The product sends its key again.
 */
struct KeyNeeded {
  LiveParticipantId who;
};
} // namespace live_event

using LiveEvent = std::variant<live_event::Left, live_event::Quiet, live_event::CutOff, live_event::TakenAsGone,
                               live_event::GaveUp, live_event::KeyNeeded>;

} // namespace pbr

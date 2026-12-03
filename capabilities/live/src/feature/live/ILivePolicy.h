#pragma once

#include "lib/live/CallPathPolicy.h"
#include "lib/live/ParticipantLiveness.h"
#include "mesh/l4/media_relay/MediaRelayTypes.h"
#include "mesh/types/MeshHopTypes.h"

#include "common/Error.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

/** A session's id as its product names it (a call id; a show's join handle): opaque to live. */
using LiveSessionId = std::string;
/** A pair's path policy (lib/live, K013: punch, race the circuit, upgrade, the relay's role); renamed in S5 (LS003). */
using LivePathPolicy = CallPathPolicy;
/** A media relay a session could take a seat on, as the product ranked it. */
using LiveRelayCandidate = mesh::MeshHopCandidate;
/** A media relay's quote for a seat (its rate, its uplink). */
using LiveRelayQuote = mesh::MediaRelayQuote;
/**
 * A gate on a relay's quote: ok accepts it, an error declines it (the attach fails with `QuoteDeclined`). It runs on
 * the relay client's I/O thread, so it holds nothing its owner replaces (DESIGN § Threads rule 2).
 */
using LiveQuoteGate = std::function<Roe<void>(const LiveRelayQuote&)>;

/** A move of a session's media from one topology or relay to another (DESIGN § Topologies). */
enum class LiveMigration {
  /** From the pair leg onto a relay seat (a group call's third join, V050). */
  PairToHop,
  /** From a relay seat back onto a pair leg. */
  HopToPair,
  /** From one relay to another while on a seat (a relay that cannot serve a newcomer, V050). */
  RelayMove,
};

/** What a session lost (or lacks) and recovers (DESIGN § Components: `LivePathManager`). */
enum class LiveLoss {
  /** Its seat's transport to the relay: the seat is taken again on the same relay (a reattach). */
  RelaySeat,
  /** Its pair leg's last path: the peer is reached again and the leg moved onto that link (a re-anchor). */
  PairPath,
  /** A relayed pair's direct link: punches for one, which the leg moves onto (an upgrade). */
  PairDirect,
  /** A direct pair's relayed standby: asks for one beside the direct path (a failover's target). */
  PairStandby,
};

/**
 * How a session recovers a loss: a first attempt (at once, or after `first_wait`), a few quick attempts, each after the
 * backoff the one before earned, then a steady pace from the last quick attempt's failure on, for as long as the loss
 * lasts — or, with no steady pace, nothing more (the attempts gave up).
 */
struct LiveRecovery {
  /** The wait before the first attempt (0: at once). */
  std::chrono::milliseconds first_wait{0};
  /** After a network change, the next attempt waits this long (the links settle; 0: no such wait). */
  std::chrono::milliseconds after_network_move{0};
  /** Attempts at the quick pace before the steady one. */
  int quick_attempts = 0;
  /** The wait after the n-th failed quick attempt (n from 1), in order; past the list's end, its last entry. */
  std::vector<std::chrono::milliseconds> backoff;
  /** Past the quick attempts: the next attempt this long after the last one failed (0: none, the attempts give up). */
  std::chrono::milliseconds steady_retry{0};

  /** The wait after failed attempt `attempt` (from 1; 0 or less reads as the first); zero when `backoff` is empty. */
  std::chrono::milliseconds BackoffAfter(const int attempt) const {
    if (backoff.empty()) {
      return std::chrono::milliseconds{0};
    }
    const size_t index = static_cast<size_t>(std::clamp(attempt, 1, static_cast<int>(backoff.size()))) - 1;
    return backoff[index];
  }
};

/**
 * What a live session may do, asked of the product that holds it (live-sessions LS001, DESIGN § Ports): live owns the
 * mechanism — paths, seats, recovery — and asks this at each choice; the product answers from its own decisions (calls:
 * `CallLivePolicy`). Neutral vocabulary only (L002, V048). The product's object outlives every session it is lent to.
 *
 * Asked on the owner (`kMediaSessionsOwner`), except the gate `QuoteGate` returns, which the relay's I/O runs.
 */
class ILivePolicy {
public:
  virtual ~ILivePolicy() = default;

  /** The pair leg's path policy for the session (calls: `DecideCallPathPolicy` from the two mobility classes, K013). */
  virtual LivePathPolicy PathPolicy(const LiveSessionId& session) const = 0;
  /**
   * Whether the session's media may make `move` (calls: V050's topology only moves up). A pair's own move onto a
   * direct link is the pair's path policy (`LivePathPolicy::upgrade_to_direct`), not this.
   */
  virtual bool MayMigrate(const LiveSessionId& session, LiveMigration move) const = 0;
  /** The relays the session could take a seat on, best first (calls: contacts ∪ directory ∪ DHT ∪ seeds, V054). */
  virtual std::vector<LiveRelayCandidate> RelayCandidates(const LiveSessionId& session) const = 0;
  /** The payment gate on a relay's quote for the session's seat (calls: volunteer / free relays only today). */
  virtual LiveQuoteGate QuoteGate(const LiveSessionId& session) const = 0;
  /** How long the session waits to be told its relay before its product decides to give up (calls: 45 s). */
  virtual std::chrono::milliseconds AttachWait(const LiveSessionId& session) const = 0;
  /** How the session recovers `loss` (attempts, backoff, the steady pace). */
  virtual LiveRecovery Recovery(const LiveSessionId& session, LiveLoss loss) const = 0;
  /** The windows of the session's per-participant clocks (V067: quiet 3 s, gone 30 s, …). */
  virtual LiveLivenessWindows Liveness(const LiveSessionId& session) const = 0;
};

} // namespace pbr

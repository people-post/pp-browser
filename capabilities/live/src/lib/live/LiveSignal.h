#pragma once

#include "lib/live/LiveMobility.h"
#include "lib/live/LiveIds.h"

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace pbr {

/**
 * What a live session tells its participants (live-sessions DESIGN § Ports, § Wire): neutral words only; each product
 * maps them to its own wire (calls: the `call_*` control messages, byte for byte) and decodes its wire back into them.
 * None carries user text: where a product's wire carries words, the product writes them.
 */

/** This device has a seat on a relay and publishes there (calls: `call_sfu_attach`; others subscribe to `stream_id`). */
struct LiveSeatNotice {
  std::string relay_peer_id;
  /** The relay's address as this device dialed it (empty: reached through a circuit). */
  std::string relay_addr;
  uint32_t stream_id = 0;

  bool operator==(const LiveSeatNotice&) const = default;
};

/** This device could not take its seat on `relay_peer_id` (calls: `call_sfu_attach_failed`, V029). */
struct LiveSeatTrouble {
  std::string relay_peer_id;
  /** The attach's failure, for the others' logs. */
  std::string error;
  /** Relays this device can reach, best first (the one who picks intersects them with its own). */
  std::vector<std::string> reachable;

  bool operator==(const LiveSeatTrouble&) const = default;
};

/** Why a seat was refused. */
enum class LiveSeatRefusal {
  /** No relay reaches both the refused and the session (calls: `no_shared_hop`). */
  NoSharedRelay,
};

/** `who` may not take a seat in the session (calls: `call_hop_refuse`, V029). */
struct LiveSeatRefused {
  LiveParticipantId who;
  LiveSeatRefusal reason = LiveSeatRefusal::NoSharedRelay;

  bool operator==(const LiveSeatRefused&) const = default;
};

/** A hole-punch offer or answer for a pair leg (calls: `call_punch_offer` / `call_punch_answer`). */
struct LivePunch {
  bool offer = true;
  std::string epoch_id;
  int window_ms = 2000;
  std::vector<std::string> addrs;
  /** The sender's mesh PeerId (an offer's initiator; an answer's target). */
  std::string peer_id;

  bool operator==(const LivePunch&) const = default;
};

/** This device stopped trying to reach the other end of a pair (calls: `call_connect_give_up`, H013). */
struct LiveGaveUpReaching {
  bool operator==(const LiveGaveUpReaching&) const = default;
};

/** A keyframe is wanted from the publisher of `stream_id`, the one it is sent to (calls: `call_video_refresh`). */
struct LiveKeyframeWanted {
  uint32_t stream_id = 0;

  bool operator==(const LiveKeyframeWanted&) const = default;
};

/** What this device can do for a session (calls: `call_caps_update`, V030 / K005). */
struct LiveCaps {
  /** It hosts a media relay others may take seats on. */
  bool hosts_relay = false;
  MobilityClass mobility = MobilityClass::Unknown;

  bool operator==(const LiveCaps&) const = default;
};

using LiveSignal = std::variant<LiveSeatNotice, LiveSeatTrouble, LiveSeatRefused, LivePunch, LiveGaveUpReaching,
                                LiveKeyframeWanted, LiveCaps>;

/** The signal's name, for logs ("seat_notice", "seat_trouble", …). */
const char* LiveSignalName(const LiveSignal& signal);

} // namespace pbr

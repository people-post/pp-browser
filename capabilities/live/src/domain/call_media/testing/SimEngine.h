#pragma once

#include "domain/call_media/testing/LiveSim.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr::live_testing {

/** V067 1: a call's audio is one frame every packet length, silence included; the simulation's is this. */
inline constexpr int64_t kSimFrameIntervalMs = 40;

/** A packet the engine port hands its send function (the product adapts it: a MediaPacket, a MediaDataFrame). */
struct SimPacket {
  /** 0: audio (mesh::kMediaChannelAudio). */
  uint16_t channel = 0;
  uint32_t seq = 0;
  /** The sender instance (never 0), as the engine's (A029 H2). */
  uint64_t instance = 0;
  /** ms since the sender started (V066). */
  uint32_t capture_ts = 0;
  std::vector<uint8_t> payload;
};

/**
 * The engine port's sender in the simulation: a participant's engine handing an audio packet to its send function
 * every `interval_ms` of manual time, from `Start` to `Stop`. Each payload names its sender and seq (`PayloadFor`), so
 * whoever receives it can say whose frame it got. The send function is the path's (the hop channel's seal-and-send, a
 * pair transport's SendMedia) or a scripted peer's; it runs as a data plane step, as the capture thread's would.
 */
class SimSender {
public:
  using SendFn = std::function<void(const SimPacket&)>;
  SimSender(LiveSim& sim, std::string who, SendFn send, int64_t interval_ms = kSimFrameIntervalMs);
  ~SimSender();
  SimSender(const SimSender&) = delete;
  SimSender& operator=(const SimSender&) = delete;

  /** The first packet now, then one per interval. */
  void Start();
  void Stop();
  bool Running() const { return running_; }
  /** Packets handed to the send function so far. */
  uint32_t Sent() const { return seq_; }
  const std::string& Who() const { return who_; }

  /** `sim|<who>|<seq>`: what the sender's packet `seq` carries. */
  static std::vector<uint8_t> PayloadFor(const std::string& who, uint32_t seq);
  /** The sender and seq a payload names; false when it is not a simulated one. */
  static bool ParsePayload(const std::vector<uint8_t>& payload, std::string& who, uint32_t& seq);

private:
  void Tick(uint64_t run);

  LiveSim& sim_;
  const std::string who_;
  SendFn send_;
  const int64_t interval_ms_;
  const uint64_t instance_;
  bool running_ = false;
  uint64_t run_ = 0;
  uint32_t seq_ = 0;
  int64_t started_ms_ = 0;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

/**
 * What a participant's engine was handed (the frames delivered to it, after whatever opened them): recorded per
 * sender, in arrival order, and in the trace as `got <sender> #<seq>` — the frames-delivered level the golden traces
 * compare. A frame that did not open is counted (`NoteUnopened`, `unopened` in the trace).
 */
class SimReceiver {
public:
  SimReceiver(LiveSim& sim, std::string who) : sim_(sim), who_(std::move(who)) {}

  /** A payload the engine got. */
  void Deliver(const std::vector<uint8_t>& payload);
  /** A frame came that no key opened. */
  void NoteUnopened();

  const std::string& Who() const { return who_; }
  size_t Total() const { return total_; }
  size_t From(const std::string& sender) const;
  /** The seqs from `sender`, in the order they came (a reorder shows here). */
  std::vector<uint32_t> SeqsFrom(const std::string& sender) const;
  uint64_t Unopened() const { return unopened_; }
  /**
   * Adds to the trace what came since the last tally (or the start): `frames <sender>:<n> ...` (senders in name order,
   * `frames none` when nothing came), and ` unopened:<n>` when frames did not open — the frames-delivered level of a
   * golden trace, which a lost frame or a reorder inside the window leaves alone (only a count would show it).
   */
  void Tally();

private:
  LiveSim& sim_;
  const std::string who_;
  std::map<std::string, std::vector<uint32_t>> seqs_;
  size_t total_ = 0;
  uint64_t unopened_ = 0;
  std::map<std::string, size_t> tallied_;
  uint64_t unopened_tallied_ = 0;
};

/**
 * AppRuntime in Manual mode beside a simulation, for components that still reach it (today's calls classes post some
 * replies to UI and assert they run on the media sessions' owner): initializes it with that owner (Manual) and the UI,
 * drains both in every simulation drain, and runs each owner task of the simulation as the owner. Shuts it down when it
 * goes (before the simulation). One per process at a time.
 */
class SimAppRuntime {
public:
  explicit SimAppRuntime(LiveSim& sim);
  ~SimAppRuntime();
  SimAppRuntime(const SimAppRuntime&) = delete;
  SimAppRuntime& operator=(const SimAppRuntime&) = delete;

private:
  LiveSim& sim_;
};

} // namespace pbr::live_testing

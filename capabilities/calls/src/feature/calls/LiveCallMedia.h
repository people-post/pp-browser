#pragma once

#include "lib/calls/LiveCall.h"
#include "feature/calls/CallMedia.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>

namespace pbr {

/**
 * Each live call's media (CallMedia: its use of the one engine and the seat, and its paths). A
 * call's media belongs to one admission of the call (LiveCall::Instance): a re-admitted id gets a
 * fresh one, and one whose call LiveCalls no longer keeps is dropped. Calls owner only.
 */
class LiveCallMedia {
public:
  explicit LiveCallMedia(const LiveCalls& live) : live_(live) {}

  /**
   * The one media engine and the media seat every call's media drives (seat may be null), and calls' answers to live's
   * policy port each call's live session asks (null: `CallLivePolicy::Unbound`, a harness).
   */
  void BindMediaResources(IMediaSessionEngine* engine, LiveMediaClaim* seat, const ILivePolicy* policy = nullptr);
  /** Where each call's live session sends its events (back to the call's media through the device's queue). */
  void BindLiveEvents(std::function<OwnerOutbox<LiveEvent>(const std::string& call_id)> make) {
    resources_.live_events = std::move(make);
  }
  /** How a call's 1:1 path is built (empty: none wired — no new paths; built ones stay until dropped). */
  void BindDirectPathFactory(CallDirectPathFactory make) { resources_.make_direct = std::move(make); }
  /** Drop every built 1:1 path (the transport they ride goes). */
  void DropDirectPaths();
  /** Each call's built 1:1 path. */
  void ForEachDirectPath(const std::function<void(CallDirectDriver&)>& fn);
  /** How a call's group path is built (empty: none — harness). */
  void BindHopPathFactory(CallHopPathFactory make) { resources_.make_hop = std::move(make); }
  /** Each call's built group path. */
  void ForEachHopPath(const std::function<void(CallHopDriver&)>& fn);

  /**
   * The call's `CallMedia`, created on first use. Null for a call this device never admitted
   * (or pruned), or before media resources are bound. An ended call keeps it for its stops.
   */
  CallMedia* Media(const std::string& call_id);
  /**
   * Who else is in a call, as calls' roster says (the workflow's; none: unreadable), told to each call's media when it is
   * made (LS007: its live session's participants). Empty: nobody is told.
   */
  void SetParticipantsSource(
      std::function<std::optional<std::vector<std::string>>(const std::string& call_id)> source) {
    participants_source_ = std::move(source);
  }
  /** The call's media if it exists (never creates it). */
  CallMedia* Find(const std::string& call_id);
  /** Same, for readers (no sweep). */
  const CallMedia* Peek(const std::string& call_id) const;
  /**
   * Stop `call_id`'s media (empty: whatever holds the seat). The seat's release tears the paths
   * down; with no seat, the hop and the call's 1:1 path stop their parts (the engine for a call
   * with neither). Also for calls not admitted here (leftovers).
   */
  void StopMedia(const std::string& call_id);
  /**
   * Another call is about to take media: stop media still running for any call but `keep_call_id`
   * (an ended call can leave the engine running). Never touches `keep_call_id`'s own media.
   */
  void StopMediaExcept(const std::string& keep_call_id);
  /** The engine runs (1:1 or group capture). */
  bool MediaRunning() const;
  /** The call the engine runs for; empty when it runs for none (or is stopped). */
  std::string MediaRunningCallId() const;

private:
  struct Entry {
    uint64_t instance = 0;
    std::unique_ptr<CallMedia> media;
  };

  /** Drop the media of calls LiveCalls no longer keeps. */
  void Sweep();

  const LiveCalls& live_;
  /** Outlives every call's media (they hold a reference). */
  CallMediaResources resources_;
  std::map<std::string, Entry> media_;
  std::function<std::optional<std::vector<std::string>>(const std::string& call_id)> participants_source_;
};

} // namespace pbr

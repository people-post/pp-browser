#pragma once

#include "common/Module.h"
#include "lib/live/LiveMobility.h"
#include "lib/live/LivePathPolicy.h"

#include <atomic>
#include <optional>
#include <string>
#include <map>
#include <utility>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * k6: this device's mobility class (attachment changes, NAT rebinds, config override; churn ages out
 * with time), and each participant's class from their caps, per session (live-sessions S5c: by participant, not one
 * per session — the pair's policy asks for the participant it is with).
 *
 * Passive: the owner feeds it events with the time, reacts to what they return, and wakes it at
 * `NextWakeAt` (a churn-driven Mobile relaxes with time alone). Calls owner, except LocalClass
 * (published for caps on any thread).
 */
class LivePathMobility : public Module {
public:
  using Clock = MobilityClassifier::Clock;

  LivePathMobility();

  /** The events below return true when this device's class changed (tell the peer, re-plan). */
  bool OnAttachment(const MobilityAttachment& attachment, bool changed, Clock::time_point now);
  bool OnObservedAddressChanged(Clock::time_point now);
  /** A pinned class (config `mesh.mobility` / `--mobility=`), or nullopt for auto. */
  bool SetOverride(std::optional<MobilityClass> pinned, Clock::time_point now);
  /** The deadline `NextWakeAt` reported came. */
  bool OnWake(Clock::time_point now) { return Reevaluate(now); }
  /** When this device's class could change with time alone; nullopt: not until the next event. */
  std::optional<Clock::time_point> NextWakeAt(Clock::time_point now) const { return local_.NextReevaluationAt(now); }

  /**
   * `participant`'s class in `session_id` (calls: invite / accept / caps update); true at the session's first note, or
   * when the class of the one noted last changed (the policy reads that one, `LastNoted`).
   */
  bool NoteRemote(const std::string& session_id, const std::string& participant, MobilityClass mobility);

  /** This device's class now (owner; the product's path policy reads it with the remote's). */
  MobilityClass OwnClass() const { return local_.Class(); }
  /** The participant whose class was noted last in `session_id` (empty: none). */
  std::string LastNoted(const std::string& session_id) const;
  /** `participant`'s class in `session_id` (Unknown until their caps say). */
  MobilityClass RemoteClass(const std::string& session_id, const std::string& participant) const;
  /** This device's class as advertised in caps (any thread). */
  MobilityClass LocalClass() const { return published_.load(std::memory_order_acquire); }

private:
  bool Reevaluate(Clock::time_point now);

  MobilityClassifier local_;
  std::atomic<MobilityClass> published_{MobilityClass::Unknown};
  /** Each participant's class, by session and participant. */
  std::map<std::pair<std::string, std::string>, MobilityClass> remote_;
  /** Whose class was noted last, per session. */
  std::map<std::string, std::string> last_noted_;
};

} // namespace pbr

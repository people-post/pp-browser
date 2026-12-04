#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace pbr {

// V067: every participant of a group session sends a sealed audio frame every 40 ms (silence too) from joining its media
// until it leaves. Each receiver watches every participant on its own by that signal (docs/architecture/CALLS.md
// § Participant liveness). The mechanism is live's (live-sessions S3); the windows are the product's
// (LiveLivenessWindows: calls' CallLivenessWindows).

/** The windows a session's per-participant clocks run on (DESIGN § Ports: ILivePolicy::Liveness). */
struct LiveLivenessWindows {
  /** Nothing heard from a participant for this long: quiet (their tile reads "Reconnecting…"). */
  int64_t quiet_ms = 0;
  /** Nothing heard for this long: gone, as a leave would be. */
  int64_t gone_ms = 0;
  /** A participant never heard yet (still joining): gone only after this. */
  int64_t never_heard_gone_ms = 0;
  /** Two or more others whose last frames came this close together, and nothing since: quiet for this device. */
  int64_t quiet_together_ms = 0;
  /** Frames come and none opens under any key held, this long: shut out (the key moved on without us). */
  int64_t shut_out_ms = 0;
  /** How long an ask to rejoin waits for the answer. */
  int64_t rejoin_wait_ms = 0;
  /** Asks to rejoin while shut out before giving up. */
  int rejoin_asks_max = 0;
  /** Two steps further apart than this: this device was asleep (every clock starts over). */
  int64_t slept_gap_ms = 0;
  /** How often the clocks step (the watch's tick). */
  int64_t step_ms = 1'000;
};

/**
 * Which frames say a participant is alive: one that opened under the session's key (the caller only notes those) and is
 * newer than any seen from that sender instance on that channel. A replay, or an older seq, says nothing — the hop
 * cannot forge a frame, but it could repeat one. Not thread-safe (the caller locks).
 */
class PublisherFrameFreshness {
public:
  /** Sender instances remembered per stream and channel (a restarted sender is a new one); the least recent goes. */
  static constexpr size_t kInstancesKept = 4;

  /** True when this frame is newer than any seen from its sender instance on its channel (and remembers it). */
  bool Advances(uint32_t stream_id, uint16_t channel_id, uint64_t instance, uint32_t seq);
  /** The stream left: nothing of it is kept. */
  void Forget(uint32_t stream_id);
  void Clear() { highest_.clear(); }

private:
  using Key = std::tuple<uint32_t, uint16_t, uint64_t>;
  struct Seen {
    uint32_t seq = 0;
    /** When it last advanced, in Advances calls (which instance is the least recent). */
    uint64_t touched = 0;
  };
  void Evict(uint32_t stream_id, uint16_t channel_id);
  std::map<Key, Seen> highest_;
  uint64_t calls_ = 0;
};

/**
 * One participant's V067 clock (live-sessions S5c: each participant holds its own, `LiveParticipant`, and the session
 * is its one writer; the watch reads it in a step's sample and returns it stepped). A value.
 */
struct LiveParticipantClock {
  /** The clock runs: they were seen joined while our side was live (since `first_seen_ms`). */
  bool watched = false;
  /** When they were first seen joined (or seen again after a pause); meaningful while `watched`. */
  int64_t first_seen_ms = 0;
  /** Taken as gone (said once), until their leave lands (the clock starts over) or they are out of the session. */
  bool gone = false;
  /** V067: nothing heard from them for the quiet window (their tile reads "Reconnecting…"); gone ones stay quiet. */
  bool quiet = false;

  void Reset() { *this = {}; }
};

/** One step's input: what this device knows of its side and of each other participant. */
struct ParticipantLivenessSample {
  int64_t now_ms = 0;
  /** Our side carries the call (on the hop, nothing being moved or recovered): else every clock pauses. */
  bool our_media_live = false;
  struct Peer {
    std::string identity;
    /** When a fresh frame (PublisherFrameFreshness) of theirs last arrived; 0: none yet. */
    int64_t last_frame_ms = 0;
    /** Their clock as it stands (a copy: the step returns it stepped, `ParticipantLivenessStep::clocks`). */
    LiveParticipantClock clock;
  };
  /** The others joined in the call (this device not among them), also while `peers_known` is false (their quiet ends). */
  std::vector<Peer> peers;
  /**
   * Out of the call (a leave, the roster, a removal) with their clocks still running: each goes into `step.left` and
   * its clock starts over (only `identity` and `clock` are read).
   */
  std::vector<Peer> departed;
  /** The call's people could be read (else nothing is taken as left, and the clocks pause). */
  bool peers_known = true;
  /** When a frame last came that no key we hold opened (from anyone, taken as gone or not); 0: none. */
  int64_t last_unopened_ms = 0;
};

struct ParticipantLivenessStep {
  /** Who reads "Reconnecting…" now, sorted. */
  std::vector<std::string> quiet;
  bool quiet_changed = false;
  /** Who is gone now (take each as a leave; said once). They stay in `quiet` until forgotten. */
  std::vector<std::string> gone;
  /** Watched before and no longer joined (left by any way: a leave, the roster, a removal): their stream goes. */
  std::vector<std::string> left;
  /** Each clock this step changed, by participant (the caller writes them back; a left one's started over). */
  std::vector<std::pair<std::string, LiveParticipantClock>> clocks;
  /**
   * This device did not run for a whole gone window while it was in the call (asleep, suspended): everyone else has
   * taken it as gone and moved the key on without it. It leaves (the group's Join takes it back).
   */
  bool away_too_long = false;
  /**
   * V067 8: the call went quiet for this device, not one of them for everyone — two or more others stopped together,
   * or frames come that no key we hold opens. Nobody is dimmed or taken as gone meanwhile; the call reads
   * "Reconnecting…".
   */
  bool cut_off = false;
  bool cut_off_changed = false;
  /** Cut off long enough that the others have taken us as gone (or shown it: the key moved on): ask to rejoin. */
  bool rejoin = false;
  /** Shut out and the asks to rejoin went unanswered: leave ("You were disconnected"; the group's Join is there). */
  bool disconnected = false;
};

/**
 * V067: the per-participant clocks of one group call, stepped every kParticipantLivenessStepMs. A participant's clock
 * counts from their last fresh frame, or from when they were first seen joined; never across a time our side was not
 * live (connecting, moving, reconnecting) or asleep — those start every clock over, so our own drop removes nobody.
 * Nor while the call went quiet for this device as a whole (V067 8: `cut_off`): then it asks to rejoin once the others
 * must have taken it as gone, and leaves only when shut out and unanswered; when nothing at all came back and the ask
 * went unanswered, the others may really have gone together, and each is judged on their own (V053's wait alone).
 */
class ParticipantLivenessWatch {
public:
  explicit ParticipantLivenessWatch(const LiveLivenessWindows& windows) : windows_(windows) {}

  /** One step: each participant's clock in `sample` (returned stepped in `clocks`) and the session's as a whole. */
  ParticipantLivenessStep Step(const ParticipantLivenessSample& sample);
  /** Our part of the call is over (media stopped): the session's side starts over (each clock is the caller's). */
  void Reset();
  const LiveLivenessWindows& Windows() const { return windows_; }

private:
  /** Clocks paused (our side not live, or asleep): nobody is quiet, everything counts from `now_ms` on. */
  void Pause(int64_t now_ms, bool live, const ParticipantLivenessSample& sample, ParticipantLivenessStep& step);
  /** Each of `departed` whose clock ran goes into `step.left`, its clock started over (in `step.clocks`). */
  void TakeLeft(const std::vector<ParticipantLivenessSample::Peer>& departed, ParticipantLivenessStep& step);
  /** Our side is live: each participant's clock. */
  void StepLive(const ParticipantLivenessSample& sample, ParticipantLivenessStep& step);
  /** Our side is live: whether the call went quiet for this device (then nobody is judged on their own), and its asks. */
  bool StepCutOff(const ParticipantLivenessSample& sample, ParticipantLivenessStep& step);
  /** Cut off while still asking to rejoin; false: it gave up (said in `step`), or nothing at all came back (V053). */
  bool StepRejoinWait(int64_t now_ms, bool shut_out, ParticipantLivenessStep& step);
  /** Asks to rejoin (said in `step`). */
  void AskRejoin(int64_t now_ms, ParticipantLivenessStep& step);
  /** Frames open again: whatever was said of being cut off starts over. */
  void ClearCutOff();
  bool SetCutOff(bool cut_off, ParticipantLivenessStep& step);
  /** Two or more others (heard, not taken as gone) whose last frames came within kParticipantsQuietTogetherMs. */
  bool MayBeQuietTogether(const ParticipantLivenessSample& sample) const;
  /**
   * Who is quiet now: each participant's clock says it (`clocks` when it changed), `step.quiet` lists them, and
   * `quiet_changed` says whether the list differs from the one the sample's clocks held.
   */
  void SetQuiet(std::vector<std::string> quiet, const ParticipantLivenessSample& sample, ParticipantLivenessStep& step);

  const LiveLivenessWindows windows_;
  /** Since when our side has been live without a pause (0: not live). */
  int64_t live_since_ms_ = 0;
  int64_t last_step_ms_ = 0;
  bool cut_off_ = false;
  /** Since when frames come that no key we hold opens, with nothing opening (0: not so). */
  int64_t shut_out_since_ms_ = 0;
  /** When we last asked to rejoin (0: not asked since frames last opened), and how often. */
  int64_t rejoin_asked_ms_ = 0;
  int rejoin_asks_ = 0;
  /** The others went quiet together, our ask went unanswered and nothing came back: they may have; each is judged. */
  bool together_given_up_ = false;
  bool disconnected_said_ = false;
};

} // namespace pbr

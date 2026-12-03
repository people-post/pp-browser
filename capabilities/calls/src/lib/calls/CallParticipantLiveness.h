#pragma once

#include "lib/calls/CallHopAttachLogic.h"
#include "lib/calls/CallSessionLogic.h"
#include "lib/live/CallMediaBundleLogic.h"
#include "lib/live/ParticipantLiveness.h"

#include <cstdint>

namespace pbr {

// V067: every participant of a group call sends a sealed audio frame every 40 ms (silence too) from joining its media
// until it leaves. Each receiver watches every participant on its own by that signal (docs/architecture/CALLS.md
// § Participant liveness).

/** Nothing heard from a participant for this long: their tile reads "Reconnecting…", dimmed. */
inline constexpr int64_t kParticipantQuietMs = 3'000;
/** Nothing heard for this long: they are taken as gone, as a leave would (the 1:1 call's reconnect window). */
inline constexpr int64_t kParticipantGoneMs = kCallMediaReconnectWindowMs;
/** A participant never heard yet (still joining the hop) is not dimmed; gone only after their attach wait and more. */
inline constexpr int64_t kParticipantNeverHeardGoneMs = kSfuAttachWaitDefaultMs + kCallMediaReconnectWindowMs;
/** How often the group path steps the watch (two steps more than CallSessionLogic::kAppSleptGapMs apart: asleep). */
inline constexpr int64_t kParticipantLivenessStepMs = 1'000;
/**
 * Two or more others whose last frames came this close together, and nothing since: the call went quiet for this
 * device (its own network), not each of them on their own (V067 8).
 */
inline constexpr int64_t kParticipantsQuietTogetherMs = 2'000;
/**
 * Frames still come and none opens under any key held, this long: the others moved the key on without us (they took
 * us as gone). Longer than a rotation's own gap and a missed key's first resend (2 s), so a late key is not it.
 */
inline constexpr int64_t kShutOutMs = 5'000;
/** How long an ask to rejoin waits for the answer (the join request's own wait, CallSessionLogic). */
inline constexpr int64_t kRejoinWaitMs = 15'000;
/** Asks to rejoin while shut out before this device gives up and leaves ("You were disconnected"). */
inline constexpr int kRejoinAsksMax = 2;

/**
 * A group call's liveness windows (V067), for live's per-participant clocks (`ParticipantLivenessWatch`, lib/live since
 * live-sessions S3): the product's policy, the mechanism live's.
 */
inline LiveLivenessWindows CallLivenessWindows() {
  LiveLivenessWindows windows;
  windows.quiet_ms = kParticipantQuietMs;
  windows.gone_ms = kParticipantGoneMs;
  windows.never_heard_gone_ms = kParticipantNeverHeardGoneMs;
  windows.quiet_together_ms = kParticipantsQuietTogetherMs;
  windows.shut_out_ms = kShutOutMs;
  windows.rejoin_wait_ms = kRejoinWaitMs;
  windows.rejoin_asks_max = kRejoinAsksMax;
  windows.slept_gap_ms = CallSessionLogic::kAppSleptGapMs;
  windows.step_ms = kParticipantLivenessStepMs;
  return windows;
}

} // namespace pbr

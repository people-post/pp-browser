#include "feature/presenters/CallMediaFrame.h"

#include <gtest/gtest.h>

#include <functional>
#include <string>
#include <vector>

namespace pbr {
namespace {

// The call screen's media decisions (CallMediaFrame, CALLS.md "CallController / shell"): one tick's facts in, what the
// status line says, whether the call reconnects, what the video stage shows — decided without a GUI.

using Status = CallScreen::Status;
using LineKind = CallStatusLine::Kind;

constexpr int64_t kLiveSince = 100'000;

CallScreen InCallScreen(const Status status = Status::Connected, const bool video = false) {
  CallScreen s;
  s.kind = CallScreen::Kind::InCall;
  s.call_id = "call-1";
  s.peer_identity = "peer";
  s.video = video;
  s.status = status;
  s.media_connected = status == Status::Connected;
  s.was_connected = true;
  s.connected_at_ms = kLiveSince;
  return s;
}

/** A live 1:1 voice call's facts at `now_ms`. */
CallMediaFacts LiveFacts(const int64_t now_ms) {
  CallMediaFacts f;
  f.call_id = "call-1";
  f.now_ms = now_ms;
  f.video_allowed = false;
  f.media_chrome_live = true;
  f.media_status = CallMediaStatus::DirectLive;
  f.live_since_ms = kLiveSince;
  f.media_active = true;
  f.have_peer_row = true;
  f.encoder_available = true;
  f.path_allows_video = true;
  return f;
}

CallMediaHealthView Health(const char* path = "direct", const CallPathQuality quality = CallPathQuality::Good,
                           const CallAudioAsymmetry asymmetry = CallAudioAsymmetry::None) {
  CallMediaHealthView h;
  h.path_kind = path;
  h.quality = quality;
  h.asymmetry = asymmetry;
  // NoMic is the page's grade for a closed microphone; the network grade and the bars are what they would be without it.
  h.network_quality = quality == CallPathQuality::NoMic ? CallPathQuality::Good : quality;
  h.mic_not_open = quality == CallPathQuality::NoMic;
  return h;
}

// The mic is gone even after the engine's audio rebuild: the hint line says the other side cannot hear, and it goes
// by itself once captured audio is back.
TEST(CallMediaFrameTest, ALostMicIsShownUntilCapturedAudioIsBack) {
  CallMediaFrame frame;
  CallMediaFacts facts = LiveFacts(160'000);
  facts.engine.capture_lost = true;
  const CallMediaScreen& lost = frame.Step(InCallScreen(), facts, Health());
  EXPECT_EQ(lost.hint_key, "call.quality.hint.mic_lost");
  EXPECT_TRUE(lost.hint_shown);

  facts.now_ms = 161'000;
  facts.engine.capture_lost = false;
  const CallMediaScreen& back = frame.Step(InCallScreen(), facts, Health());
  EXPECT_TRUE(back.hint_key.empty());
  EXPECT_FALSE(back.hint_shown);
}

TEST(CallMediaFrameTest, ALiveCallShowsItsTimerWithThePathWord) {
  CallMediaFrame frame;
  const CallMediaScreen& v = frame.Step(InCallScreen(), LiveFacts(160'000), Health("circuit"));
  EXPECT_FALSE(v.media.reconnect);
  EXPECT_EQ(v.line.kind, LineKind::Timer);
  EXPECT_EQ(v.line.since_ms, kLiveSince) << "the call's timer, from when it first went live";
  EXPECT_EQ(v.line.key, "call.status.connected") << "said while the timer reads nothing";
  EXPECT_EQ(v.line.path_key, "call.details.path.circuit");
  EXPECT_EQ(v.timer_since_ms, kLiveSince);
  EXPECT_EQ(v.reconnect.kind, CallReconnectKind::None);
}

// k4 / #171: a lost path greys the timer (it runs on) and the capsule says "Reconnecting…", "They may be offline" after
// 20 s — the call itself is dropped only after its 30 s window, by the stack — and "Restored" when the line is back.
TEST(CallMediaFrameTest, ALostPathReconnectsWithTheTimerRunningThenRestores) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  frame.Step(InCallScreen(), f, Health());
  f.now_ms = 161'000;
  f.media_status = CallMediaStatus::Reconnecting;
  f.media_chrome_live = false;
  CallMediaScreen v = frame.Step(InCallScreen(Status::Reconnecting), f, Health());
  EXPECT_TRUE(v.media.path_lost);
  EXPECT_TRUE(v.media.reconnect);
  EXPECT_EQ(v.line.kind, LineKind::Timer);
  EXPECT_EQ(v.line.since_ms, kLiveSince);
  EXPECT_TRUE(v.line.key.empty()) << "no words over the greyed timer: the capsule says it";
  EXPECT_TRUE(v.line.path_key.empty()) << "no path word while reconnecting";
  EXPECT_EQ(v.reconnect.kind, CallReconnectKind::Reconnecting);
  EXPECT_TRUE(v.reconnect.timer_dim);

  f.now_ms = 161'000 + CallReconnectCapsule::kOfflineAfterMs;
  v = frame.Step(InCallScreen(Status::Reconnecting), f, Health());
  EXPECT_EQ(v.reconnect.kind, CallReconnectKind::Offline);

  f.now_ms += 1'000;
  f.media_status = CallMediaStatus::DirectLive;
  f.media_chrome_live = true;
  v = frame.Step(InCallScreen(), f, Health());
  EXPECT_FALSE(v.media.reconnect);
  EXPECT_EQ(v.reconnect.kind, CallReconnectKind::Restored);
}

TEST(CallMediaFrameTest, MediaThatStoppedWhileTheCallRunsIsAReconnect) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.media_chrome_live = false; // was live (live_since), the engine still runs
  const CallMediaScreen& v = frame.Step(InCallScreen(), f, Health());
  EXPECT_TRUE(v.media.media_dropped);
  EXPECT_TRUE(v.media.reconnect);
  EXPECT_EQ(v.line.kind, LineKind::Timer);
  EXPECT_TRUE(v.line.key.empty());
  EXPECT_EQ(v.reconnect.kind, CallReconnectKind::Reconnecting);
}

// V060: on hold the audio is silence by design — not a reconnect, no "no audio" hint; the line says why. Only a lost
// path still reconnects.
TEST(CallMediaFrameTest, OnHoldHereTheLineSaysSoAndSilenceIsNoReconnect) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.local_on_hold = true;
  f.media_chrome_live = false; // silence: the media reads dropped
  CallMediaScreen v = frame.Step(InCallScreen(), f, Health("direct", CallPathQuality::NoAudio));
  EXPECT_TRUE(v.media.on_hold);
  EXPECT_FALSE(v.media.reconnect);
  EXPECT_EQ(v.line.kind, LineKind::Words);
  EXPECT_EQ(v.line.key, "call.status.on_hold_local");
  EXPECT_TRUE(v.line.path_key.empty());

  f.media_status = CallMediaStatus::Reconnecting;
  v = frame.Step(InCallScreen(Status::Reconnecting), f, Health());
  EXPECT_TRUE(v.media.reconnect) << "a lost path is a reconnect, on hold or not";
  EXPECT_EQ(v.line.kind, LineKind::Timer);
}

TEST(CallMediaFrameTest, OnHoldThereTheLineNamesThemAndTheStageSaysNothingMore) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.peer_on_hold = true;
  const CallMediaScreen& v =
      frame.Step(InCallScreen(), f, Health("direct", CallPathQuality::Good, CallAudioAsymmetry::SendingOnly));
  EXPECT_EQ(v.line.kind, LineKind::PeerOnHold);
  EXPECT_EQ(v.line.key, "call.status.on_hold_peer_named");
  EXPECT_EQ(v.line.fallback_key, "call.status.on_hold_peer");
  EXPECT_FALSE(v.hint_key.empty()) << "the clock still says sending-only";
  EXPECT_FALSE(v.hint_shown) << "but the hint line does not, on hold";
  EXPECT_EQ(v.media.placeholder, CallStagePlaceholder::None) << "the pill and the line say it (#181)";
}

TEST(CallMediaFrameTest, APathThatCouldNotBeSetUpSaysCouldntConnectNotReconnecting) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.media_chrome_live = false;
  f.live_since_ms = 0;
  f.direct_connect_failed = true;
  CallScreen screen = InCallScreen(Status::Connecting);
  screen.connected_at_ms = 0;
  CallMediaScreen v = frame.Step(screen, f, Health());
  EXPECT_TRUE(v.media.couldnt_connect);
  EXPECT_FALSE(v.media.reconnect);
  EXPECT_EQ(v.line.key, "call.status.couldnt_connect");

  f.on_hop = true; // the group path carries it
  EXPECT_FALSE(frame.Step(screen, f, Health()).media.couldnt_connect);
  f.on_hop = false;
  screen.status = Status::Disconnected; // was live: "disconnected", decided by the screen
  v = frame.Step(screen, f, Health());
  EXPECT_FALSE(v.media.couldnt_connect);
  EXPECT_EQ(v.line.key, "call.status.disconnected");
}

TEST(CallMediaFrameTest, CouldntConnectExplainsItselfFromTheScreensHint) {
  CallMediaFrame frame;
  CallScreen screen = InCallScreen(Status::CouldntConnect);
  screen.hint = CallScreen::Hint::DirectConnect;
  CallMediaFacts f = LiveFacts(160'000);
  f.media_chrome_live = false;
  f.media_active = false;
  const CallMediaScreen& v = frame.Step(screen, f, Health());
  EXPECT_EQ(v.line.key, "call.status.couldnt_connect");
  EXPECT_EQ(v.line.hint, CallScreen::Hint::DirectConnect);
}

// #181: the hint line carries the sentence when there is one; else a broken line says its quality on the status line.
TEST(CallMediaFrameTest, ABrokenLineSaysItsQualityUnlessTheHintLineSaysIt) {
  CallMediaFrame frame;
  CallMediaScreen v = frame.Step(InCallScreen(), LiveFacts(160'000), Health("direct", CallPathQuality::NoAudio));
  EXPECT_EQ(v.line.key, CallPathQualityLabelKey(CallPathQuality::NoAudio));
  EXPECT_EQ(v.line.kind, LineKind::Words);
  EXPECT_EQ(v.line.path_key, "call.details.path.direct");

  v = frame.Step(InCallScreen(), LiveFacts(161'000),
                 Health("direct", CallPathQuality::Good, CallAudioAsymmetry::SendingOnly));
  EXPECT_EQ(v.line.kind, LineKind::Timer) << "the timer stays; the hint line says it";
  EXPECT_EQ(v.hint_key, "call.quality.hint.connecting_voice");
  EXPECT_TRUE(v.hint_shown);
}

TEST(CallMediaFrameTest, OneWayAudioSaysItIsRetryingAfterEightSeconds) {
  CallMediaFrame frame;
  const auto one_way = Health("direct", CallPathQuality::Good, CallAudioAsymmetry::SendingOnly);
  frame.Step(InCallScreen(), LiveFacts(160'000), one_way);
  EXPECT_EQ(frame.Step(InCallScreen(), LiveFacts(168'000), one_way).hint_key, "call.quality.hint.connecting_voice");
  EXPECT_EQ(frame.Step(InCallScreen(), LiveFacts(168'001), one_way).hint_key, "call.quality.hint.retrying_voice");
}

// The participant count is the group's line while its media is live (ShowsParticipantCount), the live timer included.
TEST(CallMediaFrameTest, ALiveGroupCallsLineCountsItsPeople) {
  CallMediaFrame frame;
  CallScreen screen = InCallScreen();
  screen.group = true;
  screen.members = {{.identity = "a"}, {.identity = "b"}, {.identity = "me", .is_local = true}};
  CallMediaFacts f = LiveFacts(160'000);
  f.have_peer_row = false;
  CallMediaScreen v = frame.Step(screen, f, Health("media_relay"));
  EXPECT_EQ(v.line.kind, LineKind::Participants);
  EXPECT_EQ(v.line.key, "call.participants_elapsed");
  EXPECT_EQ(v.line.count, 3);
  EXPECT_EQ(v.line.since_ms, kLiveSince);
  EXPECT_EQ(v.line.path_key, "call.details.path.media_relay");

  f.media_status = CallMediaStatus::Reconnecting;
  screen.status = Status::Reconnecting;
  v = frame.Step(screen, f, Health());
  EXPECT_EQ(v.line.kind, LineKind::Timer) << "a reconnect keeps its own line";
}

TEST(CallMediaFrameTest, AGroupWaitingAloneCountsDown) {
  CallMediaFrame frame;
  CallScreen screen = InCallScreen(Status::WaitingForOthers);
  screen.group = true;
  screen.alone_until_ms = 200'000;
  CallMediaFacts f = LiveFacts(160'000);
  f.media_chrome_live = false;
  f.media_active = false;
  const CallMediaScreen& v = frame.Step(screen, f, Health());
  EXPECT_EQ(v.line.kind, LineKind::Countdown);
  EXPECT_EQ(v.line.key, "call.status.waiting_for_others");
  EXPECT_EQ(v.line.until_ms, 200'000);
}

// The media is still live while the group waits alone: the countdown stays, no timer / head count / path word.
TEST(CallMediaFrameTest, AGroupLeftAloneKeepsTheCountdownWhileItsMediaIsStillLive) {
  CallMediaFrame frame;
  CallScreen screen = InCallScreen(Status::WaitingForOthers);
  screen.group = true;
  screen.alone_until_ms = 200'000;
  screen.members = {{.identity = "me", .is_local = true}};
  CallMediaFacts f = LiveFacts(160'000);
  f.have_peer_row = false;
  const CallMediaScreen v = frame.Step(screen, f, Health("media_relay"));
  EXPECT_EQ(v.line.kind, LineKind::Countdown);
  EXPECT_EQ(v.line.key, "call.status.waiting_for_others");
  EXPECT_EQ(v.line.until_ms, 200'000);
  EXPECT_TRUE(v.line.path_key.empty());
}

// Kenneth 2026-09-29: a video call shows its stage from the answer with "Starting video…" until the first frame, at most
// kVideoStartMs after connect, and never while it still rings out.
TEST(CallMediaFrameTest, AVideoCallSaysStartingVideoUntilTheFirstFrameAtMostTenSeconds) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.video_allowed = true;
  f.video_intent = true;
  f.ringing_out = true;
  EXPECT_FALSE(frame.Step(InCallScreen(Status::Calling, true), f, Health()).media.starting_video);

  f.ringing_out = false;
  f.media_chrome_live = false;
  CallMediaScreen v = frame.Step(InCallScreen(Status::Connecting, true), f, Health());
  EXPECT_TRUE(v.media.starting_video);
  EXPECT_TRUE(v.media.stage_visible);
  EXPECT_EQ(v.media.placeholder, CallStagePlaceholder::StartingVideo);

  f.media_chrome_live = true;
  f.now_ms = 170'000; // live from here: the window opens
  EXPECT_TRUE(frame.Step(InCallScreen(Status::Connected, true), f, Health()).media.starting_video);
  f.now_ms = 170'000 + CallMediaFrame::kVideoStartMs - 1;
  EXPECT_TRUE(frame.Step(InCallScreen(Status::Connected, true), f, Health()).media.starting_video);
  f.now_ms = 170'000 + CallMediaFrame::kVideoStartMs;
  v = frame.Step(InCallScreen(Status::Connected, true), f, Health());
  EXPECT_FALSE(v.media.starting_video);
  EXPECT_EQ(v.media.placeholder, CallStagePlaceholder::CameraOff) << "their roster still says off";

  CallMediaFrame first_frame;
  f.now_ms = 171'000;
  f.ever_had_remote_video = true;
  EXPECT_FALSE(first_frame.Step(InCallScreen(Status::Connected, true), f, Health()).media.starting_video);
}

// B58: frames beat the roster — live frames mean the camera is on whatever the row says; an off row with no frames
// drops the last picture and the stage says "Camera off" (or "Camera paused", V060).
TEST(CallMediaFrameTest, LiveFramesBeatARosterThatSaysTheCameraIsOff) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.has_remote_video = true;
  f.peer_frames_live = true;
  CallMediaScreen v = frame.Step(InCallScreen(), f, Health());
  EXPECT_TRUE(v.media.peer_camera_on);
  EXPECT_FALSE(v.media.clear_remote_video);
  EXPECT_TRUE(v.media.remote_video);
  EXPECT_TRUE(v.media.stage_visible);
  EXPECT_EQ(v.media.placeholder, CallStagePlaceholder::None);

  f.peer_frames_live = false;
  v = frame.Step(InCallScreen(), f, Health());
  EXPECT_TRUE(v.media.clear_remote_video);
  EXPECT_FALSE(v.media.remote_video);
  EXPECT_EQ(v.media.placeholder, CallStagePlaceholder::CameraOff);
  f.peer_video_paused = true;
  v = frame.Step(InCallScreen(), f, Health());
  EXPECT_EQ(v.media.placeholder, CallStagePlaceholder::CameraPaused);
  EXPECT_TRUE(v.media.stage_visible) << "a paused camera keeps its stage";
}

// Kenneth 2026-10-23: a voice call's reconnect must not open an empty "camera off" stage; a video call's keeps it.
TEST(CallMediaFrameTest, AReconnectKeepsTheStageOnlyWhenVideoWasInTheCall) {
  CallMediaFacts f = LiveFacts(160'000);
  f.media_status = CallMediaStatus::Reconnecting;
  f.peer_camera_on = false;
  CallMediaFrame voice;
  EXPECT_FALSE(voice.Step(InCallScreen(Status::Reconnecting), f, Health()).media.stage_visible);
  f.ever_had_remote_video = true;
  f.peer_camera_on = true;
  CallMediaFrame video;
  const CallMediaScreen& v = video.Step(InCallScreen(Status::Reconnecting, true), f, Health());
  EXPECT_TRUE(v.media.reconnect);
  EXPECT_TRUE(v.media.stage_visible);
}

// V035 / M4: only an explicit "no video" narrows the call, once — and a sending camera keeps its off button.
TEST(CallMediaFrameTest, ACallNarrowedToVoiceTurnsTheCameraOffOnce) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.camera_on = true;
  f.video_allowed.reset(); // not known: hands off
  CallMediaScreen v = frame.Step(InCallScreen(), f, Health());
  EXPECT_FALSE(v.media.narrow_camera);
  EXPECT_TRUE(v.media.show_camera) << "a camera that is on can always be turned off";

  f.video_allowed = false;
  EXPECT_TRUE(frame.Step(InCallScreen(), f, Health()).media.narrow_camera);
  EXPECT_FALSE(frame.Step(InCallScreen(), f, Health()).media.narrow_camera) << "once";

  f.video_allowed = true;
  EXPECT_FALSE(frame.Step(InCallScreen(), f, Health()).media.narrow_camera);
  f.video_allowed = false;
  EXPECT_TRUE(frame.Step(InCallScreen(), f, Health()).media.narrow_camera) << "a new narrowing";

  f.camera_on = false;
  f.video_allowed = false;
  EXPECT_FALSE(frame.Step(InCallScreen(), f, Health()).media.show_camera) << "no video allowed, camera off: no button";
}

// Mac, 2026-12-02, a 4-person video call: the path's pressure jumped between 1 and 0.06 from one read to the next.
// With the camera on, the key stayed (B130); once the user turned it off, the key came and went with every read, the
// desktop rebuilt the call's keys each time (about 14 times a second) and no click landed. Once offered in a call, the
// key stays for that call; the network still decides whether video goes out (CallMediaAdaptation, untouched).
TEST(CallMediaFrameTest, OnceOfferedTheCameraKeyStaysWhileThePathFlaps) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.video_allowed = true;
  f.camera_on = true;
  for (int tick = 0; tick < 6; ++tick) {
    f.now_ms += 66;
    f.path_allows_video = tick % 2 == 0;
    EXPECT_TRUE(frame.Step(InCallScreen(), f, Health()).media.show_camera) << "camera on, tick " << tick;
  }
  f.camera_on = false; // the user's click
  for (int tick = 0; tick < 40; ++tick) {
    f.now_ms += 66;
    f.path_allows_video = tick % 3 == 0;
    EXPECT_TRUE(frame.Step(InCallScreen(), f, Health()).media.show_camera) << "camera off, tick " << tick;
  }
  f.video_allowed = false;
  EXPECT_FALSE(frame.Step(InCallScreen(), f, Health()).media.show_camera) << "a call narrowed to voice: no key";
}

// The rule for a call that never offered the key is as before: a camera that is off is not offered on a path that
// cannot carry video; a new call starts again.
TEST(CallMediaFrameTest, ACallWhosePathNeverAllowedVideoOffersNoCameraKeyAndANewCallStartsAgain) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.video_allowed = true;
  f.path_allows_video = true;
  EXPECT_TRUE(frame.Step(InCallScreen(), f, Health()).media.show_camera);
  f.call_id = "call-2";
  f.path_allows_video = false;
  CallScreen next = InCallScreen();
  next.call_id = "call-2";
  EXPECT_FALSE(frame.Step(next, f, Health()).media.show_camera) << "the key offered in the last call does not carry";
}

// The same call: the network paused our outgoing video (the engine holds the camera's frames back) while the camera
// stays on. The page says so instead of looking like the camera went off; it goes once frames flow again.
TEST(CallMediaFrameTest, OurVideoHeldBackByTheNetworkIsSaidUntilItFlowsAgain) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.video_allowed = true;
  f.camera_on = true;
  f.engine.tx_video_held = 10;
  EXPECT_FALSE(frame.Step(InCallScreen(), f, Health()).media.video_send_paused) << "the count alone says nothing";
  for (int tick = 0; tick < 5; ++tick) {
    f.now_ms += 66;
    f.engine.tx_video_held += 1;
    EXPECT_TRUE(frame.Step(InCallScreen(), f, Health()).media.video_send_paused) << tick;
  }
  f.now_ms += 1'000; // no frame held for a second: still within the window (adaptation keeps it off a while)
  EXPECT_TRUE(frame.Step(InCallScreen(), f, Health()).media.video_send_paused);
  f.now_ms += CallMediaFrame::kVideoHeldWindowMs;
  EXPECT_FALSE(frame.Step(InCallScreen(), f, Health()).media.video_send_paused) << "frames flow again";

  f.engine.tx_video_held += 3;
  f.now_ms += 66;
  EXPECT_TRUE(frame.Step(InCallScreen(), f, Health()).media.video_send_paused);
  f.camera_on = false;
  f.now_ms += 66;
  EXPECT_FALSE(frame.Step(InCallScreen(), f, Health()).media.video_send_paused) << "the camera is off: nothing paused";
}

TEST(CallMediaFrameTest, AnsweringStepsOnlyTheStoryFromYouAnswered) {
  CallMediaFrame frame;
  CallScreen ring;
  ring.kind = CallScreen::Kind::Answering;
  ring.ring_call_id = "call-2";
  const CallMediaScreen& v = frame.StepAnswering(ring, 50'000, 1'700'000'050'000);
  EXPECT_FALSE(v.in_call);
  EXPECT_EQ(v.call_id, "call-2");
  EXPECT_TRUE(v.story.connecting);
  EXPECT_FALSE(v.story.outgoing);
  EXPECT_EQ(v.story.stage, CallConnectStory::kStageAnswered);
  EXPECT_EQ(v.reconnect.kind, CallReconnectKind::None);
  ASSERT_FALSE(v.story.events.empty());
  EXPECT_EQ(v.story.events[0].wall_ms, 1'700'000'050'000) << "the time of day is the wall clock's, not now_ms's";
}

TEST(CallMediaFrameTest, ResetStartsOver) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.media_status = CallMediaStatus::Reconnecting;
  frame.Step(InCallScreen(Status::Reconnecting), f, Health());
  frame.Reset();
  EXPECT_EQ(frame.View().reconnect.kind, CallReconnectKind::None);
  EXPECT_TRUE(frame.View().call_id.empty());
}

TEST(CallMediaFrameTest, TheFactsHealthSamplesTheLinkAndReconnectsWithTheDecision) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.media_status = CallMediaStatus::Reconnecting;
  const CallMediaScreen& v = frame.Step(InCallScreen(Status::Reconnecting), f);
  EXPECT_EQ(v.health.quality, CallPathQuality::Reconnecting) << "the health hears the call reconnects";
}

// B231: the persistence timer of high buffer pressure belongs to one call.
TEST(CallMediaFrameTest, ANewCallStartsTheBufferPressureTimerOver) {
  CallMediaFrame frame;
  auto step = [&frame](const char* id, const int64_t now) {
    CallMediaFacts f = LiveFacts(now);
    f.call_id = id;
    f.engine.rx_audio_frames = 100;
    f.engine.tx_audio_frames = 100;
    f.engine.last_rx_audio_ms = now - 100;
    f.engine.last_tx_audio_ms = now - 100;
    f.engine.path_pressure = 1.0;
    CallScreen s = InCallScreen();
    s.call_id = id;
    return frame.Step(s, f).health.quality;
  };
  EXPECT_EQ(step("call-1", 160'000), CallPathQuality::Fair);
  EXPECT_EQ(step("call-1", 161'000), CallPathQuality::Poor);
  EXPECT_EQ(step("call-2", 161'500), CallPathQuality::Fair) << "the second second is not call-1's";
  EXPECT_EQ(step("call-2", 162'500), CallPathQuality::Poor);
}

// --- DEV/PLAN-call-failed-redial.md 9-10: only the steps while connecting; after connect, bottom pills ------------

/** The pills a 1:1 voice call's frame raises from `from_ms` to `to_ms` (a tick every `step_ms`), with `health_at`. */
struct Pill {
  int64_t at_ms;
  std::string key;
  bool alarm;
};
std::vector<Pill> PillsOver(CallMediaFrame& frame, const CallScreen& screen, CallMediaFacts facts,
                            const int64_t from_ms, const int64_t to_ms,
                            const std::function<CallMediaHealthView(int64_t)>& health_at, const int64_t step_ms = 100) {
  std::vector<Pill> pills;
  for (int64_t t = from_ms; t <= to_ms; t += step_ms) {
    facts.now_ms = t;
    const CallMediaScreen& v = frame.Step(screen, facts, health_at(t));
    EXPECT_TRUE(v.center_hint_key.empty()) << "nothing in the middle of a 1:1 call page, at " << t;
    if (!v.pill_key.empty()) {
      pills.push_back({t, v.pill_key, v.pill_alarm});
    }
  }
  return pills;
}

CallMediaHealthView OneWay() {
  return Health("direct", CallPathQuality::Good, CallAudioAsymmetry::SendingOnly);
}

/** A 1:1 call still connecting (the steps on screen): not live yet. */
CallScreen ConnectingScreen() {
  CallScreen s = InCallScreen(Status::Connecting);
  s.media_connected = false;
  s.was_connected = false;
  s.connected_at_ms = 0;
  return s;
}

CallMediaFacts ConnectingFacts(const int64_t now_ms) {
  CallMediaFacts f = LiveFacts(now_ms);
  f.media_chrome_live = false;
  f.media_status = CallMediaStatus::DirectConnecting;
  f.live_since_ms = 0;
  return f;
}

TEST(CallHintPromptTest, TheMiddleOfAOneToOnePageNeverCarriesASentence) {
  for (const bool steps : {true, false}) {
    for (const auto asymmetry :
         {CallAudioAsymmetry::None, CallAudioAsymmetry::SendingOnly, CallAudioAsymmetry::ReceivingOnly}) {
      for (const bool lost : {false, true}) {
        CallHintPromptInput in;
        in.steps_shown = steps;
        in.asymmetry = asymmetry;
        in.capture_lost = lost;
        in.one_way_ms = 20'000;
        in.hint_key = lost ? "call.quality.hint.mic_lost" : CallAudioAsymmetryHintKey(asymmetry);
        in.hint_shown = !in.hint_key.empty();
        in.now_ms = 500'000;
        EXPECT_TRUE(DecideCallHintPrompt(in, {}).center_key.empty())
            << "steps=" << steps << " asymmetry=" << static_cast<int>(asymmetry) << " lost=" << lost;
      }
    }
  }
}

TEST(CallHintPromptTest, ALongUnansweredRingSaysSoInTheMiddleLineEvenOverTheSteps) {
  CallHintPromptInput in;
  in.steps_shown = true;
  in.now_ms = 500'000;
  EXPECT_TRUE(DecideCallHintPrompt(in, {}).center_key.empty());
  in.ring_unanswered_long = true;
  const CallHintPrompt prompt = DecideCallHintPrompt(in, {});
  EXPECT_EQ(prompt.center_key, "call.hint.no_answer");
  EXPECT_TRUE(prompt.pill_key.empty()) << "a line, not a pill";
  in.quiet = true; // the call failed or ended: its own page speaks
  EXPECT_TRUE(DecideCallHintPrompt(in, {}).center_key.empty());
}

TEST(CallHintPromptTest, AGroupCallKeepsItsHintLineAndRaisesNoPill) {
  CallHintPromptInput in;
  in.group = true;
  in.asymmetry = CallAudioAsymmetry::SendingOnly;
  in.one_way_ms = 20'000;
  in.hint_key = "call.quality.hint.connecting_voice";
  in.hint_shown = true;
  const CallHintPrompt prompt = DecideCallHintPrompt(in, {});
  EXPECT_EQ(prompt.center_key, "call.quality.hint.connecting_voice") << "as before";
  EXPECT_TRUE(prompt.pill_key.empty());
  in.hint_shown = false; // on hold
  EXPECT_TRUE(DecideCallHintPrompt(in, {}).center_key.empty());
}

TEST(CallHintPromptTest, WhileTheStepsAreUpLongOneWayAudioRaisesNoPill) {
  CallMediaFrame frame;
  const auto pills =
      PillsOver(frame, ConnectingScreen(), ConnectingFacts(0), 200'000, 209'000, [](int64_t) { return OneWay(); });
  EXPECT_TRUE(frame.View().story.connecting) << "the steps were on screen all along";
  EXPECT_TRUE(pills.empty());
}

TEST(CallHintPromptTest, AfterConnectOneWayAudioThatClearsWithinFourSecondsRaisesNoPill) {
  for (const int64_t lasts : {int64_t{900}, int64_t{3'900}}) {
    CallMediaFrame frame;
    const auto pills = PillsOver(frame, InCallScreen(), LiveFacts(0), 300'000, 320'000,
                                 [lasts](const int64_t t) { return t < 300'000 + lasts ? OneWay() : Health(); });
    EXPECT_TRUE(pills.empty()) << "one-way for " << lasts << " ms";
  }
}

TEST(CallHintPromptTest, OneWayAudioAfterConnectSaysConnectingAtFourSecondsThenRetryingEveryThirty) {
  CallMediaFrame frame;
  const auto pills = PillsOver(frame, InCallScreen(), LiveFacts(0), 300'000, 420'000, [](int64_t) { return OneWay(); });
  ASSERT_GE(pills.size(), 2u);
  EXPECT_EQ(pills[0].key, "call.quality.hint.connecting_voice");
  EXPECT_EQ(pills[0].at_ms, 304'000) << "after four seconds of it";
  EXPECT_FALSE(pills[0].alarm);
  EXPECT_EQ(pills[1].key, "call.quality.hint.retrying_voice");
  EXPECT_EQ(pills[1].at_ms, 308'100) << "past eight seconds: retrying, said once more";
  int connecting = 0;
  for (size_t i = 1; i < pills.size(); ++i) {
    EXPECT_EQ(pills[i].key, "call.quality.hint.retrying_voice");
    if (i > 1) {
      EXPECT_GE(pills[i].at_ms - pills[i - 1].at_ms, 30'000) << "never more often than every 30 s";
      EXPECT_LE(pills[i].at_ms - pills[i - 1].at_ms, 30'100) << "and again every 30 s while it lasts";
    }
  }
  for (const Pill& p : pills) {
    connecting += p.key == "call.quality.hint.connecting_voice" ? 1 : 0;
  }
  EXPECT_EQ(connecting, 1);
  EXPECT_EQ(pills.size(), 5u) << "two minutes: connecting once, retrying at 8, 38, 68, 98 s";
}

TEST(CallHintPromptTest, AVideoCallsOneWayPillSaysVideo) {
  CallMediaFrame frame;
  const auto pills = PillsOver(frame, InCallScreen(Status::Connected, /*video=*/true), LiveFacts(0), 300'000, 310'000,
                               [](int64_t) { return OneWay(); });
  ASSERT_EQ(pills.size(), 2u);
  EXPECT_EQ(pills[0].key, "call.quality.hint.connecting_video");
  EXPECT_EQ(pills[1].key, "call.quality.hint.retrying_video");
}

TEST(CallHintPromptTest, ALostMicAfterConnectRaisesAnAlarmPillAtOnceThenEveryThirtyUntilItIsBack) {
  CallMediaFrame frame;
  CallMediaFacts facts = LiveFacts(0);
  facts.engine.capture_lost = true;
  auto pills = PillsOver(frame, InCallScreen(), facts, 300'000, 365'000, [](int64_t) { return Health(); });
  ASSERT_EQ(pills.size(), 3u) << "at once, then at 30 and 60 s";
  for (const Pill& p : pills) {
    EXPECT_EQ(p.key, "call.quality.hint.mic_lost");
    EXPECT_TRUE(p.alarm);
  }
  EXPECT_EQ(pills[0].at_ms, 300'000);
  EXPECT_EQ(pills[1].at_ms, 330'000);
  EXPECT_EQ(pills[2].at_ms, 360'000);
  facts.engine.capture_lost = false;
  pills = PillsOver(frame, InCallScreen(), facts, 365'100, 460'000, [](int64_t) { return Health(); });
  EXPECT_TRUE(pills.empty()) << "back: no more";
}

CallMediaHealthView NotSending() {
  return Health("direct", CallPathQuality::Good, CallAudioAsymmetry::ReceivingOnly);
}

TEST(CallHintPromptTest, NotSendingForFourSecondsSaysWhyWhenTheMicIsBlockedElseRestart) {
  for (const bool blocked : {true, false}) {
    CallMediaFrame frame;
    CallMediaFacts facts = LiveFacts(0);
    facts.mic_blocked = blocked;
    const auto pills = PillsOver(frame, InCallScreen(), facts, 300'000, 335'000, [](int64_t) { return NotSending(); });
    ASSERT_EQ(pills.size(), 2u) << "at four seconds, then again at 34";
    EXPECT_EQ(pills[0].key, blocked ? "hints.mic_blocked" : "call.quality.hint.not_sending_restart");
    EXPECT_TRUE(pills[0].alarm);
    EXPECT_EQ(pills[0].at_ms, 304'000) << "after four seconds of it";
    EXPECT_EQ(pills[1].at_ms, 334'000) << "still so 30 s later";
  }
}

// A mic still opening right after connect, or a route change (Bluetooth): a short gap in sending is not said.
TEST(CallHintPromptTest, NotSendingThatClearsWithinFourSecondsRaisesNoPill) {
  CallMediaFrame frame;
  const auto pills = PillsOver(frame, InCallScreen(), LiveFacts(0), 300'000, 320'000,
                               [](const int64_t t) { return t < 303'900 ? NotSending() : Health(); });
  EXPECT_TRUE(pills.empty());
}

TEST(CallHintPromptTest, NotSendingCountsFromTheStepsGoing) {
  CallMediaFrame frame;
  EXPECT_TRUE(PillsOver(frame, ConnectingScreen(), ConnectingFacts(0), 200'000, 209'000, [](int64_t) {
                return NotSending();
              }).empty());
  CallMediaFacts facts = LiveFacts(0);
  facts.live_since_ms = 209'100;
  CallScreen live = InCallScreen();
  live.was_connected = false;
  int64_t steps_gone_at = 0;
  int64_t pill_at = 0;
  for (int64_t t = 209'100; t <= 230'000 && pill_at == 0; t += 100) {
    facts.now_ms = t;
    const CallMediaScreen& v = frame.Step(live, facts, NotSending());
    if (!v.story.connecting && steps_gone_at == 0) {
      steps_gone_at = t;
    }
    if (!v.pill_key.empty()) {
      pill_at = t;
    }
  }
  ASSERT_NE(steps_gone_at, 0);
  EXPECT_EQ(pill_at, steps_gone_at + kOneWayPillAfterMs) << "four seconds after the steps went";
}

// The failed page and a reconnecting call say what they say themselves: no pill over them.
TEST(CallHintPromptTest, NoPillOnACallThatCouldNotConnectOrIsReconnecting) {
  CallMediaFacts lost = LiveFacts(0);
  lost.engine.capture_lost = true;
  {
    CallMediaFrame frame;
    CallScreen failed = InCallScreen(Status::CouldntConnect);
    failed.was_connected = false;
    failed.media_connected = false;
    CallMediaFacts f = lost;
    f.media_chrome_live = false;
    f.direct_connect_failed = true;
    f.live_since_ms = 0;
    EXPECT_TRUE(PillsOver(frame, failed, f, 300'000, 340'000, [](int64_t) { return NotSending(); }).empty());
  }
  {
    CallMediaFrame frame;
    CallMediaFacts f = lost;
    f.media_status = CallMediaStatus::Reconnecting;
    EXPECT_TRUE(PillsOver(frame, InCallScreen(Status::Reconnecting), f, 300'000, 340'000, [](int64_t) {
                  return OneWay();
                }).empty());
  }
}

TEST(CallHintPromptTest, AMicLostWhileTheStepsWereUpIsSaidOnTheFirstFrameAfterTheirHold) {
  CallMediaFrame frame;
  CallMediaFacts connecting = ConnectingFacts(0);
  connecting.engine.capture_lost = true;
  EXPECT_TRUE(
      PillsOver(frame, ConnectingScreen(), connecting, 200'000, 205'000, [](int64_t) { return Health(); }).empty())
      << "not while the steps are up";
  CallScreen live = InCallScreen();
  live.was_connected = false; // it just connected
  CallMediaFacts facts = LiveFacts(0);
  facts.live_since_ms = 205'100;
  facts.engine.capture_lost = true;
  int64_t steps_gone_at = 0;
  int64_t pill_at = 0;
  for (int64_t t = 205'100; t <= 215'000 && pill_at == 0; t += 100) {
    facts.now_ms = t;
    const CallMediaScreen& v = frame.Step(live, facts, Health());
    if (v.story.connecting) {
      EXPECT_TRUE(v.pill_key.empty()) << "the finished list's hold, at " << t;
    } else if (steps_gone_at == 0) {
      steps_gone_at = t;
    }
    if (!v.pill_key.empty()) {
      pill_at = t;
      EXPECT_EQ(v.pill_key, "call.quality.hint.mic_lost");
    }
  }
  ASSERT_NE(steps_gone_at, 0);
  EXPECT_EQ(pill_at, steps_gone_at) << "the first frame after the steps";
}

// The pill replaces the old "a lasting audio fault toasts once" for these sentences: the GUI's gate does not say them too.
TEST(CallHintPromptTest, AOneToOneCallsHintIsPilledHereNotByTheOldAudioFaultToast) {
  CallMediaFrame frame;
  EXPECT_TRUE(frame.Step(InCallScreen(), LiveFacts(300'000), OneWay()).hint_pilled);
  CallScreen group = InCallScreen();
  group.group = true;
  CallMediaFrame group_frame;
  const CallMediaScreen& g = group_frame.Step(group, LiveFacts(300'000), OneWay());
  EXPECT_FALSE(g.hint_pilled) << "a group call keeps the old toast";
  EXPECT_EQ(g.center_hint_key, "call.quality.hint.connecting_voice") << "and its hint line";
}

// Their audio arrives but nothing plays (#605, CallPlayoutStuck): a bottom pill with the advice, every 30 s while it
// lasts; the status line carries it in place of the timer meanwhile.
TEST(CallHintPromptTest, AStuckPlayoutSaysHangUpAndCallAgainEveryThirtySecondsUntilItClears) {
  CallMediaFrame frame;
  CallMediaFacts facts = LiveFacts(0);
  facts.playout_stuck = true;
  auto pills = PillsOver(frame, InCallScreen(), facts, 300'000, 365'000, [](int64_t) { return Health(); });
  ASSERT_EQ(pills.size(), 3u) << "at once, then at 30 and 60 s";
  for (const Pill& p : pills) {
    EXPECT_EQ(p.key, "call.quality.hint.cant_hear_peer");
    EXPECT_TRUE(p.alarm);
  }
  EXPECT_EQ(pills[1].at_ms - pills[0].at_ms, 30'000);
  facts.playout_stuck = false;
  pills = PillsOver(frame, InCallScreen(), facts, 365'100, 460'000, [](int64_t) { return Health(); });
  EXPECT_TRUE(pills.empty()) << "cleared: no more";
}

TEST(CallHintPromptTest, NoStuckPlayoutNoPill) {
  CallMediaFrame frame;
  const auto pills = PillsOver(frame, InCallScreen(), LiveFacts(0), 300'000, 400'000, [](int64_t) { return Health(); });
  EXPECT_TRUE(pills.empty());
}

TEST(CallHintPromptTest, AStuckPlayoutComesAfterALostMicButBeforeNotSending) {
  CallHintPromptInput in;
  in.now_ms = 500'000;
  in.playout_stuck = true;
  in.capture_lost = true;
  EXPECT_EQ(DecideCallHintPrompt(in, {}).pill_key, "call.quality.hint.mic_lost") << "our own fault first";
  in.capture_lost = false;
  in.asymmetry = CallAudioAsymmetry::ReceivingOnly;
  in.not_sending_ms = 20'000;
  EXPECT_EQ(DecideCallHintPrompt(in, {}).pill_key, "call.quality.hint.cant_hear_peer");
  in.playout_stuck = false;
  EXPECT_EQ(DecideCallHintPrompt(in, {}).pill_key, "call.quality.hint.not_sending_restart");
}

TEST(CallHintPromptTest, AStuckPlayoutRaisesNoPillOnHoldWhileReconnectingOrOverTheSteps) {
  for (int which = 0; which < 3; ++which) {
    CallHintPromptInput in;
    in.now_ms = 500'000;
    in.playout_stuck = true;
    in.on_hold = which == 0;
    in.quiet = which == 1;
    in.steps_shown = which == 2;
    EXPECT_TRUE(DecideCallHintPrompt(in, {}).pill_key.empty()) << which;
    in.group = true;
    EXPECT_TRUE(DecideCallHintPrompt(in, {}).pill_key.empty()) << "group " << which;
  }
}

TEST(CallHintPromptTest, AGroupCallSaysLeaveAndJoinAgainOnAStuckPlayoutAtMostEveryThirtySeconds) {
  CallHintPromptInput in;
  in.group = true;
  in.playout_stuck = true;
  in.now_ms = 500'000;
  CallHintPrompt p = DecideCallHintPrompt(in, {});
  EXPECT_EQ(p.pill_key, "call.quality.hint.cant_hear_group");
  EXPECT_TRUE(p.pill_alarm);
  const std::map<std::string, int64_t> last{{"call.quality.hint.cant_hear_group", 500'000}};
  in.now_ms = 529'900;
  EXPECT_TRUE(DecideCallHintPrompt(in, last).pill_key.empty());
  in.now_ms = 530'000;
  EXPECT_EQ(DecideCallHintPrompt(in, last).pill_key, "call.quality.hint.cant_hear_group");
  in.capture_lost = true;
  EXPECT_TRUE(DecideCallHintPrompt(in, {}).pill_key.empty()) << "a lost mic is said first (its hint line)";
}

TEST(CallMediaFrameTest, AStuckPlayoutReplacesTheTimerAndTheTimerComesBack) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  EXPECT_EQ(frame.Step(InCallScreen(), f, Health()).line.kind, LineKind::Timer);
  f.playout_stuck = true;
  const CallStatusLine line = frame.Step(InCallScreen(), f, Health()).line;
  EXPECT_EQ(line.kind, LineKind::Words);
  EXPECT_EQ(line.key, "call.status.cant_hear_peer");
  f.playout_stuck = false;
  EXPECT_EQ(frame.Step(InCallScreen(), f, Health()).line.kind, LineKind::Timer);
}

TEST(CallMediaFrameTest, AStuckPlayoutInAGroupReplacesTheHeadCountLine) {
  CallMediaFrame frame;
  CallScreen group = InCallScreen();
  group.group = true;
  CallMediaFacts f = LiveFacts(160'000);
  f.playout_stuck = true;
  EXPECT_EQ(frame.Step(group, f, Health()).line.key, "call.status.cant_hear_group");
}

TEST(CallMediaFrameTest, HoldsAndFailuresKeepTheirLineOverAStuckPlayout) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.playout_stuck = true;
  f.peer_on_hold = true;
  EXPECT_EQ(frame.Step(InCallScreen(), f, Health()).line.kind, LineKind::PeerOnHold);
  f.peer_on_hold = false;
  f.local_on_hold = true;
  EXPECT_EQ(frame.Step(InCallScreen(), f, Health()).line.key, "call.status.on_hold_local");
  f.local_on_hold = false;
  f.media_status = CallMediaStatus::Reconnecting;
  EXPECT_NE(frame.Step(InCallScreen(Status::Reconnecting), f, Health()).line.key, "call.status.cant_hear_peer");
}

TEST(CallMediaFrameTest, AHoldThatDoesNotEndSaysWhatHelpsAndTheHoldLineComesBack) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.local_on_hold = true;
  EXPECT_EQ(frame.Step(InCallScreen(), f, Health()).line.key, "call.status.on_hold_local");
  f.hold_stuck = true;
  const CallStatusLine line = frame.Step(InCallScreen(), f, Health()).line;
  EXPECT_EQ(line.kind, LineKind::Words);
  EXPECT_EQ(line.key, "call.status.hold_stuck_peer");
  f.hold_stuck = false;
  EXPECT_EQ(frame.Step(InCallScreen(), f, Health()).line.key, "call.status.on_hold_local");
}

TEST(CallMediaFrameTest, AHoldThatDoesNotEndInAGroupSaysLeaveAndJoinAgain) {
  CallMediaFrame frame;
  CallScreen group = InCallScreen();
  group.group = true;
  CallMediaFacts f = LiveFacts(160'000);
  f.local_on_hold = true;
  f.hold_stuck = true;
  EXPECT_EQ(frame.Step(group, f, Health()).line.key, "call.status.hold_stuck_group");
}

TEST(CallMediaFrameTest, TheStuckHoldSentenceIsOnlyForAHoldHereAndNeverOverAFailure) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.hold_stuck = true; // not held here: no sentence
  EXPECT_NE(frame.Step(InCallScreen(), f, Health()).line.key, "call.status.hold_stuck_peer");
  f.peer_on_hold = true;
  EXPECT_EQ(frame.Step(InCallScreen(), f, Health()).line.kind, LineKind::PeerOnHold);
  f.peer_on_hold = false;
  f.local_on_hold = true;
  f.media_status = CallMediaStatus::Reconnecting;
  EXPECT_NE(frame.Step(InCallScreen(Status::Reconnecting), f, Health()).line.key, "call.status.hold_stuck_peer");
}

TEST(CallMediaFrameTest, OnlyTheTwoBrokenAudioLinesCarryTheWarningTriangle) {
  CallMediaFrame frame;
  CallScreen group = InCallScreen();
  group.group = true;
  CallMediaFacts f = LiveFacts(160'000);
  EXPECT_FALSE(frame.Step(InCallScreen(), f, Health()).line.warning) << "the timer";
  EXPECT_FALSE(frame.Step(group, f, Health()).line.warning) << "the head count";
  f.playout_stuck = true;
  EXPECT_TRUE(frame.Step(InCallScreen(), f, Health()).line.warning) << "nothing plays, 1:1";
  EXPECT_TRUE(frame.Step(group, f, Health()).line.warning) << "nothing plays, group";
  f.playout_stuck = false;
  f.local_on_hold = true;
  EXPECT_FALSE(frame.Step(InCallScreen(), f, Health()).line.warning) << "a normal hold here";
  f.hold_stuck = true;
  EXPECT_TRUE(frame.Step(InCallScreen(), f, Health()).line.warning) << "the system keeps the audio, 1:1";
  EXPECT_TRUE(frame.Step(group, f, Health()).line.warning) << "the system keeps the audio, group";
  f.local_on_hold = false;
  f.hold_stuck = false;
  f.peer_on_hold = true;
  EXPECT_FALSE(frame.Step(InCallScreen(), f, Health()).line.warning) << "they are on hold";
  f.peer_on_hold = false;
  f.media_status = CallMediaStatus::Reconnecting;
  EXPECT_FALSE(frame.Step(InCallScreen(Status::Reconnecting), f, Health()).line.warning) << "reconnecting";
  EXPECT_FALSE(frame.Step(InCallScreen(Status::Connecting), LiveFacts(160'000), Health()).line.warning) << "connecting";
}

// --- B233: a microphone that is wanted and not open --------------------------------------------------------------

constexpr const char* kMicKey = "call.quality.hint.mic_not_open";

TEST(CallMediaFrameTest, ANotOpenMicrophoneReplacesTheTimerAndTheTimerComesBackAtOnce) {
  CallMediaFrame frame;
  const CallMediaFacts f = LiveFacts(160'000);
  EXPECT_EQ(frame.Step(InCallScreen(), f, Health()).line.kind, LineKind::Timer);
  const CallStatusLine line = frame.Step(InCallScreen(), f, Health("direct", CallPathQuality::NoMic)).line;
  EXPECT_EQ(line.kind, LineKind::Words);
  EXPECT_EQ(line.key, "call.quality.no_mic") << "the short words; the full sentence is the pill's";
  EXPECT_TRUE(line.warning);
  EXPECT_EQ(frame.Step(InCallScreen(), f, Health()).line.kind, LineKind::Timer) << "the microphone opened";
}

TEST(CallMediaFrameTest, ANotOpenMicrophoneInAGroupReplacesTheHeadCountLine) {
  CallMediaFrame frame;
  CallScreen group = InCallScreen();
  group.group = true;
  EXPECT_EQ(frame.Step(group, LiveFacts(160'000), Health("direct", CallPathQuality::NoMic)).line.key,
            "call.quality.no_mic");
}

TEST(CallMediaFrameTest, HoldsAndFailuresKeepTheirLineOverANotOpenMicrophone) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.peer_on_hold = true;
  EXPECT_EQ(frame.Step(InCallScreen(), f, Health("direct", CallPathQuality::NoMic)).line.kind, LineKind::PeerOnHold);
  f.peer_on_hold = false;
  f.local_on_hold = true;
  EXPECT_EQ(frame.Step(InCallScreen(), f, Health("direct", CallPathQuality::NoMic)).line.key,
            "call.status.on_hold_local");
  f.local_on_hold = false;
  f.media_status = CallMediaStatus::Reconnecting;
  EXPECT_NE(frame.Step(InCallScreen(Status::Reconnecting), f, Health("direct", CallPathQuality::NoMic)).line.key,
            "call.quality.no_mic");
}

TEST(CallMediaFrameTest, NoMicIsNotAMediaBrokenLineAndNamesNoNetworkLabel) {
  // MediaBroken (the quality label replacing the line) must not fire for NoMic: its label is empty, the line is ours.
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(160'000);
  f.engine.capture_lost = false;
  const CallMediaScreen& v = frame.Step(InCallScreen(), f, Health("direct", CallPathQuality::NoMic));
  EXPECT_STREQ(CallPathQualityLabelKey(v.health.quality), "");
  EXPECT_EQ(v.line.key, "call.quality.no_mic");
  EXPECT_TRUE(v.hint_key.empty()) << "the sentence is the pill's; no hint line says it again";
}

TEST(CallHintPromptTest, ANotOpenMicrophoneIsAnErrorPillAfterALostMicAndBeforeAStuckPlayout) {
  CallHintPromptInput in;
  in.now_ms = 500'000;
  in.mic_not_open = true;
  CallHintPrompt p = DecideCallHintPrompt(in, {});
  EXPECT_EQ(p.pill_key, kMicKey);
  EXPECT_TRUE(p.pill_alarm);
  in.playout_stuck = true;
  EXPECT_EQ(DecideCallHintPrompt(in, {}).pill_key, kMicKey);
  in.capture_lost = true;
  EXPECT_EQ(DecideCallHintPrompt(in, {}).pill_key, "call.quality.hint.mic_lost") << "our own fault first";
}

TEST(CallHintPromptTest, ANotOpenMicrophonePillIsNotSaidOverStepsHoldsOrFailuresAndRepeatsEveryThirtySeconds) {
  for (int which = 0; which < 3; ++which) {
    CallHintPromptInput in;
    in.now_ms = 500'000;
    in.mic_not_open = true;
    in.on_hold = which == 0;
    in.quiet = which == 1;
    in.steps_shown = which == 2;
    EXPECT_TRUE(DecideCallHintPrompt(in, {}).pill_key.empty()) << which;
    in.group = true;
    EXPECT_TRUE(DecideCallHintPrompt(in, {}).pill_key.empty()) << "group " << which;
  }
  CallHintPromptInput in;
  in.mic_not_open = true;
  in.now_ms = 500'000;
  const std::map<std::string, int64_t> last{{kMicKey, 500'000}};
  in.now_ms = 529'900;
  EXPECT_TRUE(DecideCallHintPrompt(in, last).pill_key.empty());
  in.now_ms = 530'000;
  EXPECT_EQ(DecideCallHintPrompt(in, last).pill_key, kMicKey);
  in.group = true;
  EXPECT_EQ(DecideCallHintPrompt(in, last).pill_key, kMicKey) << "a group call says it as well";
}

TEST(CallMediaFrameTest, TheMicrophonePillIsRaisedOnceAndWithdrawnTheMomentTheMicrophoneOpens) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(300'000);
  const CallMediaHealthView bad = Health("direct", CallPathQuality::NoMic);
  const CallMediaScreen& raised = frame.Step(InCallScreen(), f, bad);
  EXPECT_EQ(raised.pill_key, kMicKey);
  EXPECT_TRUE(raised.pill_withdraw_key.empty());
  f.now_ms += 1000;
  const CallMediaScreen& still = frame.Step(InCallScreen(), f, bad);
  EXPECT_TRUE(still.pill_key.empty()) << "not again inside 30 s";
  EXPECT_TRUE(still.pill_withdraw_key.empty());
  f.now_ms += 1000;
  const CallMediaScreen& opened = frame.Step(InCallScreen(), f, Health());
  EXPECT_EQ(opened.pill_withdraw_key, kMicKey);
  EXPECT_TRUE(opened.pill_key.empty());
  EXPECT_EQ(opened.line.kind, LineKind::Timer);
  f.now_ms += 1000;
  EXPECT_TRUE(frame.Step(InCallScreen(), f, Health()).pill_withdraw_key.empty()) << "withdrawn once";
  // A mic that keeps dropping is not re-pilled each time: the 30 s limit survives the withdrawal.
  f.now_ms += 1000;
  EXPECT_TRUE(frame.Step(InCallScreen(), f, bad).pill_key.empty()) << "inside 30 s of the first pill";
  f.now_ms += 1000;
  frame.Step(InCallScreen(), f, Health());
  f.now_ms = 300'000 + 30'000;
  EXPECT_EQ(frame.Step(InCallScreen(), f, bad).pill_key, kMicKey) << "after 30 s it may say it again";
}

TEST(CallMediaFrameTest, ANeverRaisedMicrophonePillIsNeverWithdrawnAndANewCallForgetsIt) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(300'000);
  EXPECT_TRUE(frame.Step(InCallScreen(), f, Health()).pill_withdraw_key.empty());
  frame.Step(InCallScreen(), f, Health("direct", CallPathQuality::NoMic));
  f.call_id = "call-2";
  f.now_ms += 1000;
  EXPECT_TRUE(frame.Step(InCallScreen(), f, Health()).pill_withdraw_key.empty()) << "another call, nothing raised yet";
}

CallMediaHealthView MicClosed(CallMediaHealthView h) {
  h.mic_not_open = true;
  return h;
}

// An existing audio-fault line wins over "microphone isn't on"; the pill still says it (the pill follows the fact).
TEST(CallMediaFrameTest, ARealNoAudioKeepsItsLineWhileTheMicrophonePillStillShows) {
  CallMediaFrame frame;
  const CallMediaFacts f = LiveFacts(300'000);
  const CallMediaScreen& v = frame.Step(InCallScreen(), f, MicClosed(Health("direct", CallPathQuality::NoAudio)));
  EXPECT_EQ(v.line.key, "call.quality.no_audio");
  EXPECT_EQ(v.pill_key, kMicKey);
}

TEST(CallMediaFrameTest, OneWayAudioKeepsItsLineWhileTheMicrophonePillStillShows) {
  CallMediaFrame frame;
  const CallMediaFacts f = LiveFacts(300'000);
  const CallMediaScreen& v = frame.Step(
      InCallScreen(), f, MicClosed(Health("direct", CallPathQuality::Poor, CallAudioAsymmetry::ReceivingOnly)));
  EXPECT_NE(v.line.key, "call.quality.no_mic");
  EXPECT_EQ(v.pill_key, kMicKey);
}

TEST(CallMediaFrameTest, TheMicrophoneStatusLineAndPillShowWhateverTheNetworkGradeIs) {
  CallMediaFrame frame;
  const CallMediaFacts f = LiveFacts(300'000);
  CallMediaHealthView h = MicClosed(Health("direct", CallPathQuality::Fair));
  const CallMediaScreen& v = frame.Step(InCallScreen(), f, h);
  EXPECT_EQ(v.line.key, "call.quality.no_mic");
  EXPECT_EQ(v.pill_key, kMicKey);
}

TEST(CallMediaFrameTest, TheMicrophonePillIsWithdrawnWhenTheMicrophoneOpensDuringAHold) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(300'000);
  EXPECT_EQ(frame.Step(InCallScreen(), f, Health("direct", CallPathQuality::NoMic)).pill_key, kMicKey);
  f.now_ms += 1000;
  f.local_on_hold = true;
  const CallMediaScreen& v = frame.Step(InCallScreen(), f, Health());
  EXPECT_EQ(v.pill_withdraw_key, kMicKey) << "the fact cleared; the hold does not keep the pill up";
}

TEST(CallMediaFrameTest, TheMicrophonePillIsWithdrawnWhenTheFactClearsEvenIfTheGradeIsSomethingElse) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(300'000);
  EXPECT_EQ(frame.Step(InCallScreen(), f, MicClosed(Health("direct", CallPathQuality::NoAudio))).pill_key, kMicKey);
  f.now_ms += 1000;
  EXPECT_EQ(frame.Step(InCallScreen(), f, Health("direct", CallPathQuality::NoAudio)).pill_withdraw_key, kMicKey);
}

// Another pill took the slot: ours is no longer on screen, so there is nothing to withdraw; the 30 s memory stays.
TEST(CallMediaFrameTest, ARecoveryWhileAnotherPillShowsWithdrawsNothingAndTheMemoryStays) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(300'000);
  const CallMediaHealthView bad = Health("direct", CallPathQuality::NoMic);
  EXPECT_EQ(frame.Step(InCallScreen(), f, bad).pill_key, kMicKey);
  f.now_ms += 1000;
  f.engine.capture_lost = true; // its own pill takes the slot
  EXPECT_EQ(frame.Step(InCallScreen(), f, bad).pill_key, "call.quality.hint.mic_lost");
  f.now_ms += 1000;
  EXPECT_TRUE(frame.Step(InCallScreen(), f, Health()).pill_withdraw_key.empty());
  f.engine.capture_lost = false;
  f.now_ms += 1000;
  EXPECT_TRUE(frame.Step(InCallScreen(), f, bad).pill_key.empty()) << "dropped again inside 30 s: no new pill";
}

TEST(CallMediaFrameTest, TheEnginesMissingMicrophoneTimeGradesTheCallWhenTheHealthIsEvaluatedHere) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(300'000);
  f.engine.active = true;
  f.engine.engine_running = true;
  f.engine.rx_audio_frames = 100;
  f.engine.tx_audio_frames = 100;
  f.engine.last_rx_audio_ms = f.now_ms - 100;
  f.engine.last_tx_audio_ms = f.now_ms - 100;
  f.engine.mic_missing_ms = 2'999;
  EXPECT_EQ(frame.Step(InCallScreen(), f).health.quality, CallPathQuality::Excellent);
  f.now_ms += 100;
  f.engine.last_rx_audio_ms = f.now_ms - 100;
  f.engine.last_tx_audio_ms = f.now_ms - 100;
  f.engine.mic_missing_ms = 3'000;
  const CallMediaScreen& v = frame.Step(InCallScreen(), f);
  EXPECT_EQ(v.health.quality, CallPathQuality::NoMic);
  EXPECT_EQ(v.line.key, "call.quality.no_mic");
}

// Desktop (the platform says the hint does not apply): the engine's fact does not change the page at all.
TEST(CallMediaFrameTest, WhereTheHintDoesNotApplyTheMissingMicrophoneChangesNothingOnThePage) {
  CallMediaFrame frame;
  CallMediaFacts f = LiveFacts(300'000);
  f.mic_not_open_hint = false;
  f.engine.active = true;
  f.engine.engine_running = true;
  f.engine.rx_audio_frames = 100;
  f.engine.tx_audio_frames = 100;
  f.engine.last_rx_audio_ms = f.now_ms - 100;
  f.engine.last_tx_audio_ms = f.now_ms - 100;
  f.engine.mic_missing_ms = 60'000;
  for (int i = 0; i < 3; ++i) {
    f.now_ms += 40'000;
    f.engine.last_rx_audio_ms = f.now_ms - 100;
    f.engine.last_tx_audio_ms = f.now_ms - 100;
    const CallMediaScreen& v = frame.Step(InCallScreen(), f);
    EXPECT_EQ(v.health.quality, CallPathQuality::Excellent);
    EXPECT_EQ(v.line.kind, LineKind::Timer);
    EXPECT_TRUE(v.pill_key.empty());
    EXPECT_TRUE(v.pill_withdraw_key.empty());
  }
}

} // namespace
} // namespace pbr

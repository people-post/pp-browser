#include "common/live/LiveHealth.h"

#include <gtest/gtest.h>

namespace pbr {
namespace {

LiveHealthInput BaseHealthyInput(int64_t now_ms = 10'000) {
  LiveHealthInput in;
  in.now_ms = now_ms;
  in.engine.active = true;
  in.engine.rx_audio_frames = 100;
  in.engine.tx_audio_frames = 100;
  in.engine.last_rx_audio_ms = now_ms - 100;
  in.engine.last_tx_audio_ms = now_ms - 100;
  in.engine.opus_target_bps = 24'000;
  return in;
}

TEST(LiveHealthTest, ExcellentWhenLowPressure) {
  const auto v = EvaluateLiveHealth(BaseHealthyInput());
  EXPECT_EQ(v.quality, LivePathQuality::Excellent);
  EXPECT_EQ(v.quality_bars, 4);
  EXPECT_EQ(v.asymmetry, LiveAudioAsymmetry::None);
}

TEST(LiveHealthTest, FairWhenModeratePressure) {
  auto in = BaseHealthyInput();
  in.engine.path_pressure = 0.5;
  const auto v = EvaluateLiveHealth(in);
  EXPECT_EQ(v.quality, LivePathQuality::Fair);
  EXPECT_EQ(v.quality_bars, 2);
}

TEST(LiveHealthTest, LifetimeUnderrunsDoNotForceFair) {
  auto in = BaseHealthyInput();
  in.engine.playout_underruns = 5000;
  in.engine.path_pressure = 0.0;
  EXPECT_EQ(EvaluateLiveHealth(in).quality, LivePathQuality::Excellent);
}

TEST(LiveHealthTest, LifetimeRelayDropsDoNotForcePoor) {
  auto in = BaseHealthyInput();
  in.relay.drops_total = 9000;
  in.relay.path_pressure = 0.0;
  EXPECT_EQ(EvaluateLiveHealth(in).quality, LivePathQuality::Excellent);
}

TEST(LiveHealthTest, HighRelayPressureIsPoor) {
  auto in = BaseHealthyInput();
  in.relay.path_pressure = 0.8;
  EXPECT_EQ(EvaluateLiveHealth(in).quality, LivePathQuality::Poor);
  EXPECT_EQ(EvaluateLiveHealth(in).quality_bars, 1);
}

TEST(LiveHealthTest, NoAudioWhenSendingOnly) {
  auto in = BaseHealthyInput();
  in.engine.rx_audio_frames = 0;
  in.engine.last_rx_audio_ms = 0;
  const auto v = EvaluateLiveHealth(in);
  EXPECT_EQ(v.quality, LivePathQuality::NoAudio);
  EXPECT_EQ(v.asymmetry, LiveAudioAsymmetry::SendingOnly);
  EXPECT_EQ(v.quality_bars, 0);
}

TEST(LiveHealthTest, ReceivingOnlyWhenMutedFalseAndNoTx) {
  auto in = BaseHealthyInput();
  in.engine.tx_audio_frames = 0;
  in.engine.last_tx_audio_ms = 0;
  in.engine.muted = false;
  const auto v = EvaluateLiveHealth(in);
  EXPECT_EQ(v.asymmetry, LiveAudioAsymmetry::ReceivingOnly);
  EXPECT_EQ(v.quality, LivePathQuality::Poor);
}

TEST(LiveHealthTest, MutedDoesNotFlagReceivingOnly) {
  auto in = BaseHealthyInput();
  in.engine.tx_audio_frames = 0;
  in.engine.last_tx_audio_ms = 0;
  in.engine.muted = true;
  const auto v = EvaluateLiveHealth(in);
  EXPECT_EQ(v.asymmetry, LiveAudioAsymmetry::None);
  EXPECT_EQ(v.quality, LivePathQuality::Excellent);
}

TEST(LiveHealthTest, NoCaptureDoesNotFlagReceivingOnly) {
  auto in = BaseHealthyInput();
  in.engine.tx_audio_frames = 0;
  in.engine.last_tx_audio_ms = 0;
  in.engine.muted = false;
  in.engine.capture_available = false;
  const auto v = EvaluateLiveHealth(in);
  EXPECT_EQ(v.asymmetry, LiveAudioAsymmetry::None);
  EXPECT_EQ(v.quality, LivePathQuality::Excellent);
}

TEST(LiveHealthTest, DebugSubtitleCapsStaleRxAge) {
  auto in = BaseHealthyInput(100'000);
  in.engine.last_rx_audio_ms = in.now_ms - 60'000;
  const auto v = EvaluateLiveHealth(in);
  const std::string sub = FormatLiveDebugSubtitle(v, in.now_ms);
  EXPECT_NE(sub.find("rx9999ms"), std::string::npos) << sub;
}

TEST(LiveHealthTest, ReconnectingTakesPriority) {
  auto in = BaseHealthyInput();
  in.reconnecting = true;
  const auto v = EvaluateLiveHealth(in);
  EXPECT_EQ(v.quality, LivePathQuality::Reconnecting);
  EXPECT_EQ(v.quality_bars, 1);
}

TEST(LiveHealthTest, PathKindMediaRelayWhenRelayAttached) {
  auto in = BaseHealthyInput();
  in.engine.packet_mode = true;
  // 1:1 Amp sets packet_mode without hop attach — must not force media_relay.
  EXPECT_EQ(EvaluateLiveHealth(in).path_kind, "direct");
  in.relay.attached = true;
  const auto v = EvaluateLiveHealth(in);
  EXPECT_EQ(v.path_kind, "media_relay");
  EXPECT_NE(FormatLiveDebugSubtitle(v, in.now_ms).find("media_relay"), std::string::npos);
}

TEST(LiveHealthTest, PathKindHonorsReachModes) {
  auto in = BaseHealthyInput();
  in.engine.packet_mode = true; // 1:1 capture mode — reach label still wins
  in.reach_path_kind = "circuit";
  EXPECT_EQ(EvaluateLiveHealth(in).path_kind, "circuit");
  in.reach_path_kind = "punched";
  EXPECT_EQ(EvaluateLiveHealth(in).path_kind, "punched");
  in.reach_path_kind = "direct";
  EXPECT_EQ(EvaluateLiveHealth(in).path_kind, "direct");
  in.relay.attached = true;
  in.reach_path_kind = "circuit";
  EXPECT_EQ(EvaluateLiveHealth(in).path_kind, "media_relay");
}

TEST(LiveHealthTest, DiagnosticsGate) {
  SetLiveDiagnosticsCliOverride(false);
  EXPECT_FALSE(LiveDiagnosticsEnabled(false));
  EXPECT_TRUE(LiveDiagnosticsEnabled(true));
  SetLiveDiagnosticsCliOverride(true);
  EXPECT_TRUE(LiveDiagnosticsEnabled(false));
  SetLiveDiagnosticsCliOverride(false);
}

/** The product's words for the details' headings (calls': the app's `call.details.*` in English). */
LiveDetailsCopy EnglishHeadings() {
  LiveDetailsCopy copy;
  copy.duration_heading = "Duration";
  copy.path_heading = "Path";
  copy.quality_heading = "Quality";
  copy.mic_heading = "Your mic";
  copy.incoming_heading = "Incoming audio";
  copy.note_heading = "Note";
  copy.network_heading = "Network";
  copy.diagnostics_heading = "Diagnostics";
  copy.session_heading = "call_id";
  return copy;
}

TEST(LiveHealthTest, FormatDetailsIncludesDebugSection) {
  const auto v = EvaluateLiveHealth(BaseHealthyInput());
  LiveDetailsCopy copy = EnglishHeadings();
  copy.elapsed = "1:05";
  copy.path_label = "Direct";
  copy.quality_label = "Good";
  copy.mic_label = "Speaking";
  copy.incoming_label = "Quiet";
  copy.session_id = "c1";
  const std::string thin = FormatLiveDetailsText(v, 10'000, false, copy);
  EXPECT_NE(thin.find("Duration: 1:05"), std::string::npos);
  EXPECT_EQ(thin.find("Diagnostics"), std::string::npos);
  const std::string rich = FormatLiveDetailsText(v, 10'000, true, copy);
  EXPECT_NE(rich.find("Diagnostics"), std::string::npos);
  EXPECT_NE(rich.find("call_id: c1"), std::string::npos);
}

TEST(LiveHealthTest, LogLineHasMediaHealthPrefix) {
  const auto v = EvaluateLiveHealth(BaseHealthyInput());
  const std::string line = FormatMediaHealthLogLine(v, 10'000, "abc");
  EXPECT_EQ(line.rfind("media_health ", 0), 0u);
  EXPECT_NE(line.find("call=abc"), std::string::npos);
}

TEST(LiveHealthTest, LogLineCarriesFecCounter) {
  LiveHealthView v;
  v.engine.plc_frames = 4;
  v.engine.fec_frames = 7;
  const std::string line = FormatMediaHealthLogLine(v, /*now_ms=*/1000, "call:x");
  EXPECT_NE(line.find(" plc=4 fec=7 audio_io=none io_underrun=0 "), std::string::npos) << line;
  EXPECT_NE(line.find(" audio_io="), std::string::npos) << line;
  EXPECT_NE(line.find(" io_underrun="), std::string::npos) << line;
}

// B225: where the video thread is and how long it has been inside one frame fetch, at a glance.
TEST(LiveHealthTest, LogLineCarriesTheVideoThreadStage) {
  LiveHealthView v;
  v.engine.video_stage = "wait_frame";
  v.engine.video_stage_ms = 4200;
  v.engine.video_fetch_ms = 4100;
  const std::string line = FormatMediaHealthLogLine(v, /*now_ms=*/1000, "call:x");
  EXPECT_NE(line.find(" vstage=wait_frame vstage_ms=4200 vfetch_ms=4100 "), std::string::npos) << line;
}

// #605: a stream whose every packet comes after its slot shows in the log at a glance.
TEST(LiveHealthTest, LogLineCarriesLateDrops) {
  LiveHealthView v;
  v.engine.jitter_speech_drops = 2;
  v.engine.jitter_late_drops = 9;
  const std::string line = FormatMediaHealthLogLine(v, /*now_ms=*/1000, "call:x");
  EXPECT_NE(line.find(" jb_speech_drops=2 jb_late_drops=9 "), std::string::npos) << line;
}

TEST(LiveHealthTest, LogLineIncludesRelayPeers) {
  auto in = BaseHealthyInput();
  LiveRelayPeerHealth peer;
  peer.peer_id = "12D3KooWTestPeerABCDEFGH";
  peer.bytes_up = 100;
  peer.bytes_down = 200;
  peer.drops_queue = 3;
  peer.outbound_backlog = 1;
  in.relay.peers.push_back(peer);
  const auto v = EvaluateLiveHealth(in);
  const std::string line = FormatMediaHealthLogLine(v, 10'000, "abc");
  EXPECT_NE(line.find("hop_peers="), std::string::npos);
  EXPECT_NE(line.find("ABCDEFGH:up=100/dn=200/dq=3/bl=1"), std::string::npos);
}

TEST(LiveHealthTest, LinkHealthRoundTripAndResendsBetweenSamples) {
  LiveLinkCounters before{.available = true, .reliable_sent = 100, .retransmits = 2, .srtt_ms = 40};
  LiveLinkCounters now{.available = true, .reliable_sent = 150, .retransmits = 7, .srtt_ms = 55};
  const LiveLinkHealth health = LiveLinkHealthBetween(before, now);
  EXPECT_TRUE(health.available);
  EXPECT_EQ(health.rtt_ms, 55); // the smoothed figure now, not a delta
  EXPECT_DOUBLE_EQ(health.resend_pct, 10.0);
}

TEST(LiveHealthTest, LinkHealthHasNoResendRateWithoutTwoSamplesOfOneAssociation) {
  const LiveLinkCounters now{.available = true, .reliable_sent = 10, .retransmits = 1, .srtt_ms = 30};
  EXPECT_LT(LiveLinkHealthBetween(LiveLinkCounters{}, now).resend_pct, 0.0) << "first sample";
  // A path move starts a new association: its counters restart below the last sample.
  const LiveLinkCounters old{.available = true, .reliable_sent = 500, .retransmits = 50, .srtt_ms = 80};
  const LiveLinkHealth moved = LiveLinkHealthBetween(old, now);
  EXPECT_TRUE(moved.available);
  EXPECT_EQ(moved.rtt_ms, 30);
  EXPECT_LT(moved.resend_pct, 0.0);
  EXPECT_FALSE(LiveLinkHealthBetween(now, LiveLinkCounters{}).available);
}

// Review: the call switches links (hop attach, a move onto a long-lived relay link) — the counters of
// another link are not a delta, even when they happen to be larger.
TEST(LiveHealthTest, LinkHealthHasNoResendRateAcrossALinkSwitch) {
  const LiveLinkCounters direct{.available = true, .link_id = 7, .reliable_sent = 100, .retransmits = 0, .srtt_ms = 20};
  const LiveLinkCounters relay{.available = true, .link_id = 9, .reliable_sent = 101, .retransmits = 50, .srtt_ms = 60};
  const LiveLinkHealth health = LiveLinkHealthBetween(direct, relay);
  EXPECT_TRUE(health.available);
  EXPECT_EQ(health.rtt_ms, 60);
  EXPECT_LT(health.resend_pct, 0.0) << "not 5000%";
}

TEST(LiveHealthTest, LinkHealthResendRateIsCappedAtEveryPacket) {
  const LiveLinkCounters before{.available = true, .link_id = 7, .reliable_sent = 100, .retransmits = 0, .srtt_ms = 20};
  const LiveLinkCounters now{.available = true, .link_id = 7, .reliable_sent = 102, .retransmits = 9, .srtt_ms = 20};
  EXPECT_DOUBLE_EQ(LiveLinkHealthBetween(before, now).resend_pct, 100.0);
}

TEST(LiveHealthTest, LinkHealthInformsButDoesNotGrade) {
  LiveHealthInput in;
  in.engine.active = true;
  in.now_ms = 10000;
  in.engine.last_rx_audio_ms = 9900;
  in.engine.last_tx_audio_ms = 9900;
  in.engine.rx_audio_frames = 100;
  in.engine.tx_audio_frames = 100;
  const LivePathQuality baseline = EvaluateLiveHealth(in).quality;
  in.link = LiveLinkHealth{.available = true, .rtt_ms = 900, .resend_pct = 40.0};
  const LiveHealthView view = EvaluateLiveHealth(in);
  EXPECT_EQ(view.quality, baseline);
  EXPECT_EQ(view.link.rtt_ms, 900);
}

TEST(LiveHealthTest, DetailsShowTheNetworkLineOnlyWhenGiven) {
  LiveHealthView view;
  LiveDetailsCopy copy = EnglishHeadings();
  EXPECT_EQ(FormatLiveDetailsText(view, 0, false, copy).find("Network:"), std::string::npos);
  copy.network_label = "Round trip 42 ms";
  EXPECT_NE(FormatLiveDetailsText(view, 0, false, copy).find("Network: Round trip 42 ms"), std::string::npos);
}

// --- B231: buffer pressure right after a local route change (the speaker toggle) is not a weak signal.

/** One evaluation as CallMediaFrame does it: the gate's pressure grades, the engine's figure stays for the log. */
LiveHealthView EvaluateGated(LiveBufferPressureGate& gate, LiveHealthInput in, const int64_t route_changed_ms) {
  in.engine_pressure_for_quality = gate.Step(in.engine.path_pressure, in.now_ms, route_changed_ms);
  return EvaluateLiveHealth(in);
}

LiveHealthInput PressureAt(const int64_t now_ms, const double pressure) {
  auto in = BaseHealthyInput(now_ms);
  in.engine.path_pressure = pressure;
  return in;
}

TEST(LiveBufferPressureGateTest, ASpikeRightAfterARouteChangeIsNotPoor) {
  LiveBufferPressureGate gate;
  const int64_t toggled = 10'000;
  for (int64_t t = toggled; t < toggled + kLiveRouteChangeSettleMs; t += 100) {
    const auto v = EvaluateGated(gate, PressureAt(t, 1.0), toggled);
    EXPECT_EQ(v.quality, LivePathQuality::Excellent) << "at +" << (t - toggled) << " ms";
    EXPECT_EQ(v.engine.path_pressure, 1.0) << "the media_health line still shows the engine's pressure";
  }
}

TEST(LiveBufferPressureGateTest, SustainedPressureWithoutARouteChangeIsPoorAfterASecond) {
  LiveBufferPressureGate gate;
  const int64_t from = 10'000;
  EXPECT_EQ(EvaluateGated(gate, PressureAt(from, 1.0), 0).quality, LivePathQuality::Fair);
  EXPECT_EQ(EvaluateGated(gate, PressureAt(from + 500, 1.0), 0).quality, LivePathQuality::Fair);
  EXPECT_EQ(EvaluateGated(gate, PressureAt(from + 999, 1.0), 0).quality, LivePathQuality::Fair);
  EXPECT_EQ(EvaluateGated(gate, PressureAt(from + kLiveBufferPressureSustainMs, 1.0), 0).quality,
            LivePathQuality::Poor);
  EXPECT_EQ(EvaluateGated(gate, PressureAt(from + 1'500, 1.0), 0).quality, LivePathQuality::Poor);
}

TEST(LiveBufferPressureGateTest, ADipStartsTheSecondOver) {
  LiveBufferPressureGate gate;
  const int64_t from = 10'000;
  (void)EvaluateGated(gate, PressureAt(from, 1.0), 0);
  (void)EvaluateGated(gate, PressureAt(from + 800, 1.0), 0);
  EXPECT_EQ(EvaluateGated(gate, PressureAt(from + 900, 0.2), 0).quality, LivePathQuality::Good);
  EXPECT_EQ(EvaluateGated(gate, PressureAt(from + 1'000, 1.0), 0).quality, LivePathQuality::Fair);
  EXPECT_EQ(EvaluateGated(gate, PressureAt(from + 1'500, 1.0), 0).quality, LivePathQuality::Fair);
  EXPECT_EQ(EvaluateGated(gate, PressureAt(from + 2'000, 1.0), 0).quality, LivePathQuality::Poor);
}

TEST(LiveBufferPressureGateTest, PressureOutlastingTheSettleTimeIsTimedFromItsEnd) {
  LiveBufferPressureGate gate;
  const int64_t toggled = 10'000;
  const int64_t settled = toggled + kLiveRouteChangeSettleMs;
  EXPECT_EQ(EvaluateGated(gate, PressureAt(settled - 100, 1.0), toggled).quality, LivePathQuality::Excellent);
  EXPECT_EQ(EvaluateGated(gate, PressureAt(settled, 1.0), toggled).quality, LivePathQuality::Fair);
  EXPECT_EQ(EvaluateGated(gate, PressureAt(settled + 900, 1.0), toggled).quality, LivePathQuality::Fair);
  EXPECT_EQ(EvaluateGated(gate, PressureAt(settled + 1'000, 1.0), toggled).quality, LivePathQuality::Poor);
}

// A route that flaps every second (a Bluetooth link, say) must not hide a call that is really degrading: the first
// change opens one window, the changes inside it and in the cooldown after it open none.
TEST(LiveBufferPressureGateTest, ARouteFlappingEverySecondDoesNotHideSustainedPressure) {
  LiveBufferPressureGate gate;
  const int64_t from = 10'000;
  int64_t poor_at = -1;
  for (int64_t t = from; t <= from + 20'000; t += 100) {
    const int64_t flap = from + (t - from) / 1000 * 1000; // the newest change, once a second
    const auto v = EvaluateGated(gate, PressureAt(t, 1.0), flap);
    if (v.quality == LivePathQuality::Poor && poor_at < 0) {
      poor_at = t;
    }
    if (poor_at >= 0) {
      EXPECT_EQ(v.quality, LivePathQuality::Poor) << "stays Poor, at +" << (t - from) << " ms";
    }
  }
  ASSERT_GE(poor_at, 0);
  EXPECT_LE(poor_at - from, 4'000) << "Poor within about 4 s";
}

TEST(LiveBufferPressureGateTest, AChangeInsideTheWindowDoesNotRestartIt) {
  LiveBufferPressureGate gate;
  const int64_t from = 10'000;
  (void)EvaluateGated(gate, PressureAt(from, 1.0), from);
  (void)EvaluateGated(gate, PressureAt(from + 2'000, 1.0), from + 2'000); // inside: ignored
  EXPECT_EQ(EvaluateGated(gate, PressureAt(from + kLiveRouteChangeSettleMs, 1.0), from + 2'000).quality,
            LivePathQuality::Fair)
      << "the window ended at +3 s, not +5 s";
}

TEST(LiveBufferPressureGateTest, AnotherWindowOpensOnlyTenSecondsAfterTheLastEnded) {
  LiveBufferPressureGate gate;
  const int64_t from = 10'000;
  const int64_t ended = from + kLiveRouteChangeSettleMs;
  (void)EvaluateGated(gate, PressureAt(from, 1.0), from);
  // A second change 5 s after the first window ended: in the cooldown, so it hides nothing.
  int64_t second = ended + 5'000;
  for (int64_t t = ended; t <= second + 100; t += 100) {
    (void)EvaluateGated(gate, PressureAt(t, 1.0), t >= second ? second : from);
  }
  EXPECT_EQ(EvaluateGated(gate, PressureAt(second + 200, 1.0), second).quality, LivePathQuality::Poor);
  // A third one after the cooldown opens a window: a healthy call shows no flash.
  LiveBufferPressureGate healthy;
  (void)EvaluateGated(healthy, PressureAt(from, 0.0), from);
  for (int64_t t = ended; t < ended + kLiveRouteChangeCooldownMs; t += 500) {
    (void)EvaluateGated(healthy, PressureAt(t, 0.0), from);
  }
  const int64_t third = ended + kLiveRouteChangeCooldownMs;
  EXPECT_EQ(EvaluateGated(healthy, PressureAt(third, 1.0), third).quality, LivePathQuality::Excellent);
}

TEST(LiveBufferPressureGateTest, AChangeThatWasLongAgoWhenFirstSeenOpensNoWindow) {
  LiveBufferPressureGate gate;
  EXPECT_EQ(EvaluateGated(gate, PressureAt(20'000, 1.0), 10'000).quality, LivePathQuality::Fair)
      << "a stale change (a previous call's) is not a window";
}

TEST(LiveBufferPressureGateTest, APauseInEvaluationStartsThePersistenceOver) {
  LiveBufferPressureGate gate;
  const int64_t from = 10'000;
  (void)EvaluateGated(gate, PressureAt(from, 1.0), 0);
  EXPECT_EQ(EvaluateGated(gate, PressureAt(from + 1'000, 1.0), 0).quality, LivePathQuality::Poor);
  // Nothing evaluated for 5 s (a ring over the call, the app in the background), then the same pressure.
  EXPECT_EQ(EvaluateGated(gate, PressureAt(from + 6'000, 1.0), 0).quality, LivePathQuality::Fair);
  EXPECT_EQ(EvaluateGated(gate, PressureAt(from + 7'000, 1.0), 0).quality, LivePathQuality::Poor);
}

TEST(LiveBufferPressureGateTest, ModeratePressureGradesAtOnce) {
  LiveBufferPressureGate gate;
  EXPECT_EQ(EvaluateGated(gate, PressureAt(10'000, 0.5), 0).quality, LivePathQuality::Fair);
}

TEST(LiveBufferPressureGateTest, LossRightAfterARouteChangeStillDropsTheBars) {
  const int64_t toggled = 10'000;
  const int64_t now = toggled + 300;
  {
    LiveBufferPressureGate gate;
    auto in = PressureAt(now, 1.0);
    in.engine.tx_audio_frames = 0; // nothing sent (not muted, mic present)
    in.engine.last_tx_audio_ms = 0;
    const auto v = EvaluateGated(gate, in, toggled);
    EXPECT_EQ(v.quality, LivePathQuality::Poor);
    EXPECT_EQ(v.asymmetry, LiveAudioAsymmetry::ReceivingOnly);
  }
  {
    LiveBufferPressureGate gate;
    auto in = PressureAt(now, 1.0);
    in.engine.last_rx_audio_ms = now - 5'000; // nothing heard for 5 s
    EXPECT_EQ(EvaluateGated(gate, in, toggled).quality, LivePathQuality::NoAudio);
  }
  {
    LiveBufferPressureGate gate;
    auto in = PressureAt(now, 1.0);
    in.relay.path_pressure = 0.9; // the relay's pressure is the network's
    EXPECT_EQ(EvaluateGated(gate, in, toggled).quality, LivePathQuality::Poor);
  }
  {
    LiveBufferPressureGate gate;
    auto in = PressureAt(now, 1.0);
    in.reconnecting = true;
    EXPECT_EQ(EvaluateGated(gate, in, toggled).quality, LivePathQuality::Reconnecting);
  }
}

// B233: a wanted microphone with no open device (the engine says how long) is not an excellent call.
TEST(LiveHealthTest, NoMicAfterThreeSecondsOfAWantedMicrophoneThatIsNotOpen) {
  auto in = BaseHealthyInput();
  in.engine.mic_missing_ms = kLiveMicNotOpenAfterMs - 1;
  EXPECT_EQ(EvaluateLiveHealth(in).quality, LivePathQuality::Excellent) << "an open takes a moment";
  in.engine.mic_missing_ms = kLiveMicNotOpenAfterMs;
  const auto v = EvaluateLiveHealth(in);
  EXPECT_EQ(v.quality, LivePathQuality::NoMic);
  EXPECT_TRUE(v.mic_not_open);
  EXPECT_EQ(v.network_quality, LivePathQuality::Excellent) << "a closed microphone is not a bad line";
  EXPECT_EQ(v.quality_bars, 4) << "the bars come from the network";
  EXPECT_EQ(v.asymmetry, LiveAudioAsymmetry::None);
  in.engine.mic_missing_ms = 0;
  EXPECT_EQ(EvaluateLiveHealth(in).quality, LivePathQuality::Excellent) << "the microphone opened by itself";
}

// Desktop: a missing or OS-blocked microphone is not graded, as before B233 (the engine's fact is still in the view).
TEST(LiveHealthTest, WhereTheHintDoesNotApplyAMissingMicrophoneIsNotGraded) {
  auto in = BaseHealthyInput();
  in.engine.mic_missing_ms = 30'000;
  in.grade_mic_not_open = false;
  const auto v = EvaluateLiveHealth(in);
  EXPECT_EQ(v.quality, LivePathQuality::Excellent);
  EXPECT_EQ(v.engine.mic_missing_ms, 30'000);
}

TEST(LiveHealthTest, NoMicKeepsTheOlderNumbers) {
  EXPECT_EQ(static_cast<int>(LivePathQuality::NoAudio), 5);
  EXPECT_EQ(static_cast<int>(LivePathQuality::NoMic), 6) << "appended last: metrics history keeps its meaning";
}

TEST(LiveHealthTest, ReconnectingStillComesBeforeNoMic) {
  auto in = BaseHealthyInput();
  in.engine.mic_missing_ms = 20'000;
  in.reconnecting = true;
  const auto v = EvaluateLiveHealth(in);
  EXPECT_EQ(v.quality, LivePathQuality::Reconnecting);
  EXPECT_TRUE(v.mic_not_open) << "the fact stays; only the grade gives way";
}

// B233: NoMic is the grade only where nothing else is wrong; it never hides no audio or one-way audio.
TEST(LiveHealthTest, ARealNoAudioKeepsItsGradeWhileTheMicrophoneIsNotOpen) {
  auto in = BaseHealthyInput();
  in.engine.mic_missing_ms = 20'000;
  in.engine.capture_available = false; // no microphone: transmitting is not expected, so only their side is silent
  in.engine.rx_audio_frames = 0;
  in.engine.last_rx_audio_ms = 0;
  const auto v = EvaluateLiveHealth(in);
  EXPECT_EQ(v.quality, LivePathQuality::NoAudio);
  EXPECT_EQ(v.asymmetry, LiveAudioAsymmetry::SendingOnly);
  EXPECT_EQ(v.quality_bars, 0);
  EXPECT_TRUE(v.mic_not_open) << "the pill is driven by the fact";
}

TEST(LiveHealthTest, OneWayAudioKeepsItsGradeWhileTheMicrophoneIsNotOpen) {
  auto in = BaseHealthyInput();
  in.engine.mic_missing_ms = 20'000;
  in.engine.tx_audio_frames = 0;
  in.engine.last_tx_audio_ms = 0; // wanted and not sending
  const auto v = EvaluateLiveHealth(in);
  EXPECT_EQ(v.quality, LivePathQuality::Poor);
  EXPECT_EQ(v.asymmetry, LiveAudioAsymmetry::ReceivingOnly);
  EXPECT_TRUE(v.mic_not_open);
}

TEST(LiveHealthTest, ABadNetworkBarsStayWhileTheMicrophoneIsNotOpenAndTheGradeSaysNoMic) {
  auto in = BaseHealthyInput();
  in.engine.mic_missing_ms = 20'000;
  in.engine_pressure_for_quality = 0.5; // Fair
  const auto v = EvaluateLiveHealth(in);
  EXPECT_EQ(v.quality, LivePathQuality::NoMic);
  EXPECT_EQ(v.network_quality, LivePathQuality::Fair);
  EXPECT_EQ(v.quality_bars, 2);
}

TEST(LiveHealthTest, TheMicrophoneFactIsOffWhereTheHintDoesNotApply) {
  auto in = BaseHealthyInput();
  in.engine.mic_missing_ms = 20'000;
  in.grade_mic_not_open = false;
  EXPECT_FALSE(EvaluateLiveHealth(in).mic_not_open);
}

TEST(LiveHealthTest, TheLogLineCarriesTheMissingMicrophoneTime) {
  auto in = BaseHealthyInput();
  in.engine.mic_missing_ms = 4200;
  const auto v = EvaluateLiveHealth(in);
  const std::string line = FormatMediaHealthLogLine(v, in.now_ms, "c");
  EXPECT_NE(line.find("quality=6"), std::string::npos) << line;
  EXPECT_NE(line.find("mic_missing_ms=4200"), std::string::npos) << line;
}

} // namespace
} // namespace pbr

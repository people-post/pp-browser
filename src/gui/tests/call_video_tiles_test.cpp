// DEV/PLAN-call-frame-cost.md step 2, the UI side: a frame is copied out of the engine and handed to the tiles only
// when it is not the one the tiles already hold. No picture, the same picture and a new picture are three cases.
#include "gui/CallVideoTiles.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace pbr {
namespace {

using FrameRead = IMediaView::FrameRead;

/** The engine's reads with the engine's rules (seq compared by inequality), frames set by the test. */
struct FakeMedia {
  std::optional<uint64_t> local;
  std::optional<uint64_t> remote;
  std::map<uint32_t, uint64_t> streams;
  int copies = 0;

  FrameRead Read(const std::optional<uint64_t>& seq, const uint64_t last_seq, IMediaView::VideoTileFrame& out) {
    if (!seq) {
      return FrameRead::None;
    }
    if (*seq == last_seq) {
      return FrameRead::Same;
    }
    ++copies;
    out.width = 2;
    out.height = 2;
    out.seq = *seq;
    out.rgba.assign(16, 0x20);
    return FrameRead::New;
  }
  FrameRead CopyLocalVideoFrameIfNew(uint64_t last_seq, IMediaView::VideoTileFrame& out) {
    return Read(local, last_seq, out);
  }
  FrameRead CopyRemoteVideoFrameIfNew(uint64_t last_seq, IMediaView::VideoTileFrame& out) {
    return Read(remote, last_seq, out);
  }
  FrameRead CopyRemoteVideoFrameForStreamIfNew(uint32_t stream, uint64_t last_seq, IMediaView::VideoTileFrame& out) {
    auto it = streams.find(stream);
    return Read(it == streams.end() ? std::nullopt : std::optional<uint64_t>(it->second), last_seq, out);
  }
  bool HasRemoteVideoForStream(uint32_t stream) const { return streams.count(stream) > 0; }
};

CallRosterParticipantState Row(const uint32_t stream, const bool local = false) {
  CallRosterParticipantState row;
  row.is_local = local;
  row.stream_id = std::to_string(stream).c_str();
  return row;
}

class CallVideoTilesTest : public testing::Test {
protected:
  void SetUp() override { tiles.Clear(); }
  void TearDown() override { tiles.Clear(); }
  CallVideoTileRenderer& tiles = CallVideoTileRenderer::Instance();
  FakeMedia media;
};

TEST_F(CallVideoTilesTest, NoPictureShowsNoSelfView) {
  const CallVideoTilesShown shown = SubmitCallVideoTiles(media, tiles, /*remote_video=*/true);
  EXPECT_FALSE(shown.local_preview);
  EXPECT_FALSE(shown.self_new);
  EXPECT_FALSE(shown.peer_new);
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Local), 0u);
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Remote), 0u);
}

TEST_F(CallVideoTilesTest, TheSamePictureIsNeitherCopiedNorSubmittedAndTheSelfViewStays) {
  media.local = 5;
  media.remote = 9;
  CallVideoTilesShown shown = SubmitCallVideoTiles(media, tiles, true);
  EXPECT_TRUE(shown.local_preview);
  EXPECT_TRUE(shown.self_new);
  EXPECT_TRUE(shown.peer_new);
  EXPECT_EQ(media.copies, 2);
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Local), 5u);
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Remote), 9u);

  shown = SubmitCallVideoTiles(media, tiles, true); // the next frame: nothing new arrived
  EXPECT_EQ(media.copies, 2) << "nothing copied";
  EXPECT_TRUE(shown.local_preview) << "the self-view (and so the stage) stays up";
  EXPECT_FALSE(shown.self_new) << "the metrics hear: not a new frame";
  EXPECT_FALSE(shown.peer_new);
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Local), 5u) << "the tiles keep drawing the frame they hold";
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Remote), 9u);

  media.remote = 10;
  shown = SubmitCallVideoTiles(media, tiles, true);
  EXPECT_TRUE(shown.peer_new);
  EXPECT_FALSE(shown.self_new);
  EXPECT_EQ(media.copies, 3);
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Remote), 10u);
}

TEST_F(CallVideoTilesTest, NoRemoteVideoReadsNoPeerPicture) {
  media.remote = 9;
  const CallVideoTilesShown shown = SubmitCallVideoTiles(media, tiles, /*remote_video=*/false);
  EXPECT_FALSE(shown.peer_new);
  EXPECT_EQ(media.copies, 0);
}

TEST_F(CallVideoTilesTest, APeerPictureClearedFromTheTilesIsSubmittedAgainWithTheSameNumber) {
  media.remote = 9;
  SubmitCallVideoTiles(media, tiles, true);
  tiles.ClearRemote(); // remote video went (a stall, their camera off) and came back with the same frame
  const CallVideoTilesShown shown = SubmitCallVideoTiles(media, tiles, true);
  EXPECT_TRUE(shown.peer_new);
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Remote), 9u);
}

TEST_F(CallVideoTilesTest, TheFirstFrameOfTheNextCallIsSubmittedEvenWithTheSameNumber) {
  media.local = 1;
  media.remote = 1;
  media.streams = {{101, 1}};
  std::vector<CallRosterParticipantState> roster = {Row(0, true), Row(101)};
  SubmitCallVideoTiles(media, tiles, true);
  SubmitCallRosterTiles(media, tiles, roster);
  tiles.Clear(); // the call ended (CallController::ClearInCall); the next call's frames are numbered from 1 again
  const int before = media.copies;
  const CallVideoTilesShown shown = SubmitCallVideoTiles(media, tiles, true);
  SubmitCallRosterTiles(media, tiles, roster);
  EXPECT_TRUE(shown.self_new);
  EXPECT_TRUE(shown.peer_new);
  EXPECT_EQ(media.copies, before + 3);
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Peer, 101), 1u);
}

TEST_F(CallVideoTilesTest, RosterTilesCopyOnlyNewFramesPerStream) {
  media.streams = {{101, 4}, {102, 7}};
  std::vector<CallRosterParticipantState> roster = {Row(0, true), Row(101), Row(102), Row(103)};
  std::vector<uint32_t> live = SubmitCallRosterTiles(media, tiles, roster);
  EXPECT_EQ(live, (std::vector<uint32_t>{101, 102}));
  EXPECT_FALSE(roster[0].has_remote_video);
  EXPECT_TRUE(roster[1].has_remote_video);
  EXPECT_TRUE(roster[2].has_remote_video);
  EXPECT_FALSE(roster[3].has_remote_video) << "no picture on that stream";
  EXPECT_EQ(media.copies, 2);

  media.streams[102] = 8;
  live = SubmitCallRosterTiles(media, tiles, roster);
  EXPECT_EQ(media.copies, 3) << "only stream 102 had a new frame";
  EXPECT_TRUE(roster[1].has_remote_video) << "a stream with no new frame is still on screen";
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Peer, 101), 4u);
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Peer, 102), 8u);
}

// V067: someone gone quiet (reconnecting) keeps their last frame in the engine a while; it is not shown as live.
TEST_F(CallVideoTilesTest, AReconnectingPersonsLastPictureIsNotShown) {
  media.streams = {{101, 4}};
  std::vector<CallRosterParticipantState> roster = {Row(0, true), Row(101)};
  ASSERT_EQ(SubmitCallRosterTiles(media, tiles, roster), std::vector<uint32_t>{101});
  roster[1].reconnecting = true;
  EXPECT_TRUE(SubmitCallRosterTiles(media, tiles, roster).empty());
  EXPECT_FALSE(roster[1].has_remote_video) << "the avatar shows, dimmed";
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Peer, 101), 0u) << "the tile let go of the frozen frame";
  roster[1].reconnecting = false; // frames came back
  EXPECT_EQ(SubmitCallRosterTiles(media, tiles, roster), std::vector<uint32_t>{101});
}

TEST_F(CallVideoTilesTest, SomeoneNewOnTheSameStreamWithTheSameNumberIsStillShown) {
  media.streams = {{101, 4}};
  std::vector<CallRosterParticipantState> roster = {Row(0, true), Row(101)};
  SubmitCallRosterTiles(media, tiles, roster);
  ASSERT_EQ(tiles.HeldSeq(CallVideoTileKind::Peer, 101), 4u);
  // They leave: the row goes and the tiles let go of the stream (RetainPeers).
  roster = {Row(0, true)};
  media.streams.clear();
  SubmitCallRosterTiles(media, tiles, roster);
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Peer, 101), 0u);
  // Someone joins on the same stream id and their frame happens to carry the same number.
  roster = {Row(0, true), Row(101)};
  media.streams = {{101, 4}};
  const int before = media.copies;
  SubmitCallRosterTiles(media, tiles, roster);
  EXPECT_EQ(media.copies, before + 1);
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Peer, 101), 4u);
  EXPECT_TRUE(roster[1].has_remote_video);
}

// DEV/PLAN-desktop-call-ui.md C-2: the desktop's picture not on screen (another page, collapsed): the rows still learn
// whose camera is live, but no frame is copied out of the engine or handed to a tile; back on screen, they are again.
TEST_F(CallVideoTilesTest, RosterFramesAreNotCopiedWhileThePictureIsNotOnScreen) {
  media.streams = {{21, 3}, {22, 4}};
  std::vector<CallRosterParticipantState> roster = {Row(11, true), Row(21), Row(22)};
  const std::vector<uint32_t> live = SubmitCallRosterTiles(media, tiles, roster, /*on_screen=*/false);
  EXPECT_EQ(live.size(), 2u);
  EXPECT_TRUE(roster[1].has_remote_video) << "the flag the card's line and the picture's coming back read";
  EXPECT_TRUE(roster[2].has_remote_video);
  EXPECT_EQ(media.copies, 0) << "nothing copied";
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Peer, 21), 0u) << "nothing submitted";
  (void)SubmitCallRosterTiles(media, tiles, roster, /*on_screen=*/true);
  EXPECT_EQ(media.copies, 2);
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Peer, 21), 3u);
}

// DEV/PLAN-desktop-call-ui.md D: of the group's tiles only those in view are copied. A tile out of view keeps what it
// holds (and its stream stays live); coming back, its newer frame is copied.
TEST_F(CallVideoTilesTest, OnlyTheTilesInViewAreCopied) {
  media.streams = {{21, 3}, {22, 4}, {23, 5}};
  std::vector<CallRosterParticipantState> roster = {Row(11, true), Row(21), Row(22), Row(23)};
  const std::vector<uint32_t> in_view = {21, 23};
  const std::vector<uint32_t> live = SubmitCallRosterTiles(media, tiles, roster, true, &in_view);
  EXPECT_EQ(live.size(), 3u) << "all three are live; the flags and the tiles' lives do not depend on the view";
  EXPECT_TRUE(roster[2].has_remote_video) << "their avatar is not shown for a tile that is only out of view";
  EXPECT_EQ(media.copies, 2) << "21 and 23 only";
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Peer, 22), 0u);

  media.streams[22] = 9;
  media.streams[21] = 4;
  const std::vector<uint32_t> scrolled = {22};
  (void)SubmitCallRosterTiles(media, tiles, roster, true, &scrolled);
  EXPECT_EQ(media.copies, 3) << "22 came into view and 21 left it: one copy, for 22";
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Peer, 22), 9u);
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Peer, 21), 3u) << "21 keeps the frame it held";
  EXPECT_EQ(tiles.HeldSeq(CallVideoTileKind::Peer, 23), 5u) << "and 23 is not let go of";

  const std::vector<uint32_t> none;
  media.streams[23] = 6;
  (void)SubmitCallRosterTiles(media, tiles, roster, true, &none);
  EXPECT_EQ(media.copies, 3) << "nothing in view: nothing copied";
}

/**
 * Eight remote pictures of 640x360 RGBA with the engine's cost: every read of a new frame allocates and copies a
 * frame-sized buffer. A new frame per stream every 66 ms (the UI's tick), so each tick finds eight new frames.
 */
struct BenchMedia {
  static constexpr int kStreams = 8;
  static constexpr int kWidth = 640;
  static constexpr int kHeight = 360;
  std::vector<uint8_t> source = std::vector<uint8_t>(static_cast<size_t>(kWidth) * kHeight * 4, 0x30);
  uint64_t seq = 1;
  int64_t bytes = 0;

  FrameRead CopyRemoteVideoFrameForStreamIfNew(uint32_t, uint64_t last_seq, IMediaView::VideoTileFrame& out) {
    if (last_seq == seq) {
      return FrameRead::Same;
    }
    out.width = kWidth;
    out.height = kHeight;
    out.seq = seq;
    out.rgba = source; // allocated and copied, as a read out of the engine is
    bytes += static_cast<int64_t>(out.rgba.size());
    return FrameRead::New;
  }
  bool HasRemoteVideoForStream(uint32_t) const { return true; }
};

// Run by hand (the number goes in the PR), never in CI:
//   pp_browser_gui_test --gtest_also_run_disabled_tests --gtest_filter='*DISABLED_EightStreams*'
// The UI side of the fetch path only: the engine's read and hand-over of 8 streams at one new frame each per 66 ms tick,
// logical time (no sleeping) for 20 s. The GL upload is not in it (it needs the real window and renderer).
TEST_F(CallVideoTilesTest, DISABLED_EightStreamsOfFullFramesCostOnTheUiTick) {
  BenchMedia bench;
  std::vector<CallRosterParticipantState> roster = {Row(1, true)};
  for (uint32_t stream = 0; stream < BenchMedia::kStreams; ++stream) {
    roster.push_back(Row(100 + stream));
  }
  constexpr int kTicks = 20 * 1000 / 66;
  std::vector<double> ms;
  ms.reserve(kTicks);
  for (int tick = 0; tick < kTicks; ++tick) {
    ++bench.seq; // every stream has a new frame
    const auto start = std::chrono::steady_clock::now();
    (void)SubmitCallRosterTiles(bench, tiles, roster, true, nullptr);
    ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
  }
  std::sort(ms.begin(), ms.end());
  const double seconds = kTicks * 0.066;
  std::printf(
      "BENCH 8 streams 640x360 RGBA, %d ticks (%.1f s): fetch per tick median %.3f ms, p95 %.3f ms, max %.3f ms; "
      "copied %.1f MB/s\n",
      kTicks, seconds, ms[ms.size() / 2], ms[static_cast<size_t>(static_cast<double>(ms.size()) * 0.95)], ms.back(),
      static_cast<double>(bench.bytes) / seconds / 1e6);
  EXPECT_EQ(bench.bytes,
            static_cast<int64_t>(kTicks) * BenchMedia::kStreams * BenchMedia::kWidth * BenchMedia::kHeight * 4);
}

// Device screenshot 2026-12-02: an iPhone held upright sent portrait frames; the desktop's wide 1:1 picture covered its
// box with them and showed only the middle band of the face. The default ("auto") decides from the frame's own shape:
// a portrait frame, or one that covering would crop by more than kCallVideoAutoMaxCrop, is shown whole; otherwise it
// covers the box as before. The user's explicit fill / fit still wins.
TEST(CallVideoFitTest, APortraitFrameInAWideTileIsShownWholeCentredAtTheTilesHeight) {
  EXPECT_FALSE(CallVideoFitFills(CallVideoFit::Auto, 360, 640, 800.f, 450.f));
  const CallVideoTileQuad quad = CallVideoTileQuadFor(false, {100.f, 50.f}, {800.f, 450.f}, 360, 640);
  EXPECT_FLOAT_EQ(quad.size.y, 450.f) << "the tile's height";
  EXPECT_FLOAT_EQ(quad.size.x, 450.f * 360.f / 640.f);
  EXPECT_FLOAT_EQ(quad.offset.x, 100.f + (800.f - quad.size.x) / 2.f) << "centred";
  EXPECT_FLOAT_EQ(quad.offset.y, 50.f);
  EXPECT_FLOAT_EQ(quad.uv_top_left.x, 0.f) << "the whole frame";
  EXPECT_FLOAT_EQ(quad.uv_top_left.y, 0.f);
  EXPECT_FLOAT_EQ(quad.uv_bottom_right.x, 1.f);
  EXPECT_FLOAT_EQ(quad.uv_bottom_right.y, 1.f);
}

TEST(CallVideoFitTest, ALandscapeFrameInATileOfAboutItsShapeCoversIt) {
  EXPECT_TRUE(CallVideoFitFills(CallVideoFit::Auto, 640, 360, 800.f, 470.f)) << "crops about 4%";
  const CallVideoTileQuad quad = CallVideoTileQuadFor(true, {0.f, 0.f}, {800.f, 470.f}, 640, 360);
  EXPECT_FLOAT_EQ(quad.size.x, 800.f);
  EXPECT_FLOAT_EQ(quad.size.y, 470.f);
  EXPECT_GT(quad.uv_top_left.x, 0.f) << "a little of each side is cropped";
  EXPECT_FALSE(CallVideoFitFills(CallVideoFit::Auto, 640, 360, 400.f, 400.f)) << "a square tile would crop 44%";
}

TEST(CallVideoFitTest, TheFramesShapeDecidesFrameByFrameSoARotationSwitchesWithNothingRebuilt) {
  // The same element, the same attribute (fit="auto"): only the frame's size changes.
  EXPECT_TRUE(CallVideoFitFills(CallVideoFit::Auto, 640, 360, 800.f, 450.f)) << "held sideways";
  EXPECT_FALSE(CallVideoFitFills(CallVideoFit::Auto, 360, 640, 800.f, 450.f)) << "turned upright";
  EXPECT_TRUE(CallVideoFitFills(CallVideoFit::Auto, 640, 360, 800.f, 450.f)) << "and back";
  EXPECT_FALSE(CallVideoFitFills(CallVideoFit::Auto, 0, 0, 800.f, 450.f)) << "no frame yet: nothing to crop";
}

TEST(CallVideoFitTest, TheUsersChoiceWinsOverTheFramesShape) {
  EXPECT_TRUE(CallVideoFitFills(CallVideoFit::Fill, 360, 640, 800.f, 450.f));
  EXPECT_FALSE(CallVideoFitFills(CallVideoFit::Fit, 640, 360, 800.f, 450.f));
  EXPECT_EQ(ParseCallVideoFit("auto"), CallVideoFit::Auto);
  EXPECT_EQ(ParseCallVideoFit("fill"), CallVideoFit::Fill);
  EXPECT_EQ(ParseCallVideoFit("fit"), CallVideoFit::Fit);
  EXPECT_EQ(ParseCallVideoFit(""), CallVideoFit::Fit) << "as before: no attribute is the whole frame";
}

} // namespace
} // namespace pbr

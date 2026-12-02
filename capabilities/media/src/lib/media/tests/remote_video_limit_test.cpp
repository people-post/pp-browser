// DEV/PLAN-desktop-eight-remote-videos.md: how many remote video streams a session decodes at once is the platform's
// (RemoteVideoLimit.h: phones 4, desktop 8). A stream past it gets no decoder and shows no video; a slot is freed only
// when its participant leaves. No real devices: playback only, and the decoders are stubs.
#include "lib/media/MediaEngine.h"
#include "lib/media/RemoteVideoLimit.h"
#include "mesh/types/MediaChannel.h"
#include "common/MeshAlias.h"
#include "common/Logger.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef PP_EXPECTED_REMOTE_VIDEO_LIMIT
#error "the media tests' CMakeLists.txt passes this platform's limit"
#endif

namespace pbr {
namespace {

/** H.264 NAL units the stub tells apart: an IDR slice and a non-IDR slice. */
const std::vector<uint8_t> kIdr = {0, 0, 0, 1, 0x65, 0x88, 0x84};
const std::vector<uint8_t> kDelta = {0, 0, 0, 1, 0x41, 0x9a, 0x02};

/** Shows nothing until it has seen an IDR, then a 4x2 frame per access unit (as a real decoder joining mid-stream). */
class KeyframeDecoder final : public IVideoCodec {
public:
  explicit KeyframeDecoder(std::shared_ptr<std::atomic<int>> made) { made->fetch_add(1); }
  std::string BackendName() const override { return "keyframe-decoder-stub"; }
  bool HasEncoder() const override { return false; }
  bool HasDecoder() const override { return configured_; }
  Roe<void> ConfigureEncoder(int, int, int) override { return {}; }
  Roe<void> ConfigureDecoder() override {
    configured_ = true;
    return {};
  }
  Roe<EncodedAccessUnit> Encode(const VideoFrameI420&, bool) override { return EncodedAccessUnit{}; }
  Roe<std::optional<VideoFrameRgba>> Decode(const uint8_t* data, size_t size) override {
    if (size > 4 && (data[4] & 0x1f) == 5) {
      seen_idr_ = true;
    }
    if (!seen_idr_) {
      return std::optional<VideoFrameRgba>{};
    }
    VideoFrameRgba frame;
    frame.width = 4;
    frame.height = 2;
    frame.rgba.assign(4u * 2u * 4u, 0x40);
    return std::optional<VideoFrameRgba>{std::move(frame)};
  }
  void ResetEncoder() override {}
  void ResetDecoder() override {}

private:
  bool configured_ = false;
  bool seen_idr_ = false;
};

/** The engine channel's lines from INFO up (handlers cannot be removed: one for the process). */
struct EngineLines : logging::Handler {
  void emit(logging::Level level, const std::string&, const std::string& message) override {
    std::lock_guard lock(mu);
    lines.emplace_back(level, message);
  }
  static EngineLines& Get() {
    static const std::shared_ptr<EngineLines> capture = [] {
      auto made = std::make_shared<EngineLines>();
      logging::getLogger("MediaEngine").addHandler(made);
      return made;
    }();
    return *capture;
  }
  void Clear() {
    std::lock_guard lock(mu);
    lines.clear();
  }
  /** INFO lines that contain `needle`. */
  std::vector<std::string> Info(const std::string& needle) {
    std::lock_guard lock(mu);
    std::vector<std::string> found;
    for (const auto& [level, line] : lines) {
      if (level == logging::Level::INFO && line.find(needle) != std::string::npos) {
        found.push_back(line);
      }
    }
    return found;
  }
  std::mutex mu;
  std::vector<std::pair<logging::Level, std::string>> lines;
};

class RemoteVideoLimitTest : public ::testing::Test {
protected:
  /** Starts a playback-only session; `limit` set through the test hook, or the platform's when none. */
  void Start(std::optional<size_t> limit) {
    engine_.SetSkipDeviceOpenForTest(true);
    engine_.SetVideoCodecFactoryForTest(
        [made = made_]() -> std::unique_ptr<IVideoCodec> { return std::make_unique<KeyframeDecoder>(made); });
    if (limit) {
      engine_.SetMaxRemoteVideoDecodersForTest(*limit);
    }
    auto started = engine_.Start("call:limit", MediaEngine::SessionSpec::PlaybackOnly(), {});
    ASSERT_TRUE(started) << (started ? "" : started.error().message);
  }
  void TearDown() override {
    engine_.Stop();
    (void)engine_.WaitForRetiredSessions(std::chrono::seconds(3));
  }
  /** One access unit on `stream`, decoded before this returns. */
  void Deliver(const uint32_t stream, const std::vector<uint8_t>& unit) {
    MediaEngine::MediaPacket video;
    video.stream_id = stream;
    video.channel_id = mesh::VideoChannel(mesh::kDefaultVideoLevel);
    video.seq = ++seq_[stream];
    video.payload = unit;
    engine_.OnInboundPacket(video);
    engine_.WaitForVideoDecodeForTest();
  }
  /** Streams kFirst, kFirst+1, … each sent an IDR, in order. */
  void DeliverIdrs(const size_t count) {
    for (uint32_t i = 0; i < count; ++i) {
      Deliver(kFirst + i, kIdr);
    }
  }
  /** The new frame `stream` shows after `last_seq` (0: none new). */
  uint64_t NewFrameSeq(const uint32_t stream, const uint64_t last_seq) {
    IMediaView::VideoTileFrame out;
    return engine_.CopyRemoteVideoFrameForStreamIfNew(stream, last_seq, out) == IMediaView::FrameRead::New ? out.seq
                                                                                                           : 0;
  }
  /** Fills `limit` slots, checks each shows video and the next stream does not, nor disturbs them. */
  void ExpectLimit(const size_t limit) {
    DeliverIdrs(limit + 1);
    for (uint32_t i = 0; i < limit; ++i) {
      EXPECT_TRUE(engine_.HasRemoteVideoForStream(kFirst + i)) << "stream " << i << " of " << limit << " shows video";
    }
    const uint32_t extra = kFirst + static_cast<uint32_t>(limit);
    EXPECT_FALSE(engine_.HasRemoteVideoForStream(extra)) << "past the limit: no decoder, no video";
    EXPECT_EQ(made_->load(), static_cast<int>(limit)) << "one decoder per stream up to the limit";
    std::vector<uint64_t> seqs;
    for (uint32_t i = 0; i < limit; ++i) {
      seqs.push_back(NewFrameSeq(kFirst + i, 0));
    }
    Deliver(extra, kIdr);
    for (uint32_t i = 0; i < limit; ++i) {
      Deliver(kFirst + i, kDelta);
      EXPECT_NE(NewFrameSeq(kFirst + i, seqs[i]), 0u) << "stream " << i << " keeps showing new frames";
    }
    EXPECT_FALSE(engine_.HasRemoteVideoForStream(extra));
    EXPECT_EQ(made_->load(), static_cast<int>(limit));
  }

  /** Five digits: a line's timestamp never holds one, so a line that names a stream is told by its id. */
  static constexpr uint32_t kFirst = 40961;
  MediaEngine engine_;
  std::shared_ptr<std::atomic<int>> made_ = std::make_shared<std::atomic<int>>(0);
  std::unordered_map<uint32_t, uint32_t> seq_;
};

// Plan test 1: desktop's 8.
TEST_F(RemoteVideoLimitTest, EightStreamsShowVideoAndTheNinthDoesNot) {
  Start(8);
  ExpectLimit(8);
}

// Plan test 2: a phone's 4, as before this change.
TEST_F(RemoteVideoLimitTest, FourStreamsShowVideoAndTheFifthDoesNot) {
  Start(4);
  ExpectLimit(4);
}

// Plan test 3: unset, the engine takes this platform's limit (the build says which: 4 on phones, 8 elsewhere).
TEST_F(RemoteVideoLimitTest, WithoutTheHookTheLimitIsThePlatforms) {
  EXPECT_EQ(MaxRemoteVideoDecoders(), static_cast<size_t>(PP_EXPECTED_REMOTE_VIDEO_LIMIT));
  Start(std::nullopt);
  ExpectLimit(static_cast<size_t>(PP_EXPECTED_REMOTE_VIDEO_LIMIT));
}

// Plan test 4: someone leaves; the stream that waited takes the slot with its next packet and shows from its IDR.
TEST_F(RemoteVideoLimitTest, ALeaverFreesASlotForTheStreamThatWaited) {
  Start(8);
  DeliverIdrs(9);
  const uint32_t waiting = kFirst + 8;
  ASSERT_FALSE(engine_.HasRemoteVideoForStream(waiting));
  engine_.ReleaseRemoteStream(kFirst);
  EXPECT_FALSE(engine_.HasRemoteVideoForStream(kFirst));
  Deliver(waiting, kDelta);
  EXPECT_EQ(made_->load(), 9) << "the next packet got the freed slot a decoder";
  EXPECT_FALSE(engine_.HasRemoteVideoForStream(waiting)) << "nothing to show before an IDR";
  Deliver(waiting, kIdr);
  EXPECT_TRUE(engine_.HasRemoteVideoForStream(waiting)) << "shows from its IDR";
}

// Plan test 5: a camera turned off sends nothing more but keeps its slot; the stream that waits keeps waiting.
TEST_F(RemoteVideoLimitTest, ACameraTurnedOffKeepsItsSlot) {
  Start(8);
  DeliverIdrs(8); // the eighth stream's camera then goes off: no more packets from it, nothing released
  const uint32_t waiting = kFirst + 8;
  for (int i = 0; i < 5; ++i) {
    Deliver(waiting, kIdr);
  }
  EXPECT_EQ(made_->load(), 8) << "no decoder for the stream that waits";
  EXPECT_FALSE(engine_.HasRemoteVideoForStream(waiting));
}

// Plan test 6: one INFO line when the first decoder is made, one when the count reaches the limit — once each per
// call, even when the count goes under and back — and neither names a stream.
TEST_F(RemoteVideoLimitTest, TheFirstDecoderAndReachingTheLimitAreLoggedOncePerCall) {
  EngineLines& log = EngineLines::Get();
  const logging::Level was = logging::getLogger("MediaEngine").getLevel();
  logging::getLogger("MediaEngine").setLevel(logging::Level::INFO);
  log.Clear();
  Start(8);
  DeliverIdrs(9);
  engine_.ReleaseRemoteStream(kFirst);
  Deliver(kFirst + 8, kIdr); // back at the limit
  logging::getLogger("MediaEngine").setLevel(was);

  const std::vector<std::string> first = log.Info("remote video decoders 1/8");
  const std::vector<std::string> at_limit = log.Info("remote video decoders at limit 8");
  EXPECT_EQ(first.size(), 1u);
  EXPECT_EQ(at_limit.size(), 1u);
  std::vector<std::string> both = first;
  both.insert(both.end(), at_limit.begin(), at_limit.end());
  for (const std::string& line : both) {
    EXPECT_EQ(line.find("stream"), std::string::npos) << line;
    EXPECT_EQ(line.find("call:limit"), std::string::npos) << line;
    for (uint32_t id = kFirst; id < kFirst + 9; ++id) {
      EXPECT_EQ(line.find(std::to_string(id)), std::string::npos) << line;
    }
  }
}

} // namespace
} // namespace pbr

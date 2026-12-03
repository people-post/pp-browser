#include "lib/media/MediaEngine.h"
#include "lib/media/MediaDeviceArbiter.h"
#include "common/Logger.h"
#include "core/base/Metrics.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace pbr {
namespace {

using namespace std::chrono_literals;

class QuietEndpoint final : public IAudioEndpoint {
public:
  int Read(void*, int) override { return 0; }
  bool Write(const void*, int) override { return true; }
  int Queued() const override { return 1 << 20; }
  void Clear() override {}
};

/** A camera with a frame every time it is asked. */
class FrameCamera final : public ICameraEndpoint {
public:
  CameraGeometry Geometry() const override { return CameraGeometry{0, 64, 36, true}; }
  std::optional<VideoFrameRgba> NextFrame() override {
    VideoFrameRgba frame;
    frame.width = 64;
    frame.height = 36;
    frame.rgba.assign(static_cast<size_t>(64 * 36 * 4), 0x80);
    return frame;
  }
};

class FrameBackend final : public IMediaDeviceBackend {
public:
  std::unique_ptr<IAudioEndpoint> OpenAudio(MediaDeviceKind, const AudioDeviceFormat&, const std::function<bool()>&,
                                            std::string*) override {
    return std::make_unique<QuietEndpoint>();
  }
  std::unique_ptr<ICameraEndpoint> OpenCamera(const CameraRequestFormat&, std::string*) override {
    return std::make_unique<FrameCamera>();
  }
};

/** What the encoder was asked, in order: true for a forced keyframe. */
struct EncodeLog {
  std::mutex mu;
  std::vector<bool> keyframes;
  size_t Count() {
    std::lock_guard lock(mu);
    return keyframes.size();
  }
  std::optional<bool> At(size_t i) {
    std::lock_guard lock(mu);
    return i < keyframes.size() ? std::optional<bool>(keyframes[i]) : std::nullopt;
  }
};

class RecordingCodec final : public IVideoCodec {
public:
  explicit RecordingCodec(EncodeLog& log) : log_(log) {}
  std::string BackendName() const override { return "recording-stub"; }
  bool HasEncoder() const override { return true; }
  bool HasDecoder() const override { return false; }
  Roe<void> ConfigureEncoder(int, int, int) override { return {}; }
  Roe<void> ConfigureDecoder() override { return {}; }
  Roe<EncodedAccessUnit> Encode(const VideoFrameI420&, const bool force_keyframe) override {
    {
      std::lock_guard lock(log_.mu);
      log_.keyframes.push_back(force_keyframe);
    }
    return EncodedAccessUnit{.annex_b = {0, 0, 0, 1, 0x65}, .keyframe = force_keyframe};
  }
  Roe<std::optional<VideoFrameRgba>> Decode(const uint8_t*, size_t) override { return std::optional<VideoFrameRgba>{}; }
  void ResetEncoder() override {}
  void ResetDecoder() override {}

private:
  EncodeLog& log_;
};

bool WaitFor(const std::function<bool()>& done, std::chrono::milliseconds budget = 3s) {
  const auto deadline = std::chrono::steady_clock::now() + budget;
  while (!done() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(2ms);
  }
  return done();
}

// #474: a path that cannot carry video pauses the video send; it never turns the camera off, so the
// person's switch and the roster stay as they are, and video comes back by itself — with a keyframe.
TEST(MediaEngineAdaptationTest, APathTooWeakForVideoPausesTheSendAndKeepsTheCamera) {
  EncodeLog encodes;
  MediaDeviceArbiter devices(std::make_unique<FrameBackend>());
  MediaEngine engine(devices);
  engine.SetVideoCodecFactoryForTest(
      [&encodes]() -> std::unique_ptr<IVideoCodec> { return std::make_unique<RecordingCodec>(encodes); });
  auto started = engine.StartDuplex("adaptation-call", [](const MediaEngine::MediaPacket&) {});
  ASSERT_TRUE(started) << (started ? "" : started.error().message);
  ASSERT_TRUE(engine.SetCameraEnabled(true, 0));
  ASSERT_TRUE(WaitFor([&] { return encodes.Count() >= 2; })) << "the camera never sent video";

  MediaTargets weak;
  weak.send_video = false;
  engine.ApplyTargets(weak);
  std::this_thread::sleep_for(150ms); // a frame already past the check may still go
  const size_t paused_at = encodes.Count();
  std::this_thread::sleep_for(300ms);
  EXPECT_EQ(encodes.Count(), paused_at) << "video kept going out on a path that cannot carry it";
  EXPECT_TRUE(engine.IsCameraEnabled()) << "adaptation turned the camera off";

  MediaTargets healthy;
  healthy.send_video = true;
  engine.ApplyTargets(healthy);
  ASSERT_TRUE(WaitFor([&] { return encodes.Count() > paused_at; })) << "video did not come back";
  EXPECT_EQ(encodes.At(paused_at), std::optional<bool>(true)) << "video resumes with a keyframe";

  ASSERT_TRUE(engine.SetCameraEnabled(true, 0)) << "the camera can be turned on whatever the path";
  engine.Stop();
  (void)engine.WaitForRetiredSessions(3s);
}

// The UI draws a video frame only when told (nothing else wakes its frame loop for one), and the camera runs at the
// send rate: every self-view frame is announced, and the self-view shows what is sent, frame for frame.
TEST(MediaEngineAdaptationTest, EachSelfViewFrameIsAnnouncedAndIsASentFrame) {
  EncodeLog encodes;
  MediaDeviceArbiter devices(std::make_unique<FrameBackend>());
  MediaEngine engine(devices);
  engine.SetVideoCodecFactoryForTest(
      [&encodes]() -> std::unique_ptr<IVideoCodec> { return std::make_unique<RecordingCodec>(encodes); });
  std::atomic<uint64_t> announced{0};
  engine.SetOnVideoFrame([&announced]() { announced.fetch_add(1); });
  auto started = engine.StartDuplex("self-view-call", [](const MediaEngine::MediaPacket&) {});
  ASSERT_TRUE(started) << (started ? "" : started.error().message);
  ASSERT_TRUE(engine.SetCameraEnabled(true, 0));
  ASSERT_TRUE(WaitFor([&] { return encodes.Count() >= 2; })) << "the camera never sent video";

  // Counted over a number of frames, not a wall-clock second: a busy CI runner gives fewer a second (macOS: 6).
  const uint64_t previews_at = engine.HealthSnapshot().preview_frames;
  const uint64_t announced_at = announced.load();
  const size_t sent_at = encodes.Count();
  ASSERT_TRUE(WaitFor([&] { return engine.HealthSnapshot().preview_frames - previews_at >= 10; }, 10s))
      << "the camera's frames did not reach the self-view";
  const uint64_t previews = engine.HealthSnapshot().preview_frames - previews_at;
  const uint64_t calls = announced.load() - announced_at;
  const uint64_t sent = encodes.Count() - sent_at;
  EXPECT_GE(calls, previews) << "a self-view frame the UI was not told of";
  EXPECT_LE(previews, sent + 1) << "the self-view shows the frames that are sent, no more";
  EXPECT_GE(previews + 1, sent) << "every sent frame is shown";
  engine.Stop();
  (void)engine.WaitForRetiredSessions(3s);
}

/** `video.tx` metric lines (the Metrics channel keeps its handlers: one capture for the whole binary). */
struct VideoTxCapture : logging::Handler {
  void emit(logging::Level, const std::string&, const std::string& message) override {
    if (message.find("event=video.tx ") != std::string::npos) {
      std::lock_guard lock(mutex);
      lines.push_back(message);
    }
  }
  std::vector<std::string> Take() {
    std::lock_guard lock(mutex);
    return std::exchange(lines, {});
  }
  std::mutex mutex;
  std::vector<std::string> lines;
};

VideoTxCapture& VideoTxLines() {
  static const std::shared_ptr<VideoTxCapture> capture = [] {
    auto made = std::make_shared<VideoTxCapture>();
    MetricsLog().addHandler(made);
    return made;
  }();
  return *capture;
}

int64_t Field(const std::string& line, const std::string& key) {
  const std::string needle = " " + key + "=";
  const size_t at = line.find(needle);
  return at == std::string::npos ? -1 : std::stoll(line.substr(at + needle.size()));
}

// #888: the sending side says what its video did as the session stops (`video.tx`), so a stream nobody received is
// told apart from one never sent: the frames and keyframes sent, and those adaptation held back.
TEST(MediaEngineAdaptationTest, TheVideoSendIsReportedAsTheSessionStops) {
  (void)VideoTxLines().Take();
  EncodeLog encodes;
  MediaDeviceArbiter devices(std::make_unique<FrameBackend>());
  MediaEngine engine(devices);
  engine.SetVideoCodecFactoryForTest(
      [&encodes]() -> std::unique_ptr<IVideoCodec> { return std::make_unique<RecordingCodec>(encodes); });
  auto started = engine.StartDuplex("video-tx-call", [](const MediaEngine::MediaPacket&) {});
  ASSERT_TRUE(started) << (started ? "" : started.error().message);
  ASSERT_TRUE(engine.SetCameraEnabled(true, 0));
  ASSERT_TRUE(WaitFor([&] { return encodes.Count() >= 3; })) << "the camera never sent video";

  MediaTargets weak;
  weak.send_video = false;
  engine.ApplyTargets(weak);
  ASSERT_TRUE(WaitFor([&] { return engine.HealthSnapshot().tx_video_held >= 2; })) << "nothing was held back";
  engine.Stop();
  (void)engine.WaitForRetiredSessions(3s);

  const std::vector<std::string> lines = VideoTxLines().Take();
  ASSERT_EQ(lines.size(), 1u) << "one line for the session";
  EXPECT_EQ(Field(lines[0], "frames"), static_cast<int64_t>(encodes.Count())) << lines[0];
  EXPECT_GE(Field(lines[0], "keyframes"), 1) << lines[0];
  EXPECT_GE(Field(lines[0], "held"), 2) << lines[0];
  EXPECT_EQ(Field(lines[0], "unsent"), 0) << lines[0];
}

// A session that never had a camera frame to send says nothing of video.
TEST(MediaEngineAdaptationTest, AVoiceSessionHasNoVideoSendLine) {
  (void)VideoTxLines().Take();
  MediaDeviceArbiter devices(std::make_unique<FrameBackend>());
  MediaEngine engine(devices);
  auto started = engine.StartDuplex("voice-call", [](const MediaEngine::MediaPacket&) {});
  ASSERT_TRUE(started) << (started ? "" : started.error().message);
  engine.Stop();
  (void)engine.WaitForRetiredSessions(3s);
  EXPECT_TRUE(VideoTxLines().Take().empty());
}

} // namespace
} // namespace pbr

// DEV/PLAN-desktop-eight-remote-videos.md, verification 4: can this machine decode 8 remote video streams at once?
// A local benchmark, never run in CI (DISABLED_). Run it on a Release build:
//   pp_browser_media_test --gtest_also_run_disabled_tests --gtest_filter='*EightDecodersBenchmark*'
//
// The same call-shaped H.264 stream (640x360, 15 fps, Constrained Baseline, a keyframe every 3 s, about 250 kbit/s) is
// fed to N publisher streams of one playback-only media session at 15 fps each, through the product's own path:
// OnInboundPacket -> RemoteDecoderLocked -> the one decode thread -> this platform's real decoder (behind
// GuardedVideoCodec) -> StoreRemoteFrame. Not covered: the UI thread copying and uploading frames. A poller reads the
// engine's getters every 33 ms as the call screen's tick does, so a decode holding the media lock would show as a
// lock wait. No camera, microphone or network.
//
// Scenarios: 8 streams with keyframes in phase, 8 staggered by 1/8 of the keyframe interval; 4 of each as control.
// Pass line (8 streams, both scenarios): every stream >= 14 decoded fps, p95 single-frame decode <= 8 ms, p99 of a
// full round (a tick's N access units sent -> all N decoded) <= 66 ms, no decoder dropped.
//
// The sample (tests/data/call_video_640x360_15fps.h264, 6 s, keyframes at frames 0 and 45, looped) was made with
//   ffmpeg -f lavfi -i "testsrc2=size=640x360:rate=15,noise=alls=8:allf=t" -t 6 -c:v libx264 -profile:v baseline
//     -preset veryfast -tune zerolatency -pix_fmt yuv420p -b:v 250k -maxrate 250k -bufsize 250k
//     -x264-params "keyint=45:min-keyint=45:scenecut=0:repeat-headers=1:aud=1" -f h264 call_video_640x360_15fps.h264
// (SPS/PPS before each keyframe, as the senders inline them; an access unit delimiter splits the access units).
// That command makes 5 slices per access unit (zerolatency turns on sliced threads). A second sample with exactly one
// slice per access unit and no SEI (tests/data/call_video_640x360_15fps_1slice.h264, chosen with PP_BENCH_SAMPLE=1slice)
// was made with the same command plus
//     -x264-params "...:sliced-threads=0:slices=1:threads=1" -bsf:v filter_units=remove_types=6
#include "lib/media/IVideoCodec.h"
#include "lib/media/MediaEngine.h"
#include "lib/media/ThreadCpu.h"
#include "mesh/types/MediaChannel.h"
#include "common/MeshAlias.h"
#include "common/Logger.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace pbr {
namespace {

using Clock = std::chrono::steady_clock;

constexpr int kFps = 15;
constexpr int kKeyframeEvery = kFps * kKeyframeIntervalSeconds;
constexpr int kWarmTicks = 60; // 4 s: every stream has started (the last staggered one at tick 39) and settled
constexpr int kMeasureTicks = kFps * 60;
constexpr int64_t kTickNs = 1'000'000'000LL / kFps;

int64_t NowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}

/** The sample's access units: Annex B split at each access unit delimiter (dropped), SPS/PPS kept with their IDR. */
std::vector<std::vector<uint8_t>> ReadAccessUnits(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  std::vector<size_t> starts; // offset of each NAL's 00 00 01 (or 00 00 00 01) prefix
  for (size_t i = 0; i + 3 < bytes.size(); ++i) {
    if (bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 1) {
      starts.push_back(i > 0 && bytes[i - 1] == 0 ? i - 1 : i);
      i += 2;
    }
  }
  std::vector<std::vector<uint8_t>> units;
  for (size_t n = 0; n < starts.size(); ++n) {
    const size_t begin = starts[n];
    const size_t end = n + 1 < starts.size() ? starts[n + 1] : bytes.size();
    const size_t header = bytes[begin + 2] == 1 ? begin + 3 : begin + 4;
    if ((bytes[header] & 0x1f) == 9) { // access unit delimiter: a new unit begins
      units.emplace_back();
      continue;
    }
    if (units.empty()) {
      units.emplace_back();
    }
    units.back().insert(units.back().end(), bytes.begin() + static_cast<std::ptrdiff_t>(begin),
                        bytes.begin() + static_cast<std::ptrdiff_t>(end));
  }
  return units;
}

/** One Decode call into the real decoder: when it returned, how long it took, whether it gave a frame. */
struct DecodeCall {
  int64_t done_ns = 0;
  int64_t took_ns = 0;
  bool frame = false;
};

/** Every decoder's calls, by the order the decoders were made (= stream order: the decode thread is serial). */
struct DecodeLog {
  std::mutex mu;
  std::vector<std::vector<DecodeCall>> decoders;
};

/** This platform's decoder, timed. */
class TimedDecoder final : public IVideoCodec {
public:
  TimedDecoder(std::unique_ptr<IVideoCodec> inner, std::shared_ptr<DecodeLog> log)
      : inner_(std::move(inner)), log_(std::move(log)) {
    std::lock_guard lock(log_->mu);
    index_ = log_->decoders.size();
    log_->decoders.emplace_back();
  }
  std::string BackendName() const override { return inner_->BackendName(); }
  bool HasEncoder() const override { return inner_->HasEncoder(); }
  bool HasDecoder() const override { return inner_->HasDecoder(); }
  Roe<void> ConfigureEncoder(int w, int h, int fps) override { return inner_->ConfigureEncoder(w, h, fps); }
  Roe<void> ConfigureDecoder() override { return inner_->ConfigureDecoder(); }
  Roe<EncodedAccessUnit> Encode(const VideoFrameI420& frame, bool key) override { return inner_->Encode(frame, key); }
  Roe<std::optional<VideoFrameRgba>> Decode(const uint8_t* data, size_t size) override {
    const int64_t from = NowNs();
    auto decoded = inner_->Decode(data, size);
    const int64_t done = NowNs();
    std::lock_guard lock(log_->mu);
    log_->decoders[index_].push_back(DecodeCall{done, done - from, decoded && decoded->has_value()});
    return decoded;
  }
  void ResetEncoder() override { inner_->ResetEncoder(); }
  void ResetDecoder() override { inner_->ResetDecoder(); }

private:
  std::unique_ptr<IVideoCodec> inner_;
  std::shared_ptr<DecodeLog> log_;
  size_t index_ = 0;
};

/** Counts the engine's lines for a stream behind, a getter's lock wait and a dropped decoder (one for the process). */
struct EngineWarnings : logging::Handler {
  void emit(logging::Level, const std::string&, const std::string& message) override {
    if (message.find("remote video decode behind") != std::string::npos) {
      behind.fetch_add(1);
    } else if (message.find("media lock wait") != std::string::npos) {
      lock_waits.fetch_add(1);
    } else if (message.find("decoder not responding; dropped") != std::string::npos) {
      dropped.fetch_add(1);
    }
  }
  static EngineWarnings& Get() {
    static const std::shared_ptr<EngineWarnings> made = [] {
      auto handler = std::make_shared<EngineWarnings>();
      logging::getLogger("MediaEngine").addHandler(handler);
      return handler;
    }();
    return *made;
  }
  std::atomic<int> behind{0};
  std::atomic<int> lock_waits{0};
  std::atomic<int> dropped{0};
};

double CpuSeconds() {
  double total = 0;
  for (const ThreadCpuSample& thread : ReadThreadCpu()) {
    total += thread.cpu_s;
  }
  return total;
}

double Percentile(std::vector<double> values, const double p) {
  if (values.empty()) {
    return 0;
  }
  std::sort(values.begin(), values.end());
  const auto rank = static_cast<size_t>(std::ceil(p * static_cast<double>(values.size())));
  return values[std::clamp<size_t>(rank, 1, values.size()) - 1];
}

struct Result {
  std::vector<double> fps; // per stream, decoded frames per second in the measured minute
  double median_ms = 0;
  double p95_ms = 0;
  double max_ms = 0;
  double round_median_ms = 0;
  double round_p99_ms = 0;
  double round_max_ms = 0;
  /** The round's own decode work: its N decode times summed (the rest of a round is waiting and the frame store). */
  double round_work_p99_ms = 0;
  int decoders_made = 0;
  int dropped = 0;
  int behind = 0;
  int lock_waits = 0;
  double cpu_percent = -1; // of one core; -1: not measured on this platform
  uint64_t stored_frames = 0;
  uint64_t decoded_frames = 0;
};

Result RunScenario(const size_t streams, const bool staggered, const std::vector<std::vector<uint8_t>>& units) {
  EngineWarnings& warnings = EngineWarnings::Get();
  auto log = std::make_shared<DecodeLog>();
  MediaEngine engine;
  engine.SetSkipDeviceOpenForTest(true);
  engine.SetMaxRemoteVideoDecodersForTest(streams);
  engine.SetVideoCodecFactoryForTest([log]() -> std::unique_ptr<IVideoCodec> {
    return std::make_unique<TimedDecoder>(CreatePlatformVideoCodec(), log);
  });
  auto started = engine.Start("call:bench", MediaEngine::SessionSpec::PlaybackOnly(), {});
  EXPECT_TRUE(started) << (started ? "" : started.error().message);

  std::vector<int> start_tick(streams, 0);
  for (size_t i = 0; i < streams; ++i) {
    start_tick[i] = staggered ? static_cast<int>((i * kKeyframeEvery + streams / 2) / streams) : 0;
  }
  const int total_ticks = kWarmTicks + kMeasureTicks;
  std::vector<int64_t> sent_ns(static_cast<size_t>(total_ticks), 0);
  std::vector<uint32_t> seq(streams, 0);

  std::atomic<bool> polling{true};
  std::thread poller([&] {
    while (polling.load()) {
      engine.RefreshRemoteVideoHealth();
      (void)engine.HealthSnapshot();
      std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }
  });

  const int behind_before = warnings.behind.load();
  const int lock_before = warnings.lock_waits.load();
  const int dropped_before = warnings.dropped.load();
  double cpu_before = 0;
  int64_t cpu_from_ns = 0;
  const int64_t t0 = NowNs();
  for (int tick = 0; tick < total_ticks; ++tick) {
    if (tick == kWarmTicks) {
      cpu_before = CpuSeconds();
      cpu_from_ns = NowNs();
    }
    std::this_thread::sleep_until(Clock::time_point(std::chrono::nanoseconds(t0 + tick * kTickNs)));
    sent_ns[static_cast<size_t>(tick)] = NowNs();
    for (size_t i = 0; i < streams; ++i) {
      if (tick < start_tick[i]) {
        continue;
      }
      const auto frame = static_cast<size_t>(tick - start_tick[i]);
      MediaEngine::MediaPacket packet;
      packet.stream_id = static_cast<uint32_t>(100 + i);
      packet.channel_id = mesh::VideoChannel(mesh::kDefaultVideoLevel);
      packet.seq = ++seq[i];
      packet.mark = 1;
      packet.capture_ts = static_cast<uint32_t>(frame * 1000 / kFps);
      packet.payload = units[frame % units.size()];
      engine.OnInboundPacket(packet);
    }
  }
  std::this_thread::sleep_until(Clock::time_point(std::chrono::nanoseconds(t0 + total_ticks * kTickNs)));
  engine.WaitForVideoDecodeForTest();
  const double cpu_after = CpuSeconds();
  const int64_t cpu_to_ns = NowNs();
  polling.store(false);
  poller.join();
  const uint64_t stored = engine.HealthSnapshot().rx_video_frames;
  engine.Stop();
  (void)engine.WaitForRetiredSessions(std::chrono::seconds(5));

  Result r;
  r.behind = warnings.behind.load() - behind_before;
  r.lock_waits = warnings.lock_waits.load() - lock_before;
  r.dropped = warnings.dropped.load() - dropped_before;
  r.stored_frames = stored;
  if (cpu_after > 0) {
    r.cpu_percent = (cpu_after - cpu_before) * 100.0 / (static_cast<double>(cpu_to_ns - cpu_from_ns) / 1e9);
  }
  std::lock_guard lock(log->mu);
  r.decoders_made = static_cast<int>(log->decoders.size());
  std::vector<double> took_ms;
  for (size_t d = 0; d < std::min(streams, log->decoders.size()); ++d) {
    int frames = 0;
    const std::vector<DecodeCall>& calls = log->decoders[d];
    for (size_t j = 0; j < calls.size(); ++j) {
      r.decoded_frames += calls[j].frame ? 1u : 0u;
      const int tick = start_tick[d] + static_cast<int>(j);
      if (tick < kWarmTicks || tick >= total_ticks) {
        continue;
      }
      frames += calls[j].frame ? 1 : 0;
      took_ms.push_back(static_cast<double>(calls[j].took_ns) / 1e6);
    }
    r.fps.push_back(static_cast<double>(frames) * kFps / kMeasureTicks);
  }
  r.median_ms = Percentile(took_ms, 0.5);
  r.p95_ms = Percentile(took_ms, 0.95);
  r.max_ms = took_ms.empty() ? 0 : *std::max_element(took_ms.begin(), took_ms.end());
  // A round: tick t's N access units were sent; it ends when the last of them is decoded. A stream that dropped a
  // queue (behind) or a decoder (dropped) breaks the call -> tick mapping, so rounds are then left unmeasured.
  if (r.behind == 0 && r.dropped == 0 && log->decoders.size() == streams) {
    std::vector<double> round_ms;
    std::vector<double> work_ms;
    for (int tick = kWarmTicks; tick < total_ticks; ++tick) {
      int64_t last_done = 0;
      int64_t work = 0;
      bool complete = true;
      for (size_t d = 0; d < streams; ++d) {
        const auto j = static_cast<size_t>(tick - start_tick[d]);
        if (j >= log->decoders[d].size()) {
          complete = false;
          break;
        }
        last_done = std::max(last_done, log->decoders[d][j].done_ns);
        work += log->decoders[d][j].took_ns;
      }
      if (complete) {
        round_ms.push_back(static_cast<double>(last_done - sent_ns[static_cast<size_t>(tick)]) / 1e6);
        work_ms.push_back(static_cast<double>(work) / 1e6);
      }
    }
    r.round_median_ms = Percentile(round_ms, 0.5);
    r.round_p99_ms = Percentile(round_ms, 0.99);
    r.round_work_p99_ms = Percentile(work_ms, 0.99);
    r.round_max_ms = round_ms.empty() ? 0 : *std::max_element(round_ms.begin(), round_ms.end());
  } else {
    r.round_median_ms = r.round_p99_ms = r.round_max_ms = r.round_work_p99_ms = -1;
  }
  return r;
}

void Print(const char* name, const Result& r) {
  std::string fps;
  for (const double f : r.fps) {
    char cell[16];
    std::snprintf(cell, sizeof(cell), " %.2f", f);
    fps += cell;
  }
  char cpu[32];
  if (r.cpu_percent >= 0) {
    std::snprintf(cpu, sizeof(cpu), "%.0f%%", r.cpu_percent);
  } else {
    std::snprintf(cpu, sizeof(cpu), "n/a");
  }
  std::printf("[bench] %s: decoded fps per stream:%s\n", name, fps.c_str());
  std::printf(
      "[bench] %s: decode ms median %.2f p95 %.2f max %.2f | round ms median %.1f p99 %.1f max %.1f, its decode work "
      "p99 %.1f | decoders made %d dropped %d | behind %d lock waits %d | cpu %s of one core | decoded %llu "
      "stored %llu\n",
      name, r.median_ms, r.p95_ms, r.max_ms, r.round_median_ms, r.round_p99_ms, r.round_max_ms, r.round_work_p99_ms,
      r.decoders_made, r.dropped, r.behind, r.lock_waits, cpu, static_cast<unsigned long long>(r.decoded_frames),
      static_cast<unsigned long long>(r.stored_frames));
  std::fflush(stdout);
}

void ExpectPassLine(const char* name, const Result& r) {
  for (size_t i = 0; i < r.fps.size(); ++i) {
    EXPECT_GE(r.fps[i], 14.0) << name << " stream " << i;
  }
  EXPECT_EQ(r.fps.size(), 8u) << name;
  EXPECT_LE(r.p95_ms, 8.0) << name;
  EXPECT_GE(r.round_p99_ms, 0.0) << name << ": rounds unmeasured (a stream fell behind or a decoder was dropped)";
  EXPECT_LE(r.round_p99_ms, 66.0) << name;
  EXPECT_EQ(r.dropped, 0) << name;
  EXPECT_EQ(r.decoders_made, 8) << name;
}

TEST(EightDecodersBenchmark, DISABLED_EightDecodersBenchmark) {
  auto probe = CreatePlatformVideoCodec();
  if (!probe || !probe->ConfigureDecoder()) {
    GTEST_SKIP() << "no H.264 decoder on this host";
  }
  probe.reset();
  const char* sample_env = std::getenv("PP_BENCH_SAMPLE");
  const bool one_slice = sample_env != nullptr && std::string(sample_env) == "1slice";
  const char* sample_name = one_slice ? "call_video_640x360_15fps_1slice.h264" : "call_video_640x360_15fps.h264";
  const auto units = ReadAccessUnits(std::string(PP_MEDIA_TEST_DATA_DIR) + "/" + sample_name);
  ASSERT_EQ(units.size(), 90u) << "the sample: 6 s at 15 fps";
  std::printf("[bench] decoder %s, sample %s: %zu access units, 4 s warm-up then 60 s measured per run\n",
              CreatePlatformVideoCodec()->BackendName().c_str(), sample_name, units.size());

  const Result in_phase = RunScenario(8, false, units);
  Print("8 streams, keyframes in phase", in_phase);
  const Result staggered = RunScenario(8, true, units);
  Print("8 streams, keyframes staggered", staggered);
  Print("4 streams, keyframes in phase (control)", RunScenario(4, false, units));
  Print("4 streams, keyframes staggered (control)", RunScenario(4, true, units));

  ExpectPassLine("8 in phase", in_phase);
  ExpectPassLine("8 staggered", staggered);
}

} // namespace
} // namespace pbr

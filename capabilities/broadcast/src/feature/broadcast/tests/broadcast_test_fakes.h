#pragma once

// Shared fakes for feature/broadcast gtests: a dial registry that reaches everything, a
// scripted media_relay client (attach per hop, sessions ending on demand, frames recorded) and
// an owner on a manual clock.

#include "mesh/l4/media_relay/MediaRelayVideoLevels.h"
#include "mesh/l4/media_relay/client/IMediaRelayClient.h"
#include "mesh/reach/MeshReachPorts.h"
#include "common/MeshAlias.h"
#include "common/runtime/OwnerTasks.h"

#include <opus.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pp::core::test {
using namespace ::pbr;

inline constexpr const char* kFakeRelaySelf = "12D3KooWViewer";

class FakeDial final : public mesh::IDialRegistry {
public:
  Roe<void> RegisterEndpoint(const std::string& peer_key, const std::string& multiaddr) override {
    registered[peer_key] = multiaddr; // an attach registers its request's dial hint (hop_multiaddr)
    return {};
  }
  bool IsDialable(const std::string& /*peer_key*/) const override { return true; }
  std::optional<std::string> PreferredMultiaddr(const std::string& /*peer_key*/) const override { return std::nullopt; }
  void ClearDialBackoff(const std::string& /*peer_key*/) override {}
  void AbortInflightDial(const std::string& /*peer_key*/) override {}
  void ClearPeerCircuitHop(const std::string& /*peer_key*/) override {}

  std::unordered_map<std::string, std::string> registered;
};

class FakeRelay final : public mesh::IMediaRelayClient {
public:
  Roe<std::string> LocalPeerIdBase58() const override { return std::string(kFakeRelaySelf); }
  bool IsStarted() const override { return true; }
  mesh::MediaRelayRoe<mesh::MediaRelayQuote> RequestQuote(const std::string& hop,
                                                          const mesh::MediaRelayQuoteRequest& request,
                                                          int /*timeout_ms*/) override {
    last_quote_hop = hop;
    last_quote = request;
    // The relay's answer to the video offer (B009), by this hop's policy (none = any level).
    const auto policy = video_policies.find(hop);
    auto carried =
        mesh::ChooseCarriedVideoLevels({request.video_levels, request.video_parallel},
                                       policy == video_policies.end() ? mesh::MediaRelayVideoPolicy{} : policy->second);
    if (!carried) {
      return mesh::MediaRelayFailure::Of(mesh::MediaRelayErr::HopRefused, carried.error().message);
    }
    mesh::MediaRelayQuote q;
    q.ok = true;
    q.quote_id = "q";
    q.rate = rate;
    q.video_levels = *carried;
    return q;
  }
  mesh::MediaRelayRoe<mesh::MediaRelayAttachResult> AcceptAndAttach(const std::string&, const std::string&,
                                                                    const std::string&, const std::string&,
                                                                    std::function<void(mesh::MediaDataFrame)>,
                                                                    int) override {
    return mesh::MediaRelayFailure::Of(mesh::MediaRelayErr::Generic, "sync unused");
  }
  void AcceptAndAttachAsync(const std::string& hop, const std::string& /*quote_id*/, const std::string& session_id,
                            const std::string& auth, std::function<void(mesh::MediaDataFrame)> on_frame,
                            std::function<void(mesh::MediaRelayRoe<mesh::MediaRelayAttachResult>)> on_done,
                            int /*timeout_ms*/) override {
    attach_hops.push_back(hop);
    last_session = session_id;
    last_auth = auth;
    auto complete = [this, hop, on_frame = std::move(on_frame), on_done = std::move(on_done)]() mutable {
      mesh::MediaRelayAttachResult r;
      r.ok = failing_hops.count(hop) == 0;
      r.error = r.ok ? "" : "hop refused attach";
      if (r.ok) {
        attached = true;
        attached_hop = hop;
        sink = std::move(on_frame);
      }
      on_done(r);
    };
    if (hold_attach) {
      held = std::move(complete);
    } else {
      complete();
    }
  }
  void StartClientFrameReader() override { ++reader_starts; }
  uint64_t AddClientTransportLostObserver(std::function<void(mesh::MediaRelayClientLoss)> observer) override {
    observers[next_token] = std::move(observer);
    return next_token++;
  }
  void RemoveClientTransportLostObserver(uint64_t token) override { observers.erase(token); }
  mesh::MediaRelayRoe<mesh::MediaRelayAttachResult> AttachAsLocalHop(
      const std::string&, std::function<void(mesh::MediaDataFrame)>) override {
    return mesh::MediaRelayFailure::Of(mesh::MediaRelayErr::Generic, "unused");
  }
  mesh::MediaRelayRoe<void> Subscribe(uint32_t stream_id, uint16_t channel_id) override {
    subscriptions.emplace_back(stream_id, channel_id);
    return {};
  }
  mesh::MediaRelayRoe<void> Unsubscribe(uint32_t /*stream_id*/, uint16_t /*channel_id*/) override { return {}; }
  /** Capture thread (broadcaster) — guarded. */
  mesh::MediaRelayRoe<void> SendFrame(const mesh::MediaDataFrame& frame) override {
    if (!attached.load()) {
      return mesh::MediaRelayFailure::Of(mesh::MediaRelayErr::Generic, "not attached");
    }
    std::lock_guard lock(frames_mu);
    sent_frames.push_back(frame);
    return {};
  }
  std::vector<mesh::MediaDataFrame> SentFrames() {
    std::lock_guard lock(frames_mu);
    return sent_frames;
  }
  void Detach() override {
    ++detaches;
    attached = false;
    sink = nullptr;
  }
  bool IsAttached() const override { return attached; }
  bool IsLocalHopAttached() const override { return false; }

  void Lose(mesh::MediaRelayClientLoss loss = mesh::MediaRelayClientLoss::TransportLost) {
    attached = loss == mesh::MediaRelayClientLoss::Replaced; // replaced: someone else holds it now
    for (auto& [token, observer] : std::map<uint64_t, std::function<void(mesh::MediaRelayClientLoss)>>(observers)) {
      (void)token;
      observer(loss);
    }
  }

  double rate = 0.0;
  std::atomic<bool> attached{false};
  bool hold_attach = false;
  std::function<void()> held;
  std::string attached_hop;
  std::string last_session;
  std::string last_auth;
  std::string last_quote_hop;
  mesh::MediaRelayQuoteRequest last_quote;
  std::vector<std::string> attach_hops;
  std::unordered_map<std::string, bool> failing_hops;
  std::unordered_map<std::string, mesh::MediaRelayVideoPolicy> video_policies;
  std::function<void(mesh::MediaDataFrame)> sink;
  std::vector<std::pair<uint32_t, uint16_t>> subscriptions;
  std::map<uint64_t, std::function<void(mesh::MediaRelayClientLoss)>> observers;
  uint64_t next_token = 1;
  int reader_starts = 0;
  int detaches = 0;
  std::mutex frames_mu;
  std::vector<mesh::MediaDataFrame> sent_frames;
};

inline std::vector<uint8_t> OpusFrame() {
  int err = 0;
  OpusEncoder* enc = opus_encoder_create(48000, 1, OPUS_APPLICATION_VOIP, &err);
  std::vector<int16_t> pcm(960, 0);
  std::vector<unsigned char> out(4000);
  const int n = opus_encode(enc, pcm.data(), 960, out.data(), static_cast<int>(out.size()));
  opus_encoder_destroy(enc);
  return {out.begin(), out.begin() + std::max(n, 0)};
}

/**
 * The workflow fixtures' owner: posts go onto the test's queue (as QueueOwnerExecutor's do), timers wait on a manual
 * clock. `RunFor` runs the queue, then each timer due within its span in due order (the clock moves to it), so a
 * fixture's drain fires a back-off of seconds but not a 30 s window (B010) unless the test moves the clock on.
 */
class ManualClockOwnerExecutor final : public pp::OwnerExecutor {
public:
  explicit ManualClockOwnerExecutor(std::deque<std::function<void()>>& queue) : queue_(queue) {}

  void Post(std::function<void()> task) override { queue_.push_back(std::move(task)); }
  void PostFront(std::function<void()> task) override { queue_.push_front(std::move(task)); }
  TimerId After(std::chrono::milliseconds delay, std::function<void()> task) override {
    const TimerId id = ++next_id_;
    const int64_t due = now_ms_ + delay.count();
    timers_.emplace(std::make_pair(due, id), std::move(task));
    due_.emplace(id, due);
    return id;
  }
  void Cancel(TimerId id) override {
    if (auto it = due_.find(id); it != due_.end()) {
      timers_.erase({it->second, id});
      due_.erase(it);
    }
  }
  bool IsCurrent() const override { return true; }
  void RunAndWait(const std::function<void()>& task) override { task(); }

  int64_t NowMs() const { return now_ms_; }
  /** The queue, then the timers due within `ms` (at most `max_steps` tasks); the clock stays at the last one fired. */
  void RunFor(int64_t ms, int max_steps = 1000) {
    const int64_t until = now_ms_ + ms;
    for (int steps = 0; steps < max_steps;) {
      if (!queue_.empty()) {
        auto task = std::move(queue_.front());
        queue_.pop_front();
        task();
        ++steps;
        continue;
      }
      if (timers_.empty() || timers_.begin()->first.first > until) {
        return;
      }
      auto it = timers_.begin();
      now_ms_ = it->first.first;
      auto task = std::move(it->second);
      due_.erase(it->first.second);
      timers_.erase(it);
      task();
      ++steps;
    }
  }
  /** `ms` of manual time: what falls due runs; the clock ends at now + `ms`. */
  void Advance(int64_t ms) {
    const int64_t until = now_ms_ + ms;
    RunFor(ms);
    now_ms_ = std::max(now_ms_, until);
  }

private:
  std::deque<std::function<void()>>& queue_;
  int64_t now_ms_ = 0;
  TimerId next_id_ = 0;
  std::map<std::pair<int64_t, TimerId>, std::function<void()>> timers_;
  std::unordered_map<TimerId, int64_t> due_;
};

} // namespace pp::core::test

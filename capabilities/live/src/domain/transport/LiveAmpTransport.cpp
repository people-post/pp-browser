#include "domain/transport/LiveAmpTransport.h"

#include <chrono>
#include <future>
#include <thread>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

using Clock = std::chrono::steady_clock;

} // namespace

LiveAmpTransport::LiveAmpTransport(pp::amp::MeshRuntime& runtime, const pp::adp::Clock& timer_clock, IoPump io_pump)
    : coordinator_(runtime, timer_clock), io_pump_(std::move(io_pump)) {}

LiveAmpTransport::~LiveAmpTransport() {
  alive_->store(false, std::memory_order_release);
  Stop();
}

void LiveAmpTransport::Start() {
  if (started_.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  coordinator_.Start();
}

void LiveAmpTransport::Stop() {
  if (!started_.exchange(false, std::memory_order_acq_rel)) {
    return;
  }
  coordinator_.Stop();
  std::lock_guard lock(mu_);
  active_leg_ = {};
  active_params_ = {};
}

void LiveAmpTransport::SetInboundHandler(LiveInboundHandler handler) {
  coordinator_.SetInboundHandler(
      [this, alive = alive_, handler = std::move(handler)](LivePairConnectParams params, LiveInboundAnswer answer) {
        {
          std::lock_guard lock(mu_);
          active_params_ = params;
        }
        if (!handler) {
          answer(std::move(params), {}); // no key: NACK
          return;
        }
        handler(std::move(params),
                [this, alive, answer = std::move(answer)](LivePairConnectParams answered, LivePairCallbacks cbs) {
                  if (alive->load(std::memory_order_acquire)) {
                    std::lock_guard lock(mu_);
                    active_params_ = answered; // leg id is assigned after the answer; refresh via PrimaryLinkId()
                  }
                  answer(std::move(answered), std::move(cbs));
                });
      });
}

void LiveAmpTransport::ClearInboundHandler() {
  coordinator_.ClearInboundHandler();
}

LiveLinkId LiveAmpTransport::ActiveLinkId() const {
  std::lock_guard lock(mu_);
  if (active_leg_ && coordinator_.IsLinkActive(active_leg_)) {
    return active_leg_;
  }
  return coordinator_.PrimaryLinkId();
}

bool LiveAmpTransport::IsActive() const {
  return coordinator_.IsActive();
}

LivePairConnectParams LiveAmpTransport::ActiveParams() const {
  {
    std::lock_guard lock(mu_);
    if (!active_params_.session_id.empty()) {
      return active_params_;
    }
  }
  return coordinator_.ActiveParams();
}

LivePairSessionPhase LiveAmpTransport::Phase() const {
  return coordinator_.Phase();
}

void LiveAmpTransport::MigrateTo(const LiveLinkKind kind, std::function<void(Roe<void>)> done) {
  const LiveLinkId leg = ActiveLinkId();
  if (!leg) {
    if (done) {
      done(Error("call-media migrate: no active leg"));
    }
    return;
  }
  coordinator_.MigrateLinkToKind(leg, kind, std::move(done));
}

void LiveAmpTransport::SetAutoMigrateToDirect(const bool allow) {
  coordinator_.SetAutoMigrateToDirect(allow);
}

LiveLinkKind LiveAmpTransport::StandbyLinkKind() const {
  const LiveLinkId leg = ActiveLinkId();
  return leg ? coordinator_.PathState(leg).standby_kind : LiveLinkKind::Unknown;
}

void LiveAmpTransport::AddStandby(const LiveLinkKind kind, std::function<void(Roe<void>)> done) {
  const LiveLinkId leg = ActiveLinkId();
  if (!leg) {
    if (done) {
      done(Error("call-media standby: no active leg"));
    }
    return;
  }
  coordinator_.AddStandbyLinkOfKind(leg, kind, std::move(done));
}

std::string LiveAmpTransport::ActiveRemotePeerId() const {
  return coordinator_.ActiveRemotePeerId();
}

LiveLinkCounters LiveAmpTransport::ActiveLinkCounters() const {
  return coordinator_.ActiveLinkCounters();
}

LiveLinkKind LiveAmpTransport::ActiveLinkKind() const {
  return coordinator_.ActiveLinkKind();
}

void LiveAmpTransport::Detach(const std::string& session_id) {
  coordinator_.DetachSession(session_id);
  ForgetSession(session_id);
}

void LiveAmpTransport::DetachUnlessActive(const std::string& session_id) {
  // The bundle's phase is read on the IO strand, where a peer's hello is admitted (LiveLinkCoordinator).
  coordinator_.DetachSessionUnlessActive(session_id);
}

void LiveAmpTransport::DetachAll() {
  coordinator_.DetachAll();
  std::lock_guard lock(mu_);
  active_leg_ = {};
}

void LiveAmpTransport::HangUp(const std::string& session_id) {
  coordinator_.HangUpSession(session_id);
  ForgetSession(session_id);
}

void LiveAmpTransport::ForgetSession(const std::string& session_id) {
  if (session_id.empty()) {
    return;
  }
  std::lock_guard lock(mu_);
  if (active_params_.session_id == session_id) { // else the transport has moved on: that call's leg stays
    active_leg_ = {};
  }
}

void LiveAmpTransport::ConnectAsync(const LivePairConnectParams& params, LivePairCallbacks callbacks,
                                    std::function<void(LiveTransportRoe)> on_done, int timeout_ms) {
  if (!started_.load(std::memory_order_acquire)) {
    if (on_done) {
      on_done(LiveTransportFailure::Of(LiveTransportErr::NotStarted, "amp call-media transport not started"));
    }
    return;
  }
  // Only a finished leg short-circuits. A same-call bundle still in hello / AwaitingMedia is joined
  // by StartLink (AdoptOutboundIntoExisting) and completes when it reaches MediaReady or fails —
  // reporting ok here made glare/loss half-handshakes look connected: InCall with no media, no
  // retry (hard-lab CGNAT stack, delay 80 ms + 1 % loss, 2026-09-24).
  if (Phase() == LivePairSessionPhase::MediaReady) {
    if (on_done) {
      on_done({});
    }
    return;
  }

  {
    std::lock_guard lock(mu_);
    active_params_ = params;
  }

  const LiveLinkId leg_id = coordinator_.StartLink(
      params, std::move(callbacks),
      [this, on_done = std::move(on_done)](LiveTransportRoe result) mutable {
        if (result) {
          std::lock_guard lock(mu_);
          active_leg_ = coordinator_.PrimaryLinkId();
        }
        if (on_done) {
          on_done(std::move(result));
        }
      },
      timeout_ms);
  {
    std::lock_guard lock(mu_);
    active_leg_ = leg_id;
  }
}

LiveTransportRoe LiveAmpTransport::Connect(const LivePairConnectParams& params, LivePairCallbacks callbacks,
                                           int timeout_ms) {
  auto result_promise = std::make_shared<std::promise<LiveTransportRoe>>();
  auto result_future = result_promise->get_future();
  auto settled = std::make_shared<std::atomic<bool>>(false);

  auto finish = [settled, result_promise](LiveTransportRoe value) {
    if (settled->exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    try {
      result_promise->set_value(std::move(value));
    } catch (const std::future_error&) {
    }
  };

  ConnectAsync(
      params, std::move(callbacks), [finish](LiveTransportRoe result) { finish(std::move(result)); }, timeout_ms);

  // Product MeshPump drives Amp. Harnesses without a pump may supply io_pump_ (Tick).
  const auto deadline = Clock::now() + std::chrono::milliseconds(std::max(timeout_ms, 1));
  while (Clock::now() < deadline) {
    if (result_future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
      break;
    }
    if (IsActive()) {
      finish(LiveTransportRoe());
      break;
    }
    if (io_pump_) {
      io_pump_();
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }

  if (result_future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
    if (!IsActive()) {
      Detach(params.session_id);
    }
    finish(LiveTransportFailure::Of(LiveTransportErr::Timeout, "amp call-media connect timed out"));
  }
  return result_future.get();
}

Roe<void> LiveAmpTransport::SendAudio(const std::vector<uint8_t>& opus_payload, const uint32_t seq,
                                      const uint8_t mark) {
  const LiveLinkId id = ActiveLinkId();
  if (!id) {
    return Error("amp call-media: no active leg");
  }
  return coordinator_.SendAudio(id, opus_payload, seq, mark);
}

Roe<void> LiveAmpTransport::SendMedia(const uint8_t channel, const std::vector<uint8_t>& payload, const uint32_t seq,
                                      const uint8_t mark, const uint64_t instance, const uint32_t capture_ts) {
  const LiveLinkId id = ActiveLinkId();
  if (!id) {
    return Error("amp call-media: no active leg");
  }
  return coordinator_.SendMedia(id, channel, payload, seq, mark, instance, capture_ts);
}

} // namespace pbr

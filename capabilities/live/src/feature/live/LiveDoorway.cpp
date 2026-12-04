#include "feature/live/LiveDoorway.h"

#include "common/runtime/AppRuntime.h"
#include "common/live/MediaSessionsOwner.h"

#include <chrono>
#include <type_traits>
#include <utility>
#include <variant>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

/** Inbound hello waits this long for the epoch key (offerer dials before the relay delivers it). */
constexpr int kKeyWaitMs = 8000;
/** Re-ask for the key this often while a hello is parked. */
constexpr int kKeyPollMs = 250;

} // namespace

LiveDoorway::LiveDoorway(ILiveTransport& transport, const pp::adp::Clock& clock)
    : transport_(transport), clock_(clock), key_wait_ms_(kKeyWaitMs) {
  redirectLogger("CallMediaDoorway");
}

LiveDoorway::~LiveDoorway() {
  shut_down_.store(true, std::memory_order_release);
  RejectPending("doorway gone");
  // Do not ClearInboundHandler here: a replacement may already have installed its own. Ours holds no
  // pointer to us — a late hello reaches a dropped outbox and is NACKed (the offerer retries).
}

void LiveDoorway::SetOutbox(OwnerOutbox<DoorwayEvent> outbox) {
  outbox_ = std::move(outbox);
  InstallHandler();
}

void LiveDoorway::SetPorts(LiveInboundPorts ports) {
  ports_ = std::move(ports);
  ports_set_ = true;
  InstallHandler();
}

void LiveDoorway::SetKeyWaitMsForTest(const int wait_ms) {
  key_wait_ms_ = wait_ms > 0 ? wait_ms : kKeyWaitMs;
}

void LiveDoorway::Handle(DoorwayEvent& event) {
  std::visit(
      [this](auto& e) {
        using E = std::decay_t<decltype(e)>;
        if constexpr (std::is_same_v<E, doorway_event::InboundHello>) {
          OnHello(std::move(e.hello));
        } else if constexpr (std::is_same_v<E, doorway_event::KeyAvailable>) {
          RecheckPending(/*ask_again=*/false);
        } else if constexpr (std::is_same_v<E, doorway_event::KeyPollTick>) {
          if (key_poll_timer_id_ == 0) {
            return; // cancelled since
          }
          key_poll_timer_id_ = 0;
          RecheckPending(/*ask_again=*/true);
          ArmKeyPoll();
        } else {
          static_assert(!sizeof(E), "handle every DoorwayEvent");
        }
      },
      event);
}

void LiveDoorway::Shutdown() {
  shut_down_.store(true, std::memory_order_release);
  RejectPending("shutting down");
  if (installed_) {
    transport_.ClearInboundHandler();
    installed_ = false;
  }
}

void LiveDoorway::InstallHandler() {
  if (!ports_set_ || !outbox_.IsBound() || shut_down_.load(std::memory_order_acquire)) {
    return; // both ports and the outbox are needed; the later of the two installs
  }
  // Called on the transport's IO hop: hand the hello over as an event and return. The handler holds
  // only the outbox — never this doorway.
  transport_.SetInboundHandler([outbox = outbox_](LivePairConnectParams params, LiveInboundAnswer answer) {
    outbox.Emit(doorway_event::InboundHello{std::make_shared<LiveInboundReply>(std::move(params), std::move(answer))});
  });
  installed_ = true;
}

void LiveDoorway::NotifyKeyAvailable() {
  outbox_.Emit(doorway_event::KeyAvailable{});
}

void LiveDoorway::OnHello(std::shared_ptr<LiveInboundReply> hello) {
  PP_ASSERT_ON_OWNER(kMediaSessionsOwner);
  LivePairConnectParams& params = hello->Params();
  log().info << "Inbound hello call_id=" << params.session_id << " epoch=" << params.media_epoch
             << " peer=" << (params.peer_key.empty() ? "(empty)" : params.peer_key);
  if (shut_down_.load(std::memory_order_acquire) || !ports_.session_open || !ports_.session_open(params.session_id)) {
    log().warning << "Inbound rejected: no open session call_id=" << params.session_id;
    hello->Reject();
    return;
  }
  if (TryLoadKey(params)) {
    Accept(*hello);
    return;
  }
  if (ports_.request_key) {
    ports_.request_key(params.session_id);
  }
  pending_.push_back(PendingHello{std::move(hello), clock_.NowMs() + key_wait_ms_});
  ArmKeyPoll();
}

bool LiveDoorway::TryLoadKey(LivePairConnectParams& params) const {
  if (!ports_.load_key) {
    return false;
  }
  if (auto key = ports_.load_key(params.session_id, params.media_epoch)) {
    params.media_key = std::move(*key);
    params.frame_context = ports_.frame_context ? ports_.frame_context(params.session_id) : std::string();
    return true;
  }
  return false;
}

void LiveDoorway::Accept(LiveInboundReply& reply) {
  LivePairCallbacks cbs;
  if (ports_.on_accepted) {
    const LivePairConnectParams& params = reply.Params();
    LiveInboundHello hello;
    hello.session_id = params.session_id;
    hello.media_epoch = params.media_epoch;
    hello.peer_id = params.peer_key;
    cbs = ports_.on_accepted(hello);
  }
  reply.Accept(std::move(cbs));
}

void LiveDoorway::RecheckPending(const bool ask_again) {
  PP_ASSERT_ON_OWNER(kMediaSessionsOwner);
  const int64_t now = clock_.NowMs();
  std::vector<PendingHello> still;
  auto parked = std::move(pending_);
  pending_.clear();
  for (auto& hello : parked) {
    LivePairConnectParams& params = hello.reply->Params();
    if (!ports_.session_open || !ports_.session_open(params.session_id)) {
      hello.reply->Reject(); // ended while parked
      continue;
    }
    if (TryLoadKey(params)) {
      Accept(*hello.reply);
      continue;
    }
    if (now >= hello.deadline_ms) {
      // No key in time: the transport NACKs the hello; the offerer retries.
      log().info << "Inbound rejected: media key not ready call_id=" << params.session_id;
      hello.reply->Reject();
      continue;
    }
    if (ask_again && ports_.request_key) {
      ports_.request_key(params.session_id);
    }
    still.push_back(std::move(hello));
  }
  // Appended, not assigned: an answer runs inline and could, in principle, park another hello.
  for (auto& hello : still) {
    pending_.push_back(std::move(hello));
  }
}

void LiveDoorway::ArmKeyPoll() {
  if (key_poll_timer_id_ != 0 || pending_.empty()) {
    return;
  }
  key_poll_timer_id_ = outbox_.After(std::chrono::milliseconds(kKeyPollMs), doorway_event::KeyPollTick{});
}

void LiveDoorway::RejectPending(const char* why) {
  outbox_.Cancel(key_poll_timer_id_);
  auto parked = std::move(pending_);
  pending_.clear();
  for (auto& hello : parked) {
    log().info << "Inbound rejected (" << why << ") call_id=" << hello.reply->Params().session_id;
    hello.reply->Reject();
  }
}

} // namespace pbr

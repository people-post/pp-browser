#include "feature/live/LiveFrameChannel.h"

#include "mesh/l4/shared/MediaFrame.h"
#include "mesh/types/MediaChannel.h"

#include <utility>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

LiveFrameChannel::LiveFrameChannel(std::string session_id, std::string frame_context,
                                   std::shared_ptr<LiveEngineHandle> engine, std::shared_ptr<LiveSendPort> send,
                                   const pp::adp::Clock& clock)
    : session_id_(std::move(session_id)),
      frame_context_(std::move(frame_context)),
      engine_(std::move(engine)),
      clock_(clock),
      send_(std::move(send)) {
  redirectLogger("LiveFrameChannel");
  std::lock_guard lock(owner_mu_);
  PublishLocked();
}

std::shared_ptr<const LivePathView> LiveFrameChannel::View() const {
  std::lock_guard lock(view_mu_);
  return view_;
}

void LiveFrameChannel::PublishLocked() {
  auto view = std::make_shared<LivePathView>();
  view->keys = keys_;
  view->wanted = wanted_;
  view->local_stream_id = local_stream_id_.load();
  view->frame_context = frame_context_;
  view->send = send_;
  std::shared_ptr<const LivePathView> published = std::move(view);
  std::lock_guard lock(view_mu_);
  view_.swap(published); // the one replaced goes once the last frame reading it is done
}

void LiveFrameChannel::SetSendPort(std::shared_ptr<LiveSendPort> port) {
  std::lock_guard lock(owner_mu_);
  send_ = std::move(port);
  PublishLocked();
}

void LiveFrameChannel::MakeLive(std::shared_ptr<LiveKeyRing> keys) {
  std::lock_guard lock(owner_mu_);
  keys_ = std::move(keys);
  PublishLocked();
}

bool LiveFrameChannel::HasLiveKeys() const {
  std::lock_guard lock(owner_mu_);
  return keys_ != nullptr;
}

void LiveFrameChannel::InstallKey(const uint32_t epoch, const ByteVector& key, const std::vector<uint32_t>& hold_for) {
  std::shared_ptr<LiveKeyRing> live;
  {
    std::lock_guard lock(owner_mu_);
    live = keys_;
  }
  if (live) {
    live->Install(epoch, key, clock_.NowMs(), hold_for);
  }
}

std::function<void(mesh::MediaDataFrame)> LiveFrameChannel::MakeFrameSink(std::shared_ptr<LiveKeyRing> keys,
                                                                          std::shared_ptr<std::atomic<bool>> ready) {
  return [self = shared_from_this(), ready = std::move(ready), keys = std::move(keys)](mesh::MediaDataFrame frame) {
    if (!ready->load(std::memory_order_acquire)) {
      return;
    }
    MediaPacket pkt;
    pkt.stream_id = frame.stream_id;
    pkt.channel_id = frame.channel_id;
    pkt.seq = frame.seq;
    pkt.mark = frame.mark;
    pkt.instance = frame.instance;
    pkt.capture_ts = frame.capture_ts;
    const int64_t now = self->clock_.NowMs();
    // The newest epoch first; the previous one while the others switch to it. No key: nothing opens it (B003: never
    // taken in clear).
    const std::vector<LiveKeyRing::Key> open_with = keys->ForOpen(now);
    Roe<std::vector<uint8_t>> plain = Error("no key opened the frame");
    for (const LiveKeyRing::Key& key : open_with) {
      plain = mesh::OpenMediaFrame(key.key, self->frame_context_, key.epoch, frame);
      if (plain) {
        keys->NoteOpened(frame.stream_id, key.epoch, now); // its sender holds this key (a rotation's hold, V068)
        break;
      }
    }
    if (!plain) {
      // The others seal with a key this device lacks (V067: the key moved on without us, or is still on its way).
      self->last_unopened_ms_.store(now, std::memory_order_relaxed);
      self->unopened_frames_.fetch_add(1, std::memory_order_relaxed);
      static std::atomic<int> decrypt_fail_log{0};
      const int n = decrypt_fail_log.fetch_add(1, std::memory_order_relaxed);
      if (n < 8 || (n % 100) == 0) {
        self->log().warning << "frame did not open stream=" << frame.stream_id << " ch=" << frame.channel_id
                            << " bytes=" << frame.payload.size() << " n=" << n << " err=" << plain.error().message
                            << " session=" << self->session_id_;
      }
      return;
    }
    if (!self->AdmitFrame(frame)) {
      return;
    }
    pkt.payload = std::move(*plain);
    (void)self->engine_->Deliver(pkt);
  };
}

MediaPacketSendFn LiveFrameChannel::MakeSendFn() {
  return [self = shared_from_this(), pub = LocalStreamId(),
          guard = std::make_shared<mesh::MediaFrameSendGuard>()](const MediaPacket& pkt) {
    const std::shared_ptr<const LivePathView> view = self->View(); // once per frame
    if (!view->send || !view->send->IsOpen()) {
      self->engine_->NoteOutboundDrop(); // no transport now (the relay deps changed, #890): a counted drop (#912)
      return;
    }
    mesh::MediaDataFrame frame;
    frame.stream_id = pub;
    frame.channel_id = pkt.channel_id;
    frame.channel_type = mesh::MediaChannelTypeFor(pkt.channel_id);
    frame.seq = pkt.seq;
    frame.mark = pkt.mark;
    frame.instance = pkt.instance;
    frame.capture_ts = pkt.capture_ts;
    if (!view->keys) {
      self->engine_->NoteOutboundDrop();
      return;
    }
    const LiveKeyRing::Key key = view->keys->Current(self->clock_.NowMs()); // V003 / V068: the newest the others hold
    // No key: dropped (B003: never sent in clear). Never the same (channel, seq) twice under one instance and epoch:
    // it would repeat a nonce (A029 H2).
    if (key.key.empty() || !guard->Admit(pkt.instance, key.epoch, static_cast<uint8_t>(pkt.channel_id), pkt.seq) ||
        !mesh::SealMediaFrame(key.key, view->frame_context, key.epoch, frame, pkt.payload)) {
      self->engine_->NoteOutboundDrop();
      return;
    }
    if (!view->send->Send(frame)) {
      self->engine_->NoteOutboundDrop(); // refused, or the port closed since this frame loaded the view
    }
  };
}

void LiveFrameChannel::SetLocalStreamId(const uint32_t id) {
  std::lock_guard lock(owner_mu_);
  local_stream_id_.store(id);
  PublishLocked();
}

void LiveFrameChannel::AddRemoteStream(const uint32_t id) {
  std::lock_guard lock(owner_mu_);
  wanted_.insert(id);
  PublishLocked();
}

void LiveFrameChannel::DropRemoteStream(const uint32_t id) {
  {
    std::lock_guard lock(owner_mu_);
    wanted_.erase(id);
    video_refresh_sent_.erase(id);
    PublishLocked();
  }
  // After the view without it: a frame admitted under the lock below sees that view, so nothing of `id` comes back.
  std::lock_guard lock(fresh_mu_);
  freshness_.Forget(id);
  last_fresh_ms_.erase(id);
}

int64_t LiveFrameChannel::LastFreshFrameMs(const uint32_t id) const {
  std::lock_guard lock(fresh_mu_);
  const auto it = last_fresh_ms_.find(id);
  return it != last_fresh_ms_.end() ? it->second : 0;
}

bool LiveFrameChannel::AdmitFrame(const mesh::MediaDataFrame& frame) {
  std::lock_guard lock(fresh_mu_);
  if (!View()->wanted.contains(frame.stream_id)) {
    return false; // its publisher left (or we never asked for it): nothing of it reaches the engine
  }
  // Only a frame sealed under the session's key says its sender is alive, and only a newer one: the relay could repeat.
  if (freshness_.Advances(frame.stream_id, frame.channel_id, frame.instance, frame.seq)) {
    last_fresh_ms_[frame.stream_id] = clock_.NowMs();
  }
  return true;
}

std::vector<uint32_t> LiveFrameChannel::RemoteStreams() const {
  std::lock_guard lock(owner_mu_);
  return {wanted_.begin(), wanted_.end()};
}

size_t LiveFrameChannel::RemoteStreamCount() const {
  std::lock_guard lock(owner_mu_);
  return wanted_.size();
}

bool LiveFrameChannel::FirstVideoRefresh(const uint32_t stream_id) {
  std::lock_guard lock(owner_mu_);
  return video_refresh_sent_.insert(stream_id).second;
}

void LiveFrameChannel::ResetStreams() {
  {
    std::lock_guard lock(owner_mu_);
    local_stream_id_.store(0);
    wanted_.clear();
    PublishLocked();
  }
  std::lock_guard lock(fresh_mu_);
  freshness_.Clear();
  last_fresh_ms_.clear();
  last_unopened_ms_.store(0, std::memory_order_relaxed);
  unopened_frames_.store(0, std::memory_order_relaxed);
}

} // namespace pbr

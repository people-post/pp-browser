#include "feature/live/testing/SimRelay.h"

#include <algorithm>
#include <utility>

namespace pbr::live_testing {
namespace {

using mesh::MediaRelayErr;
using mesh::MediaRelayFailure;

/** A request's answer runs once: its reply or its timeout, whichever comes first. */
template <typename Result>
struct Once {
  std::function<void(Result)> done;
  bool fired = false;
  void Fire(Result result) {
    if (!fired && done) {
      fired = true;
      done(std::move(result));
    }
  }
};

} // namespace

// --- SimRelay ---------------------------------------------------------------------------------------------------

SimRelay::SimRelay(SimNet& net, SimRelaySpec spec) : net_(net), spec_(std::move(spec)) {}

SimRelay::~SimRelay() {
  for (auto& [peer, seat] : seats_) {
    (void)peer;
    seat.client = nullptr;
  }
}

void SimRelay::Note(const std::string& what) {
  net_.Sim().Note(spec_.endpoint, what);
}

void SimRelay::RefuseQuotes(MediaRelayErr code, std::string why) {
  refuse_ = true;
  refuse_code_ = code;
  refuse_why_ = std::move(why);
}

void SimRelay::AnswerQuotes() {
  refuse_ = false;
}

mesh::MediaRelayRoe<mesh::MediaRelayQuote> SimRelay::OnQuote(const std::string& from,
                                                             const mesh::MediaRelayQuoteRequest& request) {
  if (refuse_) {
    Note("quote refused " + from);
    return MediaRelayFailure::Of(refuse_code_, refuse_why_);
  }
  mesh::MediaRelayQuote quote;
  quote.ok = true;
  quote.quote_id = "q" + std::to_string(++quotes_);
  quote.a_up_bps = spec_.a_up_bps;
  quote.a_down_bps = request.want_down_bps;
  quote.rate = spec_.rate;
  quote.pricing_mode = spec_.rate > 0 ? "paid" : "volunteer";
  quote.video_levels = request.video_levels;
  quotes_open_.insert(quote.quote_id);
  Note("quote " + quote.quote_id + " " + from);
  return quote;
}

mesh::MediaRelayRoe<mesh::MediaRelayAttachResult> SimRelay::OnAttach(SimRelayClient& client,
                                                                     const std::string& quote_id,
                                                                     const std::string& session_id) {
  const std::string peer = client.net_.PeerIdOf(client.Name());
  if (quotes_open_.count(quote_id) == 0) {
    Note("attach refused (unknown quote) " + client.Name());
    return MediaRelayFailure::Of(MediaRelayErr::UnknownQuote, "unknown quote");
  }
  size_t seated = 0;
  for (const auto& [other, seat] : seats_) {
    seated += (other != peer && seat.session_id == session_id) ? 1 : 0;
  }
  if (full_ || seated >= spec_.max_seats) {
    Note("attach refused (full) " + client.Name());
    return MediaRelayFailure::Of(MediaRelayErr::HopBusy, "media relay full");
  }
  quotes_open_.erase(quote_id);
  seats_[peer] = Seat{&client, session_id, {}};
  seat_order_.erase(std::remove(seat_order_.begin(), seat_order_.end(), peer), seat_order_.end());
  seat_order_.push_back(peer);
  Note("seat " + client.Name() + " " + session_id);
  mesh::MediaRelayAttachResult result;
  result.ok = true;
  result.session_token = "sim:" + session_id + ":" + client.Name();
  return result;
}

bool SimRelay::Subscribed(const std::string& client_peer_id, const uint32_t stream_id,
                          const uint16_t channel_id) const {
  const auto it = seats_.find(client_peer_id);
  return it != seats_.end() && it->second.subscriptions.contains({stream_id, channel_id});
}

void SimRelay::OnSubscribe(const std::string& from, uint32_t stream_id, uint16_t channel_id, bool subscribe) {
  auto it = seats_.find(from);
  if (it == seats_.end()) {
    return;
  }
  if (subscribe) {
    it->second.subscriptions.insert({stream_id, channel_id});
  } else {
    it->second.subscriptions.erase({stream_id, channel_id});
  }
}

void SimRelay::OnFrame(const std::string& from, const mesh::MediaDataFrame& frame) {
  auto sender = seats_.find(from);
  if (gone_ || sender == seats_.end()) {
    ++dropped_;
    return;
  }
  const std::string session_id = sender->second.session_id;
  bool wanted = false;
  for (const std::string& peer : seat_order_) {
    if (peer == from) {
      continue;
    }
    const Seat& seat = seats_.at(peer);
    if (!seat.client || seat.session_id != session_id ||
        seat.subscriptions.count({frame.stream_id, frame.channel_id}) == 0) {
      continue;
    }
    wanted = true;
    ++forwarded_;
    SimRelayClient* client = seat.client;
    std::weak_ptr<bool> alive = client->alive_;
    const uint64_t session = client->session_;
    net_.Send(spec_.endpoint, client->Name(), SimPathKind::Direct, /*reliable=*/false,
              [alive, client, session, frame]() {
                if (alive.lock()) {
                  client->OnFrameArrived(session, frame);
                }
              });
  }
  if (!wanted) {
    ++dropped_;
  }
}

void SimRelay::OnDetach(const std::string& from) {
  seats_.erase(from);
  seat_order_.erase(std::remove(seat_order_.begin(), seat_order_.end(), from), seat_order_.end());
}

void SimRelay::Forget(SimRelayClient& client) {
  OnDetach(client.net_.PeerIdOf(client.Name()));
}

void SimRelay::DropSession(const std::string& client_peer_id) {
  auto it = seats_.find(client_peer_id);
  if (it == seats_.end()) {
    return;
  }
  SimRelayClient* client = it->second.client;
  OnDetach(client_peer_id);
  if (!client) {
    return;
  }
  Note("drop session " + client->Name());
  std::weak_ptr<bool> alive = client->alive_;
  net_.Sim().Step(net_.DelayMs(spec_.endpoint, client->Name()), [alive, client]() {
    if (alive.lock()) {
      client->Lose(mesh::MediaRelayClientLoss::TransportLost);
    }
  });
}

void SimRelay::Gone() {
  gone_ = true;
  Note("gone");
  const std::vector<std::string> seated = seat_order_;
  for (const std::string& peer : seated) {
    auto it = seats_.find(peer);
    SimRelayClient* client = it == seats_.end() ? nullptr : it->second.client;
    OnDetach(peer);
    if (client) {
      std::weak_ptr<bool> alive = client->alive_;
      net_.Sim().Step(0, [alive, client]() {
        if (alive.lock()) {
          client->Lose(mesh::MediaRelayClientLoss::TransportLost);
        }
      });
    }
  }
}

void SimRelay::Back() {
  gone_ = false;
  Note("back");
}

std::vector<std::string> SimRelay::SeatsOf(const std::string& session_id) const {
  std::vector<std::string> out;
  for (const std::string& peer : seat_order_) {
    if (seats_.at(peer).session_id == session_id) {
      out.push_back(peer);
    }
  }
  return out;
}

// --- SimRelayClient ----------------------------------------------------------------------------------------------

SimRelayClient::SimRelayClient(SimNet& net, SimRelays& relays, std::string name)
    : net_(net), relays_(relays), name_(std::move(name)) {}

SimRelayClient::~SimRelayClient() {
  alive_.reset();
  if (path_watch_ != 0) {
    net_.Unwatch(path_watch_);
  }
  if (SimRelay* relay = relays_.Find(attached_relay_)) {
    relay->Forget(*this);
  }
}

void SimRelayClient::Note(const std::string& what) {
  net_.Sim().Note(name_, what);
}

bool SimRelayClient::PathTo(const SimRelay& relay) const {
  return net_.LinkUp(name_, relay.Endpoint());
}

void SimRelayClient::WatchPathTo(const SimRelay& relay) {
  if (path_watch_ != 0) {
    net_.Unwatch(path_watch_);
  }
  path_watch_ = net_.Watch(name_, relay.Endpoint(), [this](SimPathKind kind, SimPathChange change) {
    if (kind != SimPathKind::Direct || change == SimPathChange::Up || change == SimPathChange::Associated ||
        !attached_) {
      return;
    }
    if (SimRelay* relay = relays_.Find(attached_relay_)) {
      relay->OnDetach(net_.PeerIdOf(name_));
    }
    Lose(mesh::MediaRelayClientLoss::TransportLost);
  });
}

mesh::MediaRelayRoe<mesh::MediaRelayQuote> SimRelayClient::RequestQuote(const std::string& hop_peer_key,
                                                                        const mesh::MediaRelayQuoteRequest& request,
                                                                        int /*timeout_ms*/) {
  ++quote_calls_;
  SimRelay* relay = relays_.Find(hop_peer_key);
  if (!relay || relay->gone_ || !PathTo(*relay)) {
    return MediaRelayFailure::Of(MediaRelayErr::Timeout, "sim: no answer from " + hop_peer_key);
  }
  return relay->OnQuote(name_, request);
}

void SimRelayClient::RequestQuoteAsync(const std::string& hop_peer_key, const mesh::MediaRelayQuoteRequest& request,
                                       std::function<void(mesh::MediaRelayRoe<mesh::MediaRelayQuote>)> on_done,
                                       int timeout_ms) {
  ++quote_calls_;
  using Result = mesh::MediaRelayRoe<mesh::MediaRelayQuote>;
  auto once = std::make_shared<Once<Result>>();
  once->done = std::move(on_done);
  std::weak_ptr<bool> alive = alive_;
  net_.Sim().Step(timeout_ms, [alive, once, hop_peer_key]() {
    if (alive.lock()) {
      once->Fire(MediaRelayFailure::Of(MediaRelayErr::Timeout, "sim: quote timed out at " + hop_peer_key));
    }
  });
  SimRelay* relay = relays_.Find(hop_peer_key);
  if (!relay) {
    return; // nobody answers
  }
  net_.Send(name_, relay->Endpoint(), SimPathKind::Direct, /*reliable=*/true, [this, alive, once, relay, request]() {
    if (relay->gone_ || !alive.lock()) {
      return;
    }
    Result answer = relay->OnQuote(name_, request);
    net_.Send(relay->Endpoint(), name_, SimPathKind::Direct, /*reliable=*/true, [alive, once, answer]() {
      if (alive.lock()) {
        once->Fire(answer);
      }
    });
  });
}

mesh::MediaRelayRoe<mesh::MediaRelayAttachResult> SimRelayClient::AcceptAndAttach(
    const std::string& hop_peer_key, const std::string& quote_id, const std::string& session_id,
    const std::string& /*auth_stub*/, std::function<void(mesh::MediaDataFrame)> on_frame, int /*timeout_ms*/) {
  ++attach_calls_;
  SimRelay* relay = relays_.Find(hop_peer_key);
  if (!relay || relay->gone_ || !PathTo(*relay)) {
    return MediaRelayFailure::Of(MediaRelayErr::Timeout, "sim: no answer from " + hop_peer_key);
  }
  auto result = relay->OnAttach(*this, quote_id, session_id);
  if (result) {
    Commit(*relay, hop_peer_key, session_id, std::move(on_frame));
  }
  return result;
}

void SimRelayClient::AcceptAndAttachAsync(
    const std::string& hop_peer_key, const std::string& quote_id, const std::string& session_id,
    const std::string& /*auth_stub*/, std::function<void(mesh::MediaDataFrame)> on_frame,
    std::function<void(mesh::MediaRelayRoe<mesh::MediaRelayAttachResult>)> on_done, int timeout_ms) {
  ++attach_calls_;
  using Result = mesh::MediaRelayRoe<mesh::MediaRelayAttachResult>;
  auto once = std::make_shared<Once<Result>>();
  once->done = std::move(on_done);
  std::weak_ptr<bool> alive = alive_;
  net_.Sim().Step(timeout_ms, [alive, once, hop_peer_key]() {
    if (alive.lock()) {
      once->Fire(MediaRelayFailure::Of(MediaRelayErr::Timeout, "sim: attach timed out at " + hop_peer_key));
    }
  });
  SimRelay* relay = relays_.Find(hop_peer_key);
  if (!relay) {
    return;
  }
  net_.Send(name_, relay->Endpoint(), SimPathKind::Direct, /*reliable=*/true,
            [this, alive, once, relay, hop_peer_key, quote_id, session_id, on_frame = std::move(on_frame)]() mutable {
              if (relay->gone_ || !alive.lock()) {
                return;
              }
              Result answer = relay->OnAttach(*this, quote_id, session_id);
              net_.Send(relay->Endpoint(), name_, SimPathKind::Direct, /*reliable=*/true,
                        [this, alive, once, relay, hop_peer_key, session_id, answer,
                         on_frame = std::move(on_frame)]() mutable {
                          if (!alive.lock() || once->fired) {
                            return;
                          }
                          if (answer) {
                            Commit(*relay, hop_peer_key, session_id, std::move(on_frame));
                          }
                          once->Fire(answer);
                        });
            });
}

void SimRelayClient::Commit(SimRelay& relay, const std::string& hop_peer_key, const std::string& session_id,
                            std::function<void(mesh::MediaDataFrame)> on_frame) {
  if (attached_) {
    if (SimRelay* old = relays_.Find(attached_relay_); old && old != &relay) {
      old->OnDetach(net_.PeerIdOf(name_));
    }
    Lose(mesh::MediaRelayClientLoss::Replaced);
  }
  attached_ = true;
  reader_started_ = false;
  attached_relay_ = hop_peer_key;
  session_id_ = session_id;
  ++session_;
  on_frame_ = std::move(on_frame);
  WatchPathTo(relay);
  Note("attached " + relay.Endpoint() + " " + session_id);
}

void SimRelayClient::StartClientFrameReader() {
  ++reader_starts_;
  reader_started_ = attached_;
}

uint64_t SimRelayClient::AddClientTransportLostObserver(std::function<void(mesh::MediaRelayClientLoss)> observer) {
  const uint64_t token = ++next_observer_;
  observers_[token] = std::move(observer);
  return token;
}

void SimRelayClient::RemoveClientTransportLostObserver(uint64_t token) {
  observers_.erase(token);
}

mesh::MediaRelayRoe<mesh::MediaRelayAttachResult> SimRelayClient::AttachAsLocalHop(
    const std::string& /*session_id*/, std::function<void(mesh::MediaDataFrame)> /*on_frame*/) {
  return MediaRelayFailure::Of(MediaRelayErr::Generic, "sim: this device as the hop is not modelled");
}

mesh::MediaRelayRoe<void> SimRelayClient::Subscribe(uint32_t stream_id, uint16_t channel_id) {
  SimRelay* relay = attached_ ? relays_.Find(attached_relay_) : nullptr;
  if (!relay) {
    return MediaRelayFailure::Of(MediaRelayErr::NotAttached, "sim: not attached");
  }
  const std::string peer = net_.PeerIdOf(name_);
  net_.Send(name_, relay->Endpoint(), SimPathKind::Direct, /*reliable=*/true,
            [relay, peer, stream_id, channel_id]() { relay->OnSubscribe(peer, stream_id, channel_id, true); });
  return {};
}

mesh::MediaRelayRoe<void> SimRelayClient::Unsubscribe(uint32_t stream_id, uint16_t channel_id) {
  SimRelay* relay = attached_ ? relays_.Find(attached_relay_) : nullptr;
  if (!relay) {
    return {};
  }
  const std::string peer = net_.PeerIdOf(name_);
  net_.Send(name_, relay->Endpoint(), SimPathKind::Direct, /*reliable=*/true,
            [relay, peer, stream_id, channel_id]() { relay->OnSubscribe(peer, stream_id, channel_id, false); });
  return {};
}

mesh::MediaRelayRoe<void> SimRelayClient::SendFrame(const mesh::MediaDataFrame& frame) {
  if (!net_.Sim().OnDriver()) {
    untimed_sends_.fetch_add(1);
    return {};
  }
  SimRelay* relay = attached_ ? relays_.Find(attached_relay_) : nullptr;
  if (!relay) {
    return MediaRelayFailure::Of(MediaRelayErr::NotAttached, "sim: not attached");
  }
  const std::string peer = net_.PeerIdOf(name_);
  net_.Send(name_, relay->Endpoint(), SimPathKind::Direct, /*reliable=*/false,
            [relay, peer, frame]() { relay->OnFrame(peer, frame); });
  return {};
}

void SimRelayClient::Detach() {
  if (!attached_) {
    return;
  }
  if (SimRelay* relay = relays_.Find(attached_relay_)) {
    relay->OnDetach(net_.PeerIdOf(name_));
  }
  Note("detach");
  attached_ = false;
  reader_started_ = false;
  ++session_;
  // Observers hear it on the mesh's I/O, after this returns (a notice already queued may still arrive after Remove).
  std::weak_ptr<bool> alive = alive_;
  net_.Sim().Step(0, [this, alive]() {
    if (!alive.lock()) {
      return;
    }
    const auto observers = observers_;
    for (const auto& [token, observer] : observers) {
      (void)token;
      observer(mesh::MediaRelayClientLoss::Detached);
    }
  });
}

void SimRelayClient::Lose(mesh::MediaRelayClientLoss loss) {
  if (loss != mesh::MediaRelayClientLoss::Replaced) {
    if (!attached_) {
      return;
    }
    attached_ = false;
    reader_started_ = false;
    ++session_;
  }
  Note(loss == mesh::MediaRelayClientLoss::Replaced ? "session replaced" : "session lost");
  const auto observers = observers_;
  for (const auto& [token, observer] : observers) {
    (void)token;
    observer(loss);
  }
}

void SimRelayClient::OnFrameArrived(uint64_t session, const mesh::MediaDataFrame& frame) {
  if (session != session_ || !attached_ || !reader_started_) {
    return;
  }
  Note("frame-in stream=" + std::to_string(frame.stream_id) + " seq=" + std::to_string(frame.seq));
  if (tap_) {
    tap_(frame);
  }
  if (on_frame_) {
    on_frame_(frame);
  }
}

} // namespace pbr::live_testing

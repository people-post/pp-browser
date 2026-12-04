#pragma once

#include "feature/live/testing/SimNet.h"
#include "mesh/l4/media_relay/client/IMediaRelayClient.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr::live_testing {

class SimRelayClient;

/** A relay as the simulation runs it: what it answers and how big it is. */
struct SimRelaySpec {
  /** Its endpoint in the SimNet (added there by the test, with the relay's PeerId). */
  std::string endpoint;
  /** Seats per session (the relay is "full" past it: attaches are refused busy). */
  size_t max_seats = 8;
  /** The quote's rate (0: volunteer) and the uplink it grants. */
  double rate = 0.0;
  int64_t a_up_bps = 64'000;
};

/**
 * A `media_relay` in the simulation (S2): quotes, accepts or refuses, seats clients in a session, and forwards each
 * frame by its stream id to every other seat of the session that subscribed to it. It can refuse quotes, be full, drop
 * one client's session (the client hears TransportLost) or go away altogether (every session lost, later requests
 * unanswered). It never opens a frame: what it forwards is what the publisher sealed.
 *
 * Control (quote, attach, subscribe) travels reliably on the client's path to it; frames are datagrams and take the
 * path's loss and reorder both ways.
 */
class SimRelay {
public:
  SimRelay(SimNet& net, SimRelaySpec spec);
  ~SimRelay();
  SimRelay(const SimRelay&) = delete;
  SimRelay& operator=(const SimRelay&) = delete;

  const std::string& Endpoint() const { return spec_.endpoint; }
  std::string PeerId() const { return net_.PeerIdOf(spec_.endpoint); }

  // --- What it does next ------------------------------------------------------------------------------
  /** Quotes are refused with `code` from now (HopRefused: scope; HopBusy: load). */
  void RefuseQuotes(mesh::MediaRelayErr code = mesh::MediaRelayErr::HopRefused, std::string why = "refused");
  void AnswerQuotes();
  /** Every attach is refused busy, whatever the seats (a relay that says it is full). */
  void SetFull(bool full) { full_ = full; }
  void SetMaxSeats(size_t max_seats) { spec_.max_seats = max_seats; }
  /** `client_peer_id`'s session ends at the relay; its client hears TransportLost. */
  void DropSession(const std::string& client_peer_id);
  /** The relay goes away: every session ends (TransportLost) and nothing is answered until `Back()`. */
  void Gone();
  void Back();

  // --- What it holds --------------------------------------------------------------------------------
  /** Seated client PeerIds in `session_id`, in seat order. */
  std::vector<std::string> SeatsOf(const std::string& session_id) const;
  /** `client_peer_id`'s seat takes `stream_id`'s `channel_id` (it subscribed to it). */
  bool Subscribed(const std::string& client_peer_id, uint32_t stream_id, uint16_t channel_id) const;
  uint64_t FramesForwarded() const { return forwarded_; }
  /** Frames that reached it from a client without a seat, or for a stream nobody wanted. */
  uint64_t FramesDropped() const { return dropped_; }

private:
  friend class SimRelayClient;
  struct Seat {
    SimRelayClient* client = nullptr;
    std::string session_id;
    std::set<std::pair<uint32_t, uint16_t>> subscriptions;
  };

  // Reached by its clients (on arrival at the relay, through the SimNet).
  mesh::MediaRelayRoe<mesh::MediaRelayQuote> OnQuote(const std::string& from, const mesh::MediaRelayQuoteRequest& req);
  mesh::MediaRelayRoe<mesh::MediaRelayAttachResult> OnAttach(SimRelayClient& client, const std::string& quote_id,
                                                             const std::string& session_id);
  void OnSubscribe(const std::string& from, uint32_t stream_id, uint16_t channel_id, bool subscribe);
  void OnFrame(const std::string& from, const mesh::MediaDataFrame& frame);
  void OnDetach(const std::string& from);
  /** The client is going: it is no seat any more, and never called again. */
  void Forget(SimRelayClient& client);
  void Note(const std::string& what);

  SimNet& net_;
  SimRelaySpec spec_;
  bool gone_ = false;
  bool full_ = false;
  bool refuse_ = false;
  mesh::MediaRelayErr refuse_code_ = mesh::MediaRelayErr::HopRefused;
  std::string refuse_why_;
  int quotes_ = 0;
  std::set<std::string> quotes_open_;
  /** Seats by client PeerId. */
  std::map<std::string, Seat> seats_;
  std::vector<std::string> seat_order_;
  uint64_t forwarded_ = 0;
  uint64_t dropped_ = 0;
};

/** Where a client finds the relay a hop PeerId names. */
class SimRelays {
public:
  void Add(SimRelay& relay) { relays_[relay.PeerId()] = &relay; }
  void Remove(SimRelay& relay) { relays_.erase(relay.PeerId()); }
  SimRelay* Find(const std::string& hop_peer_id) const {
    auto it = relays_.find(hop_peer_id);
    return it == relays_.end() ? nullptr : it->second;
  }

private:
  std::map<std::string, SimRelay*> relays_;
};

/**
 * One device's `media_relay` client in the simulation (`mesh::IMediaRelayClient`, the interface the hop path and the
 * broadcast workflows attach through). One relay session at a time, as the real client (L013): a second attach
 * replaces the first (its observers hear Replaced). Quote and attach answer after the round trip on the manual clock;
 * the sync forms answer at once (a test that calls them directly). A request the relay never answers (gone, path down)
 * fails at its timeout.
 *
 * Frames: `SendFrame` puts the frame on the path to the relay; frames the relay forwards reach `on_frame` (the frame
 * sink the attach was given) once `StartClientFrameReader` ran, each recorded in the trace as `frame-in`. A send from
 * any thread but the simulation's (a real engine's capture thread) is not modelled: it is counted and dropped.
 */
class SimRelayClient final : public mesh::IMediaRelayClient {
public:
  /** `name` is the device's endpoint in `net`; its PeerId is the client's. */
  SimRelayClient(SimNet& net, SimRelays& relays, std::string name);
  ~SimRelayClient() override;

  // --- mesh::IMediaRelayClient --------------------------------------------------------------------
  Roe<std::string> LocalPeerIdBase58() const override { return net_.PeerIdOf(name_); }
  bool IsStarted() const override { return started_; }
  mesh::MediaRelayRoe<mesh::MediaRelayQuote> RequestQuote(const std::string& hop_peer_key,
                                                          const mesh::MediaRelayQuoteRequest& request,
                                                          int timeout_ms) override;
  void RequestQuoteAsync(const std::string& hop_peer_key, const mesh::MediaRelayQuoteRequest& request,
                         std::function<void(mesh::MediaRelayRoe<mesh::MediaRelayQuote>)> on_done,
                         int timeout_ms) override;
  mesh::MediaRelayRoe<mesh::MediaRelayAttachResult> AcceptAndAttach(
      const std::string& hop_peer_key, const std::string& quote_id, const std::string& session_id,
      const std::string& auth_stub, std::function<void(mesh::MediaDataFrame)> on_frame, int timeout_ms) override;
  void AcceptAndAttachAsync(const std::string& hop_peer_key, const std::string& quote_id, const std::string& session_id,
                            const std::string& auth_stub, std::function<void(mesh::MediaDataFrame)> on_frame,
                            std::function<void(mesh::MediaRelayRoe<mesh::MediaRelayAttachResult>)> on_done,
                            int timeout_ms) override;
  void StartClientFrameReader() override;
  uint64_t AddClientTransportLostObserver(std::function<void(mesh::MediaRelayClientLoss)> observer) override;
  void RemoveClientTransportLostObserver(uint64_t token) override;
  /** Not modelled: this device as the hop (PreferLocalMediaHop). Refused. */
  mesh::MediaRelayRoe<mesh::MediaRelayAttachResult> AttachAsLocalHop(
      const std::string& session_id, std::function<void(mesh::MediaDataFrame)> on_frame) override;
  mesh::MediaRelayRoe<void> Subscribe(uint32_t stream_id, uint16_t channel_id) override;
  mesh::MediaRelayRoe<void> Unsubscribe(uint32_t stream_id, uint16_t channel_id) override;
  mesh::MediaRelayRoe<void> SendFrame(const mesh::MediaDataFrame& frame) override;
  void Detach() override;
  bool IsAttached() const override { return attached_; }
  bool IsLocalHopAttached() const override { return false; }

  // --- The simulation's -------------------------------------------------------------------------------
  void SetStarted(bool started) { started_ = started; }
  const std::string& Name() const { return name_; }
  /** The hop it is attached to ("" when none). */
  const std::string& AttachedRelay() const { return attached_relay_; }
  int QuoteCalls() const { return quote_calls_; }
  int AttachCalls() const { return attach_calls_; }
  int ReaderStarts() const { return reader_starts_; }
  /** Frames sent from another thread than the simulation's (not modelled, dropped). */
  uint64_t UntimedSends() const { return untimed_sends_.load(); }
  /** Watched by the test: every frame this client's sink was handed (after the reader started). */
  void SetFrameTap(std::function<void(const mesh::MediaDataFrame&)> tap) { tap_ = std::move(tap); }

private:
  friend class SimRelay;
  /** The relay ended our session (dropped, gone, the path to it went): observers hear `loss`. */
  void Lose(mesh::MediaRelayClientLoss loss);
  /** An attach the relay seated: this is the client's session now (one at a time: the one before is replaced). */
  void Commit(SimRelay& relay, const std::string& hop_peer_key, const std::string& session_id,
              std::function<void(mesh::MediaDataFrame)> on_frame);
  void OnFrameArrived(uint64_t session, const mesh::MediaDataFrame& frame);
  void Note(const std::string& what);
  /** The path to `relay` (one-way delay), or false when there is none or it is down. */
  bool PathTo(const SimRelay& relay) const;
  void WatchPathTo(const SimRelay& relay);

  SimNet& net_;
  SimRelays& relays_;
  const std::string name_;
  bool started_ = true;
  bool attached_ = false;
  bool reader_started_ = false;
  std::string attached_relay_;
  std::string session_id_;
  /** Bumped by each attach and each loss: a frame or a reply for an older session is dropped. */
  uint64_t session_ = 0;
  std::function<void(mesh::MediaDataFrame)> on_frame_;
  std::function<void(const mesh::MediaDataFrame&)> tap_;
  std::map<uint64_t, std::function<void(mesh::MediaRelayClientLoss)>> observers_;
  uint64_t next_observer_ = 0;
  uint64_t path_watch_ = 0;
  int quote_calls_ = 0;
  int attach_calls_ = 0;
  int reader_starts_ = 0;
  std::atomic<uint64_t> untimed_sends_{0};
  /** Requests waiting for their answer or their timeout (each runs once). */
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace pbr::live_testing

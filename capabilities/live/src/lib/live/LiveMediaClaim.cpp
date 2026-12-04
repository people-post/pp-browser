#include "lib/live/LiveMediaClaim.h"

namespace pbr {
LiveMediaClaim::LiveMediaClaim() {
  redirectLogger("CallMediaSeat");
}

void LiveMediaClaim::SetTeardownHooks(TopologyStoppedFn topology_stopped, StopEngineFn stop_engine) {
  std::lock_guard lock(mu_);
  topology_stopped_ = std::move(topology_stopped);
  stop_engine_ = std::move(stop_engine);
}

LiveMediaClaim::Token LiveMediaClaim::Acquire(const std::string& session_id) {
  if (session_id.empty()) {
    return {};
  }
  std::string release_other;
  {
    std::lock_guard lock(mu_);
    if (bound_session_id_ == session_id) {
      Token out;
      out.epoch = epoch_;
      out.session_id = bound_session_id_;
      return out;
    }
    if (!bound_session_id_.empty()) {
      release_other = bound_session_id_;
      bound_session_id_.clear();
      ClearAttachLocked();
    }
  }
  // Prior bind: force teardown before bumping epoch (awaited/ordered). Do not use the
  // epoch-guarded async path — that would race NoteStart on the new call.
  if (!release_other.empty()) {
    log().info << "Acquire releasing prior call_id=" << release_other << " for=" << session_id;
    InvokeTeardown(release_other, /*epoch_at_post=*/0, /*force=*/true);
  }

  Token out;
  {
    std::lock_guard lock(mu_);
    ++epoch_;
    bound_session_id_ = session_id;
    ClearAttachLocked();
    out.epoch = epoch_;
    out.session_id = session_id;
    log().info << "Acquire call_id=" << session_id << " epoch=" << epoch_;
  }
  return out;
}

void LiveMediaClaim::Release(const std::string& session_id) {
  uint64_t epoch_at_post = 0;
  std::string target = session_id;
  {
    std::lock_guard lock(mu_);
    if (target.empty()) {
      target = bound_session_id_;
    }
    epoch_at_post = epoch_;
    if (target.empty() || bound_session_id_ == target) {
      bound_session_id_.clear();
      ClearAttachLocked();
    } else if (attach_session_id_ == target) {
      ClearAttachLocked();
    }
    // Epoch stays put — NoteStart/Acquire bump to invalidate in-flight Stop.
    log().info << "Release call_id=" << target << " epoch=" << epoch_at_post << " bound_now=" << bound_session_id_;
    // B24: a stale Leave/Ended for an *older* call (relay inbox replays them on every poll)
    // must not stop the engine that a live, different call is holding.
    if (!bound_session_id_.empty() && bound_session_id_ != target && attach_session_id_ != target) {
      log().info << "Release ignored: seat held by another call bound=" << bound_session_id_ << " release=" << target;
      return;
    }
  }
  InvokeTeardown(target, epoch_at_post, /*force=*/false);
}

void LiveMediaClaim::Release(const Token& token) {
  if (token.session_id.empty()) {
    return;
  }
  {
    std::lock_guard lock(mu_);
    if (token.epoch != epoch_) {
      log().info << "Release skip stale token call_id=" << token.session_id << " token_epoch=" << token.epoch
                 << " seat_epoch=" << epoch_;
      return;
    }
  }
  Release(token.session_id);
}

void LiveMediaClaim::NoteStart(const std::string& session_id) {
  if (session_id.empty()) {
    return;
  }
  std::lock_guard lock(mu_);
  ++epoch_;
  if (bound_session_id_ != session_id) {
    bound_session_id_ = session_id;
    log().info << "NoteStart bind call_id=" << session_id << " epoch=" << epoch_;
    return;
  }
  log().info << "NoteStart call_id=" << session_id << " epoch=" << epoch_;
}

LiveMediaClaim::AttachBeginResult LiveMediaClaim::BeginAttach(const std::string& session_id,
                                                              const std::string& relay_peer_id, AttachTicket* out) {
  if (session_id.empty() || relay_peer_id.empty() || !out) {
    return AttachBeginResult::Rejected;
  }
  std::lock_guard lock(mu_);
  if (!attach_session_id_.empty()) {
    if (attach_session_id_ == session_id && attach_relay_peer_id_ == relay_peer_id) {
      out->gen = attach_gen_;
      out->session_id = attach_session_id_;
      out->relay_peer_id = attach_relay_peer_id_;
      log().info << "BeginAttach coalesce same hop call_id=" << session_id << " hop=" << relay_peer_id
                 << " gen=" << attach_gen_;
      return AttachBeginResult::CoalescedSameRelay;
    }
    log().info << "BeginAttach defer other hop call_id=" << session_id << " hop=" << relay_peer_id
               << " in_flight_hop=" << attach_relay_peer_id_ << " gen=" << attach_gen_;
    return AttachBeginResult::DeferredOtherRelay;
  }
  ++attach_gen_;
  attach_session_id_ = session_id;
  attach_relay_peer_id_ = relay_peer_id;
  out->gen = attach_gen_;
  out->session_id = session_id;
  out->relay_peer_id = relay_peer_id;
  log().info << "BeginAttach call_id=" << session_id << " hop=" << relay_peer_id << " gen=" << attach_gen_;
  return AttachBeginResult::Started;
}

bool LiveMediaClaim::IsAttachCurrent(const AttachTicket& ticket) const {
  std::lock_guard lock(mu_);
  return ticket.gen != 0 && ticket.gen == attach_gen_ && ticket.session_id == attach_session_id_ &&
         ticket.relay_peer_id == attach_relay_peer_id_;
}

void LiveMediaClaim::EndAttach(const AttachTicket& ticket) {
  std::lock_guard lock(mu_);
  if (ticket.gen == 0 || ticket.gen != attach_gen_) {
    return;
  }
  if (ticket.session_id != attach_session_id_ || ticket.relay_peer_id != attach_relay_peer_id_) {
    return;
  }
  log().info << "EndAttach call_id=" << ticket.session_id << " hop=" << ticket.relay_peer_id << " gen=" << ticket.gen;
  ClearAttachLocked();
}

void LiveMediaClaim::EndAttachIfMatching(const std::string& session_id, const std::string& relay_peer_id) {
  std::lock_guard lock(mu_);
  if (session_id.empty() || attach_session_id_ != session_id || attach_relay_peer_id_ != relay_peer_id) {
    return;
  }
  log().info << "EndAttachIfMatching call_id=" << session_id << " hop=" << relay_peer_id << " gen=" << attach_gen_;
  ClearAttachLocked();
}

void LiveMediaClaim::CancelAttachForSession(const std::string& session_id) {
  std::lock_guard lock(mu_);
  if (session_id.empty() || attach_session_id_ != session_id) {
    return;
  }
  log().info << "CancelAttach call_id=" << session_id << " gen=" << attach_gen_;
  ClearAttachLocked();
}

bool LiveMediaClaim::HasAttachInFlight() const {
  std::lock_guard lock(mu_);
  return !attach_session_id_.empty();
}

std::string LiveMediaClaim::AttachingRelayPeerId() const {
  std::lock_guard lock(mu_);
  return attach_relay_peer_id_;
}

bool LiveMediaClaim::IsBound(const std::string& session_id) const {
  std::lock_guard lock(mu_);
  return !session_id.empty() && bound_session_id_ == session_id;
}

bool LiveMediaClaim::MatchesToken(const Token& token) const {
  std::lock_guard lock(mu_);
  return !token.session_id.empty() && token.session_id == bound_session_id_ && token.epoch == epoch_;
}

bool LiveMediaClaim::AllowsPathOp(const Token& token) const {
  std::lock_guard lock(mu_);
  return !token.session_id.empty() && token.session_id == bound_session_id_;
}

std::string LiveMediaClaim::BoundSessionId() const {
  std::lock_guard lock(mu_);
  return bound_session_id_;
}

uint64_t LiveMediaClaim::Epoch() const {
  std::lock_guard lock(mu_);
  return epoch_;
}

LiveMediaClaim::Token LiveMediaClaim::CurrentToken() const {
  std::lock_guard lock(mu_);
  Token t;
  t.epoch = epoch_;
  t.session_id = bound_session_id_;
  return t;
}

void LiveMediaClaim::ClearAttachLocked() {
  attach_session_id_.clear();
  attach_relay_peer_id_.clear();
  // Keep attach_gen_ monotonic so stale EndAttach no-ops.
}

void LiveMediaClaim::InvokeTeardown(const std::string& session_id, uint64_t epoch_at_post, bool force) {
  TopologyStoppedFn topo;
  StopEngineFn stop;
  {
    std::lock_guard lock(mu_);
    topo = topology_stopped_;
    stop = stop_engine_;
  }
  if (topo) {
    topo(session_id);
  }
  if (!stop) {
    return;
  }
  // Passive: the seat's callers run on the calls owner, so the stop runs here, before any start
  // that follows it in the same step.
  stop(session_id, epoch_at_post, force);
}

} // namespace pbr

#include "feature/live/LiveConnectDiag.h"

#include "mesh/reachability/Reachability.h"

#include <algorithm>

namespace pbr {

AddrCounts CountAddrs(const std::vector<std::string>& multiaddrs) {
  AddrCounts counts;
  for (const std::string& ma : multiaddrs) {
    const std::string host = mesh::IpHostFromMultiaddrPrefix(ma);
    if (host.empty()) {
      continue;
    }
    if (ma.rfind("/ip4/", 0) == 0) {
      (mesh::IsPrivateIpv4(host) ? counts.v4_private : counts.v4_public)++;
    } else {
      (mesh::IsGlobalIpv6(host) ? counts.v6_global : counts.v6_other)++;
    }
  }
  return counts;
}

int AddrFamily(const std::string& multiaddr) {
  if (multiaddr.rfind("/ip4/", 0) == 0) {
    return 4;
  }
  if (multiaddr.rfind("/ip6/", 0) == 0) {
    return 6;
  }
  return 0;
}

bool LiveDiagBudget::Allow(const std::string_view session_id, const LiveDiagEvent event) {
  const std::string key = ShortRandomId(session_id);
  std::lock_guard lock(mu_);
  auto it = counts_.find(key);
  if (it == counts_.end()) {
    if (order_.size() >= kSessions) {
      counts_.erase(order_.front());
      order_.erase(order_.begin());
    }
    order_.push_back(key);
    it = counts_.emplace(key, Counts{}).first;
  }
  uint8_t& used = it->second[static_cast<size_t>(event)];
  if (used >= kPerEventPerSession) {
    return false;
  }
  ++used;
  return true;
}

LiveDiagBudget& LiveDiagBudget::Shared() {
  static LiveDiagBudget budget;
  return budget;
}

ShareWord LinkKindWord(const mesh::PeerLinkKind kind) {
  switch (kind) {
    case mesh::PeerLinkKind::Direct:
      return "direct";
    case mesh::PeerLinkKind::Punched:
      return "punched";
    case mesh::PeerLinkKind::Relayed:
      return "relayed";
    case mesh::PeerLinkKind::Unknown:
      break;
  }
  return "unknown";
}

ShareWord ReachErrWord(const mesh::PeerReachCoordinator::Err code) {
  using E = mesh::PeerReachCoordinator::Err;
  switch (code) {
    case E::Ok:
      return "ok";
    case E::Unavailable:
      return "unavailable";
    case E::BadRequest:
      return "bad_request";
    case E::Cancelled:
      return "cancelled";
    case E::NoEndpoint:
      return "no_endpoint";
    case E::DialInBackoff:
      return "dial_backoff";
    case E::DialBusy:
      return "dial_busy";
    case E::NoAnswer:
      return "no_answer";
    case E::Refused:
      return "refused";
    case E::TransportFailed:
      return "transport_failed";
    case E::CircuitFailed:
      return "circuit_failed";
    case E::NotConnected:
      return "not_connected";
    case E::VersionMismatch:
      return "version_mismatch";
    case E::Generic:
      break;
  }
  return "generic";
}

ShareWord ReachWhyWord(const std::string& message) {
  const auto has = [&](const char* needle) { return message.find(needle) != std::string::npos; };
  if (has("endpoint not registered")) {
    return "not_registered";
  }
  if (has("bridge timed out")) {
    return "bridge_timeout";
  }
  if (has("nested timeout")) {
    return "nested_timeout";
  }
  if (has("nested")) {
    return "nested_miss";
  }
  if (has("refused")) {
    return "refused";
  }
  if (has("timed out") || has("timeout")) {
    return "timeout";
  }
  return "other";
}

ShareWord PeerStateWord(const mesh::PeerReachState state) {
  switch (state) {
    case mesh::PeerReachState::Live:
      return "live";
    case mesh::PeerReachState::Down:
      return "down";
    case mesh::PeerReachState::Unknown:
      break;
  }
  return "unknown";
}

ShareWord PeerFailWord(const mesh::PeerReachFailure failure) {
  switch (failure) {
    case mesh::PeerReachFailure::NoAnswer:
      return "no_answer";
    case mesh::PeerReachFailure::Refused:
      return "refused";
    case mesh::PeerReachFailure::KeepaliveLost:
      return "keepalive_lost";
    case mesh::PeerReachFailure::Unreachable:
      return "unreachable";
    case mesh::PeerReachFailure::VersionMismatch:
      return "version_mismatch";
    case mesh::PeerReachFailure::None:
      break;
  }
  return "none";
}

ShareWord MediaErrWord(const LiveTransportErr code) {
  switch (code) {
    case LiveTransportErr::Ok:
      return "ok";
    case LiveTransportErr::NotStarted:
      return "not_started";
    case LiveTransportErr::BadRequest:
      return "bad_request";
    case LiveTransportErr::Unreachable:
      return "unreachable";
    case LiveTransportErr::StaleLink:
      return "stale_link";
    case LiveTransportErr::LinkFailed:
      return "link_failed";
    case LiveTransportErr::ChannelFailed:
      return "channel_failed";
    case LiveTransportErr::HelloRejected:
      return "hello_rejected";
    case LiveTransportErr::Timeout:
      return "timeout";
    case LiveTransportErr::Closed:
      return "closed";
    case LiveTransportErr::StreamClosed:
      return "stream_closed";
    case LiveTransportErr::Aborted:
      return "aborted";
    case LiveTransportErr::AlreadyOnLink:
      return "already_on_link";
    case LiveTransportErr::Dropped:
      return "dropped";
    case LiveTransportErr::Generic:
      break;
  }
  return "generic";
}

namespace {

ShareWord Role(const bool offerer) {
  return offerer ? ShareWord("caller") : ShareWord("callee");
}

void AddCounts(DiagLine& line, const AddrCounts& counts) {
  line.Add("v4_private", counts.v4_private)
      .Add("v4_public", counts.v4_public)
      .Add("v6_global", counts.v6_global)
      .Add("v6_other", counts.v6_other);
}

} // namespace

DiagLine LiveNetLine(const std::string_view session_id, const bool offerer, const LiveConnectEnv& env) {
  DiagLine line("call.net");
  line.RandomId("call", session_id).Add("role", Role(offerer));
  line.Add("known", env.attachment_known)
      .Add("online", env.attachment.online)
      .Add("cellular", env.attachment.cellular)
      .Add("expensive", env.attachment.expensive);
  AddCounts(line, env.local);
  line.Add("relays", env.relays_surface)
      .Add("relays_up", env.relays_connected)
      .Add("relays_down", env.relays_held_down)
      .Add("peer_state", PeerStateWord(env.peer_state))
      .Add("peer_fail", PeerFailWord(env.peer_fail))
      .Add("peer_fails", env.peer_fails_in_row);
  return line;
}

DiagLine LiveSignalLine(const ShareWord phase, const std::string_view session_id, const std::vector<std::string>& addrs,
                        const int64_t age_ms, const bool implicit) {
  DiagLine line("call.signal");
  line.RandomId("call", session_id)
      .Add("phase", phase)
      .Add("age_ms", std::max<int64_t>(age_ms, 0))
      .Add("implicit", implicit);
  AddCounts(line, CountAddrs(addrs));
  return line;
}

DiagLine LiveReachOkLine(const std::string_view session_id, const bool offerer, const int attempt,
                         const mesh::PeerLinkKind kind, const bool reused, const int family, const int64_t ms) {
  DiagLine line("call.reach");
  line.RandomId("call", session_id)
      .Add("role", Role(offerer))
      .Add("attempt", attempt)
      .Add("ok", true)
      .Add("kind", LinkKindWord(kind))
      .Add("family", family)
      .Add("reused", reused)
      .Add("ms", std::max<int64_t>(ms, 0));
  return line;
}

DiagLine LiveReachFailLine(const std::string_view session_id, const bool offerer, const int attempt,
                           const mesh::PeerReachCoordinator::Failure& failure, const int64_t ms) {
  DiagLine line("call.reach");
  line.RandomId("call", session_id)
      .Add("role", Role(offerer))
      .Add("attempt", attempt)
      .Add("ok", false)
      .Add("err", ReachErrWord(failure.GetCode()))
      .Add("why", ReachWhyWord(failure.message))
      .Add("ms", std::max<int64_t>(ms, 0));
  return line;
}

DiagLine LiveRelayLine(const ShareWord dir, const std::string_view session_id, const std::string_view relay_peer) {
  DiagLine line("call.relay");
  line.RandomId("call", session_id).Add("dir", dir).Ref("relay", relay_peer);
  return line;
}

DiagLine LivePunchLine(const ShareWord phase, const std::string_view session_id, const int window_ms,
                       const size_t addrs, const int64_t ms) {
  DiagLine line("call.punch");
  line.RandomId("call", session_id)
      .Add("phase", phase)
      .Add("window_ms", window_ms)
      .Add("addrs", addrs)
      .Add("ms", std::max<int64_t>(ms, 0));
  return line;
}

DiagLine LiveResultLine(const std::string_view session_id, const LiveResultFacts& facts, const LiveConnectEnv& env) {
  DiagLine line("call.result");
  line.RandomId("call", session_id)
      .Add("role", Role(facts.offerer))
      .Add("ok", facts.ok)
      .Add("attempts", facts.attempts)
      .Add("ms", std::max<int64_t>(facts.ms, 0))
      .Add("kind", LinkKindWord(facts.kind))
      .Add("family", facts.family);
  if (!facts.ok) {
    line.Add("err", MediaErrWord(facts.media_err))
        .Add("reach_err", facts.reach_failed ? ReachErrWord(facts.reach_err) : ShareWord("none"))
        .Add("why", facts.why)
        .Add("relays", env.relays_surface)
        .Add("relays_up", env.relays_connected)
        .Add("peer_state", PeerStateWord(env.peer_state))
        .Add("peer_fail", PeerFailWord(env.peer_fail))
        .Add("peer_fails", env.peer_fails_in_row);
  }
  return line;
}

} // namespace pbr

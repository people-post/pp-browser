#include "domain/call_media/testing/SimNet.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace pbr::live_testing {

const char* SimPathKindName(SimPathKind kind) {
  return kind == SimPathKind::Direct ? "direct" : "relayed";
}

const char* SimPathChangeName(SimPathChange change) {
  switch (change) {
    case SimPathChange::Down:
      return "down";
    case SimPathChange::Up:
      return "up";
    case SimPathChange::Moved:
      return "moved";
    case SimPathChange::Associated:
      return "associated";
  }
  return "?";
}

SimNet::PathKey SimNet::KeyOf(const std::string& a, const std::string& b, SimPathKind kind) {
  return a < b ? PathKey{a, b, kind} : PathKey{b, a, kind};
}

const SimNet::Path* SimNet::Find(const std::string& a, const std::string& b, SimPathKind kind) const {
  auto it = paths_.find(KeyOf(a, b, kind));
  return it == paths_.end() ? nullptr : &it->second;
}

SimNet::Path* SimNet::Find(const std::string& a, const std::string& b, SimPathKind kind) {
  auto it = paths_.find(KeyOf(a, b, kind));
  return it == paths_.end() ? nullptr : &it->second;
}

void SimNet::AddEndpoint(const std::string& name, const std::string& peer_id, const std::string& address) {
  endpoints_[name] = Endpoint{peer_id, address, 0};
  keys_[name] = name;
  if (!peer_id.empty()) {
    keys_[peer_id] = name;
  }
}

void SimNet::AddAlias(const std::string& name, const std::string& key) {
  keys_[key] = name;
}

std::string SimNet::EndpointOf(const std::string& key) const {
  auto it = keys_.find(key);
  return it == keys_.end() ? std::string{} : it->second;
}

std::string SimNet::PeerIdOf(const std::string& name) const {
  auto it = endpoints_.find(name);
  return it == endpoints_.end() ? std::string{} : it->second.peer_id;
}

std::string SimNet::AddressOf(const std::string& name) const {
  auto it = endpoints_.find(name);
  return it == endpoints_.end() ? std::string{} : it->second.address;
}

uint64_t SimNet::AddressEpoch(const std::string& name) const {
  auto it = endpoints_.find(name);
  return it == endpoints_.end() ? 0 : it->second.epoch;
}

void SimNet::MoveEndpoint(const std::string& name, const std::string& address) {
  auto it = endpoints_.find(name);
  if (it == endpoints_.end()) {
    return;
  }
  it->second.address = address;
  ++it->second.epoch;
  sim_.Note("net", name + " moved to " + address);
  std::vector<PathKey> touched;
  for (auto& [key, path] : paths_) {
    if (std::get<0>(key) == name || std::get<1>(key) == name) {
      path.associated = false;
      ++path.generation;
      touched.push_back(key);
    }
  }
  for (const PathKey& key : touched) {
    Notify(std::get<0>(key), std::get<1>(key), std::get<2>(key), SimPathChange::Moved);
  }
}

void SimNet::Connect(const std::string& a, const std::string& b, SimLinkSpec spec, SimPathKind kind) {
  Path& path = paths_[KeyOf(a, b, kind)];
  path.spec = spec;
  path.up = true;
}

void SimNet::SetLinkSpec(const std::string& a, const std::string& b, SimLinkSpec spec, SimPathKind kind) {
  if (Path* path = Find(a, b, kind)) {
    path->spec = spec;
  }
}

void SimNet::SetLinkUp(const std::string& a, const std::string& b, bool up, SimPathKind kind) {
  Path* path = Find(a, b, kind);
  if (!path || path->up == up) {
    return;
  }
  path->up = up;
  if (!up) {
    ++path->generation;
    path->associated = false;
  }
  const PathKey key = KeyOf(a, b, kind);
  const std::string& first = std::get<0>(key);
  const std::string& second = std::get<1>(key);
  sim_.Note("net", first + "-" + second + " " + SimPathKindName(kind) + (up ? " up" : " down"));
  Notify(a, b, kind, up ? SimPathChange::Up : SimPathChange::Down);
}

bool SimNet::HasLink(const std::string& a, const std::string& b, SimPathKind kind) const {
  return Find(a, b, kind) != nullptr;
}

bool SimNet::LinkUp(const std::string& a, const std::string& b, SimPathKind kind) const {
  const Path* path = Find(a, b, kind);
  return path && path->up;
}

SimLinkSpec SimNet::LinkSpec(const std::string& a, const std::string& b, SimPathKind kind) const {
  const Path* path = Find(a, b, kind);
  return path ? path->spec : SimLinkSpec{};
}

int64_t SimNet::DelayMs(const std::string& a, const std::string& b, SimPathKind kind) const {
  const Path* path = Find(a, b, kind);
  return path ? path->spec.delay_ms : 0;
}

void SimNet::SetNat(const std::string& a, const std::string& b, SimNat nat) {
  nat_[a < b ? std::make_pair(a, b) : std::make_pair(b, a)] = nat;
}

SimNat SimNet::NatBetween(const std::string& a, const std::string& b) const {
  auto it = nat_.find(a < b ? std::make_pair(a, b) : std::make_pair(b, a));
  return it == nat_.end() ? SimNat::Open : it->second;
}

bool SimNet::Associated(const std::string& a, const std::string& b, SimPathKind kind) const {
  const Path* path = Find(a, b, kind);
  return path && path->up && path->associated;
}

void SimNet::SetAssociated(const std::string& a, const std::string& b, SimPathKind kind, bool associated) {
  Path* path = Find(a, b, kind);
  if (!path) {
    return;
  }
  const bool was = path->associated;
  path->associated = associated && path->up;
  if (path->associated && !was) {
    Notify(a, b, kind, SimPathChange::Associated);
  }
}

uint64_t SimNet::Watch(const std::string& a, const std::string& b,
                       std::function<void(SimPathKind, SimPathChange)> watch) {
  const uint64_t id = ++next_watch_;
  watchers_[id] = Watcher{a, b, std::move(watch)};
  return id;
}

void SimNet::Unwatch(uint64_t id) {
  watchers_.erase(id);
}

void SimNet::Notify(const std::string& a, const std::string& b, SimPathKind kind, SimPathChange change) {
  for (const auto& [id, watcher] : watchers_) {
    if ((watcher.a == a && watcher.b == b) || (watcher.a == b && watcher.b == a)) {
      // A step, not a call: the watcher reacts after the change, in queue order, as an I/O thread would.
      sim_.Step(0, [this, id = id, kind, change]() {
        auto it = watchers_.find(id);
        if (it != watchers_.end()) {
          it->second.watch(kind, change);
        }
      });
    }
  }
}

void SimNet::Count(const std::string& from, const std::string& to, SimPathKind kind, SimDrop drop) {
  Counts& counts = counts_[DirKey{from, to, kind}];
  switch (drop) {
    case SimDrop::Lost:
      ++counts.lost;
      break;
    case SimDrop::Down:
      ++counts.down;
      break;
    case SimDrop::Moved:
      ++counts.moved;
      break;
    case SimDrop::NoPath:
      ++counts.no_path;
      break;
  }
}

bool SimNet::Send(const std::string& from, const std::string& to, SimPathKind kind, bool reliable,
                  std::function<void()> deliver) {
  ++counts_[DirKey{from, to, kind}].sent;
  const Path* path = Find(from, to, kind);
  if (!path) {
    Count(from, to, kind, SimDrop::NoPath);
    return false;
  }
  if (!path->up) {
    Count(from, to, kind, SimDrop::Down);
    return false;
  }
  if (!reliable && sim_.Random().Chance(path->spec.loss_per_mille)) {
    Count(from, to, kind, SimDrop::Lost);
    return false;
  }
  int64_t delay = path->spec.delay_ms;
  if (!reliable && path->spec.jitter_ms > 0) {
    delay += static_cast<int64_t>(sim_.Random().Below(static_cast<uint64_t>(path->spec.jitter_ms) + 1));
  }
  if (reliable) {
    int64_t& due = reliable_due_[DirKey{from, to, kind}];
    const int64_t at = std::max(sim_.NowMs() + delay, due);
    due = at;
    delay = at - sim_.NowMs();
  }
  const uint64_t generation = path->generation;
  const uint64_t from_epoch = AddressEpoch(from);
  const uint64_t to_epoch = AddressEpoch(to);
  sim_.Step(delay, [this, from, to, kind, generation, from_epoch, to_epoch, deliver = std::move(deliver)]() {
    const Path* now = Find(from, to, kind);
    if (!now || !now->up) {
      Count(from, to, kind, SimDrop::Down);
      return;
    }
    if (AddressEpoch(from) != from_epoch || AddressEpoch(to) != to_epoch) {
      Count(from, to, kind, SimDrop::Moved);
      return;
    }
    if (now->generation != generation) {
      Count(from, to, kind, SimDrop::Down);
      return;
    }
    ++counts_[DirKey{from, to, kind}].delivered;
    deliver();
  });
  return true;
}

SimNet::Counts SimNet::CountsOf(const std::string& from, const std::string& to, SimPathKind kind) const {
  auto it = counts_.find(DirKey{from, to, kind});
  return it == counts_.end() ? Counts{} : it->second;
}

} // namespace pbr::live_testing

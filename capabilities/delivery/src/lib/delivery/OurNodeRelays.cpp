#include "lib/delivery/OurNodeRelays.h"

#include "core/net/RelayLink.h"

#include "core/base/BoundedRead.h"
#include "core/types/PlatformLimits.h"

#include "common/AtomicFileWrite.h"
#include "common/Logger.h"
#include "common/ValueJson.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <utility>

namespace pbr {

namespace {

constexpr int64_t kFileVersion = 1;
constexpr char kKeyPrefix[] = "node-relay:";

std::filesystem::path ListPath(const std::string& profile_data_dir) {
  return std::filesystem::path(profile_data_dir) / "our_node_relays.json";
}

// The registration record as our_relays.json writes it (core's OurRelaysStore): the same words, so the page reads both.
const char* StateName(const RelayRegistrationRecord::State state) {
  switch (state) {
    case RelayRegistrationRecord::State::Registered:
      return "registered";
    case RelayRegistrationRecord::State::Failed:
      return "failed";
    case RelayRegistrationRecord::State::NotRegistered:
      return "not_registered";
    case RelayRegistrationRecord::State::Expired:
      return "expired";
    case RelayRegistrationRecord::State::Unknown:
      break;
  }
  return "unknown";
}

RelayRegistrationRecord::State StateFromName(const std::string& name) {
  for (const auto state : {RelayRegistrationRecord::State::Registered, RelayRegistrationRecord::State::Failed,
                           RelayRegistrationRecord::State::NotRegistered, RelayRegistrationRecord::State::Expired}) {
    if (name == StateName(state)) {
      return state;
    }
  }
  return RelayRegistrationRecord::State::Unknown;
}

Object RecordToObject(const RelayRegistrationRecord& record) {
  Object out;
  out.set("state", std::string(StateName(record.state)));
  if (!record.reason.empty()) {
    out.set("reason", record.reason);
  }
  if (!record.expires_at.empty()) {
    out.set("expires_at", record.expires_at);
  }
  if (record.card_issued_at > 0) {
    out.set("card_issued_at", record.card_issued_at);
  }
  if (!record.registration_id.empty()) {
    out.set("registration_id", record.registration_id);
  }
  if (record.at_ms > 0) {
    out.set("at_ms", record.at_ms);
  }
  return out;
}

RelayRegistrationRecord RecordFromObject(const Object& object) {
  return RelayRegistrationRecord{.state = StateFromName(object.getString("state").value_or("")),
                                 .reason = object.getString("reason").value_or(""),
                                 .expires_at = object.getString("expires_at").value_or(""),
                                 .card_issued_at = object.getIf<int64_t>("card_issued_at").value_or(0),
                                 .registration_id = object.getString("registration_id").value_or(""),
                                 .at_ms = object.getIf<int64_t>("at_ms").value_or(0)};
}

Error ListError(const RelayListProblem problem) {
  return Error(RelayListProblemCode(problem));
}

} // namespace

std::string NodeRelayKey(const RelayId& relay_id) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string key = kKeyPrefix;
  for (const uint8_t byte : relay_id.raw()) {
    key += kHex[byte >> 4];
    key += kHex[byte & 0x0f];
  }
  return key;
}

bool IsNodeRelayKey(const std::string& key) {
  return key.rfind(kKeyPrefix, 0) == 0;
}

const OurNodeRelay* OurNodeRelaysList::Find(const RelayId& relay_id) const {
  const auto it = std::find_if(relays.begin(), relays.end(),
                               [&relay_id](const OurNodeRelay& relay) { return relay.relay_id == relay_id; });
  return it == relays.end() ? nullptr : &*it;
}

const OurNodeRelay* OurNodeRelaysList::FindKey(const std::string& key) const {
  const auto it = std::find_if(relays.begin(), relays.end(),
                               [&key](const OurNodeRelay& relay) { return NodeRelayKey(relay.relay_id) == key; });
  return it == relays.end() ? nullptr : &*it;
}

std::vector<AmpRelay> OurNodeRelaysList::CardEntries() const {
  std::vector<AmpRelay> entries;
  for (const OurNodeRelay& relay : relays) {
    entries.push_back(AmpRelay{.relay_id = relay.relay_id, .hints = relay.addrs});
  }
  return entries;
}

std::vector<RelayId> OurNodeRelaysList::OwnedBy(const std::string& account_id) const {
  std::vector<RelayId> owned;
  for (const OurNodeRelay& relay : relays) {
    if (!account_id.empty() && relay.owner == account_id) {
      owned.push_back(relay.relay_id);
    }
  }
  return owned;
}

const ReceivedInvite* OurNodeRelaysList::InviteTo(const RelayId& relay_id) const {
  const auto it = std::find_if(received.begin(), received.end(),
                               [&relay_id](const ReceivedInvite& r) { return r.invite.relay_id == relay_id; });
  return it == received.end() ? nullptr : &*it;
}

Roe<OurNodeRelaysList> WithNodeRelayAdded(const OurNodeRelaysList& list, OurNodeRelay relay) {
  if (relay.relay_id.empty() || relay.peer_id.empty()) {
    return Error("a node relay names its relay id and PeerId");
  }
  if (list.Find(relay.relay_id) != nullptr) {
    return ListError(RelayListProblem::AlreadyListed);
  }
  if (list.relays.size() >= kMaxOurNodeRelays) {
    return ListError(RelayListProblem::Full);
  }
  OurNodeRelaysList next = list;
  next.relays.push_back(std::move(relay));
  return next;
}

Roe<OurNodeRelaysList> WithNodeRelayRemoved(const OurNodeRelaysList& list, const RelayId& relay_id) {
  if (list.Find(relay_id) == nullptr) {
    return ListError(RelayListProblem::NotListed);
  }
  OurNodeRelaysList next = list;
  std::erase_if(next.relays, [&relay_id](const OurNodeRelay& relay) { return relay.relay_id == relay_id; });
  return next;
}

std::string OurNodeRelaysToJson(const OurNodeRelaysList& list) {
  std::vector<Value> relays;
  for (const OurNodeRelay& relay : list.relays) {
    Object entry;
    entry.set("relay_id", relay.relay_id.ToString());
    entry.set("peer_id", relay.peer_id);
    std::vector<Value> addrs;
    for (const std::string& addr : relay.addrs) {
      addrs.push_back(Value(addr));
    }
    entry.set("addrs", ArrayValue(std::move(addrs)));
    if (!relay.owner.empty()) {
      entry.set("owner", relay.owner);
    }
    entry.set("certificate_b64", relay.certificate_b64);
    entry.set("registration", RecordToObject(relay.registration));
    if (!relay.invites.empty()) {
      std::vector<Value> invites;
      for (const IssuedInvite& issued : relay.invites) {
        Object invite;
        invite.set("invitee_account_id", issued.invitee_account_id);
        invite.set("issued_at", issued.issued_at);
        invite.set("expires_at", issued.expires_at);
        invite.set("confirmed", issued.confirmed);
        invite.set("sent_at", issued.sent_at);
        invites.push_back(ObjectValue(std::move(invite)));
      }
      entry.set("invites", ArrayValue(std::move(invites)));
    }
    relays.push_back(ObjectValue(std::move(entry)));
  }
  Object root;
  root.set("schema_version", kFileVersion);
  root.set("relays", ArrayValue(std::move(relays)));
  if (list.delivery == DeliveryMode::All) {
    root.set("delivery", "all"); // absent: first
  }
  if (!list.received.empty()) {
    std::vector<Value> received;
    for (const ReceivedInvite& invite : list.received) {
      Object entry;
      entry.set("invite", RelayInviteToJson(invite.invite));
      entry.set("link", EncodeRelayLink(invite.link).valueOr(""));
      received.push_back(ObjectValue(std::move(entry)));
    }
    root.set("received_invites", ArrayValue(std::move(received)));
  }
  return DumpJson(root);
}

std::optional<OurNodeRelaysList> OurNodeRelaysFromJson(const std::string& text) {
  const auto root = TryParseObject(text);
  if (!root || root->getIf<int64_t>("schema_version").value_or(0) != kFileVersion) {
    return std::nullopt;
  }
  OurNodeRelaysList list;
  list.delivery = root->getString("delivery").value_or("") == "all" ? DeliveryMode::All : DeliveryMode::First;
  if (const Array* relays = root->getArray("relays")) {
    for (const Value& item : relays->elements) {
      const Object* entry = asObject(item);
      if (entry == nullptr || list.relays.size() == kMaxOurNodeRelays) {
        continue;
      }
      const auto relay_id = RelayId::Parse(entry->getString("relay_id").value_or(""));
      OurNodeRelay relay;
      relay.peer_id = entry->getString("peer_id").value_or("");
      if (!relay_id || relay_id->empty() || relay.peer_id.empty() || list.Find(*relay_id) != nullptr) {
        continue; // unreadable or twice: left out
      }
      relay.relay_id = *relay_id;
      std::vector<std::string> hints;
      if (const Array* addrs = entry->getArray("addrs")) {
        for (const Value& addr : addrs->elements) {
          if (auto text_addr = asString(addr)) {
            hints.push_back(*text_addr);
          }
        }
      }
      relay.addrs = RelayDialHints(relay.peer_id, hints);
      relay.owner = entry->getString("owner").value_or("");
      relay.certificate_b64 = entry->getString("certificate_b64").value_or("");
      if (const Object* record = entry->getObject("registration")) {
        relay.registration = RecordFromObject(*record);
      }
      if (const Array* invites = entry->getArray("invites")) {
        for (const Value& value : invites->elements) {
          const Object* invite = asObject(value);
          if (invite == nullptr || invite->getString("invitee_account_id").value_or("").empty()) {
            continue;
          }
          relay.invites.push_back(
              IssuedInvite{.invitee_account_id = invite->getString("invitee_account_id").value_or(""),
                           .issued_at = invite->getIf<int64_t>("issued_at").value_or(0),
                           .expires_at = invite->getIf<int64_t>("expires_at").value_or(0),
                           .confirmed = invite->getIf<bool>("confirmed").value_or(false),
                           .sent_at = invite->getIf<int64_t>("sent_at").value_or(0)});
        }
      }
      list.relays.push_back(std::move(relay));
    }
  }
  if (const Array* received = root->getArray("received_invites")) {
    for (const Value& value : received->elements) {
      const Object* entry = asObject(value);
      const Object* invite_json = entry ? entry->getObject("invite") : nullptr;
      auto invite = invite_json ? RelayInviteFromJson(*invite_json) : Roe<RelayInvite>(Error("no invite"));
      auto link = FindRelayLink(entry ? entry->getString("link").value_or("") : std::string());
      if (invite && link && link->relay_id == invite->relay_id && list.InviteTo(invite->relay_id) == nullptr) {
        list.received.push_back(ReceivedInvite{.invite = std::move(*invite), .link = std::move(*link)});
      }
    }
  }
  return list;
}

OurNodeRelaysStore::OurNodeRelaysStore(std::string profile_data_dir) : profile_data_dir_(std::move(profile_data_dir)) {}

OurNodeRelaysList OurNodeRelaysStore::Load() {
  std::lock_guard lock(mutex_);
  list_ = {};
  newer_file_ = false;
  std::ifstream in(ListPath(profile_data_dir_), std::ios::binary);
  if (!in) {
    return list_; // none kept: no node relay
  }
  auto text = ReadBounded(in, kMaxProfileJsonFileBytes);
  if (!text) {
    logging::getLogger("OurNodeRelays").warning << "our_node_relays.json not read: " << text.error().message;
    return list_;
  }
  if (const auto root = TryParseObject(*text);
      root && root->getIf<int64_t>("schema_version").value_or(0) > kFileVersion) {
    newer_file_ = true; // a newer app's: kept as it is
    logging::getLogger("OurNodeRelays").warning << "our_node_relays.json is a newer app's: not read";
    return list_;
  }
  if (auto list = OurNodeRelaysFromJson(*text)) {
    list_ = std::move(*list);
  }
  return list_;
}

OurNodeRelaysList OurNodeRelaysStore::List() const {
  std::lock_guard lock(mutex_);
  return list_;
}

Roe<void> OurNodeRelaysStore::Replace(const OurNodeRelaysList& list) {
  std::lock_guard lock(mutex_);
  OurNodeRelaysList next;
  next.delivery = list.delivery;
  next.received = list.received;
  for (OurNodeRelay relay : list.relays) {
    if (next.relays.size() == kMaxOurNodeRelays) {
      break;
    }
    // A record that landed after `list` was taken is never undone by it.
    if (const OurNodeRelay* kept = list_.Find(relay.relay_id);
        kept && kept->registration.at_ms > relay.registration.at_ms) {
      relay.registration = kept->registration;
    }
    next.relays.push_back(std::move(relay));
  }
  const OurNodeRelaysList before = std::move(list_);
  list_ = std::move(next);
  if (auto saved = SaveLocked(); !saved) {
    list_ = before;
    return saved.error();
  }
  return {};
}

void OurNodeRelaysStore::Record(const std::string& key, const RelayRegistrationRecord& record) {
  std::lock_guard lock(mutex_);
  for (OurNodeRelay& relay : list_.relays) {
    if (NodeRelayKey(relay.relay_id) == key) {
      relay.registration = record;
      if (auto saved = SaveLocked(); !saved) {
        logging::getLogger("OurNodeRelays").warning << "registration not kept: " << saved.error().message;
      }
      return;
    }
  }
}

void OurNodeRelaysStore::KeepCertificate(const RelayId& relay_id, const std::string& certificate_b64) {
  std::lock_guard lock(mutex_);
  for (OurNodeRelay& relay : list_.relays) {
    if (relay.relay_id == relay_id && relay.certificate_b64 != certificate_b64) {
      relay.certificate_b64 = certificate_b64;
      if (auto saved = SaveLocked(); !saved) {
        logging::getLogger("OurNodeRelays").warning << "certificate not kept: " << saved.error().message;
      }
      return;
    }
  }
}

Roe<void> OurNodeRelaysStore::SaveLocked() const {
  if (newer_file_) {
    return Error("our_node_relays.json is a newer app's: not changed");
  }
  if (profile_data_dir_.empty()) {
    return {};
  }
  std::error_code ec;
  std::filesystem::create_directories(profile_data_dir_, ec);
  return AtomicFileWrite::Write(ListPath(profile_data_dir_).string(), OurNodeRelaysToJson(list_));
}

} // namespace pbr

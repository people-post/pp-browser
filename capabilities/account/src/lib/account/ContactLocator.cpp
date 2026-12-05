#include "lib/account/ContactLocator.h"

#include "common/ValueJson.h"
#include "core/crypto/CryptoUtil.h"
#include "core/people/AccountCard.h"
#include "core/people/ContactIdentity.h"
#include "core/people/card/Card.h"

#include <algorithm>
#include <cctype>
#include <utility>
#include <variant>

namespace pbr {

namespace {

constexpr size_t kMaxLocatorDevices = 16;

/** A locator's relay as the card bounds it, with its relay id (MR008: a relay address carries it). */
bool IsLocatorRelay(const RelayAddress& relay) {
  return IsCardRelayOrigin(relay.origin) && !relay.relay_id.empty();
}

bool IsBase64UrlChar(const char c) {
  return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_';
}

Roe<ContactLocator> LocatorFromCardText(const std::string& text) {
  auto read = FindCardText(text);
  if (!read) {
    return Error("Card does not read: " + read.error().message);
  }
  for (const CardEntry& entry : read->card.entries) {
    const auto* messaging = std::get_if<CardMessaging>(&entry);
    if (!messaging) {
      continue;
    }
    ContactLocator locator{.account_id = messaging->account_id, .nickname = read->card.name};
    for (const CardReach& hint : messaging->reach) {
      if (hint.device && locator.devices.size() < kMaxLocatorDevices) {
        locator.devices.push_back(*hint.device);
      } else if (hint.relay && locator.relay.origin.empty() && IsLocatorRelay(*hint.relay)) {
        locator.relay = *hint.relay;
      }
    }
    return locator;
  }
  return Error("The card names no one to message");
}

} // namespace

std::string EncodeContactLocator(const ContactLocator& locator) {
  Object json;
  json.set("account_id", locator.account_id);
  if (!locator.nickname.empty()) {
    json.set("nickname", locator.nickname);
  }
  std::vector<Value> devices;
  for (const std::string& peer_id : locator.devices) {
    devices.emplace_back(peer_id);
  }
  json.set("devices", ArrayValue(std::move(devices)));
  if (IsLocatorRelay(locator.relay)) {
    Object relay;
    relay.set("origin", locator.relay.origin);
    relay.set("relay_id", locator.relay.relay_id.ToString());
    json.set("relay", ObjectValue(std::move(relay)));
  }
  const std::string text = DumpJson(json);
  return std::string(kContactLocatorPrefix) + Base64UrlEncode(ByteVector(text.begin(), text.end()));
}

std::string ContactShareLocator(const Contact& contact) {
  const std::optional<std::string> account = ContactAccountId(contact);
  if (!account || account->empty()) {
    return {};
  }
  ContactLocator locator{.account_id = *account, .nickname = contact.remote.nickname};
  for (const mesh::ContactId& id : contact.ids) {
    if (id.kind == mesh::ContactIdKind::PeerId && !id.value.empty() && locator.devices.size() < kMaxLocatorDevices &&
        std::find(locator.devices.begin(), locator.devices.end(), id.value) == locator.devices.end()) {
      locator.devices.push_back(id.value);
    }
  }
  return EncodeContactLocator(locator);
}

bool HoldsContactLocator(const std::string& text) {
  return text.find(kContactLocatorPrefix) != std::string::npos || text.find(kCardTextPrefix) != std::string::npos;
}

Roe<ContactLocator> FindContactLocator(const std::string& text) {
  const size_t at = text.find(kContactLocatorPrefix);
  if (text.find(kCardTextPrefix) != std::string::npos) {
    auto from_card = LocatorFromCardText(text);
    // A card that names someone wins; one that does not (it does not read, or names no one to message) leaves the
    // locator beside it, if any, to be read: a forwarded line may carry both.
    if (from_card || at == std::string::npos) {
      return from_card;
    }
  }
  if (at == std::string::npos) {
    return Error("No contact locator");
  }
  size_t end = at + std::string(kContactLocatorPrefix).size();
  const size_t start = end;
  while (end < text.size() && IsBase64UrlChar(text[end])) {
    ++end;
  }
  auto bytes = Base64UrlDecode(text.substr(start, end - start));
  if (!bytes) {
    return Error("Contact locator does not decode");
  }
  auto json = TryParseObject(std::string(bytes.value().begin(), bytes.value().end()));
  if (!json) {
    return Error("Contact locator is not JSON");
  }
  ContactLocator locator;
  locator.account_id = json->getString("account_id").value_or("");
  if (locator.account_id.rfind("account:", 0) != 0) {
    return Error("Contact locator names no account");
  }
  locator.nickname = json->getString("nickname").value_or("");
  if (const Array* devices = json->getArray("devices")) {
    for (const Value& item : devices->elements) {
      if (auto peer_id = asString(item); peer_id && !peer_id->empty() && locator.devices.size() < kMaxLocatorDevices) {
        locator.devices.push_back(*peer_id);
      }
    }
  }
  if (const Object* relay = json->getObject("relay")) {
    const RelayAddress named{.origin = relay->getString("origin").value_or(""),
                             .relay_id = RelayId::Parse(relay->getString("relay_id").value_or("")).value_or(RelayId{})};
    if (IsLocatorRelay(named)) {
      locator.relay = named; // the preferred relay's address (R4, MR008); one out of bounds, or unnamed, is no hint
    }
  }
  return locator;
}

} // namespace pbr

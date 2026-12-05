#include "lib/messaging/ContactLocator.h"

#include "common/ValueJson.h"
#include "foundation/crypto/CryptoUtil.h"
#include "foundation/crypto/PeerIdForm.h"
#include "lib/people/AccountCard.h"
#include "lib/people/ContactIdentity.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <string_view>
#include <utility>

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

// The card's text form, as pp-specs contracts/sharing/CARD.md bounds it.
constexpr size_t kMaxCardTextJsonBytes = 1536;
constexpr size_t kMaxCardTextChars = (kMaxCardTextJsonBytes * 4 + 2) / 3;
constexpr size_t kMaxCardNameCodePoints = 64;
constexpr size_t kMaxCardEntries = 8;
constexpr size_t kMaxCardReachHints = 8;
constexpr size_t kMaxCardDeviceHints = 5;
constexpr size_t kAccountIdBytes = 32;
constexpr std::string_view kAccountIdPrefix = "account:";

/** Valid UTF-8 of 1 to 64 code points with no control character (C0, DEL, C1): a card's name. */
bool IsCardName(const std::string_view text) {
  size_t count = 0;
  for (size_t i = 0; i < text.size();) {
    const auto lead = static_cast<unsigned char>(text[i]);
    size_t length = 0;
    uint32_t code = 0;
    if (lead < 0x80) {
      length = 1;
      code = lead;
    } else if ((lead & 0xE0) == 0xC0) {
      length = 2;
      code = lead & 0x1F;
    } else if ((lead & 0xF0) == 0xE0) {
      length = 3;
      code = lead & 0x0F;
    } else if ((lead & 0xF8) == 0xF0) {
      length = 4;
      code = lead & 0x07;
    } else {
      return false;
    }
    if (i + length > text.size()) {
      return false;
    }
    for (size_t k = 1; k < length; ++k) {
      const auto next = static_cast<unsigned char>(text[i + k]);
      if ((next & 0xC0) != 0x80) {
        return false;
      }
      code = (code << 6) | (next & 0x3F);
    }
    constexpr std::array<uint32_t, 5> kSmallest = {0, 0, 0x80, 0x800, 0x10000};
    if (code < kSmallest[length] || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF) || code < 0x20 ||
        (code >= 0x7F && code <= 0x9F)) {
      return false;
    }
    ++count;
    i += length;
  }
  return count >= 1 && count <= kMaxCardNameCodePoints;
}

/** `account:` and the unpadded base64url of 32 bytes, in its one spelling. */
bool IsAccountIdForm(const std::string& account_id) {
  if (account_id.rfind(kAccountIdPrefix, 0) != 0) {
    return false;
  }
  const std::string encoded = account_id.substr(kAccountIdPrefix.size());
  auto raw = Base64UrlDecode(encoded);
  return raw && raw.value().size() == kAccountIdBytes && Base64UrlEncode(raw.value()) == encoded;
}

/** A `messaging` entry's hints as a locator keeps them: its first relay and its devices, each within the card's bounds. */
void ReadCardReach(const Array* reach, ContactLocator& locator) {
  if (!reach) {
    return;
  }
  size_t hints = 0;
  for (const Value& item : reach->elements) {
    const Object* hint = asObject(item);
    if (!hint || hint->size() != 1 || hints == kMaxCardReachHints) {
      continue;
    }
    ++hints;
    if (const Object* relay = hint->getObject("relay")) {
      const RelayAddress named{
          .origin = relay->getString("origin").value_or(""),
          .relay_id = RelayId::Parse(relay->getString("relay_id").value_or("")).value_or(RelayId{})};
      if (locator.relay.origin.empty() && IsLocatorRelay(named)) {
        locator.relay = named;
      }
    } else if (auto device = hint->getString("device");
               device && IsMlDsaPeerIdForm(*device) && locator.devices.size() < kMaxCardDeviceHints) {
      locator.devices.push_back(*device);
    }
  }
}

Roe<ContactLocator> LocatorFromCardText(const std::string& text) {
  const size_t start = text.find(kCardTextPrefix) + std::string_view(kCardTextPrefix).size();
  size_t end = start;
  while (end < text.size() && IsBase64UrlChar(text[end])) {
    ++end;
  }
  if (end - start > kMaxCardTextChars) {
    return Error("The card is over 1536 bytes");
  }
  auto bytes = Base64UrlDecode(text.substr(start, end - start));
  if (!bytes) {
    return Error("The card does not decode");
  }
  if (bytes.value().size() > kMaxCardTextJsonBytes) {
    return Error("The card is over 1536 bytes");
  }
  auto json = TryParseObject(std::string(bytes.value().begin(), bytes.value().end()));
  if (!json) {
    return Error("The card is not a JSON object");
  }
  const std::string name = json->getString("name").value_or("");
  if (!IsCardName(name)) {
    return Error("The card's name is not 1 to 64 characters");
  }
  const Array* entries = json->getArray("entries");
  if (!entries || entries->elements.empty() || entries->elements.size() > kMaxCardEntries) {
    return Error("The card has not 1 to 8 entries");
  }
  for (const Value& item : entries->elements) {
    const Object* entry = asObject(item);
    if (!entry || entry->getString("type").value_or("") != "messaging") {
      continue;
    }
    ContactLocator locator{.account_id = entry->getString("account_id").value_or(""), .nickname = name};
    if (!IsAccountIdForm(locator.account_id)) {
      continue; // dropped, as the card's reader drops it
    }
    ReadCardReach(entry->getArray("reach"), locator);
    return locator;
  }
  return Error("The card names no one to message");
}

} // namespace

bool HoldsContactLocator(const std::string& text) {
  return text.find(kContactLocatorPrefix) != std::string::npos || text.find(kCardTextPrefix) != std::string::npos;
}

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

Roe<ContactLocator> FindContactLocator(const std::string& text) {
  if (text.find(kCardTextPrefix) != std::string::npos) {
    return LocatorFromCardText(text);
  }
  const size_t at = text.find(kContactLocatorPrefix);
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

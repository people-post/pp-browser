#include "lib/messaging/PeerDisplayResolver.h"

#include "core/people/ContactIdentity.h"
#include "core/people/ContactJson.h"
#include "core/types/Localized.h"
#include "core/types/Localized.h"
#include "common/MeshAlias.h"

#include <utility>

namespace pbr {

PeerDisplayResolver::PeerDisplayResolver(ContactsStore& contacts, PeerDisplaySources sources)
    : contacts_(contacts), sources_(std::move(sources)) {}

PeerDisplayLabel PeerDisplayResolver::ResolveDirectPeer(const std::string& peer_identity_kind,
                                                        const std::string& peer_identity_value) const {
  PeerDisplayLabel label;
  label.stable_id = peer_identity_value;
  if (peer_identity_value.empty()) {
    label.title = "Chat";
    return label;
  }

  std::optional<mesh::ContactIdKind> kind;
  if (!peer_identity_kind.empty()) {
    kind = ContactIdKindFromString(peer_identity_kind);
  }
  if (auto contact = contacts_.FindByIdentity(peer_identity_value, kind)) {
    if (*contact) {
      label.stable_id = ContactAvatarStableId(**contact);
      const std::string title = FormatContactTitle(**contact);
      if (!title.empty()) {
        label.title = title;
        label.trust = PeerLabelTrust::Contact;
        label.contact_id = (*contact)->id;
        return label;
      }
      label.contact_id = (*contact)->id;
    }
  }

  if (auto shadow = sources_.directory ? sources_.directory(peer_identity_value) : std::nullopt) {
    const std::string title = FormatDirectoryTitle(*shadow);
    if (!title.empty()) {
      label.title = title;
      label.peer_name = DirectoryHitName(*shadow);
      label.trust = PeerLabelTrust::DirectoryUnverified;
      return label;
    }
  }

  label.title = ShortPersonId(peer_identity_value);
  label.trust = PeerLabelTrust::RawId;
  return label;
}

PeerDisplayLabel PeerDisplayResolver::ResolveThread(const Thread& thread) const {
  if (thread.kind == ThreadKind::Group) {
    PeerDisplayLabel label;
    label.trust = PeerLabelTrust::Group;
    label.stable_id = thread.id;

    std::string shared;
    if (sources_.group_title && thread.group_id) {
      shared = sources_.group_title(*thread.group_id).value_or(std::string());
    }
    if (shared.empty()) {
      shared = thread.title;
    }
    if (shared.empty()) {
      shared = "Group chat";
    }

    if (!thread.local_title.empty()) {
      label.title = thread.local_title;
      if (shared != thread.local_title) {
        label.shared_title = shared;
      }
      return label;
    }
    label.title = shared;
    return label;
  }

  if (thread.kind == ThreadKind::Ai) {
    PeerDisplayLabel label;
    label.title = thread.title.empty() ? Localized(kProductNameKey) : thread.title;
    if (!thread.local_title.empty()) {
      label.title = thread.local_title; // the user's own name for the conversation wins over the automatic one
    }
    label.trust = PeerLabelTrust::Contact;
    label.stable_id = thread.id;
    return label;
  }

  PeerDisplayLabel label = ResolveDirectPeer(thread.peer_identity_kind, thread.peer_identity_value);
  if (label.title.empty() && !thread.title.empty()) {
    // Prefer short form of stored title when identity is empty.
    label.title = ShortPersonId(thread.title);
  }
  return label;
}

PeerDisplayLabel PeerDisplayResolver::ResolveSender(const std::string& sender_contact_id) const {
  PeerDisplayLabel label;
  if (sender_contact_id == kLocalSelfContactId) {
    label.title = Localized("chat.sender.you");
    label.trust = PeerLabelTrust::Contact;
    return label;
  }
  if (sender_contact_id == kAiAssistantContactId) {
    label.title = "AI";
    label.trust = PeerLabelTrust::Contact;
    return label;
  }
  if (auto contact = contacts_.Get(sender_contact_id)) {
    if (*contact) {
      const std::string title = FormatContactTitle(**contact);
      if (!title.empty()) {
        label.title = title;
        label.trust = PeerLabelTrust::Contact;
        label.contact_id = sender_contact_id;
        label.stable_id = ContactAvatarStableId(**contact);
        return label;
      }
    }
  }
  // Sender may be a raw Account ID (inbound stranger threads).
  return ResolveDirectPeer(ContactIdKindToString(mesh::ContactIdKind::Account), sender_contact_id);
}

} // namespace pbr

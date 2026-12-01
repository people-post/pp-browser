#pragma once

#include "lib/messaging/AttachmentDownloadPolicy.h"
#include "lib/conversation/GroupTypes.h"
#include "mesh/types/AddressDisclosure.h"
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

/** Inbound group-invite + attachment download policy projected from ProfilePreferences. */
struct HubPolicyPrefs {
  GroupInvitePolicy group_invite_policy = GroupInvitePolicy::Everyone;
  AttachmentDownloadPolicy attachment_download_policy = AttachmentDownloadPolicy::Smart;
  /** "Download everything" (AlwaysAuto) on Wi-Fi / on the mobile network; neither ticked: Smart. */
  bool attachment_auto_on_wifi = true;
  bool attachment_auto_on_cellular = false;
  /** Who may invite us into a live session (the stored "call_invite_policy": who can call me); the participants'. */
  mesh::InboundAudience live_session_invite_policy = mesh::InboundAudience::Everyone;

  bool operator==(const HubPolicyPrefs& other) const {
    return group_invite_policy == other.group_invite_policy &&
           live_session_invite_policy == other.live_session_invite_policy &&
           attachment_download_policy == other.attachment_download_policy &&
           attachment_auto_on_wifi == other.attachment_auto_on_wifi &&
           attachment_auto_on_cellular == other.attachment_auto_on_cellular;
  }
  bool operator!=(const HubPolicyPrefs& other) const { return !(*this == other); }
};

} // namespace pbr

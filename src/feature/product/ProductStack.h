#pragma once

#include "feature/conversations/ConversationsHub.h"
#include "feature/conversations/HubSettings.h"
#include "feature/conversations/ProfileData.h"
#include "feature/product/MessagingPeoplePickerPorts.h"
#include "feature/product/BroadcastParticipant.h"
#include "feature/product/CallsParticipant.h"
#include "feature/product/ProductMesh.h"

#include <memory>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

class ConversationsFacade;

/**
 * The app's profile session and feature-level composition (capability-repos CR029 move 2a): the profile's stores and
 * data objects (ProfileData, opened on the app's storage), the mesh (ProductMesh, built for the profile's role), the
 * conversations hub on it, and the features that ride the hub — calls and live broadcast — registered as its
 * participants. Conversations never names calls, broadcast or the node role; this is where they meet.
 *
 * One per app: a profile opens (OpenProfile) and closes (CloseProfile) on it, at start, at a reset and at quit. The
 * session opens the profile before the hub initializes on it and closes it after the hub's Shutdown; the hub and the
 * participants borrow it in between. A quit whose quiesce timed out leaks the whole stack, the profile with it.
 */
class ProductStack {
public:
  ProductStack();
  /** Closes the profile (the hub shut down while the participants are still alive), then lets them go. */
  ~ProductStack();
  ProductStack(const ProductStack&) = delete;
  ProductStack& operator=(const ProductStack&) = delete;

  /**
   * Opens the profile at `profile_data_dir` on the app's storage and initializes the hub on it. A no-op while the hub
   * is initialized. When the hub's Initialize fails the profile stays open (and borrowed) until the next OpenProfile
   * replaces it or the stack goes, as the hub kept it when it owned it.
   */
  Roe<void> OpenProfile(const HubSettings& settings, const std::string& profile_data_dir);
  /** The hub's Shutdown, then the profile closes. A no-op while the hub is not initialized (nothing is closed). */
  void CloseProfile();
  /**
   * The open profile's stores and data objects; null before OpenProfile and after CloseProfile. UI thread (and the
   * calls' roster reads on their owner, as the hub's GroupRosterOrNull was read).
   */
  ProfileData* Profile() { return profile_.get(); }

  ConversationsHub& Hub() { return *hub_; }
  CallsParticipant& Calls() { return calls_; }
  /** The app's mesh and its neutral objects (reach, the media relay client). */
  ProductMesh& Mesh() { return mesh_; }
  BroadcastParticipant& Broadcast() { return broadcast_; }

  /** Let the facade answer call questions about threads. */
  void BindFacade(ConversationsFacade& facade);
  /** The people picker's ports, call participants included. */
  MessagingPeoplePickerPorts PeoplePickerPorts();

private:
  // The profile goes last: everything below borrows it. The mesh goes after the hub (the hub's shutdown gives it
  // back); the hub after its participants, which unbind from its registry on the way down.
  std::unique_ptr<ProfileData> profile_;
  ProductMesh mesh_;
  std::unique_ptr<ConversationsHub> hub_;
  CallsParticipant calls_;
  BroadcastParticipant broadcast_;
};

} // namespace pbr

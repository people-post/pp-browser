#pragma once

#include "feature/conversations/HubPolicyPrefs.h"
#include "feature/conversations/ProfileData.h"
#include "common/NetworkChange.h"
#include "mesh/host/LocalNetworkChange.h"
#include "common/Error.h"
#include "lib/conversation/IGroupRosterStore.h"

#include <functional>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

class IDekConsumer;

/**
 * A feature riding the profile session (ProductStack, capability-repos CR029 move 2a step 2a-3): calls, live
 * broadcast. The session runs it at the points of the profile's life, which messaging (the session's messaging part,
 * the conversations hub) reports to the session as they happen: the session calls its participants in registration
 * order, and in reverse on the way down (OnMeshMediaDetach, OnMeshStopping, OnMeshStopped, OnShutdownRequested,
 * OnTeardownStarting, OnMessagingDropped, OnShutdown, and the DEK consumers' unregistering).
 *
 * A participant takes what it rides from the session it is built with: the profile (ProductStack::Profile, handed to
 * OnStoresOpened), the runtimes (ProductStack::Runtimes), the mesh (ProductStack::Mesh) and messaging's own objects
 * (ProductStack::Hub: the orchestrator, the router, the groups, the inbox) and the session's mesh part
 * (ProductStack::MeshPart: what the mesh's reach reads, the prefetch, the ephemeral listen).
 *
 * Threads: each hook runs on the thread the hub reports it on (HubLifecycleListener): the hub's (UI) thread unless
 * noted.
 */
class SessionParticipant {
public:
  virtual ~SessionParticipant() = default;

  // --- The profile ---------------------------------------------------------------------------------------------
  /**
   * The profile's stores are open (the session's, `profile`), no messaging, no mesh yet. An error fails the profile's
   * opening. UI.
   */
  virtual Roe<void> OnStoresOpened(ProfileData& profile) { return {}; }
  /** Vault-backed state the participant owns: registered and unregistered with messaging's own (UI). */
  virtual std::vector<IDekConsumer*> DekConsumers() { return {}; }
  /**
   * A messaging stack was built: once at the profile's opening (UI), again at an unlock after a discarded bring-up
   * (the unlock's thread: UI, or the PIN unlock's worker).
   */
  virtual void OnMessagingBuilt() {}
  /** The policy prefs: after a messaging stack is built (its thread) and on every change (UI). */
  virtual void OnPolicyPrefs(const HubPolicyPrefs& prefs) {}
  /** The profile's teardown starts: drop callbacks into UI-bound objects (UI). */
  virtual void OnTeardownStarting() {}
  /**
   * The messaging stack is going (the mesh has stopped): drop what holds it. The teardown (UI), or a discarded bring-up
   * (the unlock's thread, or the mesh bring-up worker).
   */
  virtual void OnMessagingDropped() {}
  /** The teardown's last step for the participants: free everything (DEKs already unregistered) (UI). */
  virtual void OnShutdown() {}

  // --- The mesh: the session's mesh part runs these (SessionMesh, step 2a-4): started on the bring-up worker,
  // refreshed on UI, stopped where messaging goes ------------------------------------------------------------
  /** The mesh's media objects (connectivity, media relay) are about to be rewired: let go of them. */
  virtual void OnMeshMediaDetach() {}
  /** Mesh services are up for the first time on this mesh, its media objects wired (the bring-up worker). */
  virtual void OnMeshServicesStarted() {}
  /** The media objects were rewired after a detach (a capability refresh, UI). */
  virtual void OnMeshMediaRebound() {}
  /**
   * The mesh is stopping: let go of it. `abort_circuits` unblocks in-flight circuit waits. The bring-up worker (a
   * restart), the teardown (UI), or a discarded bring-up.
   */
  virtual void OnMeshStopping(const std::function<void()>& abort_circuits) {}
  /** The mesh host stopped (its workers joined): free what used it. Same thread as OnMeshStopping. */
  virtual void OnMeshStopped() {}

  // --- Changes -------------------------------------------------------------------------------------------------
  /** Our public mapping moved (a NAT rebind, a network change's re-probe). UI. */
  virtual void OnObservedAddressChanged() {}
  /**
   * A group's roster changed (a group call drops who is gone). On the writer's thread, maybe under the roster lock:
   * post, do not block.
   */
  virtual void OnGroupRosterChanged(const GroupRosterChange& change) {}
  /**
   * The device's network changed. Any thread. `local` is what the mesh made of it; null for the baseline report
   * (generation 0), which only classifies.
   */
  virtual void OnLocalNetworkChanged(const NetworkChange& change, const mesh::LocalNetworkChange* local) {}
  /** Shutdown was requested (the app's quit or reset, through the session): unblock waits. Any thread. */
  virtual void OnShutdownRequested() {}

  /** Mobile: whether an ephemeral listen should stay up for this participant (an active call). The bring-up or UI. */
  virtual bool WantsEphemeralListen() const { return false; }
};

} // namespace pbr

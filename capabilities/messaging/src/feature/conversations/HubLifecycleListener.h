#pragma once

#include "feature/conversations/HubPolicyPrefs.h"
#include "common/NetworkChange.h"
#include "mesh/host/LocalNetworkChange.h"
#include "common/Error.h"
#include "lib/messaging/IGroupRosterStore.h"

#include <functional>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

class ProfileSecretsEngine;

/**
 * Who hears the hub's lifecycle: one listener, the app's profile session (feature/product's ProductStack, capability-
 * repos CR029 move 2a step 2a-3). The session runs the features riding the profile at these points, in its own
 * order; the hub only says where it is — at the points, on the threads and in the order it always
 * drove its participants — and never knows what rides it.
 *
 * Set on the hub before Initialize (ConversationsHub::SetLifecycleListener) and cleared after its Shutdown, before the
 * listener goes. Read from any thread. Threads below are the hub's: "the hub's thread" is the UI thread, except where
 * noted.
 */
class HubLifecycleListener {
public:
  virtual ~HubLifecycleListener() = default;

  // --- The profile (Initialize / Shutdown) -------------------------------------------------------------------
  /**
   * The profile's stores are borrowed and our relays open (no messaging, no mesh yet). An error fails initialization.
   * Initialize's thread (UI).
   */
  virtual Roe<void> OnStoresOpened() { return {}; }
  /** Register the vault-backed state of what rides the hub with the profile's secrets (Initialize's thread, UI). */
  virtual void RegisterDekConsumers(ProfileSecretsEngine& secrets) {}
  /**
   * Unregister it, before the mesh stops (Shutdown's thread, UI). The hub's own consumers are unregistered just before.
   */
  virtual void UnregisterDekConsumers(ProfileSecretsEngine& secrets) {}
  /**
   * A messaging stack was built: once at Initialize (UI), again at an unlock after a discarded bring-up
   * (EnsureMessagingReady's thread: UI, or the PIN unlock's worker).
   */
  virtual void OnMessagingBuilt() {}
  /** The policy prefs: after a messaging stack is built (its thread, as above) and on every change (Apply: UI). */
  virtual void OnPolicyPrefs(const HubPolicyPrefs& prefs) {}
  /** Shutdown starts: drop callbacks into UI-bound objects (UI). */
  virtual void OnTeardownStarting() {}
  /**
   * The messaging stack is going (the mesh has stopped): drop what holds it. Shutdown (UI), or a discarded bring-up
   * (EnsureMessagingReady's thread, or the mesh bring-up worker).
   */
  virtual void OnMessagingDropped() {}
  /** Shutdown's last step for what rides the hub: free everything (its DEK consumers are unregistered) (UI). */
  virtual void OnShutdown() {}

  // --- The mesh (StartMesh on the bring-up worker; a capability refresh on UI; StopMesh where it runs) -------------
  /** The mesh's media objects (reach, the media relay client) are about to be rewired: let go of them. */
  virtual void OnMeshMediaDetach() {}
  /** The mesh services are up for the first time on this mesh, its media objects wired (the bring-up worker). */
  virtual void OnMeshServicesStarted() {}
  /** The media objects were rewired after a detach (a capability refresh, UI). */
  virtual void OnMeshMediaRebound() {}
  /**
   * The mesh is stopping: let go of it. `abort_circuits` unblocks in-flight circuit waits. Where StopMesh runs: the
   * bring-up worker (a restart), Shutdown (UI), or a discarded bring-up.
   */
  virtual void OnMeshStopping(const std::function<void()>& abort_circuits) {}
  /** The mesh host stopped (its workers joined): free what used it. Same thread as OnMeshStopping. */
  virtual void OnMeshStopped() {}

  // --- Changes -----------------------------------------------------------------------------------------------
  /** Our public mapping moved (a NAT rebind, a network change's re-probe). UI (posted from the probe). */
  virtual void OnObservedAddressChanged() {}
  /**
   * A group's roster changed (a group call drops who is gone). On the writer's thread, maybe under the roster lock:
   * post, do not block.
   */
  virtual void OnGroupRosterChanged(const GroupRosterChange& change) {}
  /**
   * The device's network changed. Any thread (the OS monitor's, a test's). `local` is what the mesh made of it; null
   * for the baseline report (generation 0), which only classifies.
   */
  virtual void OnLocalNetworkChanged(const NetworkChange& change, const mesh::LocalNetworkChange* local) {}
  /** Shutdown was requested (RequestShutdown): unblock waits. Any thread. */
  virtual void OnShutdownRequested() {}

  /**
   * Mobile: whether an ephemeral listen should stay up for what rides the hub (an active call). Where the hub decides
   * its LAN advertisement and admission (the bring-up worker or UI).
   */
  virtual bool WantsEphemeralListen() const { return false; }
};

} // namespace pbr

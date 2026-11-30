#pragma once

#include "mesh/connectivity/MeshConnectivity.h"
#include "mesh/host/MeshHost.h"
#include "mesh/reachability/Reachability.h"
#include "mesh/types/AddressDisclosure.h"

#include <cstddef>
#include <functional>
#include <string>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

/**
 * What messaging reads of the mesh it rides, from the mesh's owner (feature/product's `ProductMesh`, capability-repos
 * CR018). Messaging never builds, starts or stops the mesh: the profile session brings it up and takes it down (CR029
 * move 2a step 2a-4: the hub says when, through its HubLifecycleListener) and tells messaging when its transports
 * attach and detach (ConversationsHub::AttachToMesh / DetachFromMesh). Through this port the hub reaches the running
 * mesh for its own work (its transports, a card's reach to a device, the registration's addresses) and answers the
 * facade and the status bar as it always did (reachability, the probe, the last start error, the link count).
 *
 * Set on the hub before Initialize; it outlives the hub. Any thread unless noted.
 */
class HubMeshOwner {
public:
  virtual ~HubMeshOwner() = default;

  /** The running mesh, from a start that succeeded to its release (null otherwise). */
  virtual mesh::MeshHost* Host() = 0;
  /** Reaching peers on the mesh (dial registry, circuits, rendezvous): messaging reaches peers through it too. */
  virtual mesh::MeshConnectivity& Connectivity() = 0;
  /** Who may learn our address (the session decides, the owner publishes); outlives the mesh and messaging. */
  virtual const mesh::AddressDisclosureGate& AddressDisclosure() const = 0;
  /** The mesh's reachability as last measured (empty while no mesh runs). */
  virtual mesh::ReachabilitySnapshot Reachability() const = 0;
  /** Why the last mesh start failed (empty when it did not). For Network settings. */
  virtual std::string LastError() const = 0;
  /** Probe reachability again (the settings' Retest); `try_upnp` maps the port first. No-op while no mesh runs. */
  virtual void RunReachabilityProbe(bool try_upnp) = 0;
  /** Try a UPnP port mapping (inside a probe). No-op while no mesh runs. */
  virtual void TryUpnpPortMapping() = 0;
  /**
   * The mesh's link count as its io lane last published it (the status bar's traffic popover). Never takes the io lock
   * (#816). 0 while no mesh runs.
   */
  virtual size_t LinkCount() const = 0;
  /**
   * The app's callback when reachability was measured again, or a Node's outbound-only state lasted (the banner).
   * Set and cleared on the UI thread; nullptr clears it. Run on the UI thread or the coordinator's tick; once a clear
   * returns it never runs again.
   */
  virtual void SetOnReachabilityUpdated(std::function<void()> callback) = 0;
};

} // namespace pbr

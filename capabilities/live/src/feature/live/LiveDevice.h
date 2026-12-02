#pragma once

#include "amp/L1/Clock.h"
#include "domain/call_media/ICallMediaTransport.h"
#include "feature/live/CallMediaDoorway.h"
#include "feature/live/LiveSendPort.h"
#include "lib/live/CallMediaSeat.h"
#include "mesh/media_plane/MediaRelayAttach.h"

#include <memory>
#include <mutex>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

/** The mesh's relay client as a session's seat and frames reach it, published whole (DESIGN § Threads rule 2). */
struct LiveRelayView {
  /** The relay client and the mesh objects an attach goes through (null relay: the mesh has none now). */
  mesh::MediaRelayAttachPorts ports;
  /** Frames to the client (null: no client); closed before the client goes. */
  std::shared_ptr<LiveSendPort> send;
};

/**
 * This device's side of every live session (live-sessions S3, DESIGN § Components; LS006): what is one per device
 * and never a "current session" — the media seat (`CallMediaSeat`: one session has the media, V036 / V055 3), the
 * pair doorway (`CallMediaDoorway`: an inbound pair hello parked until its key, handed to the session it names), and
 * the mesh's one relay client (L013) as a published view with its send port. The app's session (`ProductStack`)
 * builds it and lends it to the products' runners (calls today, broadcast in S6); a product's stack built without one
 * (tests, probes) builds its own.
 *
 * Passive (LS006): it never posts, schedules or waits; the runner that holds it drives it, on the owner
 * (`kMediaSessionsOwner`). `Relay()` is safe from any thread (it reads the published view).
 */
class LiveDevice {
public:
  LiveDevice();
  LiveDevice(const LiveDevice&) = delete;
  LiveDevice& operator=(const LiveDevice&) = delete;

  // --- The media seat ---------------------------------------------------------------------------
  CallMediaSeat& Seat() { return *seat_; }
  const CallMediaSeat& Seat() const { return *seat_; }

  // --- The pair doorway -------------------------------------------------------------------------
  /**
   * A doorway on `transport` (the pair transport now), replacing the one before; `clock` times a parked hello's key
   * wait. The product sets its outbox and ports.
   */
  CallMediaDoorway& BuildDoorway(ICallMediaTransport& transport, const pp::adp::Clock& clock);
  /** The doorway now (null: none, the pair transport is gone). */
  CallMediaDoorway* Doorway() const { return doorway_.get(); }
  /** The pair transport goes: its doorway goes with it. */
  void DropDoorway() { doorway_.reset(); }

  // --- The relay client -------------------------------------------------------------------------
  /**
   * The mesh's relay client now (L015's order: the old client's port closes first — a frame on its way is waited out,
   * none reaches it after — then the new view is published with a port onto the new client).
   */
  void SetRelay(const mesh::MediaRelayAttachPorts& ports);
  /** The relay view now (any thread). */
  std::shared_ptr<const LiveRelayView> Relay() const;

  /**
   * The product that held it let go (its stack was released): a fresh seat, no doorway, the relay's port closed and
   * no relay — as a newly built device, for the next one.
   */
  void Reset();

private:
  std::unique_ptr<CallMediaSeat> seat_ = std::make_unique<CallMediaSeat>();
  std::unique_ptr<CallMediaDoorway> doorway_;
  mutable std::mutex relay_mu_;
  std::shared_ptr<const LiveRelayView> relay_;
};

} // namespace pbr

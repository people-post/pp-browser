#pragma once

#include "domain/call_media/ICallMediaTransport.h"
#include "feature/live/CallMediaInboundReply.h"
#include "common/runtime/OwnerOutbox.h"
#include "common/Module.h"
#include "amp/L1/Clock.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/** The device's doorway for inbound call media (V056). */
namespace doorway_event {

/** An inbound hello arrived (transport I/O). */
struct InboundHello {
  std::shared_ptr<CallMediaInboundReply> hello;
};
/** A media key landed: answer parked hellos that can be answered now. */
struct KeyAvailable {};
/** Re-check parked hellos (re-armed while any is parked). */
struct KeyPollTick {};

} // namespace doorway_event

using DoorwayEvent = std::variant<doorway_event::InboundHello, doorway_event::KeyAvailable, doorway_event::KeyPollTick>;

/** An inbound call-media hello the transport is asking us to accept. */
struct CallMediaInboundHello {
  std::string call_id;
  uint32_t media_epoch = 1;
  /** Dialer's mesh PeerId (the link it arrived on). */
  std::string peer_id;
};

/** What the product decides about inbound bundles. All run on the owner. */
struct CallMediaInboundPorts {
  /** Session exists and still wants media; false → reject the hello. */
  std::function<bool(const std::string& call_id)> session_open;
  /** Epoch key for the hello, if already stored. */
  std::function<std::optional<ByteVector>(const std::string& call_id, uint32_t epoch)> load_key;
  /** Ask for the key to be fetched (e.g. inbox sync); called while waiting. */
  std::function<void(const std::string& call_id)> request_key;
  /** Bundle accepted (key found): the call's 1:1 path takes it and returns its callbacks. */
  std::function<CallMediaDirectCallbacks(const CallMediaInboundHello& hello)> on_accepted;
};

/**
 * The device's doorway for inbound 1:1 call media (V056, device level): it owns the transport's
 * inbound handler and hands each hello to the call it names. A hello is accepted once its epoch key
 * is available — the offerer often dials before the relay delivers the key — so it is parked on the
 * owner (bounded, asking for the key meanwhile) and answered when the key lands, the call's
 * session ends, the deadline passes or the doorway shuts down. No thread waits. Holds no call of its
 * own: a call id only names where a hello goes.
 *
 * Threading: passive, on the owner (`kMediaSessionsOwner`; LiveDevice holds it, the product drives it). Hellos and its timer come back through its outbox as
 * `DoorwayEvent`s, handled by `Handle`. `NotifyKeyAvailable()` is safe from any thread.
 */
class CallMediaDoorway : public Module {
public:
  /**
   * `clock` (its owner's: `MonotonicClock`, steady_clock, in the product; a test's `VirtualClock`) times a parked
   * hello's key wait; it outlives the doorway.
   */
  CallMediaDoorway(ICallMediaTransport& transport, const pp::adp::Clock& clock);
  ~CallMediaDoorway() override;
  CallMediaDoorway(const CallMediaDoorway&) = delete;
  CallMediaDoorway& operator=(const CallMediaDoorway&) = delete;

  /** Where its events go; installs the inbound handler once the ports are set too. */
  void SetOutbox(OwnerOutbox<DoorwayEvent> outbox);
  /** The inbound decisions; the handler is installed once the outbox is bound too. */
  void SetPorts(CallMediaInboundPorts ports);
  /** One of its own events, back on the owner. */
  void Handle(DoorwayEvent& event);
  /** A media key landed — wake hellos waiting for one. */
  void NotifyKeyAvailable();
  /** Release waiting hellos and drop the inbound handler (late hellos NACK at the transport). */
  void Shutdown();

  /** Inbound hello key wait budget (<= 0 = production default). */
  void SetKeyWaitMsForTest(int wait_ms);

private:
  /** A hello parked until its key lands (or the session ends / the deadline passes). */
  struct PendingHello {
    std::shared_ptr<CallMediaInboundReply> reply;
    /** On the doorway's clock (ms). */
    int64_t deadline_ms = 0;
  };

  void InstallHandler();
  void OnHello(std::shared_ptr<CallMediaInboundReply> hello);
  /** Fills params.media_key when the epoch key is stored. */
  bool TryLoadKey(CallMediaDirectConnectParams& params) const;
  void Accept(CallMediaInboundReply& reply);
  /** Answer each parked hello that can be answered now; `ask_again` re-requests missing keys. */
  void RecheckPending(bool ask_again);
  void ArmKeyPoll();
  /** NACK every parked hello (shutdown / destruction). */
  void RejectPending(const char* why);

  ICallMediaTransport& transport_;
  const pp::adp::Clock& clock_;
  OwnerOutbox<DoorwayEvent> outbox_;
  CallMediaInboundPorts ports_;
  bool ports_set_ = false;
  bool installed_ = false;
  std::atomic<bool> shut_down_{false};
  std::vector<PendingHello> pending_;
  OwnerExecutor::TimerId key_poll_timer_id_ = 0;
  int key_wait_ms_;
};

} // namespace pbr

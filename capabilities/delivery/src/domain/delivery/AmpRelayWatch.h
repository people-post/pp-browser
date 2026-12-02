#pragma once

#include "lib/delivery/RelayTransport.h"
#include "mesh/host/MeshPorts.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

/**
 * A held `watch` on one relay over Amp, so a connected device need not poll (pp-specs contracts/relay/AMP.md § watch;
 * node-relay NR4 step 4). It opens a channel to the relay's PeerId on `/pp/rpc/relay/1.0.0` with no read timeout and
 * sends `{op: "watch", body}`, the body a fresh signed `poll_inbox` one; the relay keeps the channel and says
 * `{op: "mail"}` when mail arrives for the account, `{op: "ping"}` every 30 s otherwise.
 *
 * - `on_mail` runs on each mail and on each (re)opening, since mail may have come while it was closed: the owner polls.
 * - A refused watch is answered like any call (an answer frame) and closed: `on_refused` hears the answer
 *   (`not_registered`: register again) and the watch waits out its back-off, the longest for a 4xx.
 * - After a close, a failure or `silence_ms` (90 s) without a frame it opens again, signed again: first after
 *   `first_retry_ms` (2 s), doubling to `max_retry_ms` (5 min); any frame heard resets the back-off.
 *
 * The relay is dialled as AmpRelayTransport dials it (the plain links, RelayDialHints). Threads: Start and Stop from
 * any thread; signing and the callbacks run on `post_worker`'s thread (none: inline); the link calls are asynchronous
 * and nothing parks. Callbacks that come after Stop or a later opening are ignored; the watch may be destroyed at any
 * time after Stop.
 */
class AmpRelayWatch {
public:
  using WorkerPost = std::function<void(std::function<void()>)>;
  using IoAfter = std::function<void(std::chrono::milliseconds, std::function<void()>)>;

  struct Options {
    /** The plain links (the mesh's; they outlive the watch). */
    mesh::IChatPeerLinks* links = nullptr;
    std::string relay_peer_id;
    std::vector<std::string> hints;
    /** A fresh signed `poll_inbox` body (RelayMailboxClient::SignedPollInboxBody), on the worker. */
    std::function<Roe<Object>()> signed_body;
    /** Mail may be waiting: poll the relay. On the worker. */
    std::function<void()> on_mail;
    /** The relay refused the watch with this answer. On the worker. */
    std::function<void(const RelayAnswer& answer)> on_refused;
    WorkerPost post_worker;
    /** Timers (MeshRuntime::PostAfter): the back-off and the silence check. Required. */
    IoAfter post_after;
    /** Monotonic ms: when a frame was last heard. None: the steady clock. */
    std::function<int64_t()> now_ms;
    int64_t silence_ms = 90'000;
    int64_t first_retry_ms = 2'000;
    int64_t max_retry_ms = 300'000;
  };

  explicit AmpRelayWatch(Options options);
  ~AmpRelayWatch();
  AmpRelayWatch(const AmpRelayWatch&) = delete;
  AmpRelayWatch& operator=(const AmpRelayWatch&) = delete;

  void Start();
  void Stop();
  /** A watch is held now: its channel open and the watch sent. */
  bool Watching() const;

private:
  struct State;
  std::shared_ptr<State> state_;
};

} // namespace pbr

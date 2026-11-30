#pragma once

#include "common/Error.h"
#include "common/thread/ThreadTypes.h"

#include <memory>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * What the app does to a received row on each side of its append (CR029 move 3, step 3d-5): the receive's thread steps
 * (ThreadReceivePipeline) store a chat copy's row and call these around the store; messaging fills them (its rows'
 * withdrawals and edits, the reaction cap: MessageRowSteps), and files a sibling's sent copy through them too.
 *
 * On a chat copy both run inside its turn in its timeline (ThreadTimelineIngest::Turn), between the copy's sync state
 * and its commit: they, and every hook they call, must never ingest again (a receive, a relay batch: it would wait for
 * the turn it is in), never take the hub's relay ingest lock (relay_ingest_mu_, taken before the turn), and never wait
 * for another worker that might. Reading and writing the store, and posting work, are what they do.
 */
class IInboundRowSteps {
public:
  /** What BeforeAppend found that AfterAppend needs: the implementation's own. */
  class Found {
  public:
    virtual ~Found() = default;
  };
  /** One row's way through the steps: what they found before its append, and what they tell the receive. */
  struct Pass {
    std::unique_ptr<Found> found;
    /** No unread count, preview or notice for the row (an edit, a withdrawal). */
    bool quiet = false;
    /** Its sender withdrew the row (a delete for everyone), or the row is the withdrawal. */
    bool deleted_by_sender = false;
  };

  virtual ~IInboundRowSteps() = default;

  /**
   * Before `row` (its thread, id and sender set) is appended: the row may change (stored withdrawn, an edit applied to
   * it or blanked). An error refuses it: it is not stored (a chat copy's receive marks it ReactionRejected and consumes
   * its seq). `pass` keeps what the steps found and noted, refused or not.
   */
  virtual Roe<void> BeforeAppend(ThreadMessage& row, Pass& pass) = 0;
  /** After the row BeforeAppend saw was appended (`stored`), with its `pass`. Not called when the append failed. */
  virtual void AfterAppend(const ThreadMessage& stored, Pass& pass) = 0;
};

} // namespace pbr

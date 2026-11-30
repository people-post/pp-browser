#pragma once

#include "common/Error.h"

#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * What our relays ask of the account's registrations (capability-repos CR029 2c; profile-model PM014: the account
 * registers once per provider, today at the provider's relay, the relay being the registrar). RelayAccess is relays
 * only: it asks the account whether it is registered at a relay of ours, and tells it when a relay says it is not.
 * account's ProviderRegistrations answers; the owner (the conversations hub) hands it over (RelayAccess::Ports).
 */
class AccountRegistrations {
public:
  virtual ~AccountRegistrations() = default;

  /** The Account ID our relays know us by, once registered (empty: not registered). Any thread, messaging up. */
  virtual std::string RegisteredAccountId() = 0;
  /** Another relay of ours (not the preferred one) holds our registration (this run). Any thread. */
  virtual bool RegisteredAt(const std::string& origin) = 0;
  /**
   * A relay of ours answered `not_registered` / `registration_expired` (MR007 self-heal; a worker, messaging up): our
   * registration there is made again (a relay not ours: nothing of ours is there).
   */
  virtual void NotRegisteredAt(const std::string& origin) = 0;
  /** Registers on our other relays that are due, off the caller's thread. */
  virtual void RegisterOnOtherRelaysSoon() = 0;
  /** That relay leaves our list: our registration there is revoked (with the account's push devices there). Blocks. */
  virtual Roe<void> Leave(const std::string& origin) = 0;
  /** A relay Leave left stays ours after all (the list change did not go through): registered on again. */
  virtual void Rejoin(const std::string& origin) = 0;
};

} // namespace pbr

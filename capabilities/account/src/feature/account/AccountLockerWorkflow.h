#pragma once

#include "core/people/PeerCards.h"
#include "core/net/LockerClient.h"
#include "core/people/AccountLocker.h"
#include "core/people/ContactsStore.h"
#include "core/people/IdentityStore.h"
#include "core/people/OwnCards.h"

#include "common/Error.h"
#include "common/Module.h"

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/** How one account-locker sync attempt ended (the "Syncing…" indicator after linking or a phrase restore). */
enum class AccountSyncResult {
  Synced,    // the locker was read and written, with changes or without
  Failed,    // it ran and failed (offline, the provider refused): a later attempt may succeed
  CannotSync // it can never run on this device as it is now: no recovery seed, not registered, or signed out
};

/**
 * True when a locker sync can never run in this state, whatever is retried: the account has no recovery seed (from
 * before M023), this device is not registered, or it was signed out (taken off the account). Not for "not yet" states
 * (messaging still starting, offline): those stay pending.
 */
bool LockerSyncImpossible(bool has_recovery_seed, bool registered, bool signed_out);

/**
 * The account locker as a product step (multi-device M023 s3): publish this account's state to the locker
 * provider (the relay) sealed under keys from the recovery seed, and fetch / open a locker from a seed (restore).
 * The relay half of a write is signed by the account; the snapshot by the locker key. Any thread (blocking I/O).
 */
class AccountLockerWorkflow : public Module {
public:
  /** Where the groups, card floors and grants come from (null-safe: missing ones are left out). */
  struct Sources {
    std::function<Roe<std::vector<AccountStateGroup>>()> groups;
    std::function<Roe<std::vector<PeerCardFloor>>()> card_floors;
    /**
     * Groups the locker holds as dissolved by the owner (G016), taken here at a sync: the account's own state, so
     * a device that missed the dissolve (it was off) ends the group too. Null: not taken.
     */
    std::function<void(const std::vector<AccountStateGroup>&)> take_dissolved;
    /**
     * Live groups the locker holds that this device knows nothing of (neither as a member nor as a left / dissolved
     * tombstone), taken here at a sync: a linked device's first sync brings the account's groups (rosters and the
     * owner-signed statements, no messages), as a phrase restore does. Null: not taken.
     */
    std::function<void(const std::vector<AccountStateGroup>&)> take_groups;
    /** The grants given to us that this device holds (multi-relay MR005), for the locker. Null: none published. */
    std::function<Roe<std::vector<AccountStateGrant>>()> grants;
    /**
     * The grants the locker holds, taken here at a sync: another device of the account received them, and this one
     * (a restored or linked device) needs them for its own sends. The taker checks each. Null: not taken.
     */
    std::function<void(const std::vector<AccountStateGrant>&)> take_grants;
    /**
     * The account's devices as this device knows them (its card's list, this device's PeerId): which names to keep
     * and which device the default name is for. Null or an error: the card is unknown, no default name is added.
     */
    std::function<Roe<OwnDeviceList>()> own_devices;
    /** The system's name for this device, read once at startup (the hub's copy); empty: unknown. */
    std::function<std::string()> own_system_name;
    /** Our relays as our newest card lists them (My relays), for the locker; null or empty: none published. */
    std::function<AccountStateRelays()> relays;
  };

  AccountLockerWorkflow(IdentityStore& identity, ContactsStore& contacts, Sources sources);

  /**
   * The provider to write to and read from (the relay); null: none configured. Shared: a sync in flight keeps the
   * client it started with when the org's registration URL changes. Any thread.
   */
  void SetClient(std::shared_ptr<ILockerClient> client);
  /** After a sync stored a new version (the account's other devices are worth telling). Any thread. */
  void SetOnWritten(std::function<void()> callback) { on_written_ = std::move(callback); }
  /** Where the highest version this device has seen of each locker is kept (`account_locker.json`; empty: memory). */
  void SetDataDir(std::string data_dir);

  /**
   * The device names as this device has them: the last merge with the locker, plus its own edits not yet
   * published. Also kept in `account_locker.json`. Never logged. Removal tombstones are in it (`removed`, no name):
   * the caller shows only the live ones.
   */
  std::vector<DeviceNameEntry> DeviceNames() const;
  /**
   * Give a device a name (its own, or by the main device another's — who may is the caller's rule): through
   * NormalizeDeviceName, then stored with `at = max(now_ms, its old at + 1)`. False, nothing written, when the name
   * is empty after that, is the name the device has already (`at` moves only when the name changes) or the device
   * was removed (a tombstone: not renamed). The caller publishes.
   */
  bool SetDeviceName(const std::string& peer_id, const std::string& name, int64_t now_ms);
  /**
   * A device was taken off the account: its entry becomes a removal tombstone (`at = max(now_ms, its old at + 1)`),
   * which wins over its older name on every device and is published like any entry. The caller publishes.
   */
  void ForgetDeviceName(const std::string& peer_id, int64_t now_ms);

  /**
   * Sync the account's state with its locker, both ways (M023 §7): note what changed here since the last sync (the
   * contact clock), take what changed on another device (newer registers win — contacts put in, edited or taken out
   * here), then store the merged state as a version newer than any seen — unless it is what the locker holds already
   * (no write). Errors when the account has no recovery seed (minted before M023) or is not registered on the relay, and when the locker
   * cannot be read (writing blind would drop another device's state). The version stored or found.
   */
  Roe<uint64_t> Publish();

  struct Fetched {
    AccountLockerState state;
    uint64_t version = 0;
    /**
     * A copy a newer app wrote (a newer record or state version, an unknown algorithm or critical entry) was skipped:
     * this device reads the newest copy it can, and does not publish over the newer one.
     */
    bool newer_format = false;
  };
  /**
   * The state a recovery seed's locker holds, verified and opened: the newest valid copy among the provider's and
   * `saved_copies` (exported locker files' text) — never older than the highest version this device has seen of
   * that locker, which it raises; nullopt when there is none. With saved copies, an unreachable provider is not an
   * error; a file that is not a saved account is. Only copies a newer app wrote: `AppError::NewerFormat` ("update
   * needed").
   */
  Roe<std::optional<Fetched>> Fetch(const ByteVector& recovery_seed, const std::vector<std::string>& saved_copies = {});

  /**
   * The account's state as this device has it, sealed as a locker snapshot (a version above any seen) inside an
   * exported locker file's JSON — the user keeps it where they like (M023 §6 amendment). No network.
   */
  Roe<std::string> ExportFileJson();

  /** The highest version this device has seen of a locker (hex id; published or fetched); 0 when none. */
  uint64_t HighestSeen(const std::string& locker_id_hex) const;

  /** The account state as it is here now (what Publish seals). */
  Roe<AccountLockerState> CurrentState();
  /** Our Account ID once registered on the relay (it signs a locker write); an error before. */
  Roe<std::string> RegisteredAccount();

private:
  IdentityStore& identity_;
  ContactsStore& contacts_;
  Sources sources_;
  void RaiseHighestSeen(const std::string& locker_id_hex, uint64_t version);
  /** `account_locker.json`: the highest versions seen, the contact clock and the device names. */
  void Save();
  /** The locker's device names into the local table (the larger `at` wins; a missing key erases nothing). */
  void TakeRemoteDeviceNames(const std::vector<DeviceNameEntry>& remote);
  /** The remote registers that win, applied to the address book. */
  Roe<void> TakeRemoteContacts(const std::vector<Contact>& local, const AccountLockerState& stored);

  std::shared_ptr<ILockerClient> Client() const;
  std::shared_ptr<ILockerClient> client_;
  std::function<void()> on_written_;
  std::string data_dir_;
  mutable std::mutex mutex_;
  /** Serializes Publish (read, merge, write). */
  std::mutex sync_mutex_;
  /** Held by Save() from the snapshot to the file write (never together with I/O under mutex_). */
  std::mutex save_mutex_;
  /** Under save_mutex_: `account_locker.json` is a newer app's, so Save() never writes it. */
  bool newer_state_file_ = false;
  ContactClock clock_;
  /** Per locker (hex id): a provider serving an older copy of one locker says nothing about another. */
  std::map<std::string, uint64_t> highest_seen_;
  /**
   * The version a provider said it holds when it refused a write as not newer (X12), by locker: the next write goes
   * above it. Memory only, and never the rollback floor (highest_seen_ is raised only by a verified snapshot): a
   * provider's word is not proof of a snapshot.
   */
  std::map<std::string, uint64_t> provider_holds_;
  /** Device names by peer_id order; see DeviceNames(). */
  std::vector<DeviceNameEntry> device_names_;
};

/**
 * Whether this device may name `peer_id` (a client rule: the locker cannot tell who wrote an entry): itself always;
 * another only the main device (the card's first, or a device with no list yet) and only one on the list. A
 * signed-out device names nothing.
 */
Roe<void> CanRenameDevice(const OwnDeviceList& list, const std::string& peer_id);

/** Provider text ↔ snapshot bytes (`account_locker::RecordToJson` / `RecordFromJson`: a newer record is NewerFormat). */
LockerRecord LockerRecordFromSnapshot(const LockerSnapshot& snapshot);
Roe<LockerSnapshot> LockerSnapshotFromRecord(const LockerRecord& record);
/** The record inside an exported locker file; an error when the text is not one. */
Roe<LockerRecord> LockerRecordFromFileJson(const std::string& file_json);

} // namespace pbr

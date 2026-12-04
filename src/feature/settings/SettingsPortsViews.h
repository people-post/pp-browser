#pragma once

#include <string>
#include <vector>

namespace pbr {

/** PIN vault readiness for Me → Security (app → ProfileSecretsEngine). */
struct PinProtectionView {
  bool ready = false; // secrets initialized + has vault
  bool unlocked = false;
};

/**
 * Reachability card projection for Me → Network.
 * App maps ConversationsHub::Reachability(); settings must not include libp2p.
 */
struct SettingsReachabilityView {
  enum class Status {
    Unknown,
    Checking,
    Reachable,
    OutboundOnly,
    Blocked,
  };

  Status status = Status::Unknown;
  bool has_global_ipv6 = false;
  bool dial_back_ok = false;
  bool upnp_mapped = false;
  /** From ReachabilityHelpKey — empty when no sheet. */
  std::string help_kind;
};

/** Me → Storage CAS library row (P3 / C013). */
struct CasLibraryItemView {
  std::string content_id_hex;
  std::string title;
  std::string detail;
  std::string realm_label;
  std::string pin_label;
  bool can_share_publicly = false;
  bool can_unpublish = false;
  bool can_copy_tip = false;
};

/** Me → Security → Your devices: one of the account's devices (M021 d4), with the name it was given. */
struct OwnDeviceView {
  std::string peer_id;
  /** The device's name; "Unnamed" when it has none (never a piece of its PeerId). */
  std::string name;
  /** The device has a name (the rename dialog starts from it; empty otherwise). */
  bool named = false;
  bool is_this_device = false;
  /** The account's main device: the first on the list, the only one that adds or removes devices. */
  bool is_main = false;
  /** This device may take it off the account, make it the main one or rename it (this is the main device; it is another). */
  bool can_manage = false;
};

/** This device holds no list of its account: where getting it back from our relays stands (OwnCards). */
enum class OwnListPending {
  None,
  /** "Getting your device list…": asking our relays, or waiting to ask again. */
  Getting,
  /** No relay that answered keeps it: "Start a new device list…" is offered. */
  NotFound,
};

/** The account's devices as this device knows them, in list order (the main device first). */
struct OwnDevicesView {
  std::vector<OwnDeviceView> devices;
  /** The account's newest list leaves this device out: it no longer works until linked again. */
  bool signed_out = false;
  /** This device is the main one (or the account has no list yet): it may add and remove devices. */
  bool this_is_main = false;
  /** No list here yet: being got back, or not found (then the person may start a new one). */
  OwnListPending pending = OwnListPending::None;
};

/** Me → My relays (multi-relay R3, MR006): one relay of ours as the page shows it. */
struct MyRelayRowView {
  /** Its base URL (what the actions name). */
  std::string origin;
  /** Its host (and port), what the user reads. */
  std::string label;
  /** "Registered until …", "Registering…", "Couldn't register: …". */
  std::string state;
  /** `ok`, `pending` or `error`: the state's colour. */
  std::string state_kind;
  /** Its last poll: "Reachable" / "Couldn't reach it"; empty before the first. */
  std::string reach;
  bool reach_failed = false;
  bool preferred = false;
  bool can_make_preferred = false;
  bool can_remove = false;
  /** Its identity answer names another PeerId than its address (MR008): shown as not used. */
  bool identity_mismatch = false;
  /** Its relay link (`origin#PeerId`, MR008: what another person adds it by); empty: its PeerId is not known. */
  std::string link;
};

/** Ours, preferred first. */
struct MyRelaysView {
  std::vector<MyRelayRowView> relays;
  /** This device changes the list (the main device). */
  bool editable = false;
  /** Room for another relay (MR004: at most 4). */
  bool can_add = false;
  /**
   * The org's origin, when it is not on the list and its identity answer does not match what this app names for it
   * (MR008): its line says the account copy and the assistant are paused (any device). Empty otherwise.
   */
  std::string org_identity_mismatch;
};

/** Someone we invited to a relay of ours (node-relay NR008). */
struct NodeRelayInviteeView {
  std::string account_id;
  /** "Ann · invited until 2027-03-01", "Ann · waiting for them to accept". */
  std::string text;
  bool can_revoke = false;
};

/**
 * One node relay of ours (a pp-node-plus reached over Amp; NR4): our own, or a friend's we were invited to. Never the
 * preferred relay: it is listed after the https ones.
 */
struct NodeRelayRowView {
  /** Its relay id (`relay:…`): what the actions name. */
  std::string relay_id;
  /** "Your relay (Abc123de)", "Ann's relay". */
  std::string label;
  std::string state;
  /** `ok`, `pending` or `error`. */
  std::string state_kind;
  std::string reach;
  bool reach_failed = false;
  /** Ours (its certificate names this account): we invite to it. */
  bool ours = false;
  bool can_remove = false;
  bool can_invite = false;
  std::vector<NodeRelayInviteeView> invitees;
};

/** Our node relays, and how contacts deliver to us (NR009). */
struct NodeRelaysView {
  std::vector<NodeRelayRowView> relays;
  bool editable = false;
  /** Room for another (at most 4, the card's amp_relays bound). */
  bool can_add = false;
  /** Delivery: `all` (every relay) when true, else `first`. */
  bool delivery_all = false;
  bool can_change_delivery = false;
};

/** An invite to someone else's relay, waiting for the person (accept: the relay is added; decline: it goes). */
struct PendingRelayInviteView {
  std::string relay_id;
  std::string from_account_id;
  /** "Ann invited you to their relay". */
  std::string text;
  /** "Valid until 2027-03-01". */
  std::string until;
};

} // namespace pbr

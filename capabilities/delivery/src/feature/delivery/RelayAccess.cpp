#include "feature/delivery/RelayAccess.h"

#include "feature/delivery/PushDeviceCoordinator.h"
#include "lib/net/OrgBackendClientsImpl.h"
#include "lib/net/certificate/RelayOrigins.h"
#include "common/runtime/AppRuntime.h"
#include "common/Utilities.h"

#include <algorithm>
#include <utility>

#include "common/PbrCompat.h"

namespace pbr {

namespace {

// Registration() never hands out null, but a build with no backend address creates no client (the UI demo app, or a
// custom backend left blank). This stands in so a call reports an error instead of dereferencing null.
class UnconfiguredRegistrationClient final : public IRegistrationClient {
public:
  IRelayAudience* Audience() const override { return nullptr; }
  Roe<RegistrationStartResult> StartRegistration(const std::string&, const std::string&, const std::string&,
                                                 const std::string&, const std::vector<std::string>&,
                                                 const RegistrationPublishOpts&) override {
    return Unavailable();
  }
  Roe<RegistrationResult> FinishRegistration(const std::string&, const std::string&, const std::string&,
                                             const SignedRelayCommand&, const std::string&, const std::string&,
                                             const std::string&, const std::vector<std::string>&,
                                             const RegistrationPublishOpts&) override {
    return Unavailable();
  }
  Roe<RegistrationResult> UpdateNickname(const std::string&, const SignedRelayCommand&, const std::string&) override {
    return Unavailable();
  }
  Roe<void> RevokeRegistration(const std::string&, const std::string&, const SignedRelayCommand&) override {
    return Unavailable();
  }

private:
  static Error Unavailable() { return Error("registration not configured"); }
};

} // namespace

RelayAccess::RelayAccess() {
  redirectLogger("RelayAccess");
  // A name search asks our other relays' directories on workers while it asks the first itself (multi-relay R2).
  clients_.SetDirectoryWorker([](std::function<void()> task) {
    if (!AppRuntime::IsRunning()) {
      task(); // no pool (a test, start-up): in turn
      return;
    }
    AppRuntime::PostWorkerNormal(std::move(task));
  });
}

void RelayAccess::Open(const Settings& settings, const std::string& data_dir, IdentityStore& identity,
                       MyRelaysWorkflow::Ports my_relays) {
  developer_relays_ = settings.developer_relays;
  org_first_use_ = settings.org_first_use;
  org_relay_pending_ = settings.org_relay_pending;
  data_dir_ = data_dir;
  // Before My relays (its ports read them) and the clients (each signs for its relay's pin, MR007).
  checking_passes_.store(0, std::memory_order_release); // a reset: a pass dropped at Shutdown holds no card back
  OpenRelayPins();
  // My relays (multi-relay R3, MR006): the profile's list, seeded once from the deployment's relay and config.
  CloseMyRelays(); // a profile reset: the old workflow (closed at Shutdown) goes before the store it changes
  our_relays_ = std::make_unique<OurRelaysStore>(data_dir_);
  our_relays_->LoadOrSeed(clients_.OrgRelayOf({.relay = settings.relay}),
                          RelayId::Parse(settings.relay.relay_id).value_or(RelayId{}), settings.relay_extra_base_urls,
                          settings.developer_relays);
  CloseRelayRegistrations(); // a reset: closed at Shutdown already
  auto registrations = std::make_shared<RelayRegistrationsWorkflow>(identity);
  registrations->SetCard(
      [this]() { return ports_.registration_card ? ports_.registration_card() : RegistrationPublishOpts{}; });
  registrations->SetOnResult([this](const std::string& origin, const RelayRegistrationRecord& record) {
    if (our_relays_) {
      our_relays_->Record(origin, record);
    }
    NotifyOurRelaysChanged();
  });
  FillMyRelaysPorts(my_relays);
  {
    std::lock_guard lock(my_relays_mu_);
    my_relays_ = std::make_shared<MyRelaysWorkflow>(*our_relays_, std::move(my_relays));
  }
  // A relay that took our registration takes our push token too (any relay holding mail can wake the phone).
  registrations->SetOnRegistered(
      [this](const std::string& origin) { (void)PushDeviceCoordinator::RegisterOn(*this, origin); });
  {
    std::lock_guard lock(relay_registrations_mu_);
    relay_registrations_ = std::move(registrations);
  }
}

void RelayAccess::ApplyClients(const Settings& settings) {
  clients_.Apply({.relay = settings.relay,
                  .directory = settings.directory,
                  .registration = settings.registration,
                  .account_locker = settings.account_locker_url,
                  .client_compat = settings.client_compat_url,
                  .llm_token = settings.llm_token_url,
                  .our_relays = our_relays_ ? our_relays_->List().Origins() : std::vector<std::string>{},
                  .extra_relays = settings.relay_extra_base_urls});
  relay_ = clients_.Relay();
  {
    std::lock_guard lock(clients_mu_);
    push_devices_ = clients_.PushDevices();
    client_compat_ = clients_.ClientCompat();
    registration_ = clients_.Registration();
    blob_ = clients_.Blob();
  }
}

void RelayAccess::ExpectRelayIdentities(const Settings& settings) {
  const std::shared_ptr<RelayPins> pins = Pins();
  if (!pins) {
    return;
  }
  // The org's first (the build's or the config's anchor), then ours (MR008, SIGNED_FORMATS § 3.5).
  const auto expect = [&pins](const std::string& origin, const RelayId& relay_id) {
    if (!origin.empty() && !relay_id.empty()) {
      (void)pins->Expect(origin, relay_id); // a full store is logged and leaves that relay unused
    }
  };
  // The locker service's own address names its relay id only where it is the registration URL's or the org relay's;
  // anywhere else its id is unknown and the relay cannot be signed for (fails closed, profile-model PM002).
  const std::string home_relay_id =
      SameRelay(clients_.LockerHome(), settings.registration.base_url)
          ? (settings.registration.relay_id.empty() && SameRelay(clients_.LockerHome(), clients_.OrgRelay())
                 ? settings.relay.relay_id
                 : settings.registration.relay_id)
          : (SameRelay(clients_.LockerHome(), clients_.OrgRelay()) ? settings.relay.relay_id : std::string());
  const RelayId org_id = RelayId::Parse(settings.relay.relay_id).value_or(RelayId{});
  const RelayId home_id = RelayId::Parse(home_relay_id).value_or(RelayId{});
  expect(clients_.OrgRelay(), org_id);
  expect(clients_.LockerHome(), home_id);
  // The build's certificate for the org's relay: the floor, so its audience is known before the first fetch (Q10).
  if (!org_id.empty() && !settings.org_relay_certificate_b64.empty()) {
    (void)pins->OfferCertificate(org_id, settings.org_relay_certificate_b64, "the build");
  }
  NoteOrgRelayWithoutId(settings, clients_.OrgRelay(), settings.relay.relay_id, "relay.relay_id");
  NoteOrgRelayWithoutId(settings, clients_.LockerHome(), home_relay_id, "registration.relay_id");
  const auto named_by_org = [&](const std::string& origin) {
    return (!org_id.empty() && SameRelay(origin, clients_.OrgRelay())) ||
           (!home_id.empty() && SameRelay(origin, clients_.LockerHome()));
  };
  if (our_relays_) {
    for (const OurRelayEntry& entry : our_relays_->List().relays) {
      if (!named_by_org(entry.origin)) {
        expect(entry.origin, entry.relay_id); // the org's relay on our list keeps the build's id (a newer build's)
      }
    }
  }
}

void RelayAccess::OpenRelayPins() {
  CloseRelayPins();
  auto pins = std::make_shared<RelayPins>(data_dir_);
  pins->SetKeep([this](const std::string& origin) { return KeepsPin(origin); });
  pins->SetFirstUse([this](const std::string& origin) { return FirstUseAllowed(origin); });
  pins->SetOnChanged([this](const std::string&) { OnRelayPinsChanged(); });
  pins->SetOnNotRegistered([this](const std::string& origin) { HealRegistrationSoon(origin); });
  pins->SetOnUpgradeRequired([this](const std::string& origin) { OnRelayRequiresUpgrade(origin); });
  pins->SetOnRelayOutdated([this](const std::string& origin) { OnRelayOutdated(origin); });
  {
    std::lock_guard lock(relay_pins_mu_);
    relay_pins_ = pins;
  }
  clients_.SetPins(std::move(pins)); // before the clients are built: each signs for its relay's pin
}

void RelayAccess::CloseRelayPins() {
  std::shared_ptr<RelayPins> closing;
  {
    std::lock_guard lock(relay_pins_mu_);
    closing = std::move(relay_pins_);
  }
  if (!closing) {
    return;
  }
  closing->SetKeep({});
  closing->SetFirstUse({});
  closing->SetOnChanged({});
  closing->SetOnNotRegistered({});
  closing->SetOnUpgradeRequired({});
  closing->SetOnRelayOutdated({});
}

std::shared_ptr<RelayPins> RelayAccess::Pins() const {
  std::lock_guard lock(relay_pins_mu_);
  return relay_pins_;
}

void RelayAccess::OfferOrgRelayCertificate(const std::string& certificate_b64) {
  const auto pins = Pins();
  const auto relay_id = pins ? pins->PinnedRelayId(clients_.OrgRelay()) : std::nullopt;
  if (!relay_id || certificate_b64.empty()) {
    return; // none expected (a first use pins it from the relay's own answer)
  }
  AppRuntime::PostWorkerNormal([pins, relay_id = *relay_id, certificate_b64]() {
    (void)pins->OfferCertificate(relay_id, certificate_b64, "client-compat");
  });
}

bool RelayAccess::KeepsPin(const std::string& origin) {
  // Ours and the org's origins (a relay not ours is never pinned, MR007).
  std::lock_guard lock(kept_pins_mu_);
  return std::any_of(kept_pins_.begin(), kept_pins_.end(),
                     [&origin](const std::string& kept) { return SameRelay(kept, origin); });
}

void RelayAccess::NoteOrgRelayWithoutId(const Settings& settings, const std::string& origin,
                                        const std::string& relay_id, const char* setting) {
  if (origin.empty() || RelayId::Parse(relay_id)) {
    return;
  }
  if (settings.org_relay_pending) {
    // The build's placeholder: that environment's operator set is not made yet. Fails closed.
    log().error << "the backend's relay at " << origin << " is named by a placeholder relay ID (pending its operator "
                << "set): it is not used";
    return;
  }
  if (!relay_id.empty()) {
    log().error << "the backend's relay at " << origin << ": " << setting << " is not a relay ID: it is not used";
    return;
  }
  if (settings.org_first_use) {
    return;
  }
  // MR008 item 4: a release build takes no relay on its first answer, the org's neither (Me → Network says so).
  log().error << "the backend's relay at " << origin << " names no relay ID: it is not used (set " << setting
              << " to the relay:… after # in the relay's link)";
}

bool RelayAccess::FirstUseAllowed(const std::string& origin) {
  // MR008 item 4: a developer build may take a bare origin of ours on its first answer; the org's origins too in a
  // build that names no PeerId for its compiled backend — a dogfood build, logged as a warning when it happens. A
  // release build's custom backend (or PP_BROWSER_ORIGIN) without one: never.
  if (IsOrgOrigin(origin) && org_relay_pending_) {
    return false; // the build's placeholder relay id fails closed, in every build
  }
  if (developer_relays_) {
    return KeepsPin(origin);
  }
  return org_first_use_ && IsOrgOrigin(origin);
}

bool RelayAccess::IsOrgOrigin(const std::string& origin) {
  std::lock_guard lock(kept_pins_mu_);
  return std::any_of(org_origins_.begin(), org_origins_.end(),
                     [&origin](const std::string& org) { return SameRelay(org, origin); });
}

void RelayAccess::OnRelayPinsChanged() {
  AppRuntime::PostUI([this]() {
    if (Stopping() || !MessagingReady()) {
      return;
    }
    // While a pass checks our relays, the card waits for its end: one card with every relay that answers to its
    // address, not one per check, which a linked device would follow and then follow back.
    if (checking_passes_.load(std::memory_order_acquire) == 0 && ports_.pins_settled) {
      ports_.pins_settled(); // a relay pinned now (an Add) or one that does not match its address: the card follows
    }
    NotifyOurRelaysChanged();
  });
}

void RelayAccess::CheckRelayIdentitiesSoon() {
  std::vector<std::string> origins = OurRelayOrigins();
  std::vector<std::string> org;
  for (const std::string& origin : {clients_.OrgRelay(), clients_.LockerHome()}) {
    if (!origin.empty()) {
      origins.push_back(origin); // the org's origins are checked whether or not they are ours (lockers, the LLM token)
      org.push_back(origin);
    }
  }
  {
    std::lock_guard lock(kept_pins_mu_);
    kept_pins_ = origins;
    org_origins_ = std::move(org);
  }
  const std::shared_ptr<RelayPins> pins = Pins();
  if (!pins) {
    return;
  }
  checking_passes_.fetch_add(1, std::memory_order_acq_rel);
  AppRuntime::PostWorkerNormal([this, pins, origins = std::move(origins)]() {
    if (!Stopping()) {
      pins->CheckIdentities(origins); // each change reaches OnRelayPinsChanged (the page; the card waits)
    }
    if (checking_passes_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      OnRelayPinsChanged(); // the pass is over: the card takes what it found, once
    }
  });
}

void RelayAccess::RecheckRelayIdentitiesSoon() {
  AppRuntime::PostUI([this]() {
    if (!Stopping() && MessagingReady()) {
      CheckRelayIdentitiesSoon(); // on the owner's thread: it reads the clients
    }
  });
}

void RelayAccess::HealRegistrationSoon(const std::string& origin) {
  AppRuntime::PostWorkerNormal([this, origin]() {
    if (Stopping() || !MessagingReady()) {
      return;
    }
    const std::vector<std::string> ours = OurRelayOrigins();
    if (!ours.empty() && SameRelay(origin, ours.front())) {
      if (ports_.heal_preferred) {
        ports_.heal_preferred(util::NowUnixMs());
      }
      return;
    }
    // Another relay of ours (a relay not ours, the org's origin alone, is not healed: nothing of ours is there).
    if (const auto registrations = OtherRelayRegistrations();
        registrations && registrations->Lost(origin, util::NowUnixMs())) {
      RegisterOnOtherRelaysSoon();
    }
  });
}

bool RelayAccess::PreferredHealDue(const int64_t now_ms) {
  std::lock_guard lock(preferred_loss_mu_);
  if (preferred_heal_due_ms_ == 0) {
    preferred_heal_due_ms_ = preferred_loss_.Lost(now_ms);
  }
  if (now_ms < preferred_heal_due_ms_) {
    return false; // lost again soon after the last heal: after its backoff
  }
  preferred_heal_due_ms_ = 0;
  return true;
}

void RelayAccess::OnRelayRequiresUpgrade(const std::string& origin) {
  if (Stopping()) {
    return;
  }
  if (IsOrgOrigin(origin)) {
    std::function<void()> callback;
    {
      std::lock_guard lock(org_upgrade_mu_);
      callback = on_org_upgrade_required_;
    }
    if (callback) {
      callback(); // the relay refusing us is the authority: the update screen, whatever client-compat says
    }
  }
  // A relay of ours (the org's too when it is one) says why on its row; nothing else is blocked.
  MarkRelayRowFailed(origin, kRegistrationUpgrade, "needs a newer version of this app (426 client_upgrade_required)");
}

void RelayAccess::OnRelayOutdated(const std::string& origin) {
  if (Stopping()) {
    return;
  }
  // The relay is the one to update (U11): its row says so, not "update the app"; nothing else is blocked.
  MarkRelayRowFailed(origin, kRegistrationRelayUpgrade,
                     "is older than this app and needs an update "
                     "(400 relay_upgrade_required)");
}

void RelayAccess::MarkRelayRowFailed(const std::string& origin, const std::string& reason, const char* why) {
  if (!our_relays_) {
    return;
  }
  for (const OurRelayEntry& entry : our_relays_->List().relays) {
    if (!SameRelay(entry.origin, origin)) {
      continue;
    }
    if (entry.registration.state == RelayRegistrationRecord::State::Failed && entry.registration.reason == reason) {
      return; // said so already
    }
    log().warning << "relay " << origin << " " << why;
    RelayRegistrationRecord record = entry.registration; // its registration id stays (a revoke names it)
    record.state = RelayRegistrationRecord::State::Failed;
    record.reason = reason;
    record.at_ms = util::NowUnixMs();
    our_relays_->Record(entry.origin, record);
    NotifyOurRelaysChanged();
    return;
  }
}

std::vector<RelayInbox> RelayAccess::WireRegistrations() {
  std::vector<RelayInbox> inboxes;
  std::vector<RelayRegistrationsWorkflow::Relay> others;
  const OurRelaysList kept = our_relays_ ? our_relays_->List() : OurRelaysList{};
  for (const BackendClientSet::OurRelay& relay : clients_.OurRelays()) {
    inboxes.push_back(RelayInbox{.origin = relay.origin, .client = relay.relay});
    if (relay.registration) {
      RelayRegistrationRecord last;
      for (const OurRelayEntry& entry : kept.relays) {
        if (SameRelay(entry.origin, relay.origin)) {
          last = entry.registration; // what it answered before this start
        }
      }
      others.push_back({.origin = relay.origin, .client = relay.registration, .last = std::move(last)});
    }
  }
  if (const auto registrations = OtherRelayRegistrations()) {
    registrations->SetRelays(std::move(others));
  }
  return inboxes;
}

void RelayAccess::SetOnOurRelaysChanged(std::function<void()> callback) {
  std::lock_guard lock(our_relays_changed_mu_);
  on_our_relays_changed_ = std::move(callback);
}

void RelayAccess::SetOnOrgRelayRequiresUpgrade(std::function<void()> callback) {
  std::lock_guard lock(org_upgrade_mu_);
  on_org_upgrade_required_ = std::move(callback);
}

void RelayAccess::NotifyOurRelaysChanged() {
  std::function<void()> callback;
  {
    std::lock_guard lock(our_relays_changed_mu_);
    callback = on_our_relays_changed_;
  }
  if (callback) {
    callback();
  }
}

void RelayAccess::RegisterOnOtherRelaysSoon() {
  AppRuntime::PostWorkerNormal([this]() {
    // A copy: Shutdown may take the workflow meanwhile; once it is closed this run does nothing.
    const auto registrations = OtherRelayRegistrations();
    if (!registrations || !MessagingReady() || Stopping()) {
      return;
    }
    registrations->RunDue(util::NowUnixMs());
  });
}

std::vector<std::string> RelayAccess::OurRelayOrigins() const {
  std::vector<std::string> origins;
  for (const BackendClientSet::OurRelay& relay : clients_.OurRelays()) {
    origins.push_back(relay.origin);
  }
  return origins;
}

std::shared_ptr<IRelayClient> RelayAccess::OurRelayClient(const std::string& origin) const {
  for (const BackendClientSet::OurRelay& relay : clients_.OurRelays()) {
    if (SameRelay(relay.origin, origin)) {
      return relay.relay;
    }
  }
  return nullptr;
}

std::vector<std::pair<std::string, std::shared_ptr<IPushDeviceClient>>> RelayAccess::OtherRelayPushDevices() {
  std::vector<std::pair<std::string, std::shared_ptr<IPushDeviceClient>>> out;
  const auto registrations = OtherRelayRegistrations();
  for (const BackendClientSet::OurRelay& relay : clients_.OurRelays()) {
    if (relay.registration && relay.push_devices && registrations && registrations->Registered(relay.origin)) {
      out.emplace_back(relay.origin, relay.push_devices); // shared: a binding in flight keeps it
    }
  }
  return out;
}

std::shared_ptr<RelayRegistrationsWorkflow> RelayAccess::OtherRelayRegistrations() const {
  std::lock_guard lock(relay_registrations_mu_);
  return relay_registrations_;
}

void RelayAccess::CloseRelayRegistrations() {
  std::shared_ptr<RelayRegistrationsWorkflow> closing;
  {
    std::lock_guard lock(relay_registrations_mu_);
    closing = std::move(relay_registrations_);
  }
  if (closing) {
    closing->Close();
  }
}

std::shared_ptr<MyRelaysWorkflow> RelayAccess::MyRelays() const {
  std::lock_guard lock(my_relays_mu_);
  return my_relays_;
}

void RelayAccess::CloseMyRelays() {
  std::shared_ptr<MyRelaysWorkflow> closing;
  {
    std::lock_guard lock(my_relays_mu_);
    closing = std::move(my_relays_);
  }
  if (closing) {
    closing->Close();
  }
}

void RelayAccess::CloseWorkflows() {
  CloseMyRelays();
  CloseRelayRegistrations();
}

void RelayAccess::CloseClients() {
  clients_.Clear();
  CloseRelayPins();
  relay_.reset();
  directory_.SetBackend(nullptr);
  {
    std::lock_guard lock(clients_mu_);
    push_devices_.reset();
    client_compat_.reset();
    registration_.reset();
    blob_.reset();
  }
}

void RelayAccess::FillMyRelaysPorts(MyRelaysWorkflow::Ports& ports) {
  ports.probe = [this](const std::string& base_url) -> Roe<void> {
    // The cheapest unauthenticated GET every relay answers (SERVICE_ENDPOINTS § Client compatibility discovery); a
    // public address only outside developer builds (a name that resolves inside is refused at connect time).
    auto answered = HttpClientCompatClient(base_url, !developer_relays_).Fetch();
    if (!answered) {
      return answered.error();
    }
    return {};
  };
  ports.leave = [this](const std::string& origin) -> Roe<void> {
    if (Stopping()) {
      return Error(MyRelaysWorkflow::kClosed);
    }
    if (auto unbound = PushDeviceCoordinator::UnregisterOn(*this, origin); !unbound) {
      log().info << "push binding on " << origin << " not removed: " << unbound.error().message;
    }
    const auto registrations = OtherRelayRegistrations();
    if (!registrations) {
      return {};
    }
    return registrations->Revoke(origin); // with the account's push devices there
  };
  ports.register_others = [this]() { RegisterOnOtherRelaysSoon(); };
  ports.changed = [this]() { NotifyOurRelaysChanged(); };
  // Each identity port takes the profile's pins as they are when it runs (none once the profile closes).
  ports.check_identity = [this](const std::string& base_url, const RelayId& relay_id) {
    const auto pins = Pins();
    return pins ? pins->CheckForAdd(base_url, relay_id, !developer_relays_)
                : AddIdentityCheck{.result = AddIdentityCheck::Result::Unavailable};
  };
  ports.drop_pin = [this](const std::string& origin) {
    // After the services left it (CheckRelayIdentitiesSoon named what stays): the org's origin keeps its pin, the
    // build's or the config's anchor.
    if (const auto pins = Pins(); pins && !KeepsPin(origin)) {
      pins->Drop(origin);
    }
  };
  ports.rejoin = [this](const std::string& origin) {
    if (const auto registrations = OtherRelayRegistrations()) {
      registrations->Rejoin(origin);
    }
    RegisterOnOtherRelaysSoon();
  };
  ports.identity_mismatch = [this](const std::string& origin) {
    const auto pins = Pins();
    return pins && pins->IdentityMismatch(origin);
  };
  ports.relay_id_of = [this](const std::string& origin) -> RelayId {
    const auto pins = Pins();
    return pins ? pins->PinnedRelayId(origin).value_or(RelayId{}) : RelayId{};
  };
  ports.org_identity_mismatch = [this]() -> std::string {
    const auto pins = Pins();
    std::vector<std::string> org;
    {
      std::lock_guard lock(kept_pins_mu_);
      org = org_origins_;
    }
    const std::vector<std::string> ours = OurRelayOrigins();
    for (const std::string& origin : org) {
      const bool is_ours = std::any_of(ours.begin(), ours.end(),
                                       [&origin](const std::string& relay) { return SameRelay(relay, origin); });
      if (pins && !is_ours && pins->IdentityMismatch(origin)) {
        return origin;
      }
    }
    return {};
  };
}

Roe<OurRelaysStatus> RelayAccess::Status() {
  const auto relays = MyRelays();
  if (!relays) {
    return Error(MyRelaysWorkflow::kClosed);
  }
  return relays->Status();
}

Roe<void> RelayAccess::Add(const std::string& typed) {
  const auto relays = MyRelays();
  if (!relays || !MessagingReady()) {
    return Error(MyRelaysWorkflow::kClosed);
  }
  return relays->Add(typed, developer_relays_);
}

Roe<void> RelayAccess::Remove(const std::string& origin) {
  const auto relays = MyRelays();
  if (!relays || !MessagingReady()) {
    return Error(MyRelaysWorkflow::kClosed);
  }
  return relays->Remove(origin);
}

Roe<void> RelayAccess::MakePreferred(const std::string& origin) {
  const auto relays = MyRelays();
  if (!relays || !MessagingReady()) {
    return Error(MyRelaysWorkflow::kClosed);
  }
  return relays->MakePreferred(origin);
}

void RelayAccess::Restore(const AccountStateRelays& relays) {
  // The locker's relays are `{origin, relay_id}` (SIGNED_FORMATS § 2.6; the codec checked each id's form).
  std::vector<RelayAddress> addresses;
  for (const AccountStateRelay& relay : relays.list) {
    if (auto relay_id = RelayId::Parse(relay.relay_id)) {
      addresses.push_back(RelayAddress{.origin = relay.origin, .relay_id = *relay_id});
    }
  }
  if (addresses.empty()) {
    return; // a locker from before My relays: the deployment's default stays
  }
  if (const auto workflow = MyRelays()) {
    workflow->Restore(addresses);
  }
}

AccountStateRelays RelayAccess::LockerRelays() const {
  AccountStateRelays relays;
  if (our_relays_) {
    // The locker names each relay by its relay id (SIGNED_FORMATS § 2.6); one whose id is not known yet is left out.
    for (const OurRelayEntry& entry : our_relays_->List().relays) {
      if (!entry.relay_id.empty()) {
        relays.list.push_back(AccountStateRelay{.origin = entry.origin, .relay_id = entry.relay_id.ToString()});
      }
    }
  }
  return relays;
}

std::shared_ptr<IRegistrationClient> RelayAccess::Registration() const {
  static const auto unconfigured = std::make_shared<UnconfiguredRegistrationClient>();
  std::lock_guard lock(clients_mu_);
  return registration_ ? registration_ : unconfigured;
}

std::shared_ptr<IBlobClient> RelayAccess::BlobClient() const {
  std::lock_guard lock(clients_mu_);
  return blob_;
}

std::shared_ptr<IPushDeviceClient> RelayAccess::PushDevices() const {
  std::lock_guard lock(clients_mu_);
  return push_devices_;
}

std::shared_ptr<IClientCompatClient> RelayAccess::ClientCompat() const {
  std::lock_guard lock(clients_mu_);
  return client_compat_;
}

void RelayAccess::SetOnRelayRegistrationSignal(std::function<void(RelayRegistrationSignal)> callback) {
  std::lock_guard lock(relay_registration_mu_);
  on_relay_registration_signal_ = std::move(callback);
}

void RelayAccess::InvalidateRelayRegistrationSignals() {
  relay_registration_session_->fetch_add(1);
}

void RelayAccess::NewRelayRegistrationSession() {
  relay_not_registered_posted_->store(false); // a post a teardown dropped must not hold the next session's back
  InvalidateRelayRegistrationSignals();
}

void RelayAccess::PostRelayRegistrationSignal(const RelayRegistrationSignal signal) {
  std::function<void(RelayRegistrationSignal)> callback;
  {
    std::lock_guard lock(relay_registration_mu_); // the poll worker vs. the UI binding it
    callback = on_relay_registration_signal_;
  }
  if (!callback) {
    return;
  }
  const uint64_t session = relay_registration_session_->load();
  if (signal == RelayRegistrationSignal::PollOk) {
    AppRuntime::PostUI([callback = std::move(callback), session, current = relay_registration_session_]() {
      if (current->load() != session) {
        return; // a poll of a session that is gone
      }
      callback(RelayRegistrationSignal::PollOk);
    });
    return;
  }
  // Every poll (~2 s) says it again: one waiting on the UI thread is enough. PostUI keeps the order of the two.
  if (relay_not_registered_posted_->exchange(true)) {
    return;
  }
  AppRuntime::PostUI([callback = std::move(callback), posted = relay_not_registered_posted_, session,
                      current = relay_registration_session_]() {
    posted->store(false); // cleared when the task starts, stale or not
    if (current->load() != session) {
      return; // a poll of a session that is gone: the new session decides for itself
    }
    callback(RelayRegistrationSignal::NotRegistered);
  });
}

} // namespace pbr

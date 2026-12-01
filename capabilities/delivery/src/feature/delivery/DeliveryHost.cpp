#include "feature/delivery/DeliveryHost.h"

#include "domain/peers/AccountKeyResolver.h"
#include "domain/peers/OwnCards.h"
#include "lib/people/ContactIdentity.h"
#include "lib/people/IdentityStore.h"
#include "common/CivilTime.h"
#include "common/runtime/AppRuntime.h"
#include "common/Utilities.h"

#include <ctime>
#include <iomanip>
#include <sstream>
#include <utility>

#include "common/PbrCompat.h"

namespace pbr {

namespace {

std::string FormatUnixMsIso8601Utc(const int64_t unix_ms) {
  const std::time_t seconds = static_cast<std::time_t>(unix_ms / 1000);
  std::tm tm_utc{};
  if (!civil_time::UtcTime(seconds, &tm_utc)) {
    return {};
  }
  std::ostringstream oss;
  oss << std::put_time(&tm_utc, "%Y-%m-%dT%H:%M:%S");
  oss << '.' << std::setw(3) << std::setfill('0') << (unix_ms % 1000) << 'Z';
  return oss.str();
}

} // namespace

DeliveryHost::DeliveryHost(IdentityStore& identity, OwnCards& own_cards, AccountKeyResolver& account_keys,
                           E2ePublicSessionKeys& session_keys, std::shared_ptr<IRelayClient> relay)
    : identity_(identity),
      own_cards_(own_cards),
      relay_(std::move(relay)),
      outbox_([this]() { return DirectChat(); }),
      control_lane_(
          identity, own_cards, account_keys, session_keys, [this]() { return DirectChat(); }, outbox_),
      relay_grants_(identity, account_keys, control_lane_),
      recipient_relays_(account_keys,
                        [this](const std::string& peer_id, const std::string& account_id,
                               std::function<void(Roe<PeerCardRecord>)> done) {
                          if (!ports_.ask_card) {
                            done(Error("No card exchange")); // no device asked: the directories next
                            return;
                          }
                          ports_.ask_card(peer_id, account_id, std::move(done));
                        }),
      inboxes_(InboxPorts()) {
  redirectLogger("DeliveryHost");
  relay_grants_.SetOnGrantReceived([this](const std::string& grantor) { OnGrantReceived(grantor); });
  outbox_.SetRelayClient(relay_.get()); // until SetRelays gives the sender (stable for the hub's life)
}

void DeliveryHost::SetPorts(Ports ports) {
  ports_ = std::move(ports);
  recipient_relays_.SetStartingRelays(ports_.starting_relays);
  outbox_.SetOnOutcome(ports_.sent);
  outbox_.SetThreadPaused(ports_.thread_paused);
}

IDirectMessageClient* DeliveryHost::DirectChat() const {
  return ports_.direct_chat ? ports_.direct_chat() : nullptr;
}

void DeliveryHost::SetRelays(Relays relays) {
  {
    std::lock_guard lock(relay_mu_);
    relay_ = relays.preferred;
  }
  outbox_.SetRelayClient(relays.sender ? relays.sender : relays.preferred.get());
  inboxes_.SetInboxes(std::move(relays.inboxes), profile_data_dir_);
}

void DeliveryHost::SetProfileDataDir(std::string profile_data_dir) {
  profile_data_dir_ = std::move(profile_data_dir);
  inboxes_.SetInboxes(inboxes_.Inboxes(), profile_data_dir_); // the cursors live in the profile
}

std::shared_ptr<IRelayClient> DeliveryHost::PreferredRelay() const {
  std::lock_guard lock(relay_mu_);
  return relay_;
}

void DeliveryHost::SetOnInboxPolled(std::function<void(const std::string& origin, bool ok)> polled) {
  std::lock_guard lock(inbox_polled_mu_);
  on_inbox_polled_ = std::move(polled);
}

void DeliveryHost::SetInboxReady(std::function<bool(const std::string& origin)> ready) {
  std::lock_guard lock(inbox_ready_mu_);
  inbox_ready_ = std::move(ready);
}

bool DeliveryHost::InboxReady(const std::string& origin) const {
  std::lock_guard lock(inbox_ready_mu_);
  return !inbox_ready_ || inbox_ready_(origin);
}

void DeliveryHost::SetInboxMailbox(std::function<std::string(const std::string& origin, bool preferred)> mailbox) {
  std::lock_guard lock(inbox_ready_mu_);
  inbox_mailbox_ = std::move(mailbox);
}

std::string DeliveryHost::InboxMailbox(const std::string& origin, const bool preferred) const {
  std::lock_guard lock(inbox_ready_mu_);
  return inbox_mailbox_ ? inbox_mailbox_(origin, preferred) : std::string();
}

void DeliveryHost::SetOnBriefRelayHealthChanged(std::function<void(BriefRelayHealthState)> callback) {
  std::lock_guard lock(brief_relay_health_cb_mu_);
  on_brief_relay_health_changed_ = std::move(callback);
}

void DeliveryHost::SetOnRelayNotRegistered(std::function<void()> callback) {
  std::lock_guard lock(brief_relay_health_cb_mu_);
  on_relay_not_registered_ = std::move(callback);
}

void DeliveryHost::StoreBriefRelayHealth(const BriefRelayHealthState state) {
  if (brief_relay_health_.exchange(static_cast<int>(state), std::memory_order_relaxed) == static_cast<int>(state)) {
    return;
  }
  std::function<void(BriefRelayHealthState)> callback;
  {
    std::lock_guard lock(brief_relay_health_cb_mu_); // the poll worker vs. the owner's reset
    callback = on_brief_relay_health_changed_;
  }
  if (callback) {
    callback(state);
  }
}

void DeliveryHost::RetryFailedOutbound() {
  outbox_.Retry();
}

Roe<RelayDeleteResult> DeliveryHost::ClearUndeliveredOlderThan(const int older_than_days) {
  const std::shared_ptr<IRelayClient> relay = PreferredRelay();
  if (!relay) {
    return Error("Relay client unavailable");
  }
  if (older_than_days <= 0) {
    return Error("older_than_days must be positive");
  }
  auto identity = identity_.Get();
  if (!identity) {
    return Error("Identity unavailable");
  }
  const int64_t before_ms = util::NowUnixMs() - static_cast<int64_t>(older_than_days) * 24LL * 60 * 60 * 1000;
  const std::string before = FormatUnixMsIso8601Utc(before_ms);
  auto cleared = relay->ClearInbox(identity->account_id, before);
  if (!cleared) {
    return cleared;
  }
  // Our other relays' inboxes too (multi-relay R2), best effort: the preferred relay's answer is the one reported.
  for (const RelayInbox& inbox : inboxes_.Inboxes()) {
    if (inbox.client == relay || !InboxReady(inbox.origin)) {
      continue;
    }
    if (auto other = inbox.client->ClearInbox(identity->account_id, before)) {
      cleared->deleted += other->deleted;
    } else {
      log().warning << "clearing the inbox on another relay failed: " << other.error().message;
    }
  }
  return cleared;
}

void DeliveryHost::SyncInbox(const bool force) {
  RetryFailedOutbound();
  if (inbox_sync_held_.load(std::memory_order_acquire)) {
    return;
  }
  last_relay_poll_ms_ = util::NowUnixMs();
  auto identity = identity_.Get();
  if (!identity) {
    return;
  }
  // Every poll asked for is kept (RelayInboxCoordinator): one asked while another is in flight runs after it — a
  // call's MediaKey may land meanwhile. HTTP polls never run on Browser IO (a 30 s curl wait starved AcceptInvite).
  inboxes_.Sync(force, identity->account_id);
}

RelayInboxCoordinator::Ports DeliveryHost::InboxPorts() {
  RelayInboxCoordinator::Ports ports;
  ports.poll = [](std::function<void()> fn) { AppRuntime::PostWorkerBackground(std::move(fn)); };
  // Front of IO so ingest is not stuck behind other long work; HTTP already finished.
  ports.ingest = [](std::function<void()> fn) { AppRuntime::PostWorkerCritical(std::move(fn)); };
  // Ack off Browser IO — another HTTP round-trip must not stall the queue.
  ports.ack = [](std::function<void()> fn) { AppRuntime::PostWorkerNormal(std::move(fn)); };
  ports.take = [this](const RelayInboxCoordinator::Batch& batch, const std::string& account_id) {
    if (ports_.take) {
      ports_.take(batch, account_id);
    }
  };
  ports.polled = [this](const std::string& origin, const bool preferred, const Error* failure) {
    std::function<void(const std::string&, bool)> polled;
    {
      std::lock_guard lock(inbox_polled_mu_);
      polled = on_inbox_polled_;
    }
    if (polled) {
      polled(origin, failure == nullptr);
    }
    if (!preferred) {
      return; // another relay re-registers by itself (RelayRegistrationsWorkflow)
    }
    StoreBriefRelayHealth(failure ? BriefRelayHealthState::Failed : BriefRelayHealthState::Ok);
    if (failure && IsRelayUserNotRegistered(*failure)) {
      std::function<void()> callback;
      {
        std::lock_guard lock(brief_relay_health_cb_mu_); // the poll worker vs. the owner's reset
        callback = on_relay_not_registered_;
      }
      if (callback) {
        callback();
      }
    }
  };
  ports.ready = [this](const std::string& origin) { return InboxReady(origin); };
  ports.mailbox = [this](const std::string& origin, const bool preferred) { return InboxMailbox(origin, preferred); };
  return ports;
}

Roe<void> DeliveryHost::SendControl(const std::string& peer_identity, const ThreadMessage& control, const bool urgent,
                                    const bool with_card) {
  // M021 d4 (#777): a device the account's newest list leaves out does not speak for it, on the lane as in a chat.
  // Every caller here (calls, group invite-link and membership / roster controls) speaks for the account; the card,
  // copy and device-list asks a signed-out device still needs go to the lane directly (Lane()), not through here.
  if (own_cards_.SignedOut()) {
    return SignedOutSendError();
  }
  return control_lane_.Send(peer_identity, control, urgent, with_card);
}

void DeliveryHost::SendControlToMany(std::vector<ControlSend> sends, ControlSendsDone done, const WorkerLane lane) {
  if (own_cards_.SignedOut()) { // as SendControl: each caller is told, nothing is sealed or queued
    std::vector<ControlSendResult> results;
    results.reserve(sends.size());
    for (const ControlSend& send : sends) {
      results.push_back(ControlSendResult{.peer_identity = send.peer_identity, .queued = SignedOutSendError()});
    }
    if (done) {
      done(std::move(results));
    }
    return;
  }
  control_lane_.SendToMany(std::move(sends), std::move(done), lane);
}

Roe<void> DeliveryHost::NotifyOwnDevices(const ThreadMessage& control) {
  if (auto card = own_cards_.Card(util::NowUnixMs()); !card || card->devices.size() < 2) {
    return {};
  }
  return control_lane_.NotifySiblings(control, SiblingNotice::Signal);
}

void DeliveryHost::SetRelayGrantStore(IRelayGrantStore* store) {
  relay_grants_.SetStore(store);
}

void DeliveryHost::GrantSessionPeers(std::vector<std::string> accounts) {
  if (accounts.empty()) {
    return;
  }
  // Signing and the lane sends block: not on the calls loop.
  AppRuntime::PostWorkerNormal([this, accounts = std::move(accounts)]() { relay_grants_.GrantSessionPeers(accounts); });
}

void DeliveryHost::OnGrantReceived(const std::string& grantor) {
  // The sends its stranger quota held back go at once (a held chat's probe among them: accepted, the chat is free).
  AppRuntime::PostWorkerNormal([this, grantor]() { outbox_.ReleaseHeldFor(grantor); });
}

std::optional<std::string> DeliveryHost::RelayRecipientFor(const std::string& account_id) {
  // The relay delivers to the Account ID (its inbox, MR001): any account may be sent to; one not registered on our
  // relay is refused there (recipient_not_registered).
  if (!IsAccountIdentityValue(account_id)) {
    return std::nullopt;
  }
  return account_id;
}

} // namespace pbr

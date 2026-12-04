// The recipient's delivery (node-relay NR006, NR009): `first` — the first https relay that takes it, and a copy into the
// first healthy Amp relay; `all` — every relay, only the first copy accepted carrying the push hints; a stranger's send
// always one copy; the Amp copies never failing the send.

#include "lib/delivery/RelaySendCoordinator.h"

#include "lib/delivery/OurNodeRelays.h"

#include "core/error/AppError.h"
#include "core/net/certificate/RelayOrigins.h"

#include <gtest/gtest.h>

#include <functional>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "common/PbrCompat.h"

namespace pbr {
namespace {

constexpr const char kMe[] = "account:me";
constexpr const char kBob[] = "account:bob";
constexpr const char kOurs[] = "https://ours.example/api/relay";
constexpr const char kBobsA[] = "https://a.example/api/relay";
constexpr const char kBobsB[] = "https://b.example/api/relay";

RelayId IdOf(const uint8_t fill) {
  return RelayId::FromRaw(ByteVector(kRelayIdBytes, fill)).value();
}

/** What a relay was given: by whom it is known, and the push hints the copy carried. */
struct Got {
  std::string relay;
  bool urgent = false;
  std::string wake_hint;
};

class RecordingRelay : public IRelayClient {
public:
  RecordingRelay(std::string name, std::shared_ptr<std::vector<Got>> log)
      : name_(std::move(name)), log_(std::move(log)) {}
  Roe<void> Send(const RelayEnvelope& envelope) override {
    std::lock_guard lock(mu_);
    log_->push_back({name_, envelope.relay_wake_urgent, envelope.relay_wake_hint});
    if (fail) {
      return AppError::Network(Err::Network::ConnectFailed, "down");
    }
    return {};
  }
  Roe<RelayPollResult> PollInbox(const std::string&, const std::string&) override { return RelayPollResult{}; }
  Roe<RelayDeleteResult> AckInbox(const std::string&, const std::string&) override { return RelayDeleteResult{}; }
  Roe<RelayDeleteResult> ClearInbox(const std::string&, const std::string&) override { return RelayDeleteResult{}; }
  Roe<ChatHistoryResponse> FetchChatHistory(const ChatHistoryRequest&) override { return ChatHistoryResponse{}; }
  bool fail = false;

private:
  std::string name_;
  std::shared_ptr<std::vector<Got>> log_;
  std::mutex mu_;
};

RelayEnvelope EnvelopeTo(const std::string& recipient) {
  RelayEnvelope envelope;
  envelope.message_id = "m1";
  envelope.sender_contact_id = kMe;
  envelope.recipient_account_id = recipient;
  envelope.relay_wake_urgent = true;
  envelope.relay_wake_hint = "call-1";
  return envelope;
}

class RelaySendDeliveryTest : public ::testing::Test {
protected:
  void SetUp() override {
    coordinator_.SetOurRelays({{kOurs, Relay(kOurs)}});
    coordinator_.SetForeignClients(
        [this](const AccountCardRelay& relay) -> std::shared_ptr<IRelayClient> { return Relay(relay.origin); });
    coordinator_.SetAmpClients([this](const AmpRelay& relay) -> std::shared_ptr<IRelayClient> {
      if (unprovable_.count(relay.relay_id.ToString()) != 0) {
        return nullptr;
      }
      return Relay("amp:" + relay.relay_id.ToString());
    });
    RelayRoutes routes;
    routes.relays_of = [](const std::string& account) {
      std::vector<AccountCardRelay> relays;
      if (account == kBob) {
        for (const char* origin : {kBobsA, kBobsB}) {
          relays.push_back(AccountCardRelay{.origin = origin, .relay_id = IdOf(origin[8])});
        }
      }
      return relays;
    };
    routes.amp_relays_of = [this](const std::string& account) {
      return account == kBob ? bobs_amp_ : (account == kMe ? our_amp_ : std::vector<AmpRelay>{});
    };
    routes.delivery_of = [this](const std::string&) { return mode_; };
    routes.grant_held = [this](const std::string&) { return grant_held_; };
    coordinator_.SetRoutes(std::move(routes));
  }

  std::shared_ptr<RecordingRelay> Relay(const std::string& name) {
    auto& relay = relays_[name];
    if (!relay) {
      relay = std::make_shared<RecordingRelay>(name, log_);
    }
    return relay;
  }
  std::vector<std::string> Got() {
    std::vector<std::string> names;
    for (const auto& got : *log_) {
      names.push_back(got.relay);
    }
    return names;
  }
  std::string Amp(const uint8_t fill) { return "amp:" + IdOf(fill).ToString(); }

  std::shared_ptr<std::vector<struct Got>> log_ = std::make_shared<std::vector<struct Got>>();
  std::map<std::string, std::shared_ptr<RecordingRelay>> relays_;
  std::vector<AmpRelay> bobs_amp_ = {{.relay_id = IdOf(0x51)}, {.relay_id = IdOf(0x52)}};
  std::vector<AmpRelay> our_amp_ = {{.relay_id = IdOf(0x61)}};
  std::set<std::string> unprovable_;
  DeliveryMode mode_ = DeliveryMode::First;
  bool grant_held_ = true;
  RelaySendCoordinator coordinator_;
};

TEST_F(RelaySendDeliveryTest, FirstIsTheFirstHttpsRelayAndACopyAtTheFirstAmpRelay) {
  ASSERT_TRUE(coordinator_.Send(EnvelopeTo(kBob)));
  EXPECT_EQ(Got(), (std::vector<std::string>{kBobsA, Amp(0x51)}));
  EXPECT_TRUE(log_->at(0).urgent) << "the https copy carries the push hints";
  EXPECT_EQ(log_->at(0).wake_hint, "call-1");
  EXPECT_FALSE(log_->at(1).urgent) << "a node relay serves no push";
  EXPECT_TRUE(log_->at(1).wake_hint.empty());
}

TEST_F(RelaySendDeliveryTest, AFailedAmpCopyGoesToTheNextAndNeverFailsTheSend) {
  Relay(Amp(0x51))->fail = true;
  Relay(Amp(0x52))->fail = true;
  ASSERT_TRUE(coordinator_.Send(EnvelopeTo(kBob)));
  EXPECT_EQ(Got(), (std::vector<std::string>{kBobsA, Amp(0x51), Amp(0x52)}));
  unprovable_ = {IdOf(0x51).ToString(), IdOf(0x52).ToString()};
  log_->clear();
  ASSERT_TRUE(coordinator_.Send(EnvelopeTo(kBob))) << "no Amp relay proven: still sent";
  EXPECT_EQ(Got(), std::vector<std::string>{kBobsA});
}

TEST_F(RelaySendDeliveryTest, AllIsEveryRelayAndOnlyTheFirstCopyAcceptedCarriesThePushHints) {
  mode_ = DeliveryMode::All;
  Relay(kBobsA)->fail = true;
  ASSERT_TRUE(coordinator_.Send(EnvelopeTo(kBob)));
  EXPECT_EQ(Got(), (std::vector<std::string>{kBobsA, kBobsB, Amp(0x51), Amp(0x52)}));
  EXPECT_TRUE(log_->at(1).urgent) << "B took the first copy: with the push";
  EXPECT_FALSE(log_->at(2).urgent);
  EXPECT_FALSE(log_->at(3).urgent);
}

TEST_F(RelaySendDeliveryTest, AStrangersSendStopsAtTheFirstRelayWhateverTheDelivery) {
  grant_held_ = false;
  mode_ = DeliveryMode::All;
  ASSERT_TRUE(coordinator_.Send(EnvelopeTo(kBob)));
  EXPECT_EQ(Got(), std::vector<std::string>{kBobsA}) << "no more copies, no Amp copy (NR009)";
}

TEST_F(RelaySendDeliveryTest, OurOwnAccountGetsACopyAtOurNodeRelay) {
  grant_held_ = false; // no grant to ourselves: our own account always may
  ASSERT_TRUE(coordinator_.Send(EnvelopeTo(kMe)));
  EXPECT_EQ(Got(), (std::vector<std::string>{kOurs, Amp(0x61)}));
}

TEST_F(RelaySendDeliveryTest, TheAmpCopiesRunWhereTheyArePosted) {
  std::vector<std::function<void()>> posted;
  coordinator_.SetBackground([&posted](std::function<void()> task) { posted.push_back(std::move(task)); });
  ASSERT_TRUE(coordinator_.Send(EnvelopeTo(kBob)));
  EXPECT_EQ(Got(), std::vector<std::string>{kBobsA}) << "the send answers before the Amp copy";
  ASSERT_EQ(posted.size(), 1u);
  posted[0]();
  EXPECT_EQ(Got(), (std::vector<std::string>{kBobsA, Amp(0x51)}));
}

} // namespace
} // namespace pbr

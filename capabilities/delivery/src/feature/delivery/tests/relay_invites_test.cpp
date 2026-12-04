// Invites to node relays (node-relay NR008, NR4 step 7): the owner invites a contact to a relay it owns and keeps it
// renewed; the invitee keeps an invite its owner signed and confirms it; a revoke tells the relay, then the invitee.

#include "feature/delivery/RelayInvites.h"

#include "core/crypto/CryptoUtil.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/TypedBlob.h"
#include "crypto/PeerId.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <filesystem>
#include <map>
#include <set>
#include <random>
#include <string>
#include <vector>

#include "common/PbrCompat.h"

namespace pbr {
namespace {

namespace fs = std::filesystem;

constexpr int64_t kNow = 1'800'000'000'000;
constexpr int64_t kDayMs = 24LL * 60 * 60 * 1000;

struct Account {
  MlDsaKeyPair keys;
  std::string id;
  std::string key_b64;

  static Account Of(const uint8_t seed) {
    Account a;
    a.keys = MlDsa::GenerateKeyPairFromSeed(ByteVector(pp::crypto::kMlDsa65SeedBytes, seed)).value();
    a.id = AccountIdFromMlDsaPublicKey(a.keys.public_key).value();
    a.key_b64 = Base64Encode(TypedSigningPublicKey(a.keys.public_key).value());
    return a;
  }
  ProviderBytesSigner Signer() const {
    return [secret = keys.secret_key](const ByteVector& bytes) -> Roe<std::string> {
      auto signature = MlDsa::Sign(secret, bytes);
      return signature ? Roe<std::string>(Base64Encode(*signature)) : Roe<std::string>(signature.error());
    };
  }
};

RelayId IdOf(const uint8_t fill) {
  return RelayId::FromRaw(ByteVector(kRelayIdBytes, fill)).value();
}

/** One side: its account, its node relays' list, its invites, and the notices it sent (to whom). */
struct Side {
  Side(Account account, const std::string& dir) : me(std::move(account)), store(dir) { store.Load(); }

  RelayInvites::Ports Ports(std::map<std::string, Account>* known) {
    RelayInvites::Ports ports;
    ports.account_id = [this] { return me.id; };
    ports.sign = me.Signer();
    ports.account_key = [known](const std::string& account) -> std::optional<std::string> {
      const auto it = known->find(account);
      return it == known->end() ? std::nullopt : std::optional<std::string>(it->second.key_b64);
    };
    ports.send = [this](const std::string& to, const ThreadMessage& notice) -> Roe<void> {
      sent.emplace_back(to, notice);
      return {};
    };
    ports.revoke_at_relay = [this](const OurNodeRelay& relay, const std::string& invitee,
                                   bool delete_mail) -> Roe<void> {
      if (relay_down) {
        return Error("relay down");
      }
      revoked.push_back(invitee + (delete_mail ? " +mail" : ""));
      return {};
    };
    ports.invitable = [this](const std::string& account) { return !blocked.count(account); };
    ports.drop_relay = [this](const RelayId& relay_id) { dropped.push_back(relay_id); };
    ports.now_ms = [this] { return now; };
    return ports;
  }

  Account me;
  OurNodeRelaysStore store;
  std::vector<std::pair<std::string, ThreadMessage>> sent;
  std::vector<std::string> revoked;
  std::vector<RelayId> dropped;
  std::set<std::string> blocked;
  bool relay_down = false;
  int64_t now = kNow;
};

class RelayInvitesTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    fs::remove_all(dir_);
    known_[ann_.me.id] = ann_.me;
    known_[bob_.me.id] = bob_.me;
    // Ann owns a node relay.
    OurNodeRelaysList list;
    list.relays.push_back(OurNodeRelay{.relay_id = IdOf(0x21),
                                       .peer_id = "QmAnnsRelay",
                                       .addrs = {"/ip4/10.0.0.2/udp/443/adp/2/p2p/QmAnnsRelay"},
                                       .owner = ann_.me.id});
    ASSERT_TRUE(ann_.store.Replace(list));
  }
  void TearDown() override { fs::remove_all(dir_); }

  /** Delivers what `from` sent to `to` since last time. */
  void Deliver(Side& from, RelayInvites& to_invites, const std::string& to_id) {
    auto sent = std::move(from.sent);
    from.sent.clear();
    for (const auto& [to, message] : sent) {
      if (to != to_id) {
        continue;
      }
      auto notice = relay_invite::Parse(message);
      ASSERT_TRUE(notice && *notice);
      ASSERT_TRUE(to_invites.OnNotice(**notice, from.me.id)) << "taken";
    }
  }

  fs::path dir_ = fs::temp_directory_path() / ("relay_invites_" + std::to_string(std::random_device{}()));
  std::map<std::string, Account> known_;
  Side ann_{Account::Of(0x41), (dir_ / "ann").string()};
  Side bob_{Account::Of(0x42), (dir_ / "bob").string()};
};

TEST_F(RelayInvitesTest, TheOwnerInvitesAContactWhoKeepsItAndConfirms) {
  RelayInvites ann(ann_.store, ann_.Ports(&known_));
  RelayInvites bob(bob_.store, bob_.Ports(&known_));
  ASSERT_TRUE(ann.Invite(bob_.me.id, IdOf(0x21)));
  ASSERT_EQ(ann.IssuedTo(IdOf(0x21)).size(), 1u);
  EXPECT_FALSE(ann.IssuedTo(IdOf(0x21))[0].confirmed);
  EXPECT_EQ(ann.IssuedTo(IdOf(0x21))[0].expires_at, kNow + kMaxRelayInviteLifetimeMs);

  Deliver(ann_, bob, bob_.me.id);
  const auto pending = bob.Pending();
  ASSERT_EQ(pending.size(), 1u);
  EXPECT_EQ(pending[0].invite.provider, ann_.me.id);
  EXPECT_EQ(pending[0].link.peer_id, "QmAnnsRelay") << "where the relay is, with the invite";

  Deliver(bob_, ann, ann_.me.id); // Bob's ack
  EXPECT_TRUE(ann.IssuedTo(IdOf(0x21))[0].confirmed);
}

TEST_F(RelayInvitesTest, OnlyTheOwnerInvitesAndOnlyItsOwnInviteIsKept) {
  RelayInvites ann(ann_.store, ann_.Ports(&known_));
  RelayInvites bob(bob_.store, bob_.Ports(&known_));
  EXPECT_EQ(bob.Invite(ann_.me.id, IdOf(0x21)).error().message, "relay_not_ours");
  ann_.blocked.insert(bob_.me.id);
  EXPECT_EQ(ann.Invite(bob_.me.id, IdOf(0x21)).error().message, "relay_invitee_not_a_contact");
  ann_.blocked.clear();

  ASSERT_TRUE(ann.Invite(bob_.me.id, IdOf(0x21)));
  auto notice = relay_invite::Parse(ann_.sent.at(0).second);
  ASSERT_TRUE(notice && *notice);
  const Account mallory = Account::Of(0x43);
  known_[mallory.id] = mallory;
  EXPECT_FALSE(bob.OnNotice(**notice, mallory.id)) << "an invite another account forwards is not its to give";
  EXPECT_TRUE(bob.Pending().empty());
  known_.erase(ann_.me.id);
  EXPECT_FALSE(bob.OnNotice(**notice, ann_.me.id)) << "its owner's key not known: not checked, not kept";
}

TEST_F(RelayInvitesTest, TheSweepRenewsResendsAndRevokesWhoIsNoLongerAContact) {
  RelayInvites ann(ann_.store, ann_.Ports(&known_));
  ASSERT_TRUE(ann.Invite(bob_.me.id, IdOf(0x21)));
  ann_.sent.clear();

  ann_.now += kDayMs - 1;
  ann.Sweep();
  EXPECT_TRUE(ann_.sent.empty()) << "unconfirmed, but sent less than a day ago";
  ann_.now += 1;
  ann.Sweep();
  EXPECT_EQ(ann_.sent.size(), 1u) << "unconfirmed: sent again daily";

  OurNodeRelaysList list = ann_.store.List();
  list.relays[0].invites[0].confirmed = true;
  ASSERT_TRUE(ann_.store.Replace(list));
  ann_.sent.clear();
  ann_.now = list.relays[0].invites[0].expires_at - kRelayInviteRenewBeforeMs + 1;
  ann.Sweep();
  ASSERT_EQ(ann_.sent.size(), 1u) << "less than 30 days left: renewed";
  EXPECT_GT(ann.IssuedTo(IdOf(0x21))[0].expires_at, list.relays[0].invites[0].expires_at);

  ann_.blocked.insert(bob_.me.id);
  ann_.relay_down = true;
  ann.Sweep();
  EXPECT_EQ(ann.IssuedTo(IdOf(0x21)).size(), 1u) << "the relay not told yet: kept, tried again";
  ann_.relay_down = false;
  ann_.sent.clear();
  ann.Sweep();
  EXPECT_EQ(ann_.revoked, std::vector<std::string>{bob_.me.id}) << "the relay told first";
  EXPECT_TRUE(ann.IssuedTo(IdOf(0x21)).empty());
  ASSERT_EQ(ann_.sent.size(), 1u);
  auto end = relay_invite::Parse(ann_.sent[0].second);
  EXPECT_EQ((*end)->kind, relay_invite::NoticeKind::End);
}

TEST_F(RelayInvitesTest, AnEndFromTheOwnerDropsTheInviteAndTheRelayAddedFromIt) {
  RelayInvites ann(ann_.store, ann_.Ports(&known_));
  RelayInvites bob(bob_.store, bob_.Ports(&known_));
  ASSERT_TRUE(ann.Invite(bob_.me.id, IdOf(0x21)));
  Deliver(ann_, bob, bob_.me.id);
  OurNodeRelaysList list = bob_.store.List(); // Bob added it (NodeRelaysWorkflow's part)
  list.relays.push_back(OurNodeRelay{.relay_id = IdOf(0x21), .peer_id = "QmAnnsRelay", .owner = ann_.me.id});
  ASSERT_TRUE(bob_.store.Replace(list));

  ASSERT_TRUE(ann.Revoke(bob_.me.id, true));
  EXPECT_EQ(ann_.revoked, std::vector<std::string>{bob_.me.id + " +mail"});
  Deliver(ann_, bob, bob_.me.id);
  EXPECT_TRUE(bob_.store.List().received.empty());
  EXPECT_EQ(bob_.dropped, std::vector<RelayId>{IdOf(0x21)});
}

TEST_F(RelayInvitesTest, ADeclinedInviteIsForgottenAndARenewalAsksAgain) {
  RelayInvites ann(ann_.store, ann_.Ports(&known_));
  RelayInvites bob(bob_.store, bob_.Ports(&known_));
  ASSERT_TRUE(ann.Invite(bob_.me.id, IdOf(0x21)));
  Deliver(ann_, bob, bob_.me.id);
  ASSERT_EQ(bob.Pending().size(), 1u);
  bob_.sent.clear(); // its ack

  ASSERT_TRUE(bob.Decline(IdOf(0x21)));
  EXPECT_TRUE(bob.Pending().empty());
  EXPECT_TRUE(bob_.store.List().received.empty());
  EXPECT_TRUE(bob_.sent.empty()) << "the owner is not told";
  EXPECT_EQ(bob.Decline(IdOf(0x21)).error().message, "relay_invite_none");

  ann_.now += kMaxRelayInviteLifetimeMs - kRelayInviteRenewBeforeMs + 1;
  bob_.now = ann_.now;
  OurNodeRelaysList list = ann_.store.List();
  list.relays[0].invites[0].confirmed = true;
  ASSERT_TRUE(ann_.store.Replace(list));
  ann.Sweep();
  Deliver(ann_, bob, bob_.me.id);
  EXPECT_EQ(bob.Pending().size(), 1u) << "a renewal is a new invite";
}

TEST(RelayInviteNoticeTest, AnInviteCarriesItsRelaysLinkAndTheRest) {
  const RelayInvite invite{.relay_id = IdOf(0x21),
                           .provider = "account:ann",
                           .invitee_account_id = "account:bob",
                           .issued_at = kNow,
                           .expires_at = kNow + kDayMs,
                           .signature = Base64Encode(ByteVector(3310, 1))};
  const NodeRelayLink link{.peer_id = "QmAnnsRelay", .relay_id = IdOf(0x21), .addrs = {}};
  auto parsed = relay_invite::Parse(relay_invite::BuildInvite(invite, link).value());
  ASSERT_TRUE(parsed && *parsed);
  EXPECT_EQ((*parsed)->invite, invite);
  EXPECT_EQ((*parsed)->link, link);
  EXPECT_FALSE(relay_invite::BuildInvite(invite, NodeRelayLink{.peer_id = "Qm", .relay_id = IdOf(0x22)}))
      << "another relay's link";
  auto ack = relay_invite::Parse(relay_invite::BuildAck(IdOf(0x21), kNow).value());
  EXPECT_EQ((*ack)->kind, relay_invite::NoticeKind::Ack);
  EXPECT_EQ((*ack)->issued_at, kNow);
  auto end = relay_invite::Parse(relay_invite::BuildEnd(IdOf(0x21)).value());
  EXPECT_EQ((*end)->relay_id, IdOf(0x21));
  ThreadMessage chat;
  chat.content_type = ChatContentType::Text;
  EXPECT_FALSE(*relay_invite::Parse(chat)) << "not a notice";
}

} // namespace
} // namespace pbr

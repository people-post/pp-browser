#include "domain/delivery/RelayGrantCoordinator.h"

#include "domain/delivery/ControlLane.h"
#include "domain/delivery/DeliveryOutbox.h"
#include "domain/delivery/E2ePublicSessionKeys.h"
#include "core/people/AccountKeyResolver.h"
#include "core/people/OwnCards.h"
#include "lib/delivery/RelayClients.h"
#include "core/people/RelayGrantSigner.h"
#include "core/people/CardKeys.h"
#include "lib/delivery/testing/InMemoryDeliveryStores.h"
#include "core/people/IdentityStore.h"
#include "core/people/testing/InMemoryPeerCards.h"
#include "core/people/tests/TestAccount.h"
#include "common/Utilities.h"
#include "core/base/testing/TeardownLikeTheApp.h"
#include "common/runtime/AppRuntime.h"
#include "core/crypto/CryptoConstants.h"
#include "core/crypto/TypedBlob.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/HybridKem.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace pbr {
namespace {

// Multi-relay MR005: who we grant gets a grant, renewed in time and not after a Stop; the grants given to us are kept
// only when they are the grantor's own, for us, and ride our sends to them; a refused one is asked for again.

ByteVector TestDek() {
  EnsureSodiumInit();
  return ByteVector(kDataEncryptionKeySize, 7);
}

class NoDirectory : public mesh::IDirectoryClient {
public:
  Roe<std::vector<mesh::DirectoryHit>> SearchPeople(const std::string&) override { return Error("none"); }
  Roe<mesh::DirectoryHit> LookupByAccount(const std::string&) override {
    ++lookups;
    return Error("none");
  }
  int lookups = 0;
};

class AnyPeerKem final : public IPeerKemKeyResolver {
public:
  AnyPeerKem() : public_key_(HybridKem::GenerateKeyPair().value().public_key) {}
  Roe<PeerKemKeyRecord> Resolve(const std::string&, const std::string&) override {
    PeerKemKeyRecord record;
    record.kem_public_key_b64 =
        WriteTypedBlobB64(pp::crypto::BlobKind::kKemPublicKey, public_key_).value(); // held typed
    return record;
  }

private:
  ByteVector public_key_;
};

/** Counts the relay records per recipient (each lane notice is one). */
class CountingRelay final : public IRelayClient {
public:
  Roe<void> Send(const RelayEnvelope& envelope) override {
    std::lock_guard lock(mu_);
    ++to_[envelope.recipient_account_id.value_or("")];
    return {};
  }
  int To(const std::string& account) {
    std::lock_guard lock(mu_);
    return to_[account];
  }
  Roe<RelayPollResult> PollInbox(const std::string&, const std::string&) override { return Error("unused"); }
  Roe<RelayDeleteResult> AckInbox(const std::string&, const std::string&) override { return Error("unused"); }
  Roe<RelayDeleteResult> ClearInbox(const std::string&, const std::string&) override { return Error("unused"); }
  Roe<ChatHistoryResponse> FetchChatHistory(const ChatHistoryRequest&) override { return Error("unused"); }

private:
  std::mutex mu_;
  std::map<std::string, int> to_;
};

constexpr int64_t kDayMs = 24LL * 60 * 60 * 1000;

class RelayGrantCoordinatorTest : public ::testing::Test {
protected:
  void SetUp() override {
    AppRuntime::Initialize(AppRuntimeConfig{});
    dir_ = std::filesystem::temp_directory_path() /
           ("pp_relay_grants_" + std::to_string(reinterpret_cast<uintptr_t>(this)));
    std::filesystem::remove_all(dir_);
    std::filesystem::create_directories(dir_);
    identity_ = std::make_unique<IdentityStore>(dir_.string(), "me");
    ASSERT_TRUE(identity_->SetDek(TestDek()));
    ASSERT_TRUE(identity_->LoadOrCreate());
    me_ = identity_->Get()->account_id;
    me_key_ = TypedKeyB64(pp::crypto::BlobKind::kSignaturePublicKey, identity_->Get()->account_signing_public_key_b64)
                  .value();
    cards_ = std::make_unique<InMemoryPeerCards>();
    account_keys_ = std::make_unique<AccountKeyResolver>(signing_, kem_store_, *cards_, directory_);
    own_ = std::make_unique<OwnCards>(*identity_, *account_keys_);
    psk_ = std::make_unique<InMemoryPeerSessionStore>();
    ASSERT_TRUE(static_cast<bool>(psk_->SetDek(TestDek())));
    keys_ = std::make_unique<E2ePublicSessionKeys>(*psk_, peer_kem_);
    outbox_ = std::make_unique<DeliveryOutbox>([]() -> IDirectMessageClient* { return nullptr; });
    outbox_->SetRelayClient(&relay_);
    lane_ = std::make_unique<ControlLane>(
        *identity_, *own_, *account_keys_, *keys_, []() -> IDirectMessageClient* { return nullptr; }, *outbox_);
    grants_ = std::make_unique<RelayGrantCoordinator>(*identity_, *account_keys_, *lane_);
    grants_->SetStore(&grant_store_);
    grants_->SetGrantedPeer([this](const std::string& account) {
      std::lock_guard lock(mu_);
      return granted_.contains(account);
    });
    grants_->SetClockForTest([this]() { return now_.load(); });
    grants_->SetMonotonicClockForTest([this]() { return mono_.load(); });
    ASSERT_TRUE(account_keys_->AddKeyCard(bob_.Card(), "test")) << "Bob's key, as its card brought it";
  }

  void TearDown() override {
    test::FreeLikeTheApp(grants_, lane_, outbox_); // they post raw `this` onto the workers
    AppRuntime::Shutdown();
    keys_.reset();
    psk_.reset();
    own_.reset();
    identity_.reset();
    std::filesystem::remove_all(dir_);
  }

  void Grant(const std::string& account) {
    std::lock_guard lock(mu_);
    granted_.insert(account);
  }
  /** Until `account` got `count` relay records (lane notices), or false after 5 s. */
  bool SentTo(const std::string& account, const int count) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (relay_.To(account) < count && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return relay_.To(account) >= count;
  }
  /** What the relay got for `account` once the workers are done. */
  int Settled(const std::string& account) {
    EXPECT_TRUE(AppRuntime::DrainWorkersThenUI());
    return relay_.To(account);
  }
  /** Bob's grant to us, signed by Bob's account key. */
  RelayGrant BobsGrant(const int64_t issued_at) {
    return IssueRelayGrant(bob_.account_id, me_, issued_at,
                           [this](const std::vector<uint8_t>& bytes) { return bob_.Sign(bytes); })
        .value();
  }

  std::filesystem::path dir_;
  std::unique_ptr<IdentityStore> identity_;
  std::string me_;
  std::string me_key_;
  PeerSigningKeyStore signing_;
  PeerKemKeyStore kem_store_;
  NoDirectory directory_;
  std::unique_ptr<InMemoryPeerCards> cards_;
  std::unique_ptr<AccountKeyResolver> account_keys_;
  std::unique_ptr<OwnCards> own_;
  AnyPeerKem peer_kem_;
  std::unique_ptr<InMemoryPeerSessionStore> psk_;
  std::unique_ptr<E2ePublicSessionKeys> keys_;
  CountingRelay relay_;
  std::unique_ptr<DeliveryOutbox> outbox_;
  std::unique_ptr<ControlLane> lane_;
  InMemoryRelayGrantStore grant_store_;
  std::unique_ptr<RelayGrantCoordinator> grants_;
  std::mutex mu_;
  std::set<std::string> granted_;
  /** Time passing: the wall clock (a grant's times) and the monotonic one (the rate windows) move together. */
  void Advance(const int64_t ms) {
    now_ += ms;
    mono_ += ms;
  }
  std::atomic<int64_t> now_{1761235200000};
  std::atomic<int64_t> mono_{5'000'000};
  test::TestAccount bob_ = test::TestAccount::Make();
};

TEST_F(RelayGrantCoordinatorTest, AGrantedPeerGetsAGrantOfOursOverTheLaneAndOnlyOnceUntilItIsDue) {
  Grant(bob_.account_id);
  grants_->EnsureGranted({bob_.account_id, "account:stranger", me_});
  auto issued = grant_store_.IssuedTo(bob_.account_id);
  ASSERT_TRUE(issued && *issued);
  const RelayGrant& grant = (*issued)->grant;
  EXPECT_EQ(grant.recipient_account_id, me_);
  EXPECT_EQ(grant.sender_account_id, bob_.account_id);
  EXPECT_TRUE(CheckRelayGrant(grant, me_, bob_.account_id, me_key_, now_.load())) << "signed with our account key";
  EXPECT_FALSE((*issued)->confirmed);
  EXPECT_TRUE(SentTo(bob_.account_id, 1)) << "the grant went to Bob";
  EXPECT_FALSE(grant_store_.IssuedTo("account:stranger").value()) << "nobody we do not grant";
  EXPECT_FALSE(grant_store_.IssuedTo(me_).value()) << "a self-send needs none";

  grants_->EnsureGranted({bob_.account_id});
  EXPECT_EQ(Settled(bob_.account_id), 1) << "not due: no new grant";
  EXPECT_EQ(grant_store_.IssuedTo(bob_.account_id).value()->grant, grant);

  Advance(21 * kDayMs); // less than ten days left
  grants_->EnsureGranted({bob_.account_id});
  EXPECT_EQ(Settled(bob_.account_id), 2) << "renewed before it ran out";
  EXPECT_GT(grant_store_.IssuedTo(bob_.account_id).value()->grant.issued_at, grant.issued_at);
}

// MR005: a call we answered or are in grants its people, contacts or not (a stranger's call, a call grown past our
// contacts) — an ordinary grant, sent at once; never to a blocked account; and nobody renews it unless the peer is
// also a contact or a group member.
TEST_F(RelayGrantCoordinatorTest, ACallsPeopleAreGrantedOnceNeverIfBlockedAndNotRenewed) {
  grants_->SetBlockedPeer([](const std::string& account) { return account == "account:blocked"; });
  grants_->GrantSessionPeers({bob_.account_id, "account:blocked", me_});
  auto issued = grant_store_.IssuedTo(bob_.account_id);
  ASSERT_TRUE(issued && *issued) << "Bob is no contact, but he is in our call";
  EXPECT_TRUE(CheckRelayGrant((*issued)->grant, me_, bob_.account_id, me_key_, now_.load()));
  EXPECT_EQ((*issued)->grant.expires_at - (*issued)->grant.issued_at, kRelayGrantMaxLifetimeMs);
  EXPECT_TRUE(SentTo(bob_.account_id, 1)) << "over the lane, like any grant";
  EXPECT_FALSE(grant_store_.IssuedTo("account:blocked").value()) << "a blocked account gets none";
  EXPECT_FALSE(grant_store_.IssuedTo(me_).value());

  grants_->GrantSessionPeers({bob_.account_id});
  EXPECT_EQ(Settled(bob_.account_id), 1) << "the grant it holds is current: none again";

  Advance(21 * kDayMs);
  grants_->EnsureGranted({bob_.account_id});
  EXPECT_EQ(Settled(bob_.account_id), 1) << "not a contact or a member: not renewed";
  ASSERT_TRUE(
      static_cast<bool>(grants_->OnNotice(relay_grant::Notice{.kind = relay_grant::NoticeKind::Ask}, bob_.account_id)));
  EXPECT_EQ(Settled(bob_.account_id), 2) << "asked: the same grant again while it lasts";
  EXPECT_EQ(grant_store_.IssuedTo(bob_.account_id).value()->grant, (*issued)->grant);
  Advance(10 * kDayMs); // run out
  ASSERT_TRUE(
      static_cast<bool>(grants_->OnNotice(relay_grant::Notice{.kind = relay_grant::NoticeKind::Ask}, bob_.account_id)));
  EXPECT_EQ(Settled(bob_.account_id), 2) << "run out: a call's grant is not renewed on an ask";
}

TEST_F(RelayGrantCoordinatorTest, AStoppedPeerIsNotRenewed) {
  Grant(bob_.account_id);
  grants_->EnsureGranted({bob_.account_id});
  ASSERT_TRUE(SentTo(bob_.account_id, 1));
  {
    std::lock_guard lock(mu_);
    granted_.clear(); // blocked
  }
  grants_->Stop(bob_.account_id);
  EXPECT_FALSE(grant_store_.IssuedTo(bob_.account_id).value());
  Advance(25 * kDayMs);
  grants_->EnsureGranted({bob_.account_id});
  grants_->NoteHeardFrom(bob_.account_id);
  ASSERT_TRUE(
      static_cast<bool>(grants_->OnNotice(relay_grant::Notice{.kind = relay_grant::NoticeKind::Ask}, bob_.account_id)));
  EXPECT_EQ(Settled(bob_.account_id), 1) << "nothing more to a blocked contact";
  EXPECT_FALSE(grant_store_.IssuedTo(bob_.account_id).value());
}

TEST_F(RelayGrantCoordinatorTest, AGrantGivenUsIsKeptAckedAndAttachedToOurSendsToItsGrantor) {
  const RelayGrant grant = BobsGrant(now_.load());
  ASSERT_TRUE(static_cast<bool>(
      grants_->OnNotice(relay_grant::Notice{.kind = relay_grant::NoticeKind::Grant, .grant = grant}, bob_.account_id)));
  EXPECT_EQ(grant_store_.Received(bob_.account_id).value(), grant);
  EXPECT_TRUE(SentTo(bob_.account_id, 1)) << "the ack";
  EXPECT_EQ(grants_->SendHooks().grant_for(bob_.account_id), grant);
  EXPECT_FALSE(grants_->SendHooks().grant_for(me_)) << "none to our own mailbox";
}

TEST_F(RelayGrantCoordinatorTest, AGrantThatIsNotTheGrantorsOwnForUsIsRefused) {
  const test::TestAccount mallory = test::TestAccount::Make();
  const RelayGrant forged = IssueRelayGrant(bob_.account_id, me_, now_.load(), [&](const std::vector<uint8_t>& bytes) {
                              return mallory.Sign(bytes);
                            }).value();
  EXPECT_FALSE(
      grants_->OnNotice(relay_grant::Notice{.kind = relay_grant::NoticeKind::Grant, .grant = forged}, bob_.account_id))
      << "not Bob's signature";
  const RelayGrant to_someone_else =
      IssueRelayGrant(bob_.account_id, "account:carol", now_.load(), [this](const std::vector<uint8_t>& bytes) {
        return bob_.Sign(bytes);
      }).value();
  EXPECT_FALSE(grants_->OnNotice(relay_grant::Notice{.kind = relay_grant::NoticeKind::Grant, .grant = to_someone_else},
                                 bob_.account_id))
      << "not for us";
  EXPECT_FALSE(grants_->OnNotice(
      relay_grant::Notice{.kind = relay_grant::NoticeKind::Grant, .grant = BobsGrant(now_.load())}, "account:carol"))
      << "only the grantor sends its grant";
  EXPECT_FALSE(grant_store_.Received(bob_.account_id).value());
}

// An ask is a stranger's send (we hold no grant), and the relay allows a stranger 3 an hour per pair: a send never
// asks, and a peer heard from is asked only once we have lacked its grant a few minutes (it sends one unasked when it
// adds us, which may be on its way), then at most every six hours.
TEST_F(RelayGrantCoordinatorTest, NoUsableGrantFromAGrantedPeerIsAskedForOnlyWhenLongLackedAndAtMostEverySixHours) {
  Grant(bob_.account_id);
  ASSERT_TRUE(grant_store_.PutIssued(
      IRelayGrantStore::Issued{.grant = RelayGrant{.recipient_account_id = me_,
                                                   .sender_account_id = bob_.account_id,
                                                   .issued_at = now_.load(),
                                                   .expires_at = now_.load() + kRelayGrantMaxLifetimeMs},
                               .confirmed = true}));
  EXPECT_FALSE(grants_->GrantFor(bob_.account_id));
  EXPECT_EQ(Settled(bob_.account_id), 0) << "a send does not ask";
  grants_->NoteHeardFrom(bob_.account_id);
  EXPECT_EQ(Settled(bob_.account_id), 0) << "just added us: its grant may be on its way";
  Advance(11LL * 60 * 1000);
  grants_->NoteHeardFrom(bob_.account_id);
  EXPECT_TRUE(SentTo(bob_.account_id, 1)) << "lacked for minutes: asked";
  Advance(11LL * 60 * 1000);
  grants_->NoteHeardFrom(bob_.account_id);
  EXPECT_EQ(Settled(bob_.account_id), 1) << "not again so soon";
  Advance(7LL * 60 * 60 * 1000);
  grants_->NoteHeardFrom(bob_.account_id);
  EXPECT_EQ(Settled(bob_.account_id), 2);
  grants_->NoteHeardFrom("account:stranger");
  Advance(11LL * 60 * 1000);
  grants_->NoteHeardFrom("account:stranger");
  EXPECT_EQ(Settled("account:stranger"), 0) << "a stranger is not asked";
}

// SIGNED_FORMATS § 2.4: a grant this app cannot read is none and no forgery; its grantor runs a newer app and is not
// asked again (it would send the same grant), until a grant we can read comes from it.
TEST_F(RelayGrantCoordinatorTest, AGrantANewerAppWroteIsNoneAndItsGrantorIsNotAskedAgain) {
  Grant(bob_.account_id);
  // Ours to Bob is held and confirmed, so nothing heard from Bob sends it: the relay's count below is asks alone.
  ASSERT_TRUE(grant_store_.PutIssued(
      IRelayGrantStore::Issued{.grant = RelayGrant{.recipient_account_id = me_,
                                                   .sender_account_id = bob_.account_id,
                                                   .issued_at = now_.load(),
                                                   .expires_at = now_.load() + kRelayGrantMaxLifetimeMs},
                               .confirmed = true}));
  EXPECT_TRUE(static_cast<bool>(grants_->OnNotice(
      relay_grant::Notice{.kind = relay_grant::NoticeKind::Grant, .newer_format = true}, bob_.account_id)))
      << "not an error: no forgery";
  RelayGrant critical = BobsGrant(now_.load());
  critical.ext = pp::ExtArea::FromEntries({{.type = 0x8001, .value = {}}}).value();
  critical.signature = TypedSignatureB64(bob_.Sign(BuildRelayGrantSignBytes(critical)).value()).value();
  EXPECT_TRUE(static_cast<bool>(grants_->OnNotice(
      relay_grant::Notice{.kind = relay_grant::NoticeKind::Grant, .grant = critical}, bob_.account_id)))
      << "an unknown critical entry, signed: update needed, not a forgery";
  EXPECT_FALSE(grant_store_.Received(bob_.account_id).value()) << "treated as none";
  EXPECT_TRUE(grants_->NeedsNewerApp(bob_.account_id));
  EXPECT_EQ(Settled(bob_.account_id), 0) << "nothing acked";

  grants_->NoteHeardFrom(bob_.account_id);
  Advance(11LL * 60 * 1000);
  grants_->NoteHeardFrom(bob_.account_id);
  grants_->GrantRefused(bob_.account_id);
  EXPECT_EQ(Settled(bob_.account_id), 0) << "lacking it long, or refused: not asked for again";

  ASSERT_TRUE(static_cast<bool>(grants_->OnNotice(
      relay_grant::Notice{.kind = relay_grant::NoticeKind::Grant, .grant = BobsGrant(now_.load())}, bob_.account_id)));
  EXPECT_FALSE(grants_->NeedsNewerApp(bob_.account_id)) << "a grant we read: asked again when one is lacking";
}

TEST_F(RelayGrantCoordinatorTest, AGrantArrivingReleasesWhatItsGrantorsStrangerQuotaHeldBack) {
  std::vector<std::string> released;
  grants_->SetOnGrantReceived([&released](const std::string& grantor) { released.push_back(grantor); });
  ASSERT_TRUE(static_cast<bool>(grants_->OnNotice(
      relay_grant::Notice{.kind = relay_grant::NoticeKind::Grant, .grant = BobsGrant(now_.load())}, bob_.account_id)));
  EXPECT_EQ(released, std::vector<std::string>{bob_.account_id});
  EXPECT_FALSE(grants_->OnNotice(
      relay_grant::Notice{.kind = relay_grant::NoticeKind::Grant, .grant = BobsGrant(now_.load())}, "account:carol"));
  EXPECT_EQ(released.size(), 1u) << "a refused grant releases nothing";
}

// A restored or linked device takes the grants given to the account from its locker (ACCOUNT_LOCKER § State JSON
// `grants`): each still proves itself against its grantor's key, and once kept it frees what the quota held back.
TEST_F(RelayGrantCoordinatorTest, AGrantTheLockerCarriedIsKeptOnlyWhenItProvesItselfAndReleasesWhatWasHeld) {
  std::vector<std::string> released;
  grants_->SetOnGrantReceived([&released](const std::string& grantor) { released.push_back(grantor); });
  const test::TestAccount mallory = test::TestAccount::Make();
  const RelayGrant forged = IssueRelayGrant(bob_.account_id, me_, now_.load(), [&](const std::vector<uint8_t>& bytes) {
                              return mallory.Sign(bytes);
                            }).value();
  const RelayGrant to_carol =
      IssueRelayGrant(bob_.account_id, "account:carol", now_.load(), [this](const std::vector<uint8_t>& bytes) {
        return bob_.Sign(bytes);
      }).value();
  grants_->TakeFromLocker({forged, to_carol}, true);
  EXPECT_FALSE(grant_store_.Received(bob_.account_id).value()) << "not Bob's signature, or not for us";
  EXPECT_TRUE(released.empty());

  const RelayGrant grant = BobsGrant(now_.load());
  grants_->TakeFromLocker({grant}, true);
  EXPECT_EQ(grant_store_.Received(bob_.account_id).value(), grant);
  EXPECT_EQ(grants_->SendHooks().grant_for(bob_.account_id), grant) << "it rides our first send to Bob";
  EXPECT_EQ(released, std::vector<std::string>{bob_.account_id});
  EXPECT_EQ(Settled(bob_.account_id), 0) << "no ack: Bob acked it when our other device got it";

  grants_->TakeFromLocker({BobsGrant(now_.load() - kDayMs)}, true);
  EXPECT_EQ(grant_store_.Received(bob_.account_id).value(), grant) << "an older one does not replace it";
  EXPECT_EQ(released.size(), 1u);
  EXPECT_EQ(grants_->ReceivedForLocker().value(), std::vector<RelayGrant>{grant}) << "and the locker gets it back";
}

// D8: a locker sync (under the locker's lock, every few minutes) checks a grant against kept keys only; a restore,
// which keeps no key yet, looks its grantor up.
TEST_F(RelayGrantCoordinatorTest, ALockerSyncChecksGrantsAgainstKeptKeysOnlyARestoreLooksThemUp) {
  const test::TestAccount carol = test::TestAccount::Make(); // a grantor whose key is not kept
  const RelayGrant from_carol =
      IssueRelayGrant(carol.account_id, me_, now_.load(), [&carol](const std::vector<uint8_t>& bytes) {
        return carol.Sign(bytes);
      }).value();
  directory_.lookups = 0;
  grants_->TakeFromLocker({from_carol}, false);
  EXPECT_EQ(directory_.lookups, 0) << "a sync asks no one";
  EXPECT_FALSE(grant_store_.Received(carol.account_id).value());
  grants_->TakeFromLocker({from_carol}, true);
  EXPECT_GT(directory_.lookups, 0) << "a restore looks the grantor up";
  grants_->TakeFromLocker({BobsGrant(now_.load())}, false);
  EXPECT_TRUE(grant_store_.Received(bob_.account_id).value()) << "a kept grantor's grant is taken at a sync";
}

TEST_F(RelayGrantCoordinatorTest, ARefusedGrantIsDroppedAndAskedForAgain) {
  Grant(bob_.account_id);
  ASSERT_TRUE(grant_store_.PutReceived(BobsGrant(now_.load())));
  grants_->GrantRefused(bob_.account_id);
  EXPECT_FALSE(grant_store_.Received(bob_.account_id).value());
  EXPECT_TRUE(SentTo(bob_.account_id, 1)) << "asked for a new one";
}

TEST_F(RelayGrantCoordinatorTest, AnUnconfirmedGrantGoesAgainWhenItsGranteeIsHeardFromAndAnAckSettlesIt) {
  Grant(bob_.account_id);
  ASSERT_TRUE(grant_store_.PutReceived(BobsGrant(now_.load()))); // we hold Bob's: nothing to ask for
  grants_->EnsureGranted({bob_.account_id});
  ASSERT_TRUE(SentTo(bob_.account_id, 1));
  Advance(2LL * 60 * 60 * 1000);
  grants_->NoteHeardFrom(bob_.account_id);
  EXPECT_TRUE(SentTo(bob_.account_id, 2)) << "Bob is online: ours again, unconfirmed";

  const int64_t issued_at = grant_store_.IssuedTo(bob_.account_id).value()->grant.issued_at;
  ASSERT_TRUE(static_cast<bool>(grants_->OnNotice(
      relay_grant::Notice{.kind = relay_grant::NoticeKind::Ack, .issued_at = issued_at}, bob_.account_id)));
  EXPECT_TRUE(grant_store_.IssuedTo(bob_.account_id).value()->confirmed);
  Advance(2LL * 60 * 60 * 1000);
  grants_->NoteHeardFrom(bob_.account_id);
  EXPECT_EQ(Settled(bob_.account_id), 2) << "confirmed: not sent again";
}

// A grantee that linked or restored a device: the grant it confirmed reached its devices then, never the new one, so
// it goes again when its card lists the device; at most once a minute, and not after it ran out or for the blocked.
TEST_F(RelayGrantCoordinatorTest, AConfirmedGrantGoesAgainWhenItsGranteeHasANewDevice) {
  Grant(bob_.account_id);
  ASSERT_TRUE(grant_store_.PutReceived(BobsGrant(now_.load()))); // we hold Bob's: nothing to ask for
  grants_->EnsureGranted({bob_.account_id});
  ASSERT_TRUE(SentTo(bob_.account_id, 1));
  Advance(2LL * 60 * 60 * 1000);
  grants_->NoteHeardFrom(bob_.account_id);
  ASSERT_TRUE(SentTo(bob_.account_id, 2)) << "unconfirmed: sent again a moment ago";
  const int64_t issued_at = grant_store_.IssuedTo(bob_.account_id).value()->grant.issued_at;
  ASSERT_TRUE(static_cast<bool>(grants_->OnNotice(
      relay_grant::Notice{.kind = relay_grant::NoticeKind::Ack, .issued_at = issued_at}, bob_.account_id)));

  grants_->NoteNewDevices(bob_.account_id);
  EXPECT_TRUE(SentTo(bob_.account_id, 3)) << "the same grant, to the device list Bob's card names now";
  EXPECT_EQ(grant_store_.IssuedTo(bob_.account_id).value()->grant.issued_at, issued_at) << "not a new grant";
  grants_->NoteNewDevices(bob_.account_id);
  EXPECT_EQ(Settled(bob_.account_id), 3) << "a burst of card updates sends it once";
  Advance(2LL * 60 * 1000);
  grants_->NoteNewDevices(bob_.account_id);
  EXPECT_TRUE(SentTo(bob_.account_id, 4));

  grants_->NoteNewDevices("account:stranger");
  grants_->NoteNewDevices(me_);
  Advance(31 * kDayMs); // ours ran out
  grants_->NoteNewDevices(bob_.account_id);
  EXPECT_EQ(Settled(bob_.account_id), 4) << "nothing issued to them, or nothing left to send";
}

// #896: the rate windows count on the monotonic clock: a wall clock set back (or forward) neither holds a due resend
// back nor lets one through early.
TEST_F(RelayGrantCoordinatorTest, ItsRateWindowsDoNotMoveWithTheWallClock) {
  Grant(bob_.account_id);
  ASSERT_TRUE(grant_store_.PutReceived(BobsGrant(now_.load()))); // we hold Bob's: nothing to ask for
  grants_->EnsureGranted({bob_.account_id});
  ASSERT_TRUE(SentTo(bob_.account_id, 1));
  const int64_t issued_at = grant_store_.IssuedTo(bob_.account_id).value()->grant.issued_at;
  ASSERT_TRUE(static_cast<bool>(grants_->OnNotice(
      relay_grant::Notice{.kind = relay_grant::NoticeKind::Ack, .issued_at = issued_at}, bob_.account_id)));
  grants_->NoteNewDevices(bob_.account_id);
  ASSERT_TRUE(SentTo(bob_.account_id, 2));
  now_ += 2LL * 60 * 1000; // the wall clock jumps; no time passed
  grants_->NoteNewDevices(bob_.account_id);
  EXPECT_EQ(Settled(bob_.account_id), 2) << "not again so soon, whatever the wall clock says";
  now_ -= kDayMs; // set back a day
  mono_ += 2LL * 60 * 1000;
  grants_->NoteNewDevices(bob_.account_id);
  EXPECT_TRUE(SentTo(bob_.account_id, 3)) << "a minute and more passed: due";
}

TEST_F(RelayGrantCoordinatorTest, AnAskFromAGrantedPeerIsAnsweredWithAGrant) {
  Grant(bob_.account_id);
  ASSERT_TRUE(
      static_cast<bool>(grants_->OnNotice(relay_grant::Notice{.kind = relay_grant::NoticeKind::Ask}, bob_.account_id)));
  EXPECT_TRUE(SentTo(bob_.account_id, 1));
  EXPECT_TRUE(grant_store_.IssuedTo(bob_.account_id).value());
}

} // namespace
} // namespace pbr

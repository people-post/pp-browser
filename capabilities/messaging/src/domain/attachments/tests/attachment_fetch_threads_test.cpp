// B248: the peer transport answers a chat-blob fetch on its own thread (the mesh pump, holding the mesh's io lock).
// That answer must do nothing there but hand the rest to a worker: no server download, no decrypt, no file work and
// no UI post on that thread. Before, the pump ran the server download inline and its progress posted to the UI
// while the main thread waited for the io lock: a deadlock the iOS watchdog killed.
#include "lib/content/testing/InMemoryObjectIndex.h"
#include "lib/conversation/testing/InMemoryConversationStore.h"
#include "domain/attachments/AttachmentContent.h"
#include "domain/attachments/AttachmentFetch.h"
#include "domain/attachments/AttachmentFetchWorkflow.h"

#include "common/Metrics.h"
#include "common/Utilities.h"
#include "common/chat/MessagingLimits.h"
#include "common/runtime/AppRuntime.h"
#include "foundation/crypto/CryptoConstants.h"
#include "foundation/sockets/testing/ScriptedHttpServer.h"
#include "lib/delivery/ChatPayloadCodec.h"
#include "lib/messaging/AttachmentCache.h"
#include "lib/messaging/AttachmentSuppressionStore.h"
#include "lib/messaging/ChatAttachmentPrepare.h"
#include "lib/people/ContactTypes.h"
#include "lib/people/ContactsStore.h"
#include "lib/people/IdentityStore.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <gtest/gtest.h>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

namespace pbr {
namespace {

using State = AttachmentFetchWorkflow::DownloadState;
using pbr::test::ScriptedHttpServer;
using Bytes = std::vector<uint8_t>;
using PeerAnswer = std::function<void(Roe<Bytes>)>;

bool WaitFor(const std::function<bool()>& done, const std::chrono::milliseconds budget = std::chrono::seconds(20)) {
  const auto deadline = std::chrono::steady_clock::now() + budget;
  while (!done()) {
    if (std::chrono::steady_clock::now() > deadline) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}

/** `attachment.fetch` metric lines (the Metrics channel keeps its handlers: one capture for the whole binary). */
struct FetchMetricCapture : logging::Handler {
  void emit(logging::Level, const std::string&, const std::string& message) override {
    if (message.find("event=attachment.fetch ") != std::string::npos) {
      std::lock_guard lock(mutex);
      lines.push_back(message);
    }
  }
  std::vector<std::string> Take() {
    std::lock_guard lock(mutex);
    return std::exchange(lines, {});
  }
  std::vector<std::string> Lines() {
    std::lock_guard lock(mutex);
    return lines;
  }
  std::mutex mutex;
  std::vector<std::string> lines;
};
FetchMetricCapture& FetchMetrics() {
  static const std::shared_ptr<FetchMetricCapture> capture = [] {
    auto made = std::make_shared<FetchMetricCapture>();
    MetricsLog().addHandler(made);
    return made;
  }();
  return *capture;
}
bool HasLine(const std::vector<std::string>& lines, const std::string& part1, const std::string& part2) {
  for (const std::string& line : lines) {
    if (line.find(part1) != std::string::npos && line.find(part2) != std::string::npos) {
      return true;
    }
  }
  return false;
}

/** A peer that is always reachable and answers a fetch only when the test hands the answer over. */
class HeldPeer : public IChatBlobPeerClient {
public:
  bool IsPeerReachable(const std::string&) const override { return true; }
  Roe<Bytes> FetchChatBlob(const ChatBlobRequest&) override { return Error("not used"); }
  Roe<void> PushChatBlob(const ChatBlobRequest&, const Bytes&) override { return Error("not used"); }
  void FetchChatBlobAsync(const ChatBlobRequest&, PeerAnswer on_done) override {
    std::lock_guard lock(mutex_);
    answers_.push_back(std::move(on_done));
  }
  /** The oldest fetch's answer, once one was asked for; empty when none came within the wait. */
  PeerAnswer TakeAnswer(const std::chrono::milliseconds wait = std::chrono::seconds(20)) {
    PeerAnswer answer;
    (void)WaitFor(
        [&] {
          std::lock_guard lock(mutex_);
          if (answers_.empty()) {
            return false;
          }
          answer = std::move(answers_.front());
          answers_.erase(answers_.begin());
          return true;
        },
        wait);
    return answer;
  }

private:
  std::mutex mutex_;
  std::vector<PeerAnswer> answers_;
};

/** What a peer answer did on the thread that gave it. */
struct OnAnswerThread {
  bool returned_in_time = false;
  bool ui_task_posted = false;
  /** Posts to the UI mailbox (counted by the UI wake hook) before the answer and when it returned. */
  int ui_posts_before = 0;
  int ui_posts_after = 0;
};

class FetchThreadsTest : public ::testing::Test {
protected:
  void SetUp() override {
    (void)FetchMetrics().Take();
    AppRuntime::Initialize();
    (void)AppRuntime::HasPendingUITasks(); // the UI mailbox exists before a test thread looks at it
    dir_ = std::filesystem::temp_directory_path() / ("pp_fetch_threads_" + util::GenerateUuid());
    std::filesystem::create_directories(dir_);

    identity_ = std::make_unique<IdentityStore>(dir_.string(), "test");
    ASSERT_TRUE(identity_->SetDek(ByteVector(kDataEncryptionKeySize, 0x30)));
    ASSERT_TRUE(identity_->LoadOrCreate());
    contacts_ = std::make_unique<ContactsStore>(dir_.string());
    Contact peer;
    peer.id = "contact-peer";
    peer.remote.ids.push_back(mesh::ContactId{.kind = mesh::ContactIdKind::Account, .value = "account:peer"});
    SyncContactMirrors(peer);
    ASSERT_TRUE(contacts_->Upsert(peer));
    Thread direct;
    direct.id = "t1";
    direct.kind = ThreadKind::Direct;
    direct.channel = ThreadChannel::E2e;
    direct.participant_contact_ids = {"contact-peer"};
    direct.peer_identity_kind = "account";
    direct.peer_identity_value = "account:peer";
    ASSERT_TRUE(store_.UpsertThread(direct));
    suppression_ = std::make_unique<AttachmentSuppressionStore>(dir_.string());

    workflow_.SetProfileDataDir(dir_.string());
    content_ = MakeInMemoryIndexedCasStore(dir_.string(), "test");
    workflow_.SetContent(content_);
    workflow_.SetAllowLocalCdnForTest(true);
    workflow_.SetFetchDependencies(&store_, contacts_.get(), identity_.get(), &peer_);
    workflow_.SetSuppressionStore(suppression_.get());
    ASSERT_TRUE(workflow_.SetDek(ByteVector(kDataEncryptionKeySize, 0x41)));
    workflow_.SetDiskUsageProvider([] { return uint64_t{0}; });
    workflow_.SetOnChanged([this](const AttachmentFetchWorkflow::Change&) { ++changed_; });
    AppRuntime::SetUIWakeCallback([this]() { ++ui_posts_; }); // called by every PostUI that is not dropped

    server_.SetHandler([this](const ScriptedHttpServer::Request& request) {
      std::shared_future<void> hold;
      std::string body;
      {
        std::lock_guard lock(mutex_);
        hold = holds_[request.target];
        body = bodies_[request.target];
      }
      if (hold.valid()) {
        hold.wait();
      }
      return ScriptedHttpServer::Reply{.status = 200, .headers = {}, .body = body};
    });
  }
  void TearDown() override {
    AppRuntime::ResumeWorkers();
    AppRuntime::Shutdown();
    // The UI mailbox outlives the runtime and the test: run what this fixture's workflow posted while it is alive.
    for (int i = 0; i < 100 && AppRuntime::HasPendingUITasks(); ++i) {
      AppRuntime::RunUITasks();
    }
    AppRuntime::SetUIWakeCallback(nullptr);
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  /** A small picture from alice in t1, served by the loopback server at `/name`; its ciphertext in `cipher_out`. */
  ThreadMessage Message(const std::string& name, ContentRef* fields_out, Bytes* cipher_out = nullptr) {
    Bytes plain(2'000, static_cast<uint8_t>(name.size()));
    plain[0] = static_cast<uint8_t>(name.front());
    auto prepared = PrepareChatAttachmentFromBytes(plain, name + ".bin", "", 200'000'000);
    EXPECT_TRUE(prepared);
    {
      std::lock_guard lock(mutex_);
      bodies_["/" + name] = std::string(prepared->ciphertext.begin(), prepared->ciphertext.end());
    }
    if (cipher_out != nullptr) {
      *cipher_out = prepared->ciphertext;
    }
    ContentRef fields = prepared->fields;
    fields.url = server_.Origin() + "/" + name;
    ThreadMessage message;
    message.id = name;
    message.thread_id = "t1";
    message.sender_contact_id = "alice";
    message.content_type = ChatContentType::Attachment;
    message.payload_json = ChatPayloadCodec::AttachmentFieldsToJson(fields);
    *fields_out = fields;
    return message;
  }
  std::promise<void> HoldAnswer(const std::string& name) {
    std::promise<void> release;
    std::lock_guard lock(mutex_);
    holds_["/" + name] = release.get_future().share();
    return release;
  }
  size_t Gets(const std::string& name) const {
    size_t count = 0;
    for (const auto& request : server_.Requests()) {
      count += request.target == "/" + name ? 1 : 0;
    }
    return count;
  }
  State StateOf(const ContentRef& fields) const { return workflow_.StateFor("t1", fields); }
  bool Becomes(const ContentRef& fields, const State state) {
    return WaitFor([&] {
      AppRuntime::RunUITasks();
      return StateOf(fields) == state;
    });
  }

  /**
   * Gives the peer's answer on a thread of the test's own, as the mesh pump would, and records what happened there.
   * `unblock` runs when the answer did not return in time (so a blocking answer can finish before the thread is
   * joined).
   */
  OnAnswerThread AnswerOnOwnThread(PeerAnswer answer, Roe<Bytes> value, const std::function<void()>& unblock = {}) {
    AppRuntime::RunUITasks();
    OnAnswerThread seen;
    seen.ui_posts_before = ui_posts_.load();
    std::atomic<bool> ui_task_posted{false};
    std::atomic<int> ui_posts_after{0};
    auto done = std::async(std::launch::async, [&, answer = std::move(answer), value = std::move(value)]() mutable {
      answer(std::move(value));
      ui_posts_after = ui_posts_.load();
      ui_task_posted = AppRuntime::HasPendingUITasks();
    });
    seen.returned_in_time = done.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    if (!seen.returned_in_time && unblock) {
      unblock();
    }
    done.wait();
    seen.ui_task_posted = ui_task_posted.load();
    seen.ui_posts_after = ui_posts_after.load();
    return seen;
  }

  std::mutex mutex_;
  std::map<std::string, std::string> bodies_;
  std::map<std::string, std::shared_future<void>> holds_;
  ScriptedHttpServer server_; // after what its handler reads: stopped before those go
  std::filesystem::path dir_;
  std::unique_ptr<IdentityStore> identity_;
  std::unique_ptr<ContactsStore> contacts_;
  InMemoryConversationStore store_;
  std::unique_ptr<AttachmentSuppressionStore> suppression_;
  std::shared_ptr<CasStore> content_;
  HeldPeer peer_;
  std::atomic<int> changed_{0};
  std::atomic<int> ui_posts_{0};
  AttachmentFetchWorkflow workflow_;
};

// The peer cannot be reached: the server download runs on a worker. The answer's thread returns while the server
// still holds its answer, and posts nothing to the UI.
TEST_F(FetchThreadsTest, APeerFailureReturnsAtOnceAndTheServerDownloadRunsOnAWorker) {
  ContentRef fields;
  const ThreadMessage message = Message("pic", &fields);
  std::promise<void> server_answer = HoldAnswer("pic");
  workflow_.EnqueueFromMessage("t1", message);
  PeerAnswer answer = peer_.TakeAnswer();
  ASSERT_TRUE(answer) << "the download asked the peer first";

  bool released = false;
  const OnAnswerThread seen = AnswerOnOwnThread(std::move(answer), Error("amp link manager: dial timeout"), [&] {
    server_answer.set_value();
    released = true;
  });
  EXPECT_TRUE(seen.returned_in_time) << "the answer's thread ran the server download";
  EXPECT_FALSE(seen.ui_task_posted) << "the answer's thread posted to the UI";
  EXPECT_EQ(seen.ui_posts_after, seen.ui_posts_before) << "posts to the UI mailbox while the answer ran";
  if (!released) {
    EXPECT_TRUE(WaitFor([&] { return Gets("pic") == 1u; })) << "the server download started on a worker";
    EXPECT_EQ(StateOf(fields), State::Downloading) << "and is still waiting for the server";
    server_answer.set_value();
  }
  ASSERT_TRUE(Becomes(fields, State::Ready)) << "state " << static_cast<int>(StateOf(fields));
  EXPECT_EQ(Gets("pic"), 1u);
}

// The peer sends the bytes: the size check, the decrypt and the file work run on a worker, not on the answer's
// thread. A pending copy of the same bytes is dropped by that work, so while the workers are paused it is still there.
TEST_F(FetchThreadsTest, APeerSuccessIsDecryptedOnAWorkerNotOnTheAnswersThread) {
  ContentRef fields;
  Bytes cipher;
  const ThreadMessage message = Message("pic", &fields, &cipher);
  workflow_.EnqueueFromMessage("t1", message);
  PeerAnswer answer = peer_.TakeAnswer();
  ASSERT_TRUE(answer);
  // A direct push of the same bytes lands while the fetch is out: the finished fetch drops it.
  ASSERT_TRUE(SavePendingAttachmentCiphertext(dir_.string(), "t1", fields.content_hash, cipher, {}));

  AppRuntime::PauseWorkers();
  const OnAnswerThread seen = AnswerOnOwnThread(std::move(answer), cipher);
  EXPECT_TRUE(seen.returned_in_time);
  EXPECT_FALSE(seen.ui_task_posted);
  EXPECT_EQ(seen.ui_posts_after, seen.ui_posts_before) << "posts to the UI mailbox while the answer ran";
  EXPECT_TRUE(AttachmentPendingCiphertextExists(dir_.string(), "t1", fields.content_hash))
      << "the answer's thread did the fetch's file work (and so its decrypt)";
  EXPECT_EQ(StateOf(fields), State::Downloading) << "not ready before a worker has run";
  AppRuntime::ResumeWorkers();

  ASSERT_TRUE(Becomes(fields, State::Ready));
  EXPECT_FALSE(AttachmentPendingCiphertextExists(dir_.string(), "t1", fields.content_hash));
  EXPECT_EQ(Gets("pic"), 0u) << "the peer's bytes, not the server's";
  ASSERT_TRUE(WaitFor([&] { return HasLine(FetchMetrics().Lines(), " source=peer ", " result=ok "); }))
      << "attachment.fetch says the peer sent it";
}

// The runtime stopped before the peer answered (quit): nothing is downloaded, the job fails as "not ready", and it is
// not counted as a spent server download, so a later look queues it again.
TEST_F(FetchThreadsTest, APeerAnswerAfterTheRuntimeStoppedFailsAsNotReadyAndSpendsNothing) {
  ContentRef fields;
  const ThreadMessage message = Message("pic", &fields);
  workflow_.EnqueueFromMessage("t1", message);
  PeerAnswer answer = peer_.TakeAnswer();
  ASSERT_TRUE(answer);
  AppRuntime::Shutdown();

  const OnAnswerThread seen = AnswerOnOwnThread(std::move(answer), Error("amp link manager: dial timeout"));
  EXPECT_EQ(Gets("pic"), 0u) << "no request reached the server";
  EXPECT_EQ(StateOf(fields), State::Failed);
  EXPECT_FALSE(suppression_->IsSuppressed("t1", fields.content_hash)) << "not held back as a spent download";
  // The answering thread is the mesh pump at start-up or quit: no UI post (it wakes the event loop) and no metric.
  EXPECT_EQ(seen.ui_posts_after, seen.ui_posts_before) << "posted to the UI from the answering thread";
  EXPECT_FALSE(AppRuntime::HasPendingUITasks());
  EXPECT_TRUE(FetchMetrics().Take().empty()) << "a metric line from the answering thread";

  AppRuntime::Initialize(); // the next run's look (the backfill) queues it again
  workflow_.EnqueueFromMessage("t1", message);
  EXPECT_TRUE(peer_.TakeAnswer()) << "queued again: the peer is asked again";
}

// --- A cancelled transfer whose end may never come (review of the cancel path, item 3). ---

// A tap on the ring while the peer is asked, then on Download: the new download waits for the old transfer's end. The
// peer never answers the old one (a mesh reset, a dropped post): the wait ends 60 s after the cancel (the workflow's
// clock), and the file is then asked for once more, once.
TEST_F(FetchThreadsTest, ACancelledTransferWhoseEndNeverComesHoldsTheFileOnlyUntilItsBound) {
  std::atomic<int64_t> now_ms{100'000};
  std::mutex wakes_mutex;
  std::vector<std::function<void()>> wakes;
  workflow_.SetClockForTest([&] { return now_ms.load(); });
  workflow_.SetBudgetWakeForTest([&](int64_t, std::function<void()> wake) {
    std::lock_guard lock(wakes_mutex);
    wakes.push_back(std::move(wake));
  });
  const auto run_wakes = [&] {
    std::vector<std::function<void()>> due;
    {
      std::lock_guard lock(wakes_mutex);
      due.swap(wakes);
    }
    for (auto& wake : due) {
      wake();
    }
    ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  };
  ContentRef fields;
  Bytes cipher;
  const ThreadMessage message = Message("pic", &fields, &cipher);
  workflow_.EnqueueFromMessage("t1", message, /*force=*/true);
  PeerAnswer old_answer = peer_.TakeAnswer();
  ASSERT_TRUE(old_answer);
  const std::string key = workflow_.JobKeyFor("t1", fields.content_hash);
  workflow_.CancelDownload(key);
  workflow_.EnqueueFromMessage("t1", message, /*force=*/true); // Download, while the old transfer still runs
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(StateOf(fields), State::Downloading) << "it waits";

  now_ms += 59'000;
  run_wakes();
  EXPECT_FALSE(peer_.TakeAnswer(std::chrono::milliseconds(200))) << "asked again before the old transfer's bound";

  now_ms += 1'000;
  run_wakes();
  PeerAnswer new_answer = peer_.TakeAnswer();
  ASSERT_TRUE(new_answer) << "the file is asked for again once the bound has passed";
  new_answer(cipher);
  ASSERT_TRUE(Becomes(fields, State::Ready));
  old_answer(cipher); // the old transfer's end comes after all: it touches nothing of the new
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(StateOf(fields), State::Ready);
  EXPECT_FALSE(peer_.TakeAnswer(std::chrono::milliseconds(200))) << "asked only once more";
  EXPECT_EQ(Gets("pic"), 0u) << "the relay was never asked";
}

// A cancelled transfer whose peer has not answered does not hold the queue: another file is fetched meanwhile. The
// same bytes asked for in another chat wait for its end (they would share the relay download's temporary file), then
// are fetched once.
TEST_F(FetchThreadsTest, ACancelledTransferHoldsOnlyTheSameBytesNotTheQueue) {
  ContentRef shared;
  const ThreadMessage message = Message("pic", &shared);
  workflow_.EnqueueFromMessage("t1", message, /*force=*/true);
  PeerAnswer old_answer = peer_.TakeAnswer();
  ASSERT_TRUE(old_answer);
  workflow_.CancelDownload(workflow_.JobKeyFor("t1", shared.content_hash));
  workflow_.EnqueueFromMessage("t2", message, /*force=*/true); // t2 is not a chat the peer serves: the relay is asked
  ContentRef other;
  Bytes other_cipher;
  workflow_.EnqueueFromMessage("t1", Message("oth", &other, &other_cipher), /*force=*/true);
  PeerAnswer other_answer = peer_.TakeAnswer();
  ASSERT_TRUE(other_answer) << "another file waited for the cancelled transfer";
  other_answer(other_cipher);
  ASSERT_TRUE(Becomes(other, State::Ready));
  EXPECT_EQ(Gets("pic"), 0u) << "the same bytes in t2 did not wait for the cancelled transfer's end";
  EXPECT_EQ(workflow_.StateFor("t2", shared), State::Downloading);

  old_answer(Error("amp link manager: dial timeout")); // the cancelled transfer ends
  ASSERT_TRUE(WaitFor([&] { return workflow_.StateFor("t2", shared) == State::Ready; }));
  EXPECT_EQ(Gets("pic"), 1u);
}

// A transfer cancelled while the peer is asked does not go on to the relay when the peer fails: no relay request is
// spent for a file nobody wants any more.
TEST_F(FetchThreadsTest, ACancelledTransferDoesNotAskTheRelayWhenThePeerFails) {
  ContentRef fields;
  const ThreadMessage message = Message("pic", &fields);
  workflow_.EnqueueFromMessage("t1", message, /*force=*/true);
  PeerAnswer answer = peer_.TakeAnswer();
  ASSERT_TRUE(answer);
  workflow_.CancelDownload(workflow_.JobKeyFor("t1", fields.content_hash));
  answer(Error("amp link manager: dial timeout"));
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(Gets("pic"), 0u) << "the relay was asked for a cancelled download";
  EXPECT_EQ(StateOf(fields), State::Pending);
}

// The fetch itself, without a workflow: with no runtime the answer is "not ready", which reached no server; with the
// tests' inline switch the old continuation runs on the answer's thread.
TEST_F(FetchThreadsTest, WithoutARuntimeAFetchEndsNotReadyUnlessTheTestSwitchRunsItInline) {
  ContentRef fields;
  (void)Message("pic", &fields);
  AttachmentFetchContext context;
  context.thread_id = "t1";
  context.store = &store_;
  context.contacts = contacts_.get();
  context.identity = identity_.get();
  context.peer_client = &peer_;
  context.profile_data_dir = dir_.string();
  context.allow_local_cdn_for_test = true;
  AppRuntime::Shutdown();

  std::optional<Roe<Bytes>> result;
  FetchAttachmentCiphertextAsync(fields, context, [&](Roe<Bytes> value) { result = std::move(value); });
  PeerAnswer answer = peer_.TakeAnswer();
  ASSERT_TRUE(answer);
  answer(Error("amp link manager: dial timeout"));
  ASSERT_TRUE(result.has_value());
  ASSERT_FALSE(*result);
  EXPECT_TRUE(IsAttachmentFetchNotReady(result->error())) << result->error().message;
  EXPECT_FALSE(FetchFailureReachedTheServer(result->error()));
  EXPECT_EQ(Gets("pic"), 0u);

  context.run_peer_answer_inline_for_test = true;
  result.reset();
  FetchAttachmentCiphertextAsync(fields, context, [&](Roe<Bytes> value) { result = std::move(value); });
  answer = peer_.TakeAnswer();
  ASSERT_TRUE(answer);
  answer(Error("amp link manager: dial timeout"));
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(*result) << "fetched from the server inline";
  EXPECT_EQ(Gets("pic"), 1u);
}

// --- A profile reset while a download runs (review of #879, point 1; pp-cpp-common TeardownEpoch). ---

// The peer is asked for a tapped file, then a profile reset runs (the gate closes and reopens: a new teardown epoch).
// The transfer belongs to the run before: it no longer holds the queue, so a file tapped after the reset is fetched.
// Its late end stores nothing.
TEST_F(FetchThreadsTest, ATransferOfTheRunBeforeAResetDoesNotHoldTheQueue) {
  ContentRef before;
  ContentRef after;
  Bytes before_cipher;
  Bytes after_cipher;
  const ThreadMessage before_message = Message("before", &before, &before_cipher);
  const ThreadMessage after_message = Message("after", &after, &after_cipher);
  workflow_.EnqueueFromMessage("t1", before_message, /*force=*/true);
  PeerAnswer before_answer = peer_.TakeAnswer();
  ASSERT_TRUE(before_answer);

  ASSERT_TRUE(AppRuntime::QuiesceForTeardown(std::chrono::seconds(5)));
  AppRuntime::ReopenAfterTeardown();
  workflow_.EnqueueFromMessage("t1", after_message, /*force=*/true);
  PeerAnswer after_answer = peer_.TakeAnswer();
  ASSERT_TRUE(after_answer) << "the queue was held by the transfer of the run before";
  after_answer(after_cipher);
  ASSERT_TRUE(Becomes(after, State::Ready));

  before_answer(before_cipher); // its end comes after all
  ASSERT_TRUE(WaitFor([&] { return HasLine(FetchMetrics().Lines(), " source=peer ", " result=cancelled "); }));
  EXPECT_FALSE(AttachmentBlobExists(*content_, before.content_hash)) << "nothing of the run before is stored";
  EXPECT_NE(StateOf(before), State::Ready);
}

// The same transfer's end comes after the reset but before anything looked at the workflow again: it stores nothing,
// and the file can be downloaded again at once (no wait for a cancelled transfer's bound: its end has come).
TEST_F(FetchThreadsTest, AnEndOfTheRunBeforeAResetStoresNothingAndHoldsNothing) {
  ContentRef fields;
  Bytes cipher;
  const ThreadMessage message = Message("pic", &fields, &cipher);
  workflow_.EnqueueFromMessage("t1", message, /*force=*/true);
  PeerAnswer old_answer = peer_.TakeAnswer();
  ASSERT_TRUE(old_answer);

  ASSERT_TRUE(AppRuntime::QuiesceForTeardown(std::chrono::seconds(5)));
  AppRuntime::ReopenAfterTeardown();
  old_answer(cipher);
  ASSERT_TRUE(WaitFor([&] { return HasLine(FetchMetrics().Lines(), " source=peer ", " result=cancelled "); }));
  EXPECT_FALSE(AttachmentBlobExists(*content_, fields.content_hash)) << "nothing of the run before is stored";

  workflow_.EnqueueFromMessage("t1", message, /*force=*/true); // a tap on Download in the new run
  PeerAnswer new_answer = peer_.TakeAnswer();
  ASSERT_TRUE(new_answer) << "asked again at once";
  new_answer(cipher);
  ASSERT_TRUE(Becomes(fields, State::Ready));
}

// A drain step still queued when a reset closes the gate never runs (it is of the epoch before). The drain is not
// left taken by it: the next download after the reset starts, and the one queued with that step too.
TEST_F(FetchThreadsTest, ADrainStepDroppedByAResetDoesNotStopTheQueue) {
  std::promise<void> release;
  const std::shared_future<void> gate = release.get_future().share();
  std::atomic<int> held{0};
  for (size_t i = 0; i < WorkerPool::kDefaultThreadCount; ++i) {
    ASSERT_TRUE(AppRuntime::PostWorkerNormal([&held, gate] {
      ++held;
      gate.wait();
    }));
  }
  ASSERT_TRUE(WaitFor([&] { return held.load() == static_cast<int>(WorkerPool::kDefaultThreadCount); }));
  ContentRef first;
  ContentRef second;
  Bytes first_cipher;
  Bytes second_cipher;
  const ThreadMessage first_message = Message("first", &first, &first_cipher);
  const ThreadMessage second_message = Message("second", &second, &second_cipher);
  workflow_.EnqueueFromMessage("t1", first_message, /*force=*/true); // its drain step waits for a worker

  bool drained = true;
  std::thread([&] { drained = AppRuntime::QuiesceForTeardown(std::chrono::milliseconds(50)); }).join();
  EXPECT_FALSE(drained) << "the workers were held";
  release.set_value(); // the queued drain step is skipped: the gate is closed
  AppRuntime::ReopenAfterTeardown();

  workflow_.EnqueueFromMessage("t1", second_message, /*force=*/true);
  PeerAnswer answer = peer_.TakeAnswer();
  ASSERT_TRUE(answer) << "the drain was left taken by the dropped step";
  answer(first_cipher); // tapped first, started first
  ASSERT_TRUE(Becomes(first, State::Ready));
  answer = peer_.TakeAnswer();
  ASSERT_TRUE(answer);
  answer(second_cipher);
  ASSERT_TRUE(Becomes(second, State::Ready));
}

} // namespace
} // namespace pbr

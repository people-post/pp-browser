// B248: every change notification redraws the whole loaded chat on the UI thread. A batch of downloads asked for one
// per five percent of each and one per state change, none merged. Now at most one waits on the UI thread at a time,
// and progress asks for one at most every 250 ms (state changes are not held back).
#include "lib/content/testing/InMemoryObjectIndex.h"
#include "domain/attachments/AttachmentFetchWorkflow.h"

#include "common/Utilities.h"
#include "common/runtime/AppRuntime.h"
#include "foundation/crypto/CryptoConstants.h"
#include "lib/delivery/ChatPayloadCodec.h"
#include "lib/messaging/AttachmentCache.h"
#include "lib/messaging/ChatAttachmentPrepare.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <gtest/gtest.h>
#include <thread>

namespace pbr {
namespace {

using State = AttachmentFetchWorkflow::DownloadState;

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

class ChangeNotifyTest : public ::testing::Test {
protected:
  void SetUp() override {
    AppRuntime::Initialize();
    dir_ = std::filesystem::temp_directory_path() / ("pp_change_notify_" + util::GenerateUuid());
    std::filesystem::create_directories(dir_);
    workflow_.SetProfileDataDir(dir_.string());
    workflow_.SetContent(MakeInMemoryIndexedCasStore(dir_.string(), "test"));
    ASSERT_TRUE(workflow_.SetDek(ByteVector(kDataEncryptionKeySize, 0x41)));
    workflow_.SetDiskUsageProvider([] { return uint64_t{0}; });
    workflow_.SetClockForTest([this]() { return now_ms_.load(); });
    workflow_.SetOnChanged([this](const AttachmentFetchWorkflow::Change& change) {
      ++changed_;
      told_.push_back(change);
      if (on_changed_) {
        on_changed_();
      }
    });
  }
  void TearDown() override {
    AppRuntime::ResumeWorkers();
    AppRuntime::Shutdown();
    // The UI mailbox outlives the runtime and the test: run what this fixture's workflow posted while it is alive.
    for (int i = 0; i < 100 && AppRuntime::HasPendingUITasks(); ++i) {
      AppRuntime::RunUITasks();
    }
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  /** Runs the UI tasks until none is left (a task may post another). */
  static void RunUI() {
    for (int i = 0; i < 100 && AppRuntime::HasPendingUITasks(); ++i) {
      AppRuntime::RunUITasks();
    }
  }

  /** A small file from alice whose ciphertext already waits on this device (a direct push): no network needed. */
  ThreadMessage PushedFile(const std::string& name, ContentRef* fields_out) {
    std::vector<uint8_t> plain(2'000, 0x33);
    plain[0] = static_cast<uint8_t>(name.front());
    auto prepared = PrepareChatAttachmentFromBytes(plain, name + ".bin", "", 1'000'000);
    EXPECT_TRUE(prepared);
    EXPECT_TRUE(
        SavePendingAttachmentCiphertext(dir_.string(), "t1", prepared->fields.content_hash, prepared->ciphertext, {}));
    *fields_out = prepared->fields;
    return MessageWith(name, prepared->fields);
  }
  /** A picture that "download nothing" leaves as a Download row: its enqueue is one state change. */
  static ThreadMessage DownloadRowPicture(const std::string& name, const uint8_t seed) {
    return MessageWith(name, RowFields(name, seed));
  }
  static ContentRef RowFields(const std::string& name, const uint8_t seed) {
    ContentRef fields;
    fields.url = "https://cdn.example/blob/" + name;
    fields.mime = "image/jpeg";
    fields.filename = name + ".jpg";
    fields.byte_length = 3'000;
    fields.content_hash.assign(32, seed);
    fields.content_key.assign(kSessionKeySize, 1);
    fields.blob_nonce.assign(kAeadNonceSize, 2);
    return fields;
  }
  static ThreadMessage MessageWith(const std::string& name, const ContentRef& fields) {
    ThreadMessage message;
    message.id = name;
    message.thread_id = "t1";
    message.sender_contact_id = "alice";
    message.content_type = ChatContentType::Attachment;
    message.payload_json = ChatPayloadCodec::AttachmentFieldsToJson(fields);
    return message;
  }

  std::filesystem::path dir_;
  std::atomic<int64_t> now_ms_{10'000};
  std::atomic<int> changed_{0};
  /** What each notification told (UI thread only). */
  std::vector<AttachmentFetchWorkflow::Change> told_;
  std::function<void()> on_changed_;
  AttachmentFetchWorkflow workflow_;
};

// One download whose progress steps by 1 % every 10 ms (100 steps, 1 s), the UI running after each step so nothing is
// merged: exactly 4 progress notifications and the one for its end.
//  - Progress: one at least 5 points on from the last one told and 250 ms after it. 5 % (t=50 ms) is the first; then
//    30 % (t=300), 55 % (t=550), 80 % (t=800). 100 % comes at t=1000, 200 ms after the last: held back.
//  - The end (Ready) is a state change: never held back, though it comes right after (and so shows the full bar).
//  - No notification for its start: queued and running both show "Downloading", and the workflow tells neither (so 5,
//    not the plan's "start + done + 4" = 6).
// Before: one per 5 points (20) plus the end = 21.
TEST_F(ChangeNotifyTest, AHundredProgressStepsInOneSecondAreFourNotificationsPlusTheEnd) {
  ContentRef fields;
  const ThreadMessage message = PushedFile("doc", &fields);
  AppRuntime::PauseWorkers(); // queued; it runs after the steps
  workflow_.EnqueueFromMessage("t1", message);
  RunUI();
  ASSERT_EQ(changed_.load(), 0) << "a queued download tells nothing";

  const std::string key = workflow_.JobKeyFor("t1", fields.content_hash);
  for (int percent = 1; percent <= 100; ++percent) {
    now_ms_ += 10;
    workflow_.SetProgress(key, percent);
    RunUI();
  }
  EXPECT_EQ(changed_.load(), 4);
  // What they tell: only progress, the key and the percent of each (5 %, 30 %, 55 %, 80 %).
  ASSERT_EQ(told_.size(), 4u);
  const int expected_percent[] = {5, 30, 55, 80};
  for (size_t i = 0; i < told_.size(); ++i) {
    EXPECT_TRUE(told_[i].progress_only) << i;
    EXPECT_EQ(told_[i].progress, (std::map<std::string, int>{{key, expected_percent[i]}})) << i;
  }
  EXPECT_EQ(workflow_.ProgressPercent("t1", fields.content_hash), 100) << "a refresh shows the latest percent";

  AppRuntime::ResumeWorkers();
  // The state turns Ready a moment before its notification is posted: wait for the notification itself.
  ASSERT_TRUE(WaitFor([&] {
    RunUI();
    return changed_.load() >= 5;
  }));
  EXPECT_EQ(workflow_.StateFor("t1", fields), State::Ready);
  AppRuntime::Shutdown(); // nothing else can post
  RunUI();
  EXPECT_EQ(changed_.load(), 5);
  EXPECT_FALSE(told_.back().progress_only) << "the end is a state change";
}

// Progress told while the UI has not run is merged: the union of the keys at the latest percent of each.
TEST_F(ChangeNotifyTest, WaitingProgressIsMergedIntoTheKeysAndTheirLatestPercent) {
  const std::string a = workflow_.JobKeyFor("t1", std::vector<uint8_t>(32, 1));
  const std::string b = workflow_.JobKeyFor("t1", std::vector<uint8_t>(32, 2));
  workflow_.SetProgress(a, 10); // the first one is told at once (it posts the task)
  workflow_.SetProgress(b, 20); // 0 ms after: held back by the 250 ms gap
  now_ms_ += 300;
  workflow_.SetProgress(b, 40);
  workflow_.SetProgress(a, 30);
  now_ms_ += 300;
  workflow_.SetProgress(a, 50);
  RunUI();
  ASSERT_EQ(changed_.load(), 1) << "one task waited on the UI thread";
  EXPECT_TRUE(told_[0].progress_only);
  EXPECT_EQ(told_[0].progress.at(a), 50) << "the latest percent";
  EXPECT_EQ(told_[0].progress.at(b), 40);
}

// A state change between two progress reports makes the whole merged notification a state change.
TEST_F(ChangeNotifyTest, AStateChangeBetweenProgressStepsMakesTheWholeBatchAStateChange) {
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::OnDemand);
  const std::string key = workflow_.JobKeyFor("t1", std::vector<uint8_t>(32, 9));
  workflow_.SetProgress(key, 10);
  workflow_.EnqueueFromMessage("t1", DownloadRowPicture("p", 40)); // a state change before the UI ran
  now_ms_ += 300;
  workflow_.SetProgress(key, 30);
  RunUI();
  ASSERT_EQ(changed_.load(), 1);
  EXPECT_FALSE(told_[0].progress_only);
  // The next report is progress alone again.
  now_ms_ += 300;
  workflow_.SetProgress(key, 60);
  RunUI();
  ASSERT_EQ(changed_.load(), 2);
  EXPECT_TRUE(told_[1].progress_only);
  EXPECT_EQ(told_[1].progress.at(key), 60);
}

// A step held back by the 250 ms is not lost: the next step after the gap tells it, though it is not 5 points on from
// the held-back one.
TEST_F(ChangeNotifyTest, AProgressStepHeldBackIsToldByTheNextStepAfterTheGap) {
  const std::string key = workflow_.JobKeyFor("t1", std::vector<uint8_t>(32, 9));
  workflow_.SetProgress(key, 5);
  RunUI();
  EXPECT_EQ(changed_.load(), 1);
  now_ms_ += 100;
  workflow_.SetProgress(key, 10); // 100 ms after the last: held back
  RunUI();
  EXPECT_EQ(changed_.load(), 1);
  now_ms_ += 300;
  workflow_.SetProgress(key, 11); // the download goes on: 6 points on from the last told
  RunUI();
  EXPECT_EQ(changed_.load(), 2);
  EXPECT_EQ(workflow_.ProgressPercent("t1", std::vector<uint8_t>(32, 9)), 11);
}

// Five state changes while the UI has not run: one task waits on the UI thread, and it runs once.
TEST_F(ChangeNotifyTest, ChangesWhileTheUiHasNotRunPostOneTask) {
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::OnDemand);
  for (int i = 0; i < 5; ++i) {
    workflow_.EnqueueFromMessage("t1", DownloadRowPicture("p" + std::to_string(i), static_cast<uint8_t>(10 + i)));
  }
  AppRuntime::RunUITasks();
  EXPECT_EQ(changed_.load(), 1);
  EXPECT_FALSE(AppRuntime::HasPendingUITasks());
  EXPECT_EQ(workflow_.StateFor("t1", RowFields("p4", 14)), State::Pending) << "the one refresh sees every change";
}

// A change while the UI callback runs (after it began reading) is not lost: one more refresh follows.
TEST_F(ChangeNotifyTest, AChangeWhileTheUiCallbackRunsBringsOneMoreRefresh) {
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::OnDemand);
  bool once = false;
  on_changed_ = [&]() {
    if (!once) {
      once = true;
      workflow_.EnqueueFromMessage("t1", DownloadRowPicture("late", 20));
    }
  };
  workflow_.EnqueueFromMessage("t1", DownloadRowPicture("first", 21));
  RunUI();
  EXPECT_EQ(changed_.load(), 2);
}

// A post the runtime's gate refuses (a profile reset or quit under way) never runs to clear the "one is waiting" flag.
// The workflow outlives a reset, so that flag must not silence it: the refusal says so, and no time has to pass.
TEST_F(ChangeNotifyTest, APostRefusedByTheTeardownGateDoesNotSilenceLaterChanges) {
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::OnDemand);
  ASSERT_TRUE(AppRuntime::QuiesceForTeardown(std::chrono::seconds(2))); // the gate is closed: a post is refused
  workflow_.EnqueueFromMessage("t1", DownloadRowPicture("during", 30));
  AppRuntime::ReopenAfterTeardown();
  RunUI();
  EXPECT_EQ(changed_.load(), 0) << "refused";
  workflow_.EnqueueFromMessage("t1", DownloadRowPicture("after", 31));
  RunUI();
  EXPECT_EQ(changed_.load(), 1) << "a later change is told";
}

// A post the gate accepted but skips (still queued on the UI thread when a reset closed the gate) is of an older epoch:
// the next change posts again at once, with no time passing.
TEST_F(ChangeNotifyTest, APostSkippedByAResetDoesNotSilenceLaterChanges) {
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::OnDemand);
  workflow_.EnqueueFromMessage("t1", DownloadRowPicture("before", 34)); // posted, not run: the UI is not pumped
  bool drained = true;
  std::thread([&] { drained = AppRuntime::QuiesceForTeardown(std::chrono::milliseconds(30)); }).join();
  EXPECT_FALSE(drained) << "the change was still queued on the UI thread";
  AppRuntime::ReopenAfterTeardown();
  RunUI();
  EXPECT_EQ(changed_.load(), 0) << "skipped: posted before the reset";
  workflow_.EnqueueFromMessage("t1", DownloadRowPicture("after", 35));
  RunUI();
  EXPECT_EQ(changed_.load(), 1) << "a later change is told";
}

// The hub sets the callback again at every rewire (after a reset): that clears a flag stuck by a dropped post.
TEST_F(ChangeNotifyTest, ARewireClearsAStuckChangeFlag) {
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::OnDemand);
  ASSERT_TRUE(AppRuntime::QuiesceForTeardown(std::chrono::seconds(2)));
  workflow_.EnqueueFromMessage("t1", DownloadRowPicture("during", 32));
  AppRuntime::ReopenAfterTeardown();
  workflow_.SetOnChanged([this](const AttachmentFetchWorkflow::Change&) { ++changed_; }); // the rewire; no time passed
  workflow_.EnqueueFromMessage("t1", DownloadRowPicture("after", 33));
  RunUI();
  EXPECT_EQ(changed_.load(), 1);
}

} // namespace
} // namespace pbr

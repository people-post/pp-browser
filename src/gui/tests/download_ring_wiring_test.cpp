// B1 (DEV/PLAN-attachment-auto-continue-and-cheap-progress.md): a download's progress redraws only its ring. ChatController
// and ConversationsHub cannot be built in a unit test, so their wiring is read from the source (as ChatPictureWiringTest
// does): a change that sends progress down the whole refresh again fails here. The drawing itself is tested in
// download_ring_test.cpp (DownloadRingDomTest), the notification in attachment_change_notify_test.cpp.
#include <gtest/gtest.h>

#include <fstream>
#include <optional>
#include <sstream>
#include <string>

namespace pbr {
namespace {

std::string ReadFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  std::string text = out.str();
  std::string folded;
  folded.reserve(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') {
      continue;
    }
    folded += text[i];
  }
  return folded;
}

std::string Source(const std::string& file) {
  const std::string source = ReadFile(std::string(PP_SOURCE_DIR) + "/" + file);
  EXPECT_FALSE(source.empty()) << file << " not found under PP_SOURCE_DIR";
  return source;
}

/** A function from its definition line (`signature` starts a line) to the closing brace at column 0. */
std::string Body(const std::string& file, const std::string& signature) {
  const std::string source = Source(file);
  const size_t at = source.find("\n" + signature);
  const size_t close = at == std::string::npos ? at : source.find("\n}\n", at);
  EXPECT_NE(close, std::string::npos) << signature << " not found in " << file;
  return close == std::string::npos ? std::string() : source.substr(at + 1, close + 2 - (at + 1));
}

bool Has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

constexpr const char* kController = "src/gui/chat/ChatController.cpp";
constexpr const char* kHub = "capabilities/messaging/src/feature/conversations/ConversationsHub.cpp";

TEST(DownloadRingWiring, ProgressDrawsTheRingsAndTouchesNothingElse) {
  const std::string draw = Body(kController, "void ChatController::DrawDownloadProgress(");
  EXPECT_TRUE(Has(draw, "download_rings_.Apply(context_->GetDocument(0), percents)"));
  EXPECT_TRUE(Has(draw, "ChatShowing()")) << "a chat that is not shown draws nothing";
  for (const char* forbidden : {"SyncDisplayFromThread", "RefreshFromMessaging", "Dirty", "facade_", "chat_.messages",
                                "scroller_", "BuildMessageRows", "GetMessage"}) {
    EXPECT_FALSE(Has(draw, forbidden)) << "no " << forbidden << ": no store read, no rows, no data model, no shell";
  }
}

TEST(DownloadRingWiring, TheControllerListensForProgressAndRedrawsTheTouchedRingsAfterAFullSync) {
  EXPECT_TRUE(Has(Source(kController), "facade_->SetOnAttachmentProgress("));
  EXPECT_TRUE(Has(Body(kController, "void ChatController::SyncDisplayFromThread()"), "download_rings_.FullSyncDone()"));
  const std::string after = Body(kController, "void ChatController::AfterLayout()");
  EXPECT_TRUE(Has(after, "download_rings_.RedrawDue()"));
  EXPECT_TRUE(Has(after, "download_rings_.Redraw("));
  EXPECT_TRUE(Has(after, "AttachmentProgressForKey")) << "the true value, not the one that was drawn";
}

TEST(DownloadRingWiring, ATapOnlyNotesTheCardAndTheDrawHappensInAPostedTaskAfterTheClickHasFinished) {
  // The tapped button lives in the markup the redraw replaces: drawing inside the click's dispatch freed its
  // data-event-click controller while it ran (macOS crash, 2026-11-29).
  const std::string show = Body(kController, "void ChatController::ShowDownloadCard(");
  EXPECT_TRUE(Has(show, "download_rings_.NoteTapped("));
  EXPECT_TRUE(Has(show, "AppRuntime::PostUI("));
  EXPECT_TRUE(Has(show, "chat_window_alive_")) << "a destroyed controller draws nothing";
  EXPECT_TRUE(Has(show, "download_rings_.ShowNoted("));
  const size_t post = show.find("AppRuntime::PostUI(");
  EXPECT_EQ(show.substr(0, post).find("ShowNoted("), std::string::npos)
      << "not drawn before the post, i.e. in the click";
  EXPECT_EQ(show.find("ShowTapped("), std::string::npos);
  for (const char* handler :
       {"void ChatController::DownloadAttachment(", "void ChatController::CancelAttachmentDownload(",
        "void ChatController::RetryAttachmentDownload("}) {
    const std::string body = Body(kController, handler);
    EXPECT_TRUE(Has(body, "ShowDownloadCard(")) << handler;
    EXPECT_FALSE(Has(body, "ShowNoted(") || Has(body, "ShowTapped(") || Has(body, "SetInnerRML")) << handler;
  }
}

TEST(DownloadRingWiring, ProgressOnlyReachesTheChatByTheNarrowCallbackNotTheMessagesRefresh) {
  const std::string hub = Source(kHub);
  const size_t start = hub.find("attachment_downloads_->SetOnChanged(");
  ASSERT_NE(start, std::string::npos);
  const size_t end = hub.find("SetOnGridThumbnailReady(", start);
  ASSERT_NE(end, std::string::npos);
  const std::string lambda = hub.substr(start, end - start);
  const size_t branch = lambda.find("if (change.progress_only)");
  ASSERT_NE(branch, std::string::npos);
  const size_t branch_end = lambda.find("return;", branch);
  ASSERT_NE(branch_end, std::string::npos);
  const std::string progress_only = lambda.substr(branch, branch_end - branch);
  EXPECT_TRUE(Has(progress_only, "on_attachment_progress_"));
  EXPECT_FALSE(Has(progress_only, "NotifyMessagesChanged")) << "no messages-changed refresh for progress";
  EXPECT_FALSE(Has(progress_only, "on_stored_attachments_changed_")) << "no stored-attachments recount for progress";
  // A state change keeps today's path, after the branch.
  EXPECT_LT(branch_end, lambda.find("NotifyMessagesChanged()"));
  EXPECT_LT(branch_end, lambda.find("on_stored_attachments_changed_"));
}

// A tap on the ring, Download or Retry redraws that card only (DownloadRings::ShowTapped, tested in download_ring_test.cpp
// on a real document); the controller cannot be built here, so its wiring is read from the source.
TEST(DownloadRingWiring, ATapOnTheRingDownloadOrRetryRedrawsItsCardsAndNoRow) {
  for (const char* handler :
       {"void ChatController::DownloadAttachment(", "void ChatController::CancelAttachmentDownload(",
        "void ChatController::RetryAttachmentDownload("}) {
    SCOPED_TRACE(handler);
    const std::string body = Body(kController, handler);
    EXPECT_TRUE(Has(body, "ShowDownloadCard(message_id)")) << "the card changes right after the workflow call";
    EXPECT_LT(body.find("facade_->"), body.find("ShowDownloadCard(message_id)")) << "from the state after the call";
    for (const char* forbidden : {"SyncDisplayFromThread", "RefreshFromMessaging", "Dirty", "chat_.messages",
                                  "scroller_", "BuildMessageRows", "GetMessagesPage", "Rows("}) {
      EXPECT_FALSE(Has(body, forbidden)) << "no " << forbidden << ": no transcript read, rows or data model";
    }
  }
  const std::string show = Body(kController, "void ChatController::ShowDownloadCard(");
  EXPECT_TRUE(Has(show, "download_rings_.ShowNoted("));
  for (const char* forbidden : {"SyncDisplayFromThread", "RefreshFromMessaging", "Dirty", "chat_.messages", "scroller_",
                                "BuildMessageRows", "GetMessagesPage", "Rows(", "facade_"}) {
    EXPECT_FALSE(Has(show, forbidden)) << "no " << forbidden;
  }
  // The one read: the tapped message, by its id.
  const std::string state =
      Body(kController, "std::optional<DownloadRings::CardState> ChatController::DownloadCardState(");
  EXPECT_TRUE(Has(state, "facade_->GetMessage(ActiveThreadId(), message_id)"));
  EXPECT_FALSE(Has(state, "GetMessagesPage"));
  EXPECT_FALSE(Has(state, "Rows("));
}

TEST(DownloadRingWiring, ATappedCardIsDrawnFromTheTrueStateAfterTheNextFullSync) {
  const std::string after = Body(kController, "void ChatController::AfterLayout()");
  EXPECT_TRUE(Has(after, "download_rings_.RedrawCards("));
  EXPECT_TRUE(Has(Body(kController, "void ChatController::SyncDisplayFromThread()"), "download_rings_.FullSyncDone()"));
}

} // namespace
} // namespace pbr

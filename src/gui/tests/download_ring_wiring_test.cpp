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

} // namespace
} // namespace pbr

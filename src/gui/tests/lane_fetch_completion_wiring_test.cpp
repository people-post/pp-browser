// The Amp fetches whose callers do slow work with the result complete on the io lane (a frame, a timeout, an open that
// failed) and must hand the caller to a worker there (#816): the attachment fetch may then download from the relay's
// CDN and decrypt the whole file, the card fetch writes the card store and contacts.json, the history fetch parses a
// page of messages. The card and history transports have behaviour tests of this; the chat-blob transport is read
// from source, as the other wiring tests do. And the mesh owner bounds each lane turn (pp-cpp-amp's SetTurnBudget).
#include <gtest/gtest.h>

#include <fstream>
#include <sstream>
#include <string>

namespace pbr {
namespace {

/** A source file's text with LF line ends: Windows CI checks sources out with CRLF (core.autocrlf). */
std::string ReadFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  std::string text = out.str();
  std::erase(text, '\r');
  return text;
}

/** The body of the function whose definition starts with `signature` (up to its closing brace at column 0). */
std::string Body(const std::string& source, const std::string& signature) {
  const size_t start = source.find(signature);
  if (start == std::string::npos) {
    return {};
  }
  const size_t end = source.find("\n}\n", start);
  return source.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

TEST(LaneFetchCompletionWiringTest, TheChatBlobFetchHandsItsCallerToTheWorker) {
  const std::string body = Body(
      ReadFile(std::string(PP_SOURCE_DIR) + "/capabilities/messaging/src/domain/attachments/AmpChatBlobTransport.cpp"),
      "void AmpChatBlobTransport::FetchChatBlobAsync(");
  ASSERT_FALSE(body.empty()) << "FetchChatBlobAsync not found";
  // Every lane-side completion goes through `finish`, which posts the caller's continuation to the worker.
  const size_t finish = body.find("auto finish = [finish_once, session_holder, post_worker = post_worker_]");
  ASSERT_NE(finish, std::string::npos) << "the lane-side finish takes the worker";
  const size_t hop = body.find("RunWorker(post_worker,", finish);
  ASSERT_NE(hop, std::string::npos) << "and hands the caller to it";
  EXPECT_LT(hop, body.find("(*finish_once)(std::move(*value));", finish)) << "the caller runs inside the worker task";
}

TEST(LaneFetchCompletionWiringTest, TheMeshOwnerBoundsEachLaneTurn) {
  // The lane's guards are the mesh owner's (ProductMesh, capability-repos CR018).
  const std::string body = Body(ReadFile(std::string(PP_SOURCE_DIR) + "/src/feature/product/ProductMesh.cpp"),
                                "void ProductMesh::WatchLaneTurns()");
  ASSERT_FALSE(body.empty()) << "WatchLaneTurns not found";
  EXPECT_NE(body.find("runtime.SetTurnBudget(kMeshTurnBudget);"), std::string::npos)
      << "a burst of lane work yields to the socket and keepalives";
  EXPECT_NE(body.find("runtime.SetSlowTurnReporter(kSlowMeshTurn,"), std::string::npos);
}

} // namespace
} // namespace pbr

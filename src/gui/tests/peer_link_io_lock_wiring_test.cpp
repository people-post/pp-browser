// The UI's peer-link reads must never wait for the mesh's io lock (#816): the pump holds it for a whole turn and may post
// to the UI from it, and the chat header reads the link every 400 ms (and the call screen does, once inside SDL's
// lifecycle watch on Android). They go through the lane instead: GetThreadPeerLink shows the snapshot the lane read
// last and posts a refresh; opening a chat warms the link with a task on the lane. Read from source, as the other wiring
// tests do: a direct read brought back into these paths fails here. Routing reads (the send path) stay as they are.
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

const std::string kConversations = std::string(PP_SOURCE_DIR) + "/capabilities/messaging/src/feature/conversations/";

TEST(PeerLinkIoLockWiringTest, TheChatHeaderReadsTheLanesSnapshotAndPostsARefresh) {
  const std::string body = Body(ReadFile(kConversations + "MeshDeliveryOrchestrator.cpp"),
                                "ThreadPeerLinkView MeshDeliveryOrchestrator::GetThreadPeerLink(");
  ASSERT_FALSE(body.empty()) << "GetThreadPeerLink not found";
  const size_t post = body.find("transports_.PostToLinks(");
  ASSERT_NE(post, std::string::npos) << "the refresh is posted to the lane";
  EXPECT_NE(body.find("peer_link_cache_"), std::string::npos) << "the UI reads the lane's last snapshot";
  // The one direct read left is the no-lane fallback, after the post was refused.
  const size_t direct = body.find("links->GetLinkSnapshot(");
  ASSERT_NE(direct, std::string::npos);
  EXPECT_GT(direct, body.find("} else {", post)) << "a direct read only when there is no lane";
}

TEST(PeerLinkIoLockWiringTest, OpeningAChatWarmsTheLinkOnTheLane) {
  const std::string body = Body(ReadFile(kConversations + "PeerTransports.cpp"),
                                "void PeerTransports::WarmByKey(const std::string& peer_key)");
  ASSERT_FALSE(body.empty()) << "WarmByKey not found";
  const size_t post = body.find("PostToLinks(warm)");
  ASSERT_NE(post, std::string::npos) << "the warm-up is a task on the lane";
  EXPECT_EQ(body.find("links_->GetLinkSnapshot("), std::string::npos) << "no read under the io lock from the caller";
  EXPECT_EQ(body.find("links_->EnsureAssociation("), std::string::npos);
}

TEST(PeerLinkIoLockWiringTest, ALaneTaskAfterADetachTouchesNothing) {
  const std::string source = ReadFile(kConversations + "PeerTransports.cpp");
  const std::string post = Body(source, "bool PeerTransports::PostToLinks(");
  ASSERT_FALSE(post.empty());
  EXPECT_NE(post.find("attached->load("), std::string::npos) << "a queued task checks the links are still attached";
  const std::string detach = Body(source, "void PeerTransports::Detach()");
  EXPECT_NE(detach.find("attached_->store(false"), std::string::npos) << "Detach clears the token";
}

} // namespace
} // namespace pbr

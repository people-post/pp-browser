// The UI's peer-link reads must never wait for the mesh's io lock (#816): the pump holds it for a whole turn and may post
// to the UI from it, and the chat header reads the link every 400 ms (and the call screen does, once inside SDL's
// lifecycle watch on Android). They go through the lane instead: GetThreadPeerLink reads the link state the lane
// published (pp-cpp-amp's PublishLinkState); opening a chat warms the link with a task on the lane. Read from source, as the other wiring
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
/** Delivery's feature level: PeerAccess holds the peer links (CR029 move 2b). */
const std::string kDelivery = std::string(PP_SOURCE_DIR) + "/capabilities/delivery/src/feature/delivery/";

TEST(PeerLinkIoLockWiringTest, TheChatHeaderReadsWhatTheLanePublished) {
  const std::string body = Body(ReadFile(kConversations + "MeshDeliveryOrchestrator.cpp"),
                                "ThreadPeerLinkView MeshDeliveryOrchestrator::GetThreadPeerLink(");
  ASSERT_FALSE(body.empty()) << "GetThreadPeerLink not found";
  EXPECT_NE(body.find("links->PublishedLinkSnapshot(peer)"), std::string::npos)
      << "the link state the lane published: no io lock";
  EXPECT_EQ(body.find("GetLinkSnapshot("), std::string::npos) << "no read under the io lock from the UI";
}

TEST(PeerLinkIoLockWiringTest, OpeningAChatWarmsTheLinkOnTheLane) {
  const std::string body =
      Body(ReadFile(kDelivery + "PeerAccess.cpp"), "void PeerAccess::WarmByKey(const std::string& peer_key)");
  ASSERT_FALSE(body.empty()) << "WarmByKey not found";
  const size_t post = body.find("PostToLinks(\"warm a peer link\", warm)");
  ASSERT_NE(post, std::string::npos) << "the warm-up is a task on the lane";
  EXPECT_EQ(body.find("links_->GetLinkSnapshot("), std::string::npos) << "no read under the io lock from the caller";
  EXPECT_EQ(body.find("links_->EnsureAssociation("), std::string::npos);
}

TEST(PeerLinkIoLockWiringTest, ALaneTaskAfterADetachTouchesNothing) {
  const std::string source = ReadFile(kDelivery + "PeerAccess.cpp");
  const std::string post = Body(source, "bool PeerAccess::PostToLinks(");
  ASSERT_FALSE(post.empty());
  EXPECT_NE(post.find("attached->load("), std::string::npos) << "a queued task checks the links are still attached";
  const std::string detach = Body(source, "void PeerAccess::Detach()");
  EXPECT_NE(detach.find("attached_->store(false"), std::string::npos) << "Detach clears the token";
}

} // namespace
} // namespace pbr

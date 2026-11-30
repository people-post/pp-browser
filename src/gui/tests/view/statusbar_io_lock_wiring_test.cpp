// The status bar is drawn inside SDL's event watch during a live window resize (BrowserHost's LiveResizeEventWatch). What
// it reads must never wait for the mesh's io lock: the pump holds that lock for a whole turn and may post to the UI from
// it, which needs SDL's watch lock — a deadlock (#816). Its ports are read from their source, as the other wiring tests
// do: a WithIoLock (or a link-table read, which needs the lock) brought back into them fails here.
#include <gtest/gtest.h>

#include <fstream>
#include <sstream>
#include <string>

namespace pbr {
namespace {

/** A source file's text with LF line ends: Windows CI checks sources out with CRLF (core.autocrlf), and the body
 * search below looks for "\n}\n". */
std::string ReadFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  std::string text = out.str();
  std::erase(text, '\r');
  return text;
}

TEST(StatusbarIoLockWiringTest, TheStatusbarPortsTakeNoIoLock) {
  const std::string source = ReadFile(std::string(PP_SOURCE_DIR) +
                                      "/capabilities/messaging/src/feature/conversations/MessagingShellPorts.cpp");
  ASSERT_FALSE(source.empty()) << "MessagingShellPorts.cpp not found";
  EXPECT_EQ(source.find("WithIoLock"), std::string::npos) << "the status bar must not wait for the io lock";
  EXPECT_EQ(source.find("RunAndWait"), std::string::npos) << "nor run a task on the lane and wait for it";
  EXPECT_EQ(source.find(".Links()"), std::string::npos) << "the link table is read under the io lock";
  EXPECT_NE(source.find("hub.MeshLinkCount()"), std::string::npos) << "the link count is the one the lane published";
}

TEST(StatusbarIoLockWiringTest, TheLinkCountIsPublishedFromTheLane) {
  // The count is the mesh owner's (ProductMesh, capability-repos CR018); the hub forwards it.
  const std::string source = ReadFile(std::string(PP_SOURCE_DIR) + "/src/feature/product/ProductMesh.cpp");
  ASSERT_FALSE(source.empty()) << "ProductMesh.cpp not found";
  const size_t start = source.find("void ProductMesh::StartLinkState()");
  ASSERT_NE(start, std::string::npos);
  const std::string body = source.substr(start, source.find("\n}\n", start) - start);
  EXPECT_NE(body.find("AddLinkStateListener"), std::string::npos) << "counted from what the lane published";
  EXPECT_NE(body.find("view->link_count"), std::string::npos);
  EXPECT_NE(body.find("PublishLinkState()"), std::string::npos) << "the mesh's owner turns publishing on";
  EXPECT_EQ(body.find("WithIoLock"), std::string::npos);
  // The session stops the mesh (SessionMesh, step 2a-4): the listener goes first.
  const std::string session = ReadFile(std::string(PP_SOURCE_DIR) + "/src/feature/product/SessionMesh.cpp");
  const size_t stop = session.find("void SessionMesh::StopMesh()");
  ASSERT_NE(stop, std::string::npos);
  const std::string stop_body = session.substr(stop, session.find("\n}\n", stop) - stop);
  EXPECT_NE(stop_body.find("mesh_.StopLinkState();"), std::string::npos) << "the listener goes";
  EXPECT_LT(stop_body.find("mesh_.StopLinkState();"), stop_body.find("mesh_.Release();")) << "before the runtime does";
}

} // namespace
} // namespace pbr

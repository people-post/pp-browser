// The send path never waits for the io lane's turn (#816, step 4): each transport's reachability check reads what the
// lane published (pp-cpp-mesh's Published* reads), a call's media frames are posted to the lane (LaneFramePoster), and
// the hub's warm-mark clear is posted. Read from source, as the other wiring tests do: a direct read under the io lock
// brought back into these paths fails here.
#include <gtest/gtest.h>

#include <fstream>
#include <sstream>
#include <string>
#include <utility>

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

/** No read of the links that takes the io lock: only the published ones. */
void ExpectOnlyPublishedReads(const std::string& body, const std::string& where) {
  ASSERT_FALSE(body.empty()) << where << " not found";
  EXPECT_NE(body.find("Published"), std::string::npos) << where;
  for (const char* direct : {".IsReachable(", "->IsReachable(", ".GetLinkSnapshot(", "->GetLinkSnapshot(",
                             ".IsConnected(", "->IsConnected("}) {
    EXPECT_EQ(body.find(direct), std::string::npos) << where << " reads " << direct << " under the io lock";
  }
}

TEST(SendPathIoLockWiringTest, EveryTransportsReachabilityReadsWhatTheLanePublished) {
  const std::string caps = std::string(PP_SOURCE_DIR) + "/capabilities/";
  for (const auto& [file, function] : {
           std::pair<const char*, const char*>{"messaging/src/domain/attachments/AmpChatBlobTransport.cpp",
                                               "bool AmpChatBlobTransport::IsPeerReachable("},
           {"messaging/src/feature/conversations/AmpChatHistoryTransport.cpp",
            "bool AmpChatHistoryTransport::IsPeerReachable("},
           {"broadcast/src/feature/broadcast/AmpBroadcastTransport.cpp",
            "bool AmpBroadcastTransport::IsPeerReachable("},
           {"broadcast/src/feature/broadcast/AmpPeerAnnounceTransport.cpp",
            "bool AmpPeerAnnounceTransport::IsPeerReachable("},
           {"broadcast/src/feature/broadcast/AmpBroadcastRpcClient.cpp", "bool IsPeerReachable(const State& state"},
           {"delivery/src/domain/delivery/AmpDirectChatTransport.cpp",
            "std::string AmpDirectChatTransport::ReachableKey("},
           {"delivery/src/domain/delivery/AmpDirectChatTransport.cpp", "bool AmpDirectChatTransport::IsPeerConnected("},
       }) {
    ExpectOnlyPublishedReads(Body(ReadFile(caps + file), function), function);
  }
}

TEST(SendPathIoLockWiringTest, ACallsMediaFramesArePostedToTheLane) {
  const std::string body = Body(
      ReadFile(std::string(PP_SOURCE_DIR) + "/capabilities/calls/src/domain/call_media/CallMediaLegCoordinator.cpp"),
      "Roe<void> CallMediaLegCoordinator::SendMedia(");
  ASSERT_FALSE(body.empty()) << "SendMedia not found";
  EXPECT_NE(body.find("frame_poster.Post(runtime_,"), std::string::npos) << "posted, at most so many waiting";
  EXPECT_EQ(body.find("WithIoLock"), std::string::npos) << "a frame never waits for the lane's turn";
}

TEST(SendPathIoLockWiringTest, TheHubTakesNoIoLock) {
  const std::string source =
      ReadFile(std::string(PP_SOURCE_DIR) + "/capabilities/messaging/src/feature/conversations/ConversationsHub.cpp");
  ASSERT_FALSE(source.empty());
  EXPECT_EQ(source.find("WithIoLock"), std::string::npos) << "the warm-mark clear is posted";
}

TEST(SendPathIoLockWiringTest, NobodyDrivesTheLaneByHand) {
  // Pump() from a thread that is not the lane's driver takes the io lock, waits for the turn, then is refused.
  const std::string calls =
      ReadFile(std::string(PP_SOURCE_DIR) + "/capabilities/calls/src/domain/call_media/CallMediaLegCoordinator.cpp");
  ASSERT_FALSE(calls.empty());
  EXPECT_EQ(calls.find("runtime_.Pump()"), std::string::npos) << "a post wakes the pump";
  const std::string hub =
      ReadFile(std::string(PP_SOURCE_DIR) + "/capabilities/messaging/src/feature/conversations/ConversationsHub.cpp");
  EXPECT_EQ(hub.find("AmpDht()->Tick()"), std::string::npos) << "the DHT ticks on the lane (MeshHost's io tick)";
}

TEST(SendPathIoLockWiringTest, ACallsCountersReadThePublishedStats) {
  // Read after every task of the calls owner (CallStack's after-task hook): never under the io lock.
  const std::string body = Body(
      ReadFile(std::string(PP_SOURCE_DIR) + "/capabilities/calls/src/domain/call_media/CallMediaLegCoordinator.cpp"),
      "CallLinkCounters CallMediaLegCoordinator::ActiveLinkCounters() const {");
  ASSERT_FALSE(body.empty()) << "ActiveLinkCounters not found";
  EXPECT_NE(body.find("runtime_.PublishedConnectionStats("), std::string::npos);
  EXPECT_EQ(body.find("Links().LinkConnectionStats("), std::string::npos) << "the live call takes the io lock";
}

TEST(SendPathIoLockWiringTest, AContactsRegistrationReadsThePublishedAddress) {
  // RegisterContactEndpoints runs from the UI thread (after a reachability update) and per contact.
  const std::string body =
      Body(ReadFile(std::string(PP_SOURCE_DIR) + "/capabilities/delivery/src/feature/delivery/PeerAccess.cpp"),
           "void PeerAccess::RegisterContactEndpoints(");
  ASSERT_FALSE(body.empty()) << "RegisterContactEndpoints not found";
  EXPECT_NE(body.find("PublishedPreferredMultiaddr("), std::string::npos);
  EXPECT_EQ(body.find("->PreferredMultiaddr("), std::string::npos) << "the live read takes the io lock";
}

TEST(SendPathIoLockWiringTest, DebugBuildsLogWhatStillWaitsForTheLane) {
  // pp-cpp-amp's off-lane report (#816 step 5): a Debug app logs each place off the lane that still takes the io lock
  // outside a setup call; the reads kept under the lock on purpose say so with a setup scope.
  const std::string app = ReadFile(std::string(PP_SOURCE_DIR) + "/src/app/Application.cpp");
  const size_t installed = app.find("IoLaneMutex::SetOffLaneReporter(&ReportOffLaneLock)");
  ASSERT_NE(installed, std::string::npos);
  EXPECT_LT(app.rfind("#if !defined(NDEBUG)", installed), installed) << "Debug builds only";
  EXPECT_NE(app.find("IoLaneMutex::SetOffLaneReporter(nullptr)"), std::string::npos) << "cleared at teardown";
  const std::string leg = Body(
      ReadFile(std::string(PP_SOURCE_DIR) + "/capabilities/calls/src/domain/call_media/CallMediaLegCoordinator.cpp"),
      "CallMediaLegId CallMediaLegCoordinator::StartLeg(");
  EXPECT_NE(leg.find("IoLaneMutex::SetupScope leg_start;"), std::string::npos);
}

} // namespace
} // namespace pbr

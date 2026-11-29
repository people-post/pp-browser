#pragma once

#include "feature/calls/CallStack.h"
#include "feature/product/ProductMesh.h"
#include "feature/product/SessionParticipant.h"
#include "common/thread/ThreadTypes.h"

#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

class ProductStack;

/**
 * Calls riding the profile session: owns the call stack and drives it from the session's lifecycle (the points
 * messaging reports, SessionParticipant). The call stack is built when a messaging stack is (never on Amp attach: that
 * would abandon a call already ringing over the relay) and borrows the profile's stores and the system-control registry
 * (the session's), the mesh objects (the session's mesh), and messaging's delivery (the orchestrator) and, until the
 * mesh glue moves to ProductMesh, the hub's mesh glue (who may learn our address, what the mesh's reach reads, the
 * prefetch and the ephemeral listen), through the session's messaging part (ProductStack::Hub).
 */
class CallsParticipant : public SessionParticipant {
public:
  /**
   * `mesh` lends the neutral mesh objects (reach, the media relay client); `session` the profile's stores and data
   * objects (ProductStack::Profile). Both outlive the participant.
   */
  CallsParticipant(ProductMesh& mesh, ProductStack& session) : mesh_(mesh), session_(session) {}
  CallStack& Stack() { return stack_; }
  /** Whether the active local call is this thread's (origin / peer / group). UI thread. */
  bool ThreadInActiveCall(const Thread& thread);
  /** Any call at all: one ringing here (an invite waiting) or one this device is in. Read only. UI thread. */
  bool AnyCallLive();
  Roe<std::vector<CallParticipant>> JoinedParticipants(const std::string& call_id);
  /** G022: this device is in the live call `call_id` right now, with `identity` in it too. Any thread. */
  bool InLiveCallWith(const std::string& call_id, const std::string& identity);

  Roe<void> OnStoresOpened(ProfileData& profile) override;
  std::vector<IDekConsumer*> DekConsumers() override;
  void OnMessagingBuilt() override;
  void OnPolicyPrefs(const HubPolicyPrefs& prefs) override;
  void OnTeardownStarting() override;
  void OnMessagingDropped() override;
  void OnShutdown() override;
  void OnMeshMediaDetach() override;
  void OnMeshServicesStarted() override;
  void OnMeshMediaRebound() override;
  void OnMeshStopping(const std::function<void()>& abort_circuits) override;
  void OnMeshStopped() override;
  void OnObservedAddressChanged() override;
  void OnGroupRosterChanged(const GroupRosterChange& change) override;
  void OnLocalNetworkChanged(const NetworkChange& change, const mesh::LocalNetworkChange* local) override;
  void OnShutdownRequested() override;
  bool WantsEphemeralListen() const override;

private:
  ProductMesh& mesh_;
  ProductStack& session_;
  CallStack stack_;
};

} // namespace pbr

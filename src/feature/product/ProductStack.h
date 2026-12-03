#pragma once

#include "feature/conversations/ConversationsHub.h"
#include "feature/conversations/HubLifecycleListener.h"
#include "feature/conversations/HubSettings.h"
#include "feature/conversations/ProfileData.h"
#include "feature/conversations/SessionRuntimes.h"
#include "feature/product/BriefLlmTokenRenewal.h"
#include "feature/product/MessagingPeoplePickerPorts.h"
#include "feature/product/BroadcastParticipant.h"
#include "feature/product/CallsParticipant.h"
#include "feature/product/ProductMesh.h"
#include "feature/product/SessionMesh.h"
#include "feature/product/SessionParticipant.h"
#include "feature/live/LiveDevice.h"

#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

class ConversationsFacade;

/**
 * The app's profile session and feature-level composition (capability-repos CR029 move 2a): the profile's stores and
 * data objects (ProfileData, opened on the app's storage), the runtimes that run on each profile (SessionRuntimes:
 * delivery's relays and status line, the account's registrations, our own account, the people we know, the
 * system-control registry, people's key stores and, per profile, the key resolver and the directory nicknames), the
 * mesh (ProductMesh, built for the profile's role) and the session's mesh part (SessionMesh, step 2a-4: it brings the
 * mesh up and down where messaging says, and decides on it), and the session's participants: messaging (the conversations hub
 * on them), then the features riding the profile — calls and live broadcast (SessionParticipant). Conversations never
 * names calls, broadcast or the node role; this is where they meet.
 *
 * One per app: a profile opens (OpenProfile) and closes (CloseProfile) on it, at start, at a reset and at quit, and
 * the app's quit and reset ask it to stop (RequestShutdown, AbortParticipantsForShutdown, CancelShutdownRequest,
 * FlushForExit). The session runs the lifecycle (step 2a-3): it opens the profile and its runtimes' profile part, then
 * messaging on them; messaging reports the points of its lifecycle to the session (the hub's one HubLifecycleListener)
 * — the stores opened, messaging built, the policy prefs, the mesh's points, the changes, the teardown — and the session
 * runs its participants at each, in registration order (calls, then broadcast), and in reverse on the way down (the
 * mesh's points through its mesh part, which runs the mesh's sequence and the participants' mesh hooks); then it
 * closes the runtimes' profile part and the profile after messaging's Shutdown. Messaging and the participants borrow
 * them in between. The runtimes themselves are the session's for its whole life: the hub borrows them from its
 * construction to its end, sets their ports and opens and closes them with each profile inside its Initialize and
 * Shutdown. A quit whose quiesce timed out leaks the whole stack, the profile and the runtimes with it.
 */
class ProductStack : private HubLifecycleListener {
public:
  ProductStack();
  /**
   * Closes the profile (messaging shut down while the participants are still alive), then messaging forgets the
   * session (its listener cleared) and the session its participants, before any of them goes.
   */
  ~ProductStack() override;
  ProductStack(const ProductStack&) = delete;
  ProductStack& operator=(const ProductStack&) = delete;

  /**
   * The profile's secrets engine (the app's; its vault and data key), for every profile the session opens: messaging
   * registers the profile's encrypted stores and the participants' (DekConsumers) with it at its points, and waits for
   * its unlock. Before the first OpenProfile; `secrets` outlives the session. UI thread.
   */
  void BindSecrets(ProfileSecretsEngine& secrets);
  /**
   * Opens the profile at `profile_data_dir` on the app's storage and initializes the hub on it (the participants run
   * at the points it reports: OnStoresOpened, the DEK consumers, OnMessagingBuilt, OnPolicyPrefs). A no-op while the
   * hub is initialized. When the hub's Initialize fails the profile stays open (and borrowed) until the next
   * OpenProfile replaces it or the stack goes, as the hub kept it when it owned it; the runtimes' relays and
   * registrations it opened are closed again (nothing of them holds the identity the next OpenProfile frees). UI thread.
   */
  Roe<void> OpenProfile(const HubSettings& settings, const std::string& profile_data_dir);
  /**
   * The hub's Shutdown (the participants run at its points, in reverse: OnTeardownStarting, the DEK consumers,
   * OnMeshStopping / OnMeshStopped, OnMessagingDropped, OnShutdown), then the runtimes' profile part and the profile
   * close. A no-op while the hub is not initialized (nothing is closed). UI thread.
   */
  void CloseProfile();

  // --- The app's quit and reset (THREADING.md § Shutdown order, § Teardown quiesce) ------------------------------
  /**
   * The app is stopping (a quit, or a reset before its quiesce): messaging refuses to finish a bring-up in flight, the
   * participants unblock their waits (OnShutdownRequested, reported by the hub, in reverse), then the mesh is told to
   * stop. Any thread (the app's: UI).
   */
  void RequestShutdown();
  /** A reset's quiesce timed out: messaging's RequestShutdown is undone (nothing was freed). UI thread. */
  void CancelShutdownRequest();
  /**
   * The participants unblock their waits (OnShutdownRequested, in reverse): the app's quit when it never initialized
   * (after RequestShutdown, which tells them too). Any thread (the app's: UI).
   */
  void AbortParticipantsForShutdown();
  /**
   * A quit whose quiesce timed out: messaging persists its stores and frees nothing (work still running may touch
   * them); the app then leaks the whole stack until exit. UI thread.
   */
  void FlushForExit();

  /**
   * Registers a participant (non-owning) after calls and broadcast: it runs at the points that come after (in
   * registration order, first on the way down). It must outlive the session's CloseProfile; the session forgets it
   * when it goes. Any thread (read from any thread).
   */
  void AddParticipant(SessionParticipant& participant);
  /**
   * The open profile's stores and data objects; null before OpenProfile and after CloseProfile. UI thread (and the
   * calls' roster reads on their owner, as the hub's GroupRosterOrNull was read).
   */
  ProfileData* Profile() { return profile_.get(); }
  /** The session's runtimes (the hub borrows them); for the stack's whole life. */
  SessionRuntimes& Runtimes() { return runtimes_; }
  /** The system-control registry the hub, pricing and calls bind their families in (the session's). */
  SystemControlRegistry& SystemControls() { return runtimes_.system_controls; }

  /**
   * The Brief LLM token's renewal (the app's AI credential, CR007; CR029 move 2d): its timer runs while messaging does,
   * on the session's relays' registrations and the profile's identity. Me's "Regenerate AI access credential" and the
   * assistant (which takes a renewed token) use it.
   */
  BriefLlmTokenRenewal& BriefLlmToken() { return brief_llm_token_; }
  /** The session's messaging part: the conversations hub (its orchestrator, router, groups and inbox). */
  ConversationsHub& Hub() { return *hub_; }
  CallsParticipant& Calls() { return calls_; }
  /** This device's live side, lent to the products' stacks (on the media sessions' owner). */
  LiveDevice& Live() { return live_device_; }
  /** The app's mesh and its neutral objects (reach, the media relay client). */
  ProductMesh& Mesh() { return mesh_; }
  /**
   * The session's mesh part (step 2a-4): when the mesh comes up and goes down, the decisions on it, and what calls
   * borrow of it (what its reach reads, the prefetch, the ephemeral listen).
   */
  SessionMesh& MeshPart() { return session_mesh_; }
  BroadcastParticipant& Broadcast() { return broadcast_; }

  /** Let the facade answer call questions about threads. */
  void BindFacade(ConversationsFacade& facade);
  /** The people picker's ports, call participants included. */
  MessagingPeoplePickerPorts PeoplePickerPorts();

private:
  /** The participants now, in registration order (a copy: read from any thread). */
  std::vector<SessionParticipant*> Participants() const;
  /** In reverse registration order (the way down). */
  std::vector<SessionParticipant*> ParticipantsDown() const;

  // What messaging reports (HubLifecycleListener): each runs the participants, on the thread it is reported on.
  Roe<void> OnStoresOpened() override;
  void RegisterDekConsumers(ProfileSecretsEngine& secrets) override;
  void UnregisterDekConsumers(ProfileSecretsEngine& secrets) override;
  void OnMessagingBuilt() override;
  void OnPolicyPrefs(const HubPolicyPrefs& prefs) override;
  void StartSessionTimers() override;
  void StopSessionTimers() override;
  void OnTeardownStarting() override;
  void OnMessagingDropped() override;
  void OnShutdown() override;
  void OnGroupRosterChanged(const GroupRosterChange& change) override;
  void OnShutdownRequested() override;
  // The mesh's points (the session's mesh part runs them, and the participants' mesh hooks at its own points).
  void BringUpMesh() override;
  void StopMesh() override;
  void OnLocalStackReady() override;
  void OnMeshAttached() override;
  void OnMeshTick() override;
  void OnMeshSettingsChanged() override;
  void RefreshMeshCapabilities() override;
  void SuspendMeshColdPeers() override;
  void OnAppForeground() override;
  void OnLocalNetworkChanged(const NetworkChange& change) override;
  void OnContactsChanged() override;
  void RepublishAddressDisclosure() override;

  // The profile goes last: everything below borrows it. The runtimes go after the mesh (its directory cache reads our
  // relays' directory), the hub (which borrows them) and the participants (calls bind in their registry). The mesh
  // goes after the hub and the session's mesh part (the profile's close stops it, and every callback of theirs it
  // held); the mesh part after the hub and the participants (calls hold its reads); the hub after its participants.
  // The participants' list is emptied (and the hub's listener cleared) in the destructor's body, before any of them goes.
  std::unique_ptr<ProfileData> profile_;
  SessionRuntimes runtimes_;
  /** Reads the runtimes' relays; its ports read the hub and the profile (the hub stops its timer at Shutdown). */
  BriefLlmTokenRenewal brief_llm_token_{runtimes_.relays};
  ProductMesh mesh_;
  SessionMesh session_mesh_;
  /** The registered participants (non-owning), in registration order: calls, broadcast, then any added later. */
  mutable std::mutex participants_mu_;
  std::vector<SessionParticipant*> participants_;
  std::unique_ptr<ConversationsHub> hub_;
  /**
   * This device's live side (live-sessions S3, LS006: the media seat, the pair doorway, the mesh's relay view): one per
   * device, lent to the participants that run live sessions (calls; broadcast in S6). Before them: it outlives them.
   */
  LiveDevice live_device_;
  CallsParticipant calls_;
  BroadcastParticipant broadcast_;
};

} // namespace pbr

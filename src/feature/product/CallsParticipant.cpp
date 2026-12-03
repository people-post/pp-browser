#include "feature/product/CallsParticipant.h"

#include "core/types/Localized.h"

#include "lib/storage/ProfileStorage.h"
#include "lib/calls/CallSessionLogic.h"
#include "lib/calls/CallSessionQueries.h"
#include "lib/conversation/LiveSessionConversation.h"
#include "feature/calls/CallSessionManager.h"
#include "feature/calls/LocalNetworkReaction.h"
#include "feature/conversations/ConversationsHub.h"
#include "feature/product/ProductStack.h"

#include <memory>
#include <utility>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

namespace {

/**
 * The call stack's view of the session and its messaging part: the profile's stores (the session's, open while the
 * sessions built on them are: they are reset before the profile closes), the system-control registry (the session's,
 * for its whole life), the mesh objects and who may learn our address (the session's mesh), what the mesh's reach
 * reads, the prefetch and the ephemeral listen (the session's mesh part, CR018 step 2a-4); delivery through messaging
 * (the orchestrator, `hub`); the conversation a call belongs to (the conversation's, over the profile's stores).
 */
CallStackDeps MakeCallStackDeps(ConversationsHub& hub, ProductStack& session, ProfileData& profile, ProductMesh& mesh) {
  CallStackDeps deps;
  deps.address_disclosure = &mesh.AddressDisclosure();
  deps.threads = profile.threads.get();
  deps.transcript = profile.threads.get();
  deps.contacts = profile.contacts.get();
  deps.account = profile.identity.get();
  deps.initiation_billing = profile.initiation_billing.get();
  deps.live_device = &session.Live(); // the device's live side, the session's (LS006)
  if (hub.MeshMessagingOrNull()) {
    deps.delivery.send_control = [&hub](const std::string& peer_identity, const ThreadMessage& control,
                                        const bool urgent) -> Roe<void> {
      auto* messaging = hub.MeshMessagingOrNull();
      if (!messaging) {
        return Error("Messaging not ready");
      }
      return messaging->SendControl(peer_identity, control, urgent);
    };
    deps.delivery.send_control_to_many = [&hub](std::vector<ControlSend> sends, ControlSendsDone done) {
      auto* messaging = hub.MeshMessagingOrNull();
      if (!messaging) {
        std::vector<ControlSendResult> results;
        for (const ControlSend& send : sends) {
          results.push_back(
              ControlSendResult{.peer_identity = send.peer_identity, .queued = Error("Messaging not ready")});
        }
        if (done) {
          done(std::move(results));
        }
        return;
      }
      messaging->SendControlToMany(std::move(sends), std::move(done));
    };
    deps.delivery.notify_own_devices = [&hub](const ThreadMessage& control) -> Roe<void> {
      auto* messaging = hub.MeshMessagingOrNull();
      if (!messaging) {
        return Error("Messaging not ready");
      }
      return messaging->NotifyOwnDevices(control);
    };
    deps.delivery.send_to_thread = [&hub, &profile](const std::string& thread_id, const std::string& text,
                                                    const SendRelayOptions& options) -> Roe<ThreadMessage> {
      auto* messaging = hub.MeshMessagingOrNull();
      if (!messaging) {
        return Error("Messaging not ready");
      }
      auto thread = profile.threads->GetThread(thread_id);
      if (!thread) {
        return thread.error();
      }
      if (*thread && (*thread)->kind == ThreadKind::Group) {
        return messaging->SendGroupMessage(thread_id, text, options);
      }
      return messaging->SendUserMessage(thread_id, text, options);
    };
    // The conversation a call belongs to (CR029 move 5): the thread an invite lands in, a group's members and
    // standing. The roster store, not Groups(): the membership workflow goes with the messaging session; the calls may
    // outlive it. Read where it is now: none once the profile closed.
    deps.conversation = std::make_shared<LiveSessionConversation>(*profile.threads, *profile.contacts, [&session]() {
      return session.Profile() ? session.Profile()->rosters.get() : nullptr;
    });
    deps.delivery.grant_call_peers = [&hub](std::vector<std::string> accounts) {
      if (auto* messaging = hub.MeshMessagingOrNull()) {
        messaging->GrantSessionPeers(std::move(accounts));
      }
    };
    deps.delivery.sync_inbox_from_wake = [&hub](bool force) {
      if (auto* messaging = hub.MeshMessagingOrNull()) {
        messaging->SyncInboxFromWake(force);
      }
    };
    deps.delivery.note_missed_group_call = [&hub](const std::string& thread_id, bool video) {
      if (auto* messaging = hub.MeshMessagingOrNull()) {
        // The calls' words for it; messaging surfaces it in the chat.
        messaging->SurfaceParticipantEvent(
            thread_id, Localized(video ? "call.summary.group_missed_video" : "call.summary.group_missed_voice"));
      }
    };
    deps.delivery.catch_up_after_call = [&hub]() {
      if (auto* messaging = hub.MeshMessagingOrNull()) {
        messaging->SyncInboxFromWake(true);
        messaging->TailSyncActiveE2eThread();
      }
    };
    deps.system_controls = &session.SystemControls(); // the session's registry, which the hub binds its families in
  }
  SessionMesh& mesh_part = session.MeshPart();
  const MeshConnectivityWiringInputs reach = mesh_part.MeshInputs();
  deps.mesh = reach.mesh;
  deps.mesh_config = reach.mesh_config;
  deps.list_directory_nodes = reach.list_directory_nodes;
  deps.node_reputation = reach.node_reputation;
  deps.list_dht_nodes = reach.list_dht_nodes;
  deps.seed_dial_ok = reach.seed_dial_ok;
  deps.note_peer_device = [&hub](const std::string& account, const std::string& peer_id) {
    if (auto* messaging = hub.MeshMessagingOrNull()) {
      messaging->AccountCards().NoteDevice(account, peer_id);
    }
  };
  deps.prefetch_peer_reachability = [&mesh_part](const std::string& identity) {
    mesh_part.PrefetchPeerReachability(identity);
  };
  deps.sync_mobile_ephemeral_listen = [&mesh_part]() { mesh_part.SyncMobileEphemeralListen(); };
  deps.connectivity = &mesh.Connectivity();
  deps.media_relay = &mesh.MediaRelay();
  deps.set_on_relay_chosen = [&mesh](std::function<void(const std::string&)> hook) {
    mesh.SetOnRelayChosen(std::move(hook)); // the app's mesh keeps the slot (it remembers the relay, K015)
  };
  return deps;
}

} // namespace

bool CallsParticipant::ThreadInActiveCall(const Thread& thread) {
  const CallReads* calls = stack_.Reads();
  if (!calls) {
    return false;
  }
  auto active = calls->ActiveLocalCall();
  if (!active || !*active) {
    return false;
  }
  std::vector<CallParticipant> joined;
  if (auto parts = calls->JoinedParticipants((*active)->call_id); parts) {
    joined = std::move(*parts);
  }
  return ThreadMatchesActiveCall(thread, **active, joined);
}

bool CallsParticipant::AnyCallLive() {
  const CallReads* calls = stack_.Reads();
  if (!calls) {
    return false;
  }
  if (auto active = calls->ActiveLocalCall(); active && *active) {
    return true;
  }
  const auto invite = calls->TopPendingInvite(); // read only: no ring is started or cleared by asking
  return invite && *invite;
}

Roe<std::vector<CallParticipant>> CallsParticipant::JoinedParticipants(const std::string& call_id) {
  const CallReads* calls = stack_.Reads();
  if (!calls) {
    return Error("calls unavailable");
  }
  if (auto participants = calls->JoinedParticipants(call_id)) {
    return *participants;
  }
  return Error("call participants unavailable");
}

bool CallsParticipant::InLiveCallWith(const std::string& call_id, const std::string& identity) {
  const CallReads* calls = stack_.Reads();
  const ICallSessionStore* sessions = stack_.Sessions();
  if (!calls || !sessions) {
    return false;
  }
  auto local = calls->LocalIdentity();
  return local && call_queries::InLiveCallWith(*sessions, *local, call_id, identity);
}

Roe<void> CallsParticipant::OnStoresOpened(ProfileData& profile) {
  // The session's profile, opened before messaging initialized on it.
  auto stores = OpenSqliteCallStores(profile.profile_db_path, profile.profile_id);
  if (!stores) {
    return stores.error();
  }
  return stack_.InitializeStores(std::move(*stores));
}

std::vector<IDekConsumer*> CallsParticipant::DekConsumers() {
  return stack_.AtRestStores();
}

void CallsParticipant::OnMessagingBuilt() {
  // Delivery is messaging's (the session's messaging part); the profile, the registry and the mesh are the session's.
  stack_.BuildSessions(MakeCallStackDeps(session_.Hub(), session_, *session_.Profile(), mesh_));
}

void CallsParticipant::OnPolicyPrefs(const HubPolicyPrefs& prefs) {
  stack_.SetInboundCallAudience(prefs.live_session_invite_policy);
}

void CallsParticipant::OnTeardownStarting() {
  stack_.RunOnOwner([](CallDevice& calls) { calls.DropFollowUps(); });
}

void CallsParticipant::OnMessagingDropped() {
  stack_.ResetSessions();
}

void CallsParticipant::OnShutdown() {
  stack_.Shutdown();
}

void CallsParticipant::OnMeshMediaDetach() {
  stack_.DetachMeshMedia();
}

void CallsParticipant::OnMeshServicesStarted() {
  stack_.OnMeshServicesStarted();
}

void CallsParticipant::OnMeshMediaRebound() {
  stack_.RebindMeshMedia();
}

void CallsParticipant::OnMeshStopping(const std::function<void()>& abort_circuits) {
  stack_.PrepareForMeshStop(abort_circuits);
}

void CallsParticipant::OnMeshStopped() {
  stack_.FinishMeshStop();
}

void CallsParticipant::OnObservedAddressChanged() {
  stack_.OnObservedAddressChanged();
}

void CallsParticipant::OnGroupRosterChanged(const GroupRosterChange& change) {
  if (change.ended) {
    stack_.OnGroupMembersGone(change.group_id, std::nullopt);
  } else if (!change.member_gone.empty()) {
    stack_.OnGroupMembersGone(change.group_id, change.member_gone);
  }
}

void CallsParticipant::OnLocalNetworkChanged(const NetworkChange& change, const mesh::LocalNetworkChange* local) {
  ReactCallsToNetworkChange(change, local, stack_);
}

void CallsParticipant::OnShutdownRequested() {
  stack_.AbortCallMediaForShutdown();
}

bool CallsParticipant::WantsEphemeralListen() const {
  return stack_.WantEphemeralListen();
}

} // namespace pbr

#include "feature/product/ProductStack.h"

#include "feature/conversations/ConversationsFacade.h"
#include "foundation/crypto/ProfileSecretsEngine.h"
#include "foundation/platform/ImageThumbnail.h"
#include "foundation/platform/PlatformOpenFile.h"
#include "foundation/platform/Platform.h"
#include "foundation/platform/VideoPosterExtractor.h"
#include "foundation/platform/os/OsDownloadMark.h"
#include "lib/media/AudioSession.h"
#include "lib/messaging/AttachmentPlatform.h"
#include "lib/storage/ProfileStorage.h"

#include <algorithm>

#include "common/PbrCompat.h"

namespace pbr {

ProductStack::ProductStack()
    : session_mesh_(mesh_, *this, [this]() { return Participants(); }),
      hub_(std::make_unique<ConversationsHub>(runtimes_)),
      calls_(mesh_, *this),
      broadcast_(mesh_, *this) {
  // What the attachment cache asks of the OS: the platform's (quarantine mark, video posters).
  SetAttachmentPlatform({
      .mark_downloaded = [](const std::string& path) { return os::MarkFileAsDownloaded(path); },
      .video_poster_jpeg = [](const std::string& path,
                              int max_dimension) { return ExtractVideoPosterJpeg(path, max_dimension); },
      .soft_poster_jpeg = [](int max_dimension) { return SoftVideoPosterJpeg(max_dimension); },
      .image_thumbnail_jpeg = [](const std::vector<uint8_t>& image_bytes,
                                 int max_dimension) { return MakeImageThumbnailJpeg(image_bytes, max_dimension); },
      .forget_opened_copies = [] { PlatformForgetOpenedFiles(); },
  });
  // A sound or video shown in the app plays like a voice message: on the loudspeaker, also with the silent switch on
  // (never while a call holds the session).
  SetPlatformOpenFileSoundHooks([] { AudioSession::ActivateForVoicePlayback(); }, [] { AudioSession::ReleaseVoice(); });
  // The Brief LLM token is renewed while messaging runs, with the profile's identity (the app's AI credential).
  brief_llm_token_.SetPorts({
      .stopping = [this]() { return hub_->ShutdownRequested(); },
      .initialized = [this]() { return hub_->IsInitialized(); },
      .messaging_ready = [this]() { return hub_->IsMessagingReady(); },
      .identity = [this]() -> IdentityStore* { return profile_ ? profile_->identity.get() : nullptr; },
  });
  hub_->SetMeshOwner(&mesh_);
  hub_->SetHost({.mobile = Platform::IsMobile(), .desktop = Platform::IsDesktop()});
  // The hub's backend defaults are set by Bootstrap::Run, after the backend is latched (a constructor runs before it).
  // G022: a group invite made during a call reaches us from someone we are in that call with (calls' to say).
  hub_->SetInLiveSessionQuery([this](const std::string& call_id, const std::string& inviter) {
    return calls_.InLiveCallWith(call_id, inviter);
  });
  // The session runs the lifecycle (CR029 move 2a step 2a-3): messaging reports its points here, the session runs the
  // participants at each. Order matters: up in this order (calls, then broadcast), down in reverse.
  AddParticipant(calls_);
  AddParticipant(broadcast_);
  hub_->SetLifecycleListener(this);
}

ProductStack::~ProductStack() {
  CloseProfile();
  // Nothing of messaging reaches the session or its participants any more (a hub that was never initialized, or a
  // failed Initialize, lets go here too); the participants go after the hub (members, in reverse).
  hub_->SetLifecycleListener(nullptr);
  std::lock_guard lock(participants_mu_);
  participants_.clear();
}

void ProductStack::AddParticipant(SessionParticipant& participant) {
  std::lock_guard lock(participants_mu_);
  participants_.push_back(&participant);
}

std::vector<SessionParticipant*> ProductStack::Participants() const {
  std::lock_guard lock(participants_mu_);
  return participants_;
}

std::vector<SessionParticipant*> ProductStack::ParticipantsDown() const {
  std::vector<SessionParticipant*> participants = Participants();
  std::reverse(participants.begin(), participants.end());
  return participants;
}

void ProductStack::BindSecrets(ProfileSecretsEngine& secrets) {
  // The registrations stay at messaging's points (its Initialize and Shutdown): their order there is load-bearing.
  hub_->BindSecrets(secrets);
}

Roe<void> ProductStack::OpenProfile(const HubSettings& settings, const std::string& profile_data_dir) {
  if (hub_->IsInitialized()) {
    return {};
  }
  // The app's storage (CR024): the profile database and its stores, the content index beside it.
  auto opened =
      ProfileData::Open({.open_stores = &OpenSqliteProfileStores, .open_content_index = &OpenSqliteObjectIndex},
                        profile_data_dir, settings.backend_id);
  if (!opened) {
    return opened.error();
  }
  // One a failed Initialize left open goes now, the new one opened first (the hub's order when it opened them): the
  // runtimes' profile part before it (it reads the old profile's kept cards).
  runtimes_.CloseProfile();
  profile_ = std::move(*opened);
  runtimes_.OpenProfile(*profile_);              // the key resolver and the directory nicknames, on the new profile
  session_mesh_.OnProfileOpening(settings.mesh); // the mesh config, who may learn our address (the hub's first step)
  return hub_->Initialize(settings, *profile_);
}

void ProductStack::CloseProfile() {
  if (!hub_->IsInitialized()) {
    return;
  }
  hub_->Shutdown();         // lets go of the profile's stores and runtimes (and the participants of theirs)
  runtimes_.CloseProfile(); // the key resolver, the directory nicknames; the key stores forget the profile's keys
  profile_.reset();         // closes the stores, in the order the hub let go of them
}

void ProductStack::RequestShutdown() {
  hub_->RequestShutdown(); // its flag, the participants (OnShutdownRequested, reported back here)
  mesh_.SetStopping(true); // then the mesh: circuit / dial waits inside a bring-up in flight end
}

void ProductStack::CancelShutdownRequest() {
  hub_->CancelShutdownRequest();
  mesh_.SetStopping(false);
}

void ProductStack::AbortParticipantsForShutdown() {
  OnShutdownRequested();
}

void ProductStack::FlushForExit() {
  hub_->FlushForExit();
}

// --- What messaging reports: the session runs its participants --------------------------------------------------

Roe<void> ProductStack::OnStoresOpened() {
  // Messaging borrowed the session's profile (opened before it initialized): the participants open theirs on it.
  for (SessionParticipant* participant : Participants()) {
    if (auto opened = participant->OnStoresOpened(*profile_); !opened) {
      return opened.error();
    }
  }
  session_mesh_.OnStoresOpened(); // the directory's mesh nodes
  return {};
}

void ProductStack::RegisterDekConsumers(ProfileSecretsEngine& secrets) {
  for (SessionParticipant* participant : Participants()) {
    for (IDekConsumer* consumer : participant->DekConsumers()) {
      secrets.RegisterDekConsumer(consumer);
    }
  }
}

void ProductStack::UnregisterDekConsumers(ProfileSecretsEngine& secrets) {
  for (SessionParticipant* participant : ParticipantsDown()) {
    for (IDekConsumer* consumer : participant->DekConsumers()) {
      secrets.UnregisterDekConsumer(consumer);
    }
  }
}

void ProductStack::OnMessagingBuilt() {
  session_mesh_.WireMeshConnectivity(); // the mesh objects read the new orchestrator before the participants build
  for (SessionParticipant* participant : Participants()) {
    participant->OnMessagingBuilt();
  }
}

void ProductStack::OnPolicyPrefs(const HubPolicyPrefs& prefs) {
  for (SessionParticipant* participant : Participants()) {
    participant->OnPolicyPrefs(prefs);
  }
}

void ProductStack::StartSessionTimers() {
  brief_llm_token_.Start();
}

void ProductStack::StopSessionTimers() {
  brief_llm_token_.Stop();
}

void ProductStack::OnTeardownStarting() {
  for (SessionParticipant* participant : ParticipantsDown()) {
    participant->OnTeardownStarting();
  }
}

void ProductStack::OnMessagingDropped() {
  for (SessionParticipant* participant : ParticipantsDown()) {
    participant->OnMessagingDropped();
  }
  session_mesh_.OnMessagingDropped();
}

void ProductStack::OnShutdown() {
  for (SessionParticipant* participant : ParticipantsDown()) {
    participant->OnShutdown();
  }
  session_mesh_.OnShutdown(); // the mesh objects and the directory cache
}

void ProductStack::OnGroupRosterChanged(const GroupRosterChange& change) {
  for (SessionParticipant* participant : Participants()) {
    participant->OnGroupRosterChanged(change);
  }
}

void ProductStack::OnShutdownRequested() {
  for (SessionParticipant* participant : ParticipantsDown()) {
    participant->OnShutdownRequested();
  }
}

// --- The mesh's points: the session's mesh part --------------------------------------------------------------------

void ProductStack::BringUpMesh() {
  session_mesh_.ScheduleMeshBringUp();
}

void ProductStack::StopMesh() {
  session_mesh_.StopMesh();
}

void ProductStack::OnLocalStackReady() {
  session_mesh_.RegisterContactEndpoints();
}

void ProductStack::OnMeshAttached() {
  session_mesh_.OnMeshAttached();
}

void ProductStack::OnMeshTick() {
  session_mesh_.OnMeshTick();
}

void ProductStack::OnMeshSettingsChanged() {
  session_mesh_.OnMeshSettingsChanged();
}

void ProductStack::RefreshMeshCapabilities() {
  session_mesh_.RefreshMeshCapabilities();
}

void ProductStack::SuspendMeshColdPeers() {
  session_mesh_.SyncMobileEphemeralListen();
}

void ProductStack::OnAppForeground() {
  session_mesh_.OnAppForeground();
}

void ProductStack::OnLocalNetworkChanged(const NetworkChange& change) {
  session_mesh_.OnLocalNetworkChanged(change);
}

void ProductStack::OnContactsChanged() {
  session_mesh_.OnContactsChanged();
}

void ProductStack::RepublishAddressDisclosure() {
  session_mesh_.PublishAddressDisclosure();
}

void ProductStack::BindFacade(ConversationsFacade& facade) {
  facade.SetLiveSessionQuery([this](const Thread& thread) { return calls_.ThreadInActiveCall(thread); });
  facade.SetAnySessionLiveQuery([this]() { return calls_.AnyCallLive(); });
}

MessagingPeoplePickerPorts ProductStack::PeoplePickerPorts() {
  MessagingPeoplePickerPorts ports = MakeMessagingPeoplePickerPorts(*hub_);
  ports.list_call_participants = [this](const std::string& call_id) { return calls_.JoinedParticipants(call_id); };
  return ports;
}

} // namespace pbr

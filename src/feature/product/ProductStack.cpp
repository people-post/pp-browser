#include "feature/product/ProductStack.h"

#include "feature/conversations/ConversationsFacade.h"
#include "foundation/platform/ImageThumbnail.h"
#include "foundation/platform/PlatformOpenFile.h"
#include "foundation/platform/Platform.h"
#include "foundation/platform/VideoPosterExtractor.h"
#include "foundation/platform/os/OsDownloadMark.h"
#include "lib/media/AudioSession.h"
#include "lib/messaging/AttachmentPlatform.h"
#include "lib/storage/ProfileStorage.h"

#include "common/PbrCompat.h"

namespace pbr {

ProductStack::ProductStack()
    : hub_(std::make_unique<ConversationsHub>(runtimes_)), calls_(mesh_, *this), broadcast_(*hub_, mesh_, *this) {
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
  hub_->SetMeshOwner(&mesh_);
  hub_->SetHost({.mobile = Platform::IsMobile(), .desktop = Platform::IsDesktop()});
  // The hub's backend defaults are set by Bootstrap::Run, after the backend is latched (a constructor runs before it).
  // G022: a group invite made during a call reaches us from someone we are in that call with (calls' to say).
  hub_->SetInLiveCallQuery([this](const std::string& call_id, const std::string& inviter) {
    return calls_.InLiveCallWith(call_id, inviter);
  });
  // Order matters: up in this order (calls, then broadcast), down in reverse.
  hub_->AddParticipant(calls_);
  hub_->AddParticipant(broadcast_);
}

ProductStack::~ProductStack() {
  CloseProfile();
  hub_->ClearParticipants();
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
  runtimes_.OpenProfile(*profile_); // the key resolver and the directory nicknames, on the new profile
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

void ProductStack::BindFacade(ConversationsFacade& facade) {
  facade.SetActiveCallQuery([this](const Thread& thread) { return calls_.ThreadInActiveCall(thread); });
  facade.SetAnyCallQuery([this]() { return calls_.AnyCallLive(); });
}

MessagingPeoplePickerPorts ProductStack::PeoplePickerPorts() {
  MessagingPeoplePickerPorts ports = MakeMessagingPeoplePickerPorts(*hub_);
  ports.list_call_participants = [this](const std::string& call_id) { return calls_.JoinedParticipants(call_id); };
  return ports;
}

} // namespace pbr

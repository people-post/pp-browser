#include "gui/chat/AgentTurnController.h"
#include "gui/chat/StartupNoticePolicy.h"
#include "gui/chat/ThreadDrafts.h"
#include "foundation/data/SessionStore.h"
#include "lib/ai/WorkingSetPolicy.h"
#include "lib/ai/LocalizedLabels.h"
#include "core/people/types/PeopleDiscoveryBlocks.h"
#include "common/ValueJson.h"

#include <algorithm>
#include <chrono>
#include <thread>
#include <stdexcept>
#include <filesystem>
#include <fstream>
#include <utility>
#include "gui/chat/DeliveryNoticeText.h"
#include "gui/chat/TranscriptRml.h"
#include "gui/chat/AttachmentBackfillPolicy.h"
#include "core/base/Metrics.h"
#include "feature/conversations/ConversationsFacade.h"
#include "gui/shell/ShellSetupPorts.h"
#include "gui/chat/ChatDataModel.h"
#include "gui/chat/AiImageAttach.h"
#include "gui/chat/ApprovalCard.h"
#include "gui/chat/ChatAnswer.h"
#include "feature/presenters/SessionListText.h"
#include "feature/presenters/SessionMenu.h"
#include "gui/chat/BriefFeedIntent.h"
#include "gui/chat/SuggestionPayload.h"
#include "gui/chat/ChatWidgetHost.h"
#include "gui/BadgeAggregator.h"
#include "gui/BadgeNotifyPorts.h"
#include "foundation/i18n/LocalizationService.h"
#include "foundation/i18n/ScriptLanguageDetector.h"
#include "core/runtime/AppLifecycle.h"
#include "common/runtime/AppRuntime.h"
#include "common/PbrCompat.h"
#include "foundation/platform/ui/DesktopWindowChrome.h"
#include "foundation/platform/ILocalNotifier.h"
#include "core/product/Platform.h"
#include "core/types/IPushDeviceRegistrar.h"
#include "lib/ui/ContextMenuHost.h"
#include "foundation/platform/CameraCapture.h"
#include "foundation/platform/NativeFileDialog.h"
#include "lib/messaging/DeleteForEveryone.h"
#include "lib/messaging/AttachmentCache.h"
#include "lib/messaging/PlainTextLinks.h"
#include "lib/messaging/QuoteReply.h"
#include "foundation/platform/PlatformOpenFile.h"
#include "foundation/platform/PlatformOpenUrl.h"
#include "lib/ai/MarkdownToRml.h"
#include "lib/ai/StructuredTextParser.h"
#include "lib/ui/ChatFormHelper.h"
#include "common/ui/WorkingSetCodec.h"
#include "foundation/platform/ui/RmlUi_Backend.h"
#include "common/chat/MessagingLimits.h"
#include "gui/shell/DataModelHost.h"
#include "gui/UserFeedback.h"
#include "foundation/data/LlmPreset.h"
#include "core/error/AppError.h"
#include "core/net/BriefGuestLlmClient.h"
#include "core/product/DeploymentProfile.h"
#include "core/product/DevTools.h"

namespace pbr {

namespace {

std::string ToolActivityLabel(const std::string& tool_name, const std::string& status) {
  // brief_AI status events: tool = backend tool name, status = phase.
  if (tool_name == "search_web") {
    return Tr("chat.status.searching_web");
  }
  if (tool_name == "read_url") {
    return Tr("chat.status.reading_page");
  }
  if (tool_name == "search_opensearch") {
    return Tr("chat.status.searching");
  }
  if (tool_name == "get_quote") {
    return Tr("chat.status.getting_quote");
  }
  if (tool_name == "blog_articles") {
    // The briefs feed: never show the raw tool name to the user.
    if (status == "running") {
      return Tr("chat.tool.fetching_briefs");
    }
    if (status == "done") {
      return Tr("chat.tool.briefs_fetched");
    }
  }
  if (tool_name == "web_search") {
    if (status == "running") {
      return Tr("chat.tool.searching_web");
    }
    if (status == "done") {
      return Tr("chat.tool.search_complete");
    }
    if (status == "error") {
      return Tr("chat.tool.search_failed");
    }
  }
  if (status == "running") {
    return Tr("chat.tool.running", {{"tool", tool_name}});
  }
  if (status == "done") {
    return Tr("chat.tool.finished", {{"tool", tool_name}});
  }
  return tool_name;
}

/** Result of preparing an image on a worker: the bytes for the request plus a thumbnail file for the UI. */
struct PreparedDraft {
  BriefAiImage image;
  std::string file_path;
  int width = 0;
  int height = 0;
};

Roe<PreparedDraft> PrepareAiImageDraft(const std::string& path, const std::string& profile_dir) {
  auto prepared = PrepareAiImageFromFile(path);
  if (!prepared) {
    return prepared.error();
  }
  PreparedDraft draft;
  draft.image.mime = prepared->mime;
  draft.image.data = prepared->bytes;
  draft.width = prepared->width;
  draft.height = prepared->height;
  if (!profile_dir.empty()) {
    const std::filesystem::path dir = AttachmentViewRoot(profile_dir, kAiImageViewThread);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::filesystem::path file = dir / (util::GenerateUuid() + (prepared->mime == "image/png" ? ".png" : ".jpg"));
    if (!ec) {
      std::ofstream out(file, std::ios::binary | std::ios::trunc);
      out.write(reinterpret_cast<const char*>(prepared->bytes.data()),
                static_cast<std::streamsize>(prepared->bytes.size()));
      out.close();
      if (out) {
        draft.file_path = file.string();
      } else {
        std::filesystem::remove(file, ec);
      }
    }
  }
  return draft;
}

void RemoveSessionFile(const std::string& path) {
  if (!path.empty()) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
  }
}

} // namespace

AgentTurnController::AgentTurnController(AgentTurnHost& host, ChatScreenState& chat,
                                         std::map<std::string, std::vector<MarkdownLink>>& chat_links,
                                         ChatWidgetHost& widgets, WorkingSetController& working_set,
                                         ShellFeedbackPorts& shell_feedback)
    : host_(host),
      chat_(chat),
      chat_links_(chat_links),
      widgets_(widgets),
      working_set_(working_set),
      shell_feedback_(shell_feedback) {
  redirectLogger("ChatController");
}

void AgentTurnController::Tick() {
  FlushStreamingRow();
  FlushHeldAgentSend();
  if (AgentReady() && agent_ports_.poll_events) {
    std::vector<AgentEvent> events;
    agent_ports_.poll_events(events);
    for (const AgentEvent& event : events) {
      HandleAgentEvent(event);
    }
  }
  if (reload_when_idle_ && !(agent_ports_.any_busy && agent_ports_.any_busy())) {
    reload_when_idle_ = false; // reconfiguring under a running turn would rebuild its client and tools
    ReloadAgentConfig();
  }
  RecoverMissedTurnEnd();
  RetryQueueDrain();
  RetryQuietMint();
}

void AgentTurnController::RetryQuietMint() {
  if (!quiet_mint_retry_pending_) {
    return;
  }
  const int64_t since_launch_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - launched_at_).count();
  if (since_launch_ms < kStartupQuietWindowMs) {
    return;
  }
  quiet_mint_retry_pending_ = false;
  RefreshLlmSetupBanner(); // mints again if still keyless; a failure now passes the quiet policy and shows
}

void AgentTurnController::RetryQueueDrain() {
  // DrainQueue runs when a turn ends. If the sessions refused the head (can_start) for a turn the UI never saw, no end
  // may come for it; ask again, at most once a second.
  constexpr auto kDrainRetry = std::chrono::seconds(1);
  if (queue_.Empty()) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (last_drain_retry_ && now - *last_drain_retry_ < kDrainRetry) {
    return;
  }
  last_drain_retry_ = now;
  DrainQueue();
}

void AgentTurnController::RecoverMissedTurnEnd() {
  // Every session path that ends a turn should say so (LoadingChanged false); if one ever does not, the open thread
  // would show "thinking" forever and every other AI send would queue for nothing. A safety net, logged.
  constexpr auto kBusyRecoveryDelay = std::chrono::seconds(2);
  if (!use_llm_ || !agent_ports_.is_busy) {
    busy_without_session_since_.clear();
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  std::vector<std::string> missed;
  for (const std::string& thread : busy_.threads) {
    // A Home composer's turn runs in the Home session.
    if (agent_ports_.is_busy(home_turn_thread_ == thread ? std::string() : thread)) {
      busy_without_session_since_.erase(thread);
      continue;
    }
    const auto [since, first] = busy_without_session_since_.try_emplace(thread, now);
    if (!first && now - since->second >= kBusyRecoveryDelay) {
      missed.push_back(thread);
    }
  }
  for (auto it = busy_without_session_since_.begin(); it != busy_without_session_since_.end();) {
    it = busy_.BusyIn(it->first) ? std::next(it) : busy_without_session_since_.erase(it);
  }
  if (missed.empty()) {
    return;
  }
  for (const std::string& thread : missed) {
    log().warning << "AI busy without a running turn for 2 s: the turn's end was not heard; recovering";
    busy_without_session_since_.erase(thread);
    MarkAgentIdle(thread);
    if (news_turns_.erase(thread) > 0) {
      host_.OnAgentTurnEnded(thread); // the news reader stops waiting too
    }
  }
  DrainQueue();
}

void AgentTurnController::Cancel() {
  if (AgentReady() && agent_ports_.cancel_all) {
    agent_ports_.cancel_all();
  }
}

void AgentTurnController::ForgetThread(const std::string& thread_id) {
  if (thread_id.empty()) {
    return;
  }
  forgotten_threads_.insert(thread_id);
  if (AgentReady() && agent_ports_.cancel && busy_.BusyIn(thread_id)) {
    agent_ports_.cancel(home_turn_thread_ == thread_id ? std::string() : thread_id);
  }
  (void)queue_.Take(thread_id);
  ClearStreamingRow(thread_id);
  news_turns_.erase(thread_id);
  MarkAgentIdle(thread_id);
}

void AgentTurnController::ClearForgottenThreads() {
  forgotten_threads_.clear();
}

void AgentTurnController::Reset() {
  ClearForgottenThreads();
  held_agent_send_.Clear();
  streaming_.clear();
  news_turns_.clear();
  use_llm_ = false;
}

void AgentTurnController::BindPorts(AgentUiPorts ports) {
  agent_ports_ = std::move(ports);
}

bool AgentTurnController::AgentReady() const {
  return agent_ports_.has_session && agent_ports_.has_session();
}

bool AgentTurnController::AgentConfigured() const {
  if (agent_ports_.snapshot) {
    return agent_ports_.snapshot().configured;
  }
  return false;
}

bool AgentTurnController::AgentCloudReady() const {
  if (!AgentReady() || !host_.Store().IsInitialized()) {
    return false;
  }
  const AppConfig& config = host_.Store().Snapshot().config;
  // Mock replies (no base_url) are always usable once the agent session exists.
  if (config.llm.base_url.empty()) {
    return true;
  }
  if (agent_ports_.snapshot) {
    if (!agent_ports_.snapshot().cloud_ready) {
      return false;
    }
  } else if (!AgentConfigured()) {
    return false;
  }
  return AgentHasCredentials();
}

bool AgentTurnController::AgentHasCredentials() const {
  const AppConfig& config = host_.Store().Snapshot().config;
  if (ResolvePreset(config) == "brief") {
    std::string registered;
    std::string guest;
    if (host_.MessagingReady() && host_.Facade()) {
      if (auto identity = host_.Facade()->GetIdentity()) {
        registered = identity->brief_llm_api_key.Reveal();
        guest = identity->brief_llm_guest_api_key.Reveal();
      }
    }
    std::string brief_key = ResolveBriefLlmApiKey(registered, guest);
    if (brief_key.empty()) {
      AppConfig last_probe;
      last_probe.llm = last_agent_runtime_.llm;
      if (ResolvePreset(last_probe) == "brief") {
        brief_key = last_agent_runtime_.llm.api_key.Reveal();
      }
    }
    return !brief_key.empty();
  }
  if (config.llm.require_api_key) {
    return !config.llm.api_key.empty() || !last_agent_runtime_.llm.api_key.empty();
  }
  return true;
}

void AgentTurnController::SendSharedAssistantRelay(const std::string& thread_id, const AtAiMode mode,
                                                   const std::string& plain_text) {
  if (!host_.MessagingIsReady() || plain_text.empty()) {
    return;
  }
  auto thread = host_.Facade()->GetThread(thread_id);
  if (!thread || !*thread) {
    return;
  }

  SendRelayOptions opts;
  opts.sender_contact_id = kAiAssistantContactId;
  opts.generation = "ai_on_behalf";
  opts.ai_invoke_mode = mode == AtAiMode::SharedFull ? "shared_full" : "shared_reply";
  opts.update_preview = true;
  if ((*thread)->kind == ThreadKind::Group) {
    (void)host_.Facade()->SendGroupMessage(thread_id, plain_text, opts);
    return;
  }
  if (!(*thread)->participant_contact_ids.empty()) {
    opts.seq_owner_contact_id = (*thread)->participant_contact_ids.front();
  }
  (void)host_.Facade()->SendUserMessage(thread_id, plain_text, opts);
}

void AgentTurnController::OnAttachAiImage() {
  PickAiImage([this](std::string path) { OnAiImagePicked(std::move(path)); });
}

void AgentTurnController::OnAiImagePicked(std::string path) {
  if (host_.OpenAiPicturePreview(path)) {
    return; // the preview page has it (its queue releases the file)
  }
  StartAiImagePrepare(std::move(path));
}

bool AgentTurnController::MayStartAiPicture(const std::string& queue_thread) {
  // The AI home has no thread yet: the question is whether a new turn may start from it (the open thread, if any).
  const std::string thread_id = queue_thread == ThreadDrafts::kHome ? host_.ActiveThreadId() : queue_thread;
  if (!AgentCloudReady()) {
    UserFeedback::Fail(Tr("ai.image.not_ready"));
    return false;
  }
  if (const TurnStart start = CanStart(thread_id); start != TurnStart::Yes) {
    UserFeedback::Fail(Tr(start == TurnStart::Full ? "chat.ai_queue.image_busy" : "chat.ai_queue.image_busy_here"));
    return false;
  }
  return true;
}

namespace {
/** A thread id no turn ever runs in: the home send asks "may a turn start in a new conversation" with it. */
constexpr const char* kNewHomeThreadProbe = "\x01new-home-thread";
} // namespace

void AgentTurnController::SendAiPicture(const std::string& queue_thread, std::string path, std::string caption,
                                        std::function<void(bool started)> done) {
  PrepareAiImage(std::move(path), [this, queue_thread, caption = std::move(caption),
                                   done = std::move(done)](Roe<PendingAiImage> prepared) mutable {
    if (!prepared) {
      UserFeedback::Fail(Tr(AiImagePrepErrorKey(AiImagePrepErrorOf(prepared.error()))));
      done(false);
      return;
    }
    const std::string thumb = prepared->file_path;
    // The AI home: the conversation is made now, as the first text send from the home composer does (the page it
    // came from is closed; the new thread is the open one). The picture was being prepared meanwhile, so first check
    // that the person is still on the AI home and that a turn may start: when not, nothing is created or switched, the
    // picture and the line go back (done(false): the page keeps them, the line returns to the home composer) and the
    // pill says why. A new thread is not busy, so the checks SendAiImageTo makes are made here on a thread id that is
    // never busy: it cannot refuse a thread made now, and no empty AI thread is ever left behind.
    if (queue_thread == ThreadDrafts::kHome) {
      if (!(host_.InAiComposerContext() && SendStartsHomeConversation(host_.ChromeSnapshot()))) {
        RemoveSessionFile(thumb);
        UserFeedback::Fail(Tr("chat.attach.not_sent_left_chat"));
        done(false);
        return;
      }
      if (const ImageSend block = ImageSendBlock(kNewHomeThreadProbe); block != ImageSend::Started) {
        RemoveSessionFile(thumb);
        UserFeedback::Fail(Tr(block == ImageSend::Full       ? "chat.ai_queue.image_busy"
                              : block == ImageSend::BusyHere ? "chat.ai_queue.image_busy_here"
                                                             : "ai.image.not_ready"));
        done(false);
        return;
      }
      if (!host_.EnsureHomeOutboundSession()) {
        RemoveSessionFile(thumb);
        UserFeedback::Fail(Tr("ai.image.not_ready"));
        done(false);
        return;
      }
    }
    const std::string thread_id = queue_thread == ThreadDrafts::kHome ? host_.ActiveThreadId() : queue_thread;
    const ImageSend sent = SendAiImageTo(thread_id, caption, std::move(*prepared));
    if (sent != ImageSend::Started) {
      RemoveSessionFile(thumb);
      UserFeedback::Fail(Tr(sent == ImageSend::Full       ? "chat.ai_queue.image_busy"
                            : sent == ImageSend::BusyHere ? "chat.ai_queue.image_busy_here"
                                                          : "ai.image.not_ready"));
    }
    done(sent == ImageSend::Started);
  });
}

std::optional<AiImageRef> AgentTurnHost::StoredAiPictureOf(const std::string& message_id) {
  ConversationsFacade* facade = Facade();
  if (!facade || message_id.empty() || !MessagingIsReady()) {
    return std::nullopt;
  }
  auto message = facade->GetMessage(ActiveThreadId(), message_id);
  if (!message || !*message || !(*message)->ai_image_json) {
    return std::nullopt;
  }
  return AiImageRefFromJson(*(*message)->ai_image_json);
}

std::optional<std::string> AgentTurnHost::StoredAiPictureFile(const std::string& thread_id, const AiImageRef& ref) {
  ConversationsFacade* facade = Facade();
  return facade ? facade->AiImageViewPath(thread_id, ref.content_hash, ref.mime) : std::nullopt;
}

bool AgentTurnController::OpenAiPicture(const std::string& message_id,
                                        std::function<void(std::function<void()>)> post_worker,
                                        std::function<void(std::function<void()>)> post_ui) {
  const auto ref = host_.StoredAiPictureOf(message_id);
  if (!ref) {
    return false;
  }
  if (!post_worker) {
    post_worker = [](std::function<void()> work) { AppRuntime::PostWorkerNormal(std::move(work)); };
  }
  if (!post_ui) {
    post_ui = [](std::function<void()> work) { AppRuntime::PostUI(std::move(work)); };
  }
  // The stored copy is the prepared one (<= 1.5 MB): the original is not kept. Materializing its view file is disk work.
  post_worker([this, post_ui = std::move(post_ui), thread_id = host_.ActiveThreadId(), ref = *ref]() {
    auto view = host_.StoredAiPictureFile(thread_id, ref);
    post_ui([this, view = std::move(view)]() {
      if (!view) {
        UserFeedback::Fail(Tr("chat.attachment.not_ready"));
        return;
      }
      host_.OpenPictureFile(*view);
    });
  });
  return true;
}

std::vector<ContextMenuAction> AgentTurnController::HomeAttachActions(std::function<void()> camera,
                                                                      std::function<void()> photos,
                                                                      std::function<void()> file) {
  std::vector<ContextMenuAction> actions;
  actions.push_back(
      {"home_attach_camera", Tr("home.attach.camera"), nullptr, std::move(camera), "../icons/v2/camera.svg"});
  actions.push_back(
      {"home_attach_photo", Tr("home.attach.photo"), nullptr, std::move(photos), "../icons/v2/photo.svg"});
  actions.push_back({"home_attach_file", Tr("chat.attach.file"), nullptr, std::move(file), "../icons/v2/file.svg"});
  return actions;
}

void AgentTurnController::ShowHomeAttachMenu(ui::Element* anchor, const bool above) {
  auto camera = [this]() { CaptureAiPhoto([this](std::string path) { OnAiImagePicked(std::move(path)); }); };
  const auto picker = [this](const bool files_app) {
    return [this, files_app]() {
      PickAiImageFrom(files_app, [this](std::string path) { OnAiImagePicked(std::move(path)); });
    };
  };
  ContextMenuHost::Instance().ShowActionsPopoverLeftAligned(
      anchor, HomeAttachActions(std::move(camera), picker(false), picker(true)), {}, above);
}

void AgentTurnController::PickAiImageFrom(const bool files_app, std::function<void(std::string path)> picked) {
  NativeFileDialogCallback on_picked = [picked = std::move(picked)](std::vector<std::string> paths) {
    AppRuntime::PostUI([picked, paths = std::move(paths)]() mutable {
      if (!paths.empty()) {
        picked(std::move(paths.front()));
      }
    });
  };
  // The assistant reads images only: "Photos" is the library, "File" the Files app's image files.
  if (files_app) {
    ShowOpenImageDocumentDialog(Backend::GetWindow(), std::move(on_picked), /*include_heic=*/true);
  } else {
    ShowOpenImageFileDialog(Backend::GetWindow(), std::move(on_picked), /*include_heic=*/true);
  }
}

void AgentTurnController::PickAiImage(std::function<void(std::string path)> picked) {
  NativeFileDialogCallback on_picked = [picked = std::move(picked)](std::vector<std::string> paths) {
    AppRuntime::PostUI([picked, paths = std::move(paths)]() mutable {
      if (paths.empty()) {
        return;
      }
      picked(std::move(paths.front()));
    });
  };
  if (!Platform::IsMobile()) {
    ShowOpenImageFileDialog(Backend::GetWindow(), std::move(on_picked), /*include_heic=*/true);
    return;
  }
  // Same two ways as a chat; the assistant reads images only, so "File" offers image files.
  host_.ShowAttachChoice(
      [on_picked]() { ShowOpenImageFileDialog(Backend::GetWindow(), on_picked, /*include_heic=*/true); },
      [on_picked]() { ShowOpenImageDocumentDialog(Backend::GetWindow(), on_picked, /*include_heic=*/true); });
}

void AgentTurnController::CaptureAiPhoto(std::function<void(std::string path)> picked) {
  ShowCameraCapture(
      Backend::GetWindow(), CameraCaptureKind::Photo, 0, 0,
      [picked = std::move(picked)](const CameraCaptureOutcome outcome, std::vector<std::string> paths) {
        AppRuntime::PostUI([picked, outcome, paths = std::move(paths)]() mutable {
          if (outcome == CameraCaptureOutcome::Picked && !paths.empty()) {
            picked(std::move(paths.front()));
          } else if (outcome == CameraCaptureOutcome::Unavailable || outcome == CameraCaptureOutcome::Unprocessable) {
            UserFeedback::Fail(Tr("chat.attach.camera_unavailable"));
          }
        });
      });
}

void AgentTurnController::PrepareAiImage(std::string path, std::function<void(Roe<PendingAiImage>)> done) {
  const std::string profile_dir = host_.Facade() ? host_.Facade()->ProfileDataDir() : std::string();
  AppRuntime::PostWorkerNormal([this, path = std::move(path), profile_dir, done = std::move(done)]() mutable {
    Roe<PreparedDraft> result = PrepareAiImageDraft(path, profile_dir);
    ReleasePickedFile(path); // the draft keeps its own copy
    AppRuntime::PostUI([this, result = std::move(result), done = std::move(done)]() mutable {
      if (!result) {
        // Sizes and kinds only in the log: no file name, no path.
        log().warning << "AI image not prepared: kind=" << result.error().code;
        done(result.error());
        return;
      }
      log().info << "AI image ready: " << result->image.data.size() << " bytes";
      done(PendingAiImage{.image = std::move(result->image),
                          .name = {},
                          .file_path = std::move(result->file_path),
                          .width = result->width,
                          .height = result->height});
    });
  });
}

void AgentTurnController::DropAiImage(const PendingAiImage& image) {
  RemoveSessionFile(image.file_path);
}

AgentTurnController::ImageSend AgentTurnController::ImageSendBlock(const std::string& thread_id) const {
  if (thread_id.empty() || !host_.MessagingIsReady() || !agent_ports_.submit_image_to_thread || !AgentCloudReady()) {
    return ImageSend::Unavailable;
  }
  if (const TurnStart start = CanStart(thread_id); start != TurnStart::Yes) {
    return start == TurnStart::Full ? ImageSend::Full : ImageSend::BusyHere;
  }
  return host_.Facade() ? ImageSend::Started : ImageSend::Unavailable;
}

AgentTurnController::ImageSend AgentTurnController::SendAiImageTo(const std::string& thread_id, const std::string& text,
                                                                  PendingAiImage image) {
  if (const ImageSend block = ImageSendBlock(thread_id); block != ImageSend::Started) {
    return block;
  }
  StartPreparedImageSend(thread_id, text, std::move(image));
  return ImageSend::Started;
}

void AgentTurnController::StartAiImagePrepare(std::string path) {
  DiscardPendingAiImage();
  const uint64_t generation = ++image_prepare_generation_;
  std::string name = std::filesystem::path(path).filename().string();
  chat_.image_chip = true;
  chat_.image_preparing = true;
  chat_.image_thumb_ready = false;
  chat_.image_thumb_src = "";
  chat_.image_draft_name = name.c_str();
  host_.SyncComposerInputState();
  DirtyChatChrome();
  DirtyChatHeader();

  const std::string profile_dir = host_.Facade() ? host_.Facade()->ProfileDataDir() : std::string();
  // Decoding and re-encoding a photo is blocking work: off the UI thread, reply on it.
  AppRuntime::PostWorkerNormal(
      [this, path = std::move(path), profile_dir, generation, name = std::move(name)]() mutable {
        Roe<PreparedDraft> result = PrepareAiImageDraft(path, profile_dir);
        ReleasePickedFile(path); // the draft keeps its own copy
        AppRuntime::PostUI([this, generation, name = std::move(name), result = std::move(result)]() mutable {
          if (generation != image_prepare_generation_) {
            if (result) {
              RemoveSessionFile(result->file_path); // removed or replaced while it was being prepared
            }
            return;
          }
          chat_.image_preparing = false;
          if (!result) {
            // Sizes and kinds only in the log: no file name, no path.
            log().warning << "AI image not prepared: kind=" << result.error().code;
            chat_.image_chip = false;
            chat_.image_draft_name = "";
            host_.SyncComposerInputState();
            DirtyChatChrome();
            DirtyChatHeader();
            UserFeedback::Fail(Tr(AiImagePrepErrorKey(AiImagePrepErrorOf(result.error()))));
            return;
          }
          log().info << "AI image ready: " << result->image.data.size() << " bytes";
          pending_image_ = PendingAiImage{.image = std::move(result->image),
                                          .name = std::move(name),
                                          .file_path = std::move(result->file_path),
                                          .width = result->width,
                                          .height = result->height};
          chat_.image_thumb_ready = !pending_image_->file_path.empty();
          chat_.image_thumb_src = pending_image_->file_path.c_str();
          host_.SyncComposerInputState();
          DirtyChatChrome();
          DirtyChatHeader();
        });
      });
}

void AgentTurnController::DiscardPendingAiImage() {
  ++image_prepare_generation_;
  if (pending_image_) {
    RemoveSessionFile(pending_image_->file_path);
    pending_image_.reset();
  }
  if (!chat_.image_chip && !chat_.image_preparing) {
    return;
  }
  chat_.image_chip = false;
  chat_.image_preparing = false;
  chat_.image_thumb_ready = false;
  chat_.image_thumb_src = "";
  chat_.image_draft_name = "";
  host_.SyncComposerInputState();
  DirtyChatChrome();
  DirtyChatHeader();
}

void AgentTurnController::StashPendingImage(const std::string& key) {
  if (chat_.image_preparing) {
    DiscardPendingAiImage(); // still being prepared: nothing to keep yet
    return;
  }
  if (!pending_image_) {
    return;
  }
  ForgetPendingImage(key); // at most one kept per conversation
  stashed_images_.emplace(key, std::move(*pending_image_));
  pending_image_.reset();
  chat_.image_chip = false;
  chat_.image_thumb_ready = false;
  chat_.image_thumb_src = "";
  chat_.image_draft_name = "";
  host_.SyncComposerInputState();
  DirtyChatChrome();
  DirtyChatHeader();
}

void AgentTurnController::RestorePendingImage(const std::string& key) {
  auto it = stashed_images_.find(key);
  if (it == stashed_images_.end()) {
    return;
  }
  DiscardPendingAiImage();
  pending_image_ = std::move(it->second);
  stashed_images_.erase(it);
  chat_.image_chip = true;
  chat_.image_preparing = false;
  chat_.image_thumb_ready = !pending_image_->file_path.empty();
  chat_.image_thumb_src = pending_image_->file_path.c_str();
  chat_.image_draft_name = pending_image_->name.c_str();
  host_.SyncComposerInputState();
  DirtyChatChrome();
  DirtyChatHeader();
}

void AgentTurnController::ForgetPendingImage(const std::string& key) {
  auto it = stashed_images_.find(key);
  if (it == stashed_images_.end()) {
    return;
  }
  RemoveSessionFile(it->second.file_path);
  stashed_images_.erase(it);
}

void AgentTurnController::ForgetAllPendingImages() {
  for (auto& [key, image] : stashed_images_) {
    RemoveSessionFile(image.file_path);
  }
  stashed_images_.clear();
  DiscardPendingAiImage();
}

bool AgentTurnController::SendImageQuestion(const std::string& text) {
  if (!host_.MessagingIsReady() || !host_.Facade() || !pending_image_ || !agent_ports_.submit_image_to_thread) {
    return false;
  }
  if (!AgentCloudReady()) {
    RefreshLlmSetupBanner();
    return false;
  }
  if (const TurnStart start = CanStart(host_.ActiveThreadId()); start != TurnStart::Yes) {
    // A picture is not queued (it lives in this composer only): the chip and the question stay for later.
    UserFeedback::Fail(Tr(start == TurnStart::Full ? "chat.ai_queue.image_busy" : "chat.ai_queue.image_busy_here"));
    return false;
  }
  // Taken out first: opening the AI thread from Home switches threads, which discards a pending image.
  PendingAiImage image = std::move(*pending_image_);
  pending_image_.reset();
  // Only from the AI page's own composer: in a conversation open over it the picture goes to that conversation.
  if (SendStartsHomeConversation(host_.ChromeSnapshot()) && !host_.EnsureHomeOutboundSession()) {
    pending_image_ = std::move(image);
    return false;
  }
  chat_.image_chip = false;
  chat_.image_thumb_ready = false;
  chat_.image_thumb_src = "";
  chat_.image_draft_name = "";
  StartPreparedImageSend(host_.ActiveThreadId(), text, std::move(image));
  return true;
}

void AgentTurnController::StartPreparedImageSend(const std::string& thread_id, const std::string& text,
                                                 PendingAiImage image) {
  const std::string question = text.empty() ? Tr("chat.image.default_question") : text;
  const std::string message_id = util::GenerateUuid();
  widgets_.ExpireOpenForms();
  DirtyChatTurns();
  chat_.status = "";
  MarkAgentBusy(thread_id);
  (void)host_.Facade()->NameAiThreadFromFirstMessage(thread_id, question);
  host_.UpdateSidebarPreview(question);
  DirtyChatChrome();
  DirtyChatHeader();
  // The image is kept like a received attachment (private CAS + this thread's view file) and the message
  // stores a reference to it, so the bubble can show it after a restart. Hashing, encrypting and writing
  // ~1.5 MB is blocking work: off the UI thread, submit from the reply. If the store fails the question
  // still goes out and the bubble shows only the marker.
  ConversationsFacade* facade = host_.Facade();
  AppRuntime::PostWorkerNormal(
      [this, facade, thread_id, text, question, message_id, image = std::move(image)]() mutable {
        auto stored = facade->StoreAiImage(thread_id, image.image.data, image.image.mime);
        AppRuntime::PostUI([this, thread_id, text, question, message_id, image = std::move(image),
                            stored = std::move(stored)]() mutable {
          std::string ai_image_json;
          if (stored) {
            ai_image_json = AiImageRefToJson(AiImageRef{.content_hash = std::move(stored->content_hash),
                                                        .mime = image.image.mime,
                                                        .width = image.width,
                                                        .height = image.height});
          } else {
            log().warning << "AI image not stored: " << AppError::Log(stored.error());
          }
          SubmitStoredImageQuestion(thread_id, text, question, message_id, std::move(image), std::move(ai_image_json));
        });
      });
}

void AgentTurnController::SubmitStoredImageQuestion(const std::string& thread_id, const std::string& text,
                                                    const std::string& question, const std::string& message_id,
                                                    PendingAiImage image, std::string ai_image_json) {
  if (!agent_ports_.submit_image_to_thread) {
    RemoveSessionFile(image.file_path);
    return;
  }
  log().info << "Submitting an image question to the agent session";
  // The bytes are copied (about 1.5 MB at most) so a question the session does not take can be given back whole.
  const SubmitOutcome outcome = agent_ports_.submit_image_to_thread(
      thread_id, question,
      AgentImageTurn{.image = image.image, .message_id = message_id, .ai_image_json = std::move(ai_image_json)});
  if (outcome == SubmitOutcome::Started) {
    RemoveSessionFile(image.file_path); // the composer's preview; the thread's view file takes over
    return;
  }
  // Another turn took the slot while the image was stored (the UI's own busy state normally prevents it): the
  // picture and the question go back to that chat's composer, and "busy" there ends.
  log().warning << "Image question not started (outcome " << static_cast<int>(outcome) << "): given back";
  if (busy_.BusyIn(thread_id)) {
    MarkAgentIdle(thread_id);
  }
  if (!text.empty()) {
    host_.PutBackDraft(thread_id, text);
  }
  if (thread_id == host_.ActiveThreadId() && !pending_image_ && !chat_.image_preparing) {
    pending_image_ = std::move(image);
    chat_.image_chip = true;
    chat_.image_thumb_ready = !pending_image_->file_path.empty();
    chat_.image_thumb_src = pending_image_->file_path.c_str();
    chat_.image_draft_name = pending_image_->name.c_str();
    host_.SyncComposerInputState();
    DirtyChatChrome();
    DirtyChatHeader();
  } else if (stashed_images_.count(thread_id) == 0) {
    stashed_images_.emplace(thread_id, std::move(image)); // shown when that chat is opened again
  } else {
    RemoveSessionFile(image.file_path); // that chat already keeps a picture of its own
  }
  UserFeedback::Fail(Tr(outcome == SubmitOutcome::Full ? "chat.ai_queue.image_busy" : "chat.ai_queue.image_busy_here"));
}

void AgentTurnController::DecorateAiImageRows(std::vector<MessageDisplayRow>& rows,
                                              const std::string& thread_id) const {
  // Only the user's own questions in an AI thread carry the marker; a peer's or the AI's text that
  // happens to start with it is left alone.
  if (!host_.Facade()) {
    return;
  }
  std::optional<Thread> thread;
  if (thread_id.empty()) {
    if (auto active = host_.Facade()->GetActiveThread()) {
      thread = *active;
    }
  } else if (auto found = host_.Facade()->GetThread(thread_id); found && *found) {
    thread = **found;
  }
  if (!thread || thread->kind != ThreadKind::Ai) {
    return;
  }
  for (MessageDisplayRow& row : rows) {
    if (row.row_class != "message-row-user") {
      continue;
    }
    std::string rml = row.content_rml.c_str();
    if (rml.find(kAiImageTurnMarker) == std::string::npos) {
      continue;
    }
    // The message references the stored image (private CAS); the view file is materialized on demand.
    // Without a reference (older questions, a failed store) or while locked only the marker remains.
    std::string src;
    int width = 0;
    int height = 0;
    if (const auto ref = AiImageRefFromJson(row.ai_image_json)) {
      if (const auto view = host_.Facade()->AiImageViewPath(thread->id, ref->content_hash, ref->mime)) {
        src = StructuredTextParser::EscapeText(*view);
        width = ref->width;
        height = ref->height;
      }
    }
    row.content_rml =
        DecorateAiImageBubble(std::move(rml), src, width, height, Tr("chat.image.marker"), row.message_id.c_str())
            .c_str();
  }
}

void AgentTurnController::OnAssistantDelta(const AgentEvent& event) {
  if (!host_.MessagingIsReady()) {
    return;
  }
  const std::string thread_id = EventThread(event); // a Home turn streams into the chat it shows in
  if (thread_id.empty()) {
    return; // a Home turn with no chat to show in: never the open one
  }
  if (ReadingNews(thread_id)) {
    host_.OnNewsReadText(thread_id, event.text); // the reader shows it; never a bubble in the chat
    return;
  }
  const auto it = streaming_.find(thread_id);
  if (it == streaming_.end() || it->second.row_id != "streaming-" + event.entry_id) {
    ClearStreamingRow(thread_id);
    StreamingRow& row = streaming_[thread_id];
    row.row_id = "streaming-" + event.entry_id;
    row.thread_id = thread_id;
  }
  StreamingRow& row = streaming_[thread_id];
  row.text = event.text;
  row.dirty = true;
  FlushStreamingRow();
}

void AgentTurnController::FlushStreamingRow() {
  const auto now = std::chrono::steady_clock::now();
  for (auto& [thread_id, row] : streaming_) {
    if (thread_id != host_.ActiveThreadId()) {
      continue; // another chat's answer only gathers text; it is rendered when that chat is shown
    }
    bool changed = false;
    if (row.dirty && ShouldRenderStreamDelta(row.last_render, now)) {
      ChatAnswerRml answer = BuildMarkdownAnswer(row.text);
      row.rml = ApplyLangAttribute(R"(<div class="bubble bubble-assistant")", row.text) + R"( selectable="text">)" +
                InjectEntryPlaceholders(answer.rml, row.row_id) + "</div>";
      chat_links_[row.row_id] = std::move(answer.links);
      row.last_render = now;
      row.dirty = false;
      changed = true;
    }
    if (row.rml.empty()) {
      continue;
    }
    // Row rebuilds (scroller paging, thread sync) drop the synthetic row; put it back.
    if (chat_.messages.empty() || std::string(chat_.messages.back().message_id.c_str()) != row.row_id) {
      MessageDisplayRow message;
      message.message_id = row.row_id.c_str();
      message.row_class = "message-row-ai";
      chat_.messages.push_back(std::move(message));
      changed = true;
    }
    if (changed) {
      chat_.messages.back().content_rml = row.rml.c_str();
      DirtyChatTurns();
    }
  }
}

void AgentTurnController::ClearStreamingRow(const std::string& thread_id) {
  const auto it = streaming_.find(thread_id);
  if (it == streaming_.end()) {
    return;
  }
  chat_links_.erase(it->second.row_id);
  streaming_.erase(it);
}

std::string AgentTurnController::EventThread(const AgentEvent& event) const {
  return event.thread_id.empty() ? home_turn_thread_.value_or(std::string()) : event.thread_id;
}

void AgentTurnController::OnStopTurn() {
  // The stop key only shows in a thread whose turn runs, and stops that one: the other chats go on answering.
  const std::string& thread_id = host_.ActiveThreadId();
  if (!busy_.BusyIn(thread_id)) {
    log().debug << "Stop ignored: no turn runs in the open thread";
    return;
  }
  if (AgentReady() && agent_ports_.cancel) {
    agent_ports_.cancel(home_turn_thread_ == thread_id ? std::string() : thread_id);
  }
}

SubmitOutcome AgentTurnController::StartNewsRead(const std::string& thread_id, const std::string& request_text,
                                                 const std::string& title, const bool retry) {
  if (thread_id.empty() || !AgentReady() || !agent_ports_.submit_news_read) {
    return SubmitOutcome::Ignored;
  }
  const SubmitOutcome outcome = agent_ports_.submit_news_read(thread_id, request_text, title, retry);
  if (outcome != SubmitOutcome::Started) {
    return outcome;
  }
  news_turns_.insert(thread_id);
  step_status_[thread_id] = Tr("chat.news.reading", {{"title", title}});
  MarkAgentBusy(thread_id);
  return outcome;
}

void AgentTurnController::SubmitHomeQuestion(const std::string& thread_id, const std::string& text,
                                             std::optional<std::string> payload) {
  if (!agent_ports_.submit) {
    return;
  }
  if (agent_ports_.submit(text, std::move(payload)) != SubmitOutcome::Started) {
    log().info << "Home question not started: a turn still runs there; the text goes back to the composer";
    host_.PutBackDraft(thread_id, text);
    return;
  }
  MarkAgentBusy(thread_id);      // "thinking" shows in the chat it was typed in
  home_turn_thread_ = thread_id; // but it runs in the Home session: stop and recovery ask that one
  NoteHomeTurnStarted();
}

void AgentTurnController::NoteHomeTurnStarted() {
  if (agent_ports_.home_turn) {
    home_turn_ = std::max(home_turn_, agent_ports_.home_turn());
  }
}

std::string AgentTurnController::StreamingText(const std::string& thread_id) const {
  const auto it = streaming_.find(thread_id);
  return it == streaming_.end() ? std::string() : it->second.text;
}

std::string AgentTurnController::QueuedText(const std::string& thread_id) const {
  const QueuedAgentSend* queued = queue_.Find(thread_id);
  return queued ? queued->text : std::string();
}

TurnStart AgentTurnController::CanStart(const std::string& thread_id) const {
  if (busy_.BusyIn(thread_id)) {
    return TurnStart::BusyHere;
  }
  if (!use_llm_ && busy_.Any()) {
    return TurnStart::Full; // the mock assistant has one reply slot
  }
  return agent_ports_.can_start ? agent_ports_.can_start(thread_id) : TurnStart::Yes;
}

void AgentTurnController::MarkAgentBusy(const std::string& thread_id) {
  if (thread_id.empty()) {
    log().warning << "AI turn without a thread: \"thinking\" is shown nowhere";
    return;
  }
  busy_.threads.insert(thread_id);
  RefreshBusyForActiveThread();
}

void AgentTurnController::MarkAgentIdle(const std::string& thread_id) {
  busy_.threads.erase(thread_id);
  step_status_.erase(thread_id);
  if (home_turn_thread_ == thread_id) {
    home_turn_thread_.reset();
  }
  RefreshBusyForActiveThread();
}

void AgentTurnController::RefreshBusyForActiveThread() {
  const std::string& thread_id = host_.ActiveThreadId();
  // "Thinking" (and the step it is at) only in a conversation whose turn runs.
  const bool here = busy_.BusyIn(thread_id);
  chat_.loading = here;
  const auto step = step_status_.find(thread_id);
  chat_.status = here && step != step_status_.end() ? ui::String(step->second.c_str()) : ui::String{};
  const QueuedAgentSend* queued = queue_.Find(thread_id);
  chat_.has_queued = queued != nullptr;
  // Said above the composer only when a question here would have to wait for another chat's answer.
  chat_.busy_elsewhere = !here && busy_.Any() && CanStart(thread_id) == TurnStart::Full;
  chat_.queued_text = queued ? queued->text.c_str() : "";
  const size_t cap = agent_ports_.max_thread_turns ? agent_ports_.max_thread_turns() : 1;
  chat_.queued_note = cap > 1 ? Tr("chat.ai_queue.pending_cap", {{"count", std::to_string(cap)}}).c_str()
                              : Tr("chat.ai_queue.pending").c_str();
  host_.ShellSetActivity(here, here ? chat_.status : ui::String{});
  DirtyChatChrome();
}

bool AgentTurnController::QueueSend(QueuedAgentSend item) {
  if (!queue_.Enqueue(std::move(item))) {
    return false;
  }
  log().info << "AI send queued: as many chats as allowed are being answered (" << queue_.Size() << " waiting)";
  RefreshBusyForActiveThread();
  DrainQueue(); // a turn may have ended while a dialog was open (e.g. the "@ai+" confirm): nothing else would start it
  return true;
}

std::optional<QueuedAgentSend> AgentTurnController::TakeQueued(const std::string& thread_id) {
  auto item = queue_.Take(thread_id);
  if (item) {
    RefreshBusyForActiveThread();
  }
  return item;
}

void AgentTurnController::DrainQueue() {
  if (draining_) {
    return;
  }
  draining_ = true;
  // Sends whose own thread still answers wait for that turn; the ones behind them may go first.
  std::vector<QueuedAgentSend> skipped;
  while (std::optional<QueuedAgentSend> item = queue_.PopFront()) {
    const TurnStart start = CanStart(item->thread_id);
    if (start == TurnStart::BusyHere) {
      skipped.push_back(std::move(*item));
      continue;
    }
    if (start == TurnStart::Full) {
      if (!queue_held_) { // asked again every second while it waits: said once
        log().debug << "Queued AI send kept: as many chats as allowed are being answered";
        queue_held_ = true;
      }
      queue_.PushFront(std::move(*item));
      break;
    }
    const QueuedSendOutcome outcome = host_.RunQueuedAgentSend(*item);
    if (outcome == QueuedSendOutcome::Busy) {
      if (!queue_held_) {
        log().debug << "Queued AI send put back: the assistant is still busy";
        queue_held_ = true;
      }
      queue_.PushFront(std::move(*item));
      break;
    }
    queue_held_ = false;
    if (outcome == QueuedSendOutcome::NotStarted) {
      log().info << "Queued AI send did not start a turn; going on with the next one";
    }
  }
  for (auto it = skipped.rbegin(); it != skipped.rend(); ++it) {
    queue_.PushFront(std::move(*it)); // back at the head, in their order
  }
  draining_ = false;
  RefreshBusyForActiveThread();
}

void AgentTurnController::SubmitForm(const std::string& entry_id, const std::string& form_id) {
  if (chat_.loading) {
    return;
  }
  const auto submission = widgets_.TrySubmit(entry_id, form_id);
  if (!submission) {
    log().warning << "Ignoring submit for inactive or expired form: " << entry_id << "/" << form_id;
    return;
  }
  working_set_.Clear();
  host_.SyncDisplayFromThread();
  host_.SendUserText(submission->display_text, submission->payload);
}

void AgentTurnController::CalendarPrev(const std::string& entry_id) {
  if (!widgets_.ShiftCalendar(entry_id, -1)) {
    return;
  }
  if (working_set_.ActiveEntryId() == entry_id) {
    working_set_.SyncWidgetBindings(entry_id);
  }
  host_.SyncDisplayFromThread();
}

void AgentTurnController::CalendarNext(const std::string& entry_id) {
  if (!widgets_.ShiftCalendar(entry_id, 1)) {
    return;
  }
  if (working_set_.ActiveEntryId() == entry_id) {
    working_set_.SyncWidgetBindings(entry_id);
  }
  host_.SyncDisplayFromThread();
}

void AgentTurnController::SelectCalendarDay(const std::string& entry_id, const std::string& iso_date) {
  if (chat_.loading) {
    return;
  }
  if (!widgets_.IsCalendarDayAvailable(entry_id, iso_date)) {
    return;
  }
  host_.SendUserText("Selected " + iso_date);
}

void AgentTurnController::SendChatAction(const std::string& entry_id, int action_index) {
  if (chat_.loading || action_index < 0 || !host_.MessagingIsReady()) {
    return;
  }

  std::optional<TranscriptChatAction> resolved = working_set_.LookupChatAction(entry_id, action_index);
  if (!resolved) {
    const std::string thread_id = host_.ActiveThreadId();
    auto found = host_.Facade()->GetMessage(thread_id, entry_id);
    if (found && found->has_value()) {
      const ThreadMessage& message = **found;
      if (action_index >= static_cast<int>(message.chat_actions.size())) {
        log().warning << "Chat action index out of range: entry=" << entry_id << " index=" << action_index
                      << " size=" << message.chat_actions.size();
        return;
      }
      resolved = message.chat_actions[static_cast<size_t>(action_index)];
    }
  }

  if (!resolved) {
    log().warning << "Chat action entry not found: " << entry_id << " thread=" << host_.ActiveThreadId()
                  << " working_set_entry=" << working_set_.ActiveEntryId();
    return;
  }

  // "Show more" of a people list reveals more rows of the same list in place: no new turn, no network.
  // Deferred like the actions below: the re-render replaces the button that was clicked.
  if (const auto payload = resolved->payload ? TryParseObject(*resolved->payload) : std::nullopt;
      payload && payload->getString("type").value_or("") == kShowMoreRowsActionType) {
    const size_t block_index = payload->getNonNegInt("block").value_or(0);
    const size_t step = payload->getNonNegInt("step").value_or(0);
    AppRuntime::PostUI([this, entry_id, block_index, step]() { ShowMoreRows(entry_id, block_index, step); });
    return;
  }

  // Copy by value: layout-mutating actions close the working set / remount panes. Doing that
  // synchronously destroys the click target and leaves RmlUi data views with dangling aliases
  // ("Variable address not found" → segfault). Defer like SettingsController section open.
  const std::string action_message = resolved->message;
  const std::optional<std::string> action_payload = resolved->payload;
  const bool close_working_set = working_set_.ShouldCloseForAction(action_payload);
  AppRuntime::PostUI([this, action_message, action_payload, close_working_set, entry_id]() {
    if (close_working_set) {
      working_set_.Clear();
    }
    host_.HandleLocalAction(action_message, action_payload, entry_id);
  });
}

void AgentTurnController::ShowMoreRows(const std::string& entry_id, const size_t block_index, const size_t step) {
  if (chat_.loading || !host_.MessagingIsReady()) {
    return;
  }
  const std::string thread_id = host_.ActiveThreadId();
  auto found = host_.Facade()->GetMessage(thread_id, entry_id);
  if (!found || !found->has_value()) {
    return;
  }
  ThreadMessage message = **found;
  auto expanded = RevealMoreRowsInBlocksJson(message.text, block_index, step, LocalizedPeopleDiscoveryLabels());
  if (!expanded) {
    log().warning << "Show more: no hidden rows in entry=" << entry_id << " block=" << block_index;
    return;
  }
  if (expanded->size() > kMaxComposeTextBytes) {
    log().warning << "Show more: expanded text too large for the store, entry=" << entry_id;
    return;
  }
  const ParseResult parsed =
      StructuredTextParser::ParseBlocksJson(*expanded, InferResponseGoalFromBlocksJson(*expanded));
  if (!parsed.ok) {
    log().warning << "Show more: re-render failed for entry=" << entry_id << ": " << parsed.error;
    return;
  }

  // Re-render this message only, as FinishAssistantReply stored it (bubble, actions, panel snapshot); the
  // stored document carries the new `visible`, so the expansion survives a restart. No turn, no preview.
  std::vector<TranscriptChatAction> chat_actions;
  chat_actions.reserve(parsed.chat_actions.size());
  for (const ParsedChatAction& action : parsed.chat_actions) {
    chat_actions.push_back({action.label, action.message, action.payload});
  }
  const std::vector<WorkingSetCandidate> candidates =
      working_set_.HydrateCandidates(parsed.working_set_candidates, entry_id);
  std::string hydrated = InjectEntryPlaceholders(parsed.rml, entry_id);
  if (candidates.empty()) {
    hydrated = HydrateChatActionButtons(hydrated, chat_actions);
  }
  message.text = std::move(*expanded);
  message.content_rml = ApplyLangAttribute(R"(<div class="bubble bubble-assistant")", message.text) +
                        R"( selectable="text">)" + hydrated + "</div>";
  message.chat_actions = chat_actions;
  message.working_set_json =
      candidates.empty() ? std::nullopt : std::optional<std::string>(WorkingSetCandidatesToJson(candidates));
  if (auto updated = host_.Facade()->UpdateMessage(message); !updated) {
    log().warning << "Show more: could not store entry=" << entry_id << ": " << updated.error().message;
    return;
  }

  working_set_.ApplyFromParse(entry_id, candidates, std::move(chat_actions));
  host_.SyncDisplayFromThread();
  DirtyChat();
}

void AgentTurnController::CloseApprovalCard(const std::string& thread_id, const std::string& given_entry_id,
                                            const ApprovalOutcome outcome, const std::string& approval_id) {
  if (!host_.MessagingIsReady()) {
    return;
  }
  const std::string target_thread = thread_id.empty() ? host_.ActiveThreadId() : thread_id;
  // A shared "@ai+" card was stored by the UI, so the session does not know its id: find it by its request.
  const std::string entry_id =
      !given_entry_id.empty() ? given_entry_id : FindApprovalCardEntry(*host_.Facade(), target_thread, approval_id);
  if (entry_id.empty()) {
    log().info << "Permission card not found to rewrite (thread has no card for that request)";
    return;
  }
  if (!CloseApprovalCardInStore(*host_.Facade(), target_thread, entry_id, outcome)) {
    log().warning << "Permission card not rewritten: entry=" << entry_id;
    return;
  }
  working_set_.ApplyFromParse(entry_id, {}, {}); // the old buttons must not resolve any more
  if (target_thread == host_.ActiveThreadId()) {
    host_.SyncDisplayFromThread();
  }
  DirtyChat();
}

void AgentTurnController::FinishAssistantReply(const std::string& entry_id, const std::string& raw_output,
                                               const bool from_llm, const std::string& finish_reason,
                                               const std::string& thread_id, ResponseGoal response_goal,
                                               RenderMode render_mode, const AtAiMode shared_ai_mode,
                                               const std::vector<BriefAiSource>& sources,
                                               const std::string& answer_kind) {
  if (thread_id.empty()) {
    log().warning << "AI answer with no chat to go in dropped (never stored in the open chat)";
    return;
  }
  const bool markdown = render_mode == RenderMode::Markdown;
  if (!from_llm && !markdown) {
    response_goal = InferResponseGoalFromBlocksJson(raw_output);
  }

  ChatAnswerRml markdown_answer;
  std::string answer_text;
  ParseResult parsed;
  const bool shared = shared_ai_mode == AtAiMode::SharedReply || shared_ai_mode == AtAiMode::SharedFull;
  if (markdown) {
    // A news item opens the reader only in the AI assistant's own answers in an AI conversation (never in a chat with
    // a person, where "@ai" answers land too). ChatController::OpenChatLinkIn decides the same way after a restart.
    bool ai_thread = false;
    if (host_.Facade() && !shared) {
      auto thread = host_.Facade()->GetThread(thread_id);
      ai_thread = thread && *thread && (*thread)->kind == ThreadKind::Ai;
    }
    // Cap the body first and append the link after: cutting the finished text at the store's limit
    // would drop exactly the trailing details link that the link table is rebuilt from.
    answer_text = WithDetailsLink(
        StructuredTextParser::StorableText(raw_output, kMaxComposeTextBytes - kDetailsLinkHeadroomBytes), sources,
        Tr("chat.view_details"), ai_thread && answer_kind == "news_pick");
    markdown_answer = BuildMarkdownAnswer(answer_text, ai_thread);
    parsed.ok = true;
    parsed.rml = markdown_answer.rml;
  } else {
    parsed = from_llm ? StructuredTextParser::ParseFromLlmOutput(raw_output, response_goal, render_mode)
                      : StructuredTextParser::ParseBlocksJson(raw_output, response_goal, render_mode);
  }
  if (!parsed.ok) {
    log().warning << "Failed to parse assistant reply: " << parsed.error;
    if (from_llm && !finish_reason.empty()) {
      log().warning << "LLM finish_reason: " << finish_reason;
    }
    if (host_.MessagingIsReady()) {
      auto found = host_.Facade()->GetMessage(thread_id, entry_id);
      if (found && found->has_value()) {
        ThreadMessage message = **found;
        message.content_rml = ApplyLangAttribute(R"(<div class="bubble bubble-assistant")", parsed.error) +
                              R"( selectable="text"><p class="error">)" +
                              StructuredTextParser::EscapeText(parsed.error) + "</p></div>";
        (void)host_.Facade()->UpdateMessage(message);
      }
    }
  } else {
    for (const std::string& warning : parsed.warnings) {
      log().warning << "Skipped block in assistant reply: " << warning;
    }

    if (!parsed.widget_inits.empty()) {
      widgets_.Initialize(entry_id, parsed.widget_inits);
    }

    std::vector<TranscriptChatAction> chat_actions;
    chat_actions.reserve(parsed.chat_actions.size());
    for (const ParsedChatAction& action : parsed.chat_actions) {
      chat_actions.push_back({action.label, action.message, action.payload});
    }

    // Working-set / bubble buttons must key send_chat_action to the ThreadMessage that
    // actually stores chat_actions — not a stale agent entry id when we append a new row.
    std::string action_entry_id = entry_id;
    const std::string& active_thread = thread_id;
    bool message_exists = false;
    if (host_.MessagingIsReady() && !action_entry_id.empty()) {
      auto found = host_.Facade()->GetMessage(active_thread, action_entry_id);
      message_exists = found && found->has_value();
    }
    if (host_.MessagingIsReady() && !message_exists) {
      action_entry_id = util::GenerateUuid();
    }

    std::string hydrated = InjectEntryPlaceholders(parsed.rml, action_entry_id);
    std::vector<WorkingSetCandidate> working_set_candidates =
        working_set_.HydrateCandidates(parsed.working_set_candidates, action_entry_id);
    // Panel owns long_list row actions; only inline chips for chat-only replies.
    if (working_set_candidates.empty()) {
      hydrated = HydrateChatActionButtons(hydrated, chat_actions);
    }

    std::optional<std::string> working_set_json;
    if (!working_set_candidates.empty()) {
      working_set_json = WorkingSetCandidatesToJson(working_set_candidates);
    }

    const std::string assistant_open =
        ApplyLangAttribute(R"(<div class="bubble bubble-assistant")", raw_output) + R"( selectable="text">)";
    log().debug << "assistant bubble markup length=" << hydrated.size();

    // A shared answer ("@ai+" / "@ai++") is stored once, by the relay below, as the "AI · shared" message
    // the peer also sees; a second local copy showed the same text twice (Kenneth 2026-10-28).
    if (host_.MessagingIsReady() && !shared) {
      if (message_exists) {
        auto found = host_.Facade()->GetMessage(active_thread, action_entry_id);
        if (found && found->has_value()) {
          ThreadMessage message = **found;
          if (markdown) {
            // The session stored the raw answer; the details link must be in the stored text too,
            // or the link table cannot be rebuilt from it after a restart.
            message.text = StructuredTextParser::StorableText(answer_text);
          }
          message.content_rml = assistant_open + hydrated + "</div>";
          message.chat_actions = chat_actions;
          message.working_set_json = working_set_json;
          (void)host_.Facade()->UpdateMessage(message);
        }
      } else {
        ThreadMessage ai_message;
        ai_message.id = action_entry_id;
        ai_message.thread_id = active_thread;
        ai_message.sender_contact_id = kAiAssistantContactId;
        ai_message.text = StructuredTextParser::StorableText(markdown ? answer_text : raw_output);
        ai_message.content_rml = assistant_open + hydrated + "</div>";
        ai_message.chat_actions = chat_actions;
        ai_message.working_set_json = working_set_json;
        ai_message.timestamp = util::NowUnixMs();
        ai_message.transport = MessageTransport::Local;
        if (auto appended = host_.Facade()->AppendMessage(ai_message)) {
          if (!appended->id.empty()) {
            action_entry_id = appended->id;
            if (action_entry_id != ai_message.id) {
              hydrated = InjectEntryPlaceholders(parsed.rml, action_entry_id);
              working_set_candidates = working_set_.HydrateCandidates(parsed.working_set_candidates, action_entry_id);
              if (working_set_candidates.empty()) {
                hydrated = HydrateChatActionButtons(hydrated, chat_actions);
              }
              if (!working_set_candidates.empty()) {
                working_set_json = WorkingSetCandidatesToJson(working_set_candidates);
              }
              ai_message.id = action_entry_id;
              ai_message.content_rml = assistant_open + hydrated + "</div>";
              ai_message.working_set_json = working_set_json;
              (void)host_.Facade()->UpdateMessage(ai_message);
            }
          }
        } else {
          log().warning << "Failed to append assistant message for chat actions: " << appended.error().message;
        }
      }
      (void)host_.Facade()->UpdatePreview(active_thread, parsed.rml, /*assistant_text=*/true);
    }

    if (markdown) {
      chat_links_[action_entry_id] = std::move(markdown_answer.links);
    }

    working_set_.ApplyFromParse(action_entry_id, working_set_candidates, chat_actions);

    if (shared) {
      // The peer gets prose, never the blocks document (fenced answers used to go out as raw JSON).
      SendSharedAssistantRelay(active_thread, shared_ai_mode, StructuredTextParser::PlainText(raw_output));
    }
  }

  // An answer that arrived in a chat the user is not looking at shows as unread in the chat list (Kenneth
  // 2026-10-28: "在那个对话框列表那显示……一或者是二这样的一个提醒"). The open chat is never counted.
  if (host_.Facade() && !ChatPageShows(host_.ChromeSnapshot(), host_.ActiveThreadId(), thread_id) &&
      !host_.AskAiPanelShows(thread_id)) {
    host_.Facade()->IncrementUnread(thread_id);
  }
  host_.SyncDisplayFromThread();
  host_.SyncShellSessions();
  chat_.status = "";
  if (!use_llm_) {
    MarkAgentIdle(thread_id); // the mock has no session to say it ended
    DrainQueue();
  } else {
    RefreshBusyForActiveThread(); // the session's LoadingChanged(false) ends "busy"
  }
  DirtyChat();
  DirtyShell();
}

void AgentTurnController::HandleAgentEvent(const AgentEvent& event) {
  if (event.thread_id.empty() && event.turn != 0) {
    // A Home event carries no thread: its turn tells a stopped turn's late answer or end from the turn now running.
    if (event.turn < home_turn_) {
      log().info << "Late event of a stopped Home turn dropped (type " << static_cast<int>(event.type) << ")";
      return;
    }
    home_turn_ = event.turn; // a Home turn started elsewhere (a card, a button) is newer
  }
  if (!forgotten_threads_.empty() && forgotten_threads_.count(EventThread(event)) > 0) {
    log().info << "Late event of a deleted conversation dropped (type " << static_cast<int>(event.type) << ")";
    return;
  }
  // An image turn rejected by the server (413 / 400) is worded here, not with the server's text.
  const char* image_error_key = AiImageErrorKindKey(event.error_kind);
  const std::string error_message = image_error_key ? Tr(image_error_key) : event.message;
  switch (event.type) {
    case AgentEventType::LoadingChanged:
      if (!event.loading) {
        const std::string thread = EventThread(event);
        if (streaming_.count(thread) > 0) { // turn ended without a persisted answer
          ClearStreamingRow(thread);
          host_.SyncDisplayFromThread();
          DirtyChatTurns();
        }
        if (!thread.empty() && busy_.BusyIn(thread)) {
          MarkAgentIdle(thread);
        } else {
          log().debug << "Turn-end of a chat not shown as busy (an earlier turn's)";
        }
        if (event.thread_id.empty()) {
          home_turn_thread_.reset(); // the Home session's turn is over
        }
        news_turns_.erase(thread);
        host_.OnAgentTurnEnded(thread);
        DrainQueue(); // a turn ended: the next question waiting, if one does
      } else {
        if (event.thread_id.empty() && !home_turn_thread_) {
          // A Home session turn started elsewhere than the composer (a card, a button): it shows in the open chat.
          home_turn_thread_ = host_.ActiveThreadId();
        }
        MarkAgentBusy(EventThread(event));
        if (host_.MessagingIsReady()) {
          host_.SyncDisplayFromThread();
          DirtyChatTurns();
        }
      }
      DirtyChatChrome();
      break;
    case AgentEventType::ToolActivity:
      // The "answer" phase has no tool and gets no label of its own: the last step ("Searching the web…")
      // stays until the text arrives. Saying "Writing…" read as the AI making the answer up.
      if ((event.tool_name.empty() && event.status == "answer") || ReadingNews(EventThread(event))) {
        break; // a news read keeps "Reading “title”" until it ends
      }
      // The step label belongs to the thread whose turn takes it; shown while that thread is open.
      step_status_[EventThread(event)] = ToolActivityLabel(event.tool_name, event.status);
      RefreshBusyForActiveThread();
      break;
    case AgentEventType::AssistantDelta:
      OnAssistantDelta(event);
      break;
    case AgentEventType::AssistantReady: {
      const std::string thread = EventThread(event);
      ClearStreamingRow(thread);
      if (thread.empty()) {
        // A Home answer whose turn the UI no longer knows: storing it in the open chat could put it in a chat with a
        // person. Dropped, said in the log.
        log().warning << "AI answer with no chat to go in dropped (never stored in the open chat)";
        break;
      }
      if (ReadingNews(thread)) {
        break; // stored hidden by the session; the reader shows it when the turn ends (OnAgentTurnEnded)
      }
      FinishAssistantReply(event.entry_id, event.text, event.from_model, event.finish_reason, thread,
                           event.response_goal, event.render_mode, event.shared_ai_mode, event.sources,
                           event.answer_kind);
      break;
    }
    case AgentEventType::ApprovalClosed:
      CloseApprovalCard(event.thread_id, event.entry_id, event.approval_outcome, event.approval_id);
      break;
    case AgentEventType::Error:
      log().error << "Agent session error: " << event.message;
      if (ReadingNews(EventThread(event))) {
        break; // the reader says "couldn't get the article text" once the turn ends
      }
      // A partial answer was already persisted via AssistantReady; the error toast is separate.
      UserFeedback::NeedsSetup(error_message);
      // Only the Home session's own turn (no thread, its entry named) writes into the Home conversation: an error of
      // another chat, or one outside any turn, must not replace a Home answer (it would go to brief_AI as history).
      if (AgentReady() && event.thread_id.empty() && !event.entry_id.empty() &&
          agent_ports_.complete_assistant_message && agent_ports_.set_assistant_display_plain) {
        agent_ports_.complete_assistant_message(event.entry_id, error_message);
        agent_ports_.set_assistant_display_plain(event.entry_id, error_message);
        host_.SyncDisplayFromThread();
        DirtyChatTurns();
      }
      chat_.status = "";
      // "Busy" ends with the turn's LoadingChanged(false), which follows; ending it here could mark the next queued
      // turn idle when that late event arrives.
      RefreshBusyForActiveThread();
      DirtyChatChrome();
      break;
  }
}

void AgentTurnController::RefreshLlmSetupBanner() {
  const AppConfig& config = host_.Store().Snapshot().config;
  use_llm_ = !config.llm.base_url.empty();
  const std::string kRegisterBriefHard = Tr("chat.hint.brief_register");
  const std::string kBriefUnavailable = Tr("chat.hint.brief_unavailable");
  const std::string kBriefUnavailableTemp = Tr("chat.hint.brief_unavailable_temp");

  if (!use_llm_) {
    if (MockReplyBannerVisible(kUiDemoBuild)) {
      UserFeedback::NeedsSetup(Tr("chat.hint.mock_replies"), /*sticky=*/true);
    }
    return;
  }
  if (ResolvePreset(config) == "brief") {
    EnsureBriefGuestLlmKey();
    std::string registered;
    std::string guest;
    if (host_.MessagingReady()) {
      if (auto identity = host_.Facade()->GetIdentity()) {
        registered = identity->brief_llm_api_key.Reveal();
        guest = identity->brief_llm_guest_api_key.Reveal();
      }
    }
    const std::string brief_key = ResolveBriefLlmApiKey(registered, guest);
    if (brief_key.empty() && brief_key_run_->InFlight()) {
      return; // a key is on its way: keep the banner as it is until the mint ends (OnBriefKeyMintEnded)
    }
    if (brief_key.empty()) {
      // The mint hint can be the server's own wording, so remember what was shown to dismiss it later.
      last_brief_banner_ = !brief_guest_mint_user_hint_.empty() ? brief_guest_mint_user_hint_ : kBriefUnavailable;
      UserFeedback::NeedsSetup(last_brief_banner_, /*sticky=*/true);
      return;
    }
    const std::string& banner = host_.ChromeSnapshot().banner_message;
    if ((!last_brief_banner_.empty() && banner == last_brief_banner_) || banner == kRegisterBriefHard ||
        banner == kBriefUnavailable || banner == kBriefUnavailableTemp) {
      last_brief_banner_.clear();
      if (shell_feedback_.dismiss_banner) {
        shell_feedback_.dismiss_banner();
      }
    }
    return;
  }
  if (config.llm.require_api_key && config.llm.api_key.empty()) {
    UserFeedback::NeedsSetup(Tr("chat.hint.api_key_needed"), /*sticky=*/true);
  }
}

void AgentTurnController::EnsureBriefGuestLlmKey() {
  if (!host_.MessagingReady() || !host_.Facade()) {
    return;
  }
  auto identity = host_.Facade()->GetIdentity();
  if (!identity) {
    return;
  }
  if (!identity->brief_llm_api_key.empty() || !identity->brief_llm_guest_api_key.empty()) {
    brief_guest_mint_user_hint_.clear();
    return;
  }
  if (brief_guest_mint_attempted_) {
    return;
  }
  brief_guest_mint_attempted_ = true;

  std::string base_url = host_.Store().Snapshot().config.llm.base_url;
  if (ResolvePreset(host_.Store().Snapshot().config) != "brief" || base_url.empty()) {
    base_url = BriefLlmBaseUrl();
  }
  if (base_url.empty()) {
    return; // the backend names no LLM gateway: nothing to mint at, and never at another backend's (profile-model PM002)
  }
  // The HTTP goes off the UI thread; the key is stored back on it, and OnBriefKeyMintEnded says how it went.
  host_.MintBriefGuestKey(base_url);
}

void AgentTurnController::OnBriefKeyMintEnded(const BriefKeyMintEnd& end) {
  switch (end.outcome) {
    case BriefKeyMintOutcome::Stored:
      had_backend_success_ = true;
      brief_guest_mint_user_hint_.clear();
      return; // after_identity_changed reloads the agent and refreshes the banner
    case BriefKeyMintOutcome::MintFailed:
      if (end.error) {
        const int64_t since_launch_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - launched_at_)
                .count();
        if (!ShowBackgroundFailure(*end.error, /*user_initiated=*/false, since_launch_ms, had_backend_success_)) {
          // Not shown: the network is not usable yet. The mint runs again at the next RefreshLlmSetupBanner /
          // ReloadAgentConfig (a send tap, an identity change, unlock), which is the retry that exists.
          log().info << "Brief guest key mint failed, network not usable yet; no banner: " << AppError::Log(*end.error);
          brief_guest_mint_attempted_ = false;
          brief_guest_mint_user_hint_.clear(); // an earlier failure's wording must not outlive this one
          if (!quiet_mint_retry_used_) {
            quiet_mint_retry_used_ = true;
            quiet_mint_retry_pending_ = true; // Tick asks once more when the quiet window ends
          }
          return;
        }
      }
      brief_guest_mint_user_hint_ = end.error ? AppError::Display(*end.error) : std::string();
      if (brief_guest_mint_user_hint_.empty()) {
        brief_guest_mint_user_hint_ = Tr("chat.hint.brief_unavailable_temp");
      }
      break;
    case BriefKeyMintOutcome::SaveFailed:
      brief_guest_mint_user_hint_ = Tr("chat.hint.brief_key_save_failed");
      break;
    case BriefKeyMintOutcome::Discarded:
      brief_guest_mint_attempted_ = false; // nothing was written: the next session mints again
      return;
  }
  RefreshLlmSetupBanner(); // it kept the banner while the mint was in flight
}

AgentTurnController::AgentConfig AgentTurnController::ProjectAgent(const AppConfig& config) {
  return {.llm = config.llm,
          .llm_api_key_env = config.llm_api_key_env,
          .promoted_mcp = config.promoted_mcp,
          .mcp_servers = config.mcp_servers,
          .search = config.search,
          .context = config.context};
}

void AgentTurnController::ApplyConfig(const AgentConfig& config) {
  AgentConfig runtime = config;
  use_llm_ = !runtime.llm.base_url.empty();
  if (!AgentReady()) {
    return;
  }

  AppConfig preset_probe;
  preset_probe.llm = runtime.llm;
  if (ResolvePreset(preset_probe) == "brief") {
    runtime.llm.require_api_key = true;
    EnsureBriefGuestLlmKey();
    std::string brief_key;
    bool registered_slot = false;
    if (host_.MessagingInitialized() && host_.MessagingReady()) {
      if (auto identity = host_.Facade()->GetIdentity()) {
        brief_key =
            ResolveBriefLlmApiKey(identity->brief_llm_api_key.Reveal(), identity->brief_llm_guest_api_key.Reveal());
        registered_slot = !identity->brief_llm_api_key.empty(); // the slot it came from, not its text (RC018)
      }
    }
    if (!brief_key.empty()) {
      runtime.llm.api_key = brief_key;
      runtime.llm.brief_key_registered = registered_slot;
    } else {
      AppConfig last_probe;
      last_probe.llm = last_agent_runtime_.llm;
      if (ResolvePreset(last_probe) == "brief" && !last_agent_runtime_.llm.api_key.empty()) {
        // Me tab ReloadFromDisk may re-notify while identity is briefly unreadable.
        runtime.llm.api_key = last_agent_runtime_.llm.api_key;
        runtime.llm.brief_key_registered = last_agent_runtime_.llm.brief_key_registered;
      }
    }
  }

  if (!AgentConfigured() || runtime != last_agent_runtime_) {
    if (agent_ports_.set_tool_registration_hook) {
      agent_ports_.set_tool_registration_hook([this](ToolRegistry& tools) {
        if (host_.MessagingInitialized()) {
          host_.RegisterMessagingTools(tools);
        }
      });
    }
    AppConfig configure = host_.Store().IsInitialized() ? host_.Store().Snapshot().config : AppConfig{};
    configure.llm = runtime.llm;
    configure.llm_api_key_env = runtime.llm_api_key_env;
    configure.promoted_mcp = runtime.promoted_mcp;
    configure.mcp_servers = runtime.mcp_servers;
    configure.search = runtime.search;
    configure.context = runtime.context;
    if (agent_ports_.configure) {
      agent_ports_.configure(configure);
    }
    last_agent_runtime_ = std::move(runtime);
  }
}

void AgentTurnController::ReloadAgentConfig() {
  ApplyConfig(ProjectAgent(host_.Store().Snapshot().config));
}

void AgentTurnController::FlushHeldAgentSend() {
  if (!held_agent_send_.Holding()) {
    return;
  }
  HeldAgentSend::Polled polled = held_agent_send_.Poll(AgentCloudReady(), std::chrono::steady_clock::now());
  if (polled.expired > 0) {
    log().info << "Held send given up: the assistant did not connect in time (" << polled.expired << ")";
    UserFeedback::NeedsSetup(Tr("chat.hint.assistant_not_connected"));
  }
  if (polled.ready.empty()) {
    return;
  }
  if (host_.ChromeSnapshot().banner_message == Tr("chat.status.connecting") && shell_feedback_.dismiss_banner) {
    shell_feedback_.dismiss_banner();
  }
  for (HeldAgentSend::Send& send : polled.ready) {
    // Only a turn in the send's own thread holds it back; a full assistant just queues it (SendUserText).
    switch (HeldSendFateOf(send, host_.ActiveThreadId(), busy_.BusyIn(send.thread_id))) {
      case HeldSendFate::Send:
        log().info << "Sending the held message: the assistant is connected";
        host_.SendUserText(send.text, std::move(send.payload), send.from_home_chip);
        break;
      case HeldSendFate::BackToDraft:
        log().info << "Held send put back in its own composer: another thread is open, or a reply is loading";
        host_.PutBackDraft(send.thread_id, send.text);
        break;
      case HeldSendFate::Drop:
        log().info << "Held chip send dropped: another thread is open, or a reply is loading";
        break;
    }
  }
}

} // namespace pbr

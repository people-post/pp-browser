#pragma once

#include "common/chat/SystemControl.h"

#include "common/Module.h"
#include "common/chat/ChatPayloadTypes.h"
#include "lib/messaging/IThreadMentionsStore.h"
#include "core/people/ContactsStore.h"
#include "lib/messaging/TranscriptAssembly.h"
#include "common/thread/IThreadStore.h"
#include "common/thread/ThreadTypes.h"
#include "core/people/DirectoryShadowCache.h"
#include "domain/attachments/AttachmentFetchWorkflow.h"
#include "feature/conversations/PeerDisplaySources.h"

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

class GroupMembershipWorkflow;

/** What a message's attachment card shows: its download state and the files on disk. */
struct TranscriptAttachmentView {
  AttachmentFetchWorkflow::DownloadState state = AttachmentFetchWorkflow::DownloadState::Pending;
  /** The viewable file (empty: none on disk, or a large private video kept off disk until opened). */
  std::string local_path;
  /** A video's poster frame, or a sound file's cover from its own tags (empty: none). */
  std::string poster_path;
  /** A sound file's own title and artist and its length, read on this device from its tags (empty / 0: none). */
  std::string audio_title;
  std::string audio_artist;
  int64_t audio_duration_ms = 0;
  /**
   * False for a picture that must not be decoded for display: its header is unreadable or declares more pixels
   * than AttachmentLimits::max_image_pixels. Such a card is a file row with "Open".
   */
  bool inline_image_ok = true;
  /** A picture's size in pixels the right way up (its EXIF orientation applied); 0 when unknown. */
  int image_width = 0;
  int image_height = 0;
  /**
   * A picture whose preview is not made yet (B203): the bubble is a placeholder of the picture's size (the fallback
   * size, kPicturePlaceholderFallback*, when it is not known without decrypting) and `local_path` is empty; the
   * preview has been asked for. A picture's bubble never shows the full picture once it is longer than the preview.
   */
  bool picture_placeholder = false;
  /**
   * A file above the direct size: stored encrypted, shown as a file row (a video: a placeholder with its size)
   * with Open until an Open has made its view for this session. `local_path` is that view, empty before.
   */
  bool on_demand = false;
  /** Percent of a download in progress (0..100), -1 when not downloading or not yet known. */
  int download_percent = -1;
  /** The file's key in AttachmentFetchWorkflow (JobKeyFor), set while it is not downloaded yet: `dl-key`, `dl-card`. */
  std::string download_key;
};

/**
 * A large picture's placeholder size before its preview exists (its own size is read from the preview: the large file
 * is not decrypted to draw a bubble): the bubble's width, 4:3.
 */
inline constexpr int kPicturePlaceholderFallbackWidth = 1600;
inline constexpr int kPicturePlaceholderFallbackHeight = 1200;

/** What a voice message's bubble shows while it plays (all zero when it is not the one playing). */
struct VoiceBubbleState {
  bool playing = false;
  bool paused = false;
  int64_t position_ms = 0;
  int64_t duration_ms = 0;
};

/**
 * The mark beside a message of ours (#210): a clock while a send of it is under way, the red mark when it did not go
 * out, nothing once it is out. The presenter decides it; the transcript draws it.
 */
enum class SendMark { None, Queued, Failed };

/** What drawing a transcript needs besides its entries: names, control lines, attachment state. */
struct TranscriptFacts {
  std::function<std::string(const std::string& contact_id)> sender_label;
  /** Local file of a sender's cached profile photo; empty: none cached, the letter avatar shows. */
  std::function<std::string(const std::string& contact_id)> sender_icon;
  /** The id a sender's letter-avatar colour is seeded with (the person's account id when known). */
  std::function<std::string(const std::string& contact_id)> sender_stable_id;
  /**
   * The Account ID of a contact card message that passes the check a tap makes (ContactCardExchange::Check), else empty.
   * Checked once per message and kept (InboxController); the bubble's photo and colour come only from a card that
   * passes. Unset: no card passes.
   */
  std::function<std::string(const std::string& message_id, const ChatContactCardFields& card)> card_account;
  /** A feature's control message line, names included; none: the message's own text. */
  std::function<std::optional<std::string>(const ThreadMessage&)> control_line;
  std::function<TranscriptAttachmentView(const ThreadMessage&)> attachment;
  /** A group member's public name (card nickname, then directory nickname, then short id; never a local remark). */
  std::function<std::string(const std::string& account_id)> member_name;
  /** This account's id: a group line about it reads "you". */
  std::string local_account;
  /**
   * Voice messages: drawn as a play / pause bubble when this build can play them (false on Linux: a file row),
   * with the length clamped to `voice_max_seconds` and the progress `voice_state` gives. The GUI sets these.
   */
  bool voice_supported = false;
  int voice_max_seconds = 120;
  std::function<VoiceBubbleState(const std::string& message_id)> voice_state;
  /** Sound files (an MP3 sent as a file) play in place with the voice controls, not in the system's viewer. */
  bool audio_files_play = false;
  /** The open chat is a group (or a broadcast / AI thread, not a 1:1): its call records are not tappable. The GUI sets this. */
  bool thread_is_group = false;
  /** "Edit" is offered on this message now (the message menu's own condition); the wide layout's hover bar shows a pencil for it. Optional. The GUI sets this. */
  std::function<bool(const std::string& message_id)> can_edit;
  /**
   * What the message menu offers on this message beyond Edit (the same decision, MessageMenuSlots.h): a reaction row, a
   * Reply. The wide layout's hover bar draws only these. Unset: neither. The GUI sets this.
   */
  struct MessageBarOffer {
    bool react = false;
    bool reply = false;
  };
  std::function<MessageBarOffer(const std::string& message_id)> bar_offer;
  /** The send mark on a message (none when unset). The GUI sets this. */
  std::function<SendMark(const ThreadMessage&)> send_mark;
  /**
   * The words of a "did not go out" line (a local send_failure row) when they depend on the message it is under (how a
   * tap on its red mark goes on); none: the reason's own words. The GUI sets this.
   */
  std::function<std::optional<std::string>(const ThreadMessage& failure_row)> send_failure_line;
};

/** Stored title of a new AI thread until its first question names it (shown localized by the GUI). */
inline constexpr const char* kDefaultAiThreadTitle = "New chat";

/**
 * An inbound message counts as unread in `thread_id`: always, unless it is the open chat and the user is looking at
 * the app (`attentive`). Shared by the unread count and the "you were mentioned" marker.
 */
inline bool CountsAsUnread(const std::string& thread_id, const std::string& active_thread_id, bool attentive) {
  return thread_id != active_thread_id || !attentive;
}

class InboxController : public Module {
public:
  InboxController(IThreadStore& store, ContactsStore& contacts, PeerDisplayResolver& labels,
                  DirectoryShadowCache* shadows = nullptr);

  void SetGroupMembership(GroupMembershipWorkflow* groups);
  /** The system-control families features bind: how their messages show (hidden, worded). Not owned. */
  void SetSystemControls(const SystemControlRegistry* controls) { controls_ = controls; }
  void SetCardCheckForTest(std::function<Roe<std::string>(const ChatContactCardFields&)> check) {
    check_card_ = std::move(check);
  }

  /** The chats the user has (a direct chat made only by a group's events is left out until it is theirs). */
  Roe<std::vector<Thread>> ListThreads();
  /** The user did something with this chat (opened, pinned it): it is listed from now on. */
  void KeepListed(const std::string& thread_id);
  Roe<Thread> GetActiveThread() const;
  const std::string& ActiveThreadId() const { return active_thread_id_; }

  Roe<Thread> OpenThread(const std::string& thread_id);
  void ClearActiveThread();
  Roe<Thread> CreateNewAiThread();
  /** A new AI thread, stored but not opened (the open chat stays as it is). */
  Roe<Thread> CreateAiThread();
  Roe<Thread> CreateDirectThread(const std::string& contact_id, ThreadChannel channel);
  Roe<Thread> FindOrCreateDirectThread(const std::string& contact_id);
  Roe<Thread> FindOrCreateDirectThread(const std::string& contact_id, ThreadChannel channel);
  /**
   * The same chat FindOrCreateDirectThread finds or makes, but not opened: it does not become the active thread, is not
   * marked read and is not listed on its own (a call from a contact's page reads the thread id and nothing else).
   */
  Roe<Thread> FindOrCreateDirectThreadQuietly(const std::string& contact_id, ThreadChannel channel);
  Roe<Thread> CreateGroup(const std::string& title, const std::vector<std::string>& member_contact_ids);
  Roe<void> SetThreadLocalTitle(const std::string& thread_id, const std::string& local_title);
  /**
   * Names an AI thread after its first question (`first_message` is the raw text; the title is cut to
   * kAiThreadTitleMaxChars display characters, and a sensitive message keeps the default title). Applies only
   * while the thread still has kDefaultAiThreadTitle; does not notify (the caller refreshes the list as part of
   * the send).
   */
  Roe<void> NameAiThreadFromFirstMessage(const std::string& thread_id, const std::string& first_message);

  Roe<void> CloseThread(const std::string& thread_id);
  Roe<void> ClearThreadHistory(const std::string& thread_id, bool forget_memory);
  /**
   * "Delete for me": the message's content and its attachment / image bytes are deleted from this device;
   * an id-only tombstone stays so sync cannot bring it back, and the bubble shows "This message was deleted".
   * Nothing is sent.
   */
  Roe<void> DeleteMessageForMe(const std::string& thread_id, const std::string& message_id);
  /**
   * After a message's row became a tombstone (here, or by its sender's retract): delete its bytes, forget a
   * summary that folded it in, and stop the list preview from showing its text.
   */
  void AfterMessageDeleted(const std::string& thread_id, const ThreadMessage& original);
  /**
   * After a message's text was replaced by an edit (its sender's, or ours — DEV/PLAN-message-edit.md): its mention
   * marker goes (the edited text is plain), a summary that folded it in is forgotten, and the list preview shows the
   * new text when it is the newest message. The chat does not move up the list.
   */
  void AfterMessageEdited(const std::string& thread_id, const ThreadMessage& before, const ThreadMessage& after);
  Roe<void> ForgetThreadMemory(const std::string& thread_id);

  void MarkThreadRead(const std::string& thread_id);
  /** `even_if_active`: count it although it is the active thread (the user left its page, e.g. back to the list). */
  void IncrementUnread(const std::string& thread_id, int delta = 1, bool even_if_active = false);
  /**
   * `attentive`: the user is looking at the app right now (AppLifecycle::IsUserAttentive(), taken by the caller). The
   * open thread counts as unread when nobody is looking at it; no default, so a caller cannot forget to decide.
   */
  void OnInboundMessagePersisted(const std::string& thread_id, const std::optional<std::string>& preview,
                                 bool attentive);
  int SumUnread() const;
  /** SumUnread(), or empty when the thread list could not be read (0 would then look like "all read"). */
  std::optional<int> SumUnreadIfKnown() const;
  int SumUnreadForContact(const std::string& contact_id) const;
  /** `assistant_text`: an AI answer, shown as is (only the user's own text is checked for codes and pasted blobs). */
  Roe<void> UpdatePreview(const std::string& thread_id, const std::string& preview, bool assistant_text = false);

  /**
   * The thread's transcript entries (D031), drawn by the GUI with Facts().
   * @param oldest_inclusive when set, load pages until this display_order is included
   *        (expanded window after scroll-up); otherwise newest page only.
   */
  std::vector<TranscriptRow> BuildTranscript(const std::string& thread_id,
                                             std::optional<int64_t> oldest_inclusive = std::nullopt,
                                             std::optional<int64_t> newest_inclusive = std::nullopt) const;
  /** Bound to this controller; valid while it lives. */
  TranscriptFacts Facts() const;
  /** True when local transcript has rows older than the given display_order. */
  bool HasLocalMessagesBefore(const std::string& thread_id, int64_t before_display_order) const;

  PeerDisplayLabel ResolveThreadLabel(const Thread& thread) const;
  PeerDisplayResolver& Labels() { return labels_; }
  const PeerDisplayResolver& Labels() const { return labels_; }
  DirectoryShadowCache* Shadows() { return shadows_; }

  using ThreadChangedCallback = std::function<void()>;
  void SetOnThreadChanged(ThreadChangedCallback callback);
  void NotifyThreadChanged();

  void SetProfileDataDir(std::string profile_dir);
  void SetAttachmentDownloads(AttachmentFetchWorkflow* downloads);
  /** The unread-mention marker (G015): a thread's rows go when it is opened or deleted, a message's when it is. */
  void SetThreadMentions(IThreadMentionsStore* mentions) { mentions_ = mentions; }
  /**
   * Drops a message's queued send (MeshDeliveryOrchestrator::CancelPendingSend): an edit of ours not sent yet goes
   * nowhere once its message is deleted here (DeleteMessageForMe).
   */
  void SetCancelPendingSend(std::function<void(const std::string& message_id)> cancel) {
    cancel_pending_send_ = std::move(cancel);
  }

private:
  std::string ResolveSenderLabel(const std::string& sender_contact_id) const;
  std::optional<std::string> ControlLine(const ThreadMessage& message) const;
  TranscriptAttachmentView AttachmentView(const ThreadMessage& message) const;

  IThreadStore& store_;
  ContactsStore& contacts_;
  PeerDisplayResolver& labels_;
  const SystemControlRegistry* controls_ = nullptr;
  DirectoryShadowCache* shadows_ = nullptr;
  GroupMembershipWorkflow* groups_ = nullptr;
  std::string profile_data_dir_;
  AttachmentFetchWorkflow* attachment_downloads_ = nullptr;
  /** Pixel-cap verdict and upright size per view file, so a render does not re-read the head of every picture. */
  struct InlineImageFacts {
    bool ok = false;
    int width = 0;
    int height = 0;
  };
  mutable std::unordered_map<std::string, InlineImageFacts> inline_image_ok_;
  /**
   * Contact card messages already checked: message id -> the checked Account ID, empty for a card that failed. Checked on
   * the first draw of a message, forgotten when the open chat changes and whenever it passes kMaxCheckedCards (so it
   * never outgrows one chat's visible cards by much).
   */
  mutable std::mutex checked_cards_mu_;
  mutable std::unordered_map<std::string, std::string> checked_cards_;
  static constexpr size_t kMaxCheckedCards = 256;
  /** The check itself; ContactCardExchange::Check unless a test says otherwise. */
  std::function<Roe<std::string>(const ChatContactCardFields&)> check_card_;
  std::string CheckedCardAccount(const std::string& message_id, const ChatContactCardFields& card) const;
  std::string active_thread_id_;
  /**
   * Held around each read-modify-write of one thread row here (GetThread ... UpsertThread): the ingest threads add
   * unread / preview while the UI thread marks read, and a lost update would resurrect unread or keep a stale
   * preview. Never held across a callback or another locked method (not recursive).
   */
  std::mutex thread_row_mu_;
  IThreadMentionsStore* mentions_ = nullptr;
  std::function<void(const std::string&)> cancel_pending_send_;
  ThreadChangedCallback on_thread_changed_;
};

} // namespace pbr

#pragma once

#include "lib/messaging/TranscriptAssembly.h"
#include "lib/ui/ChatWidgetTypes.h"
#include "feature/conversations/GroupMentions.h"
#include "feature/conversations/InboxController.h"
#include "feature/presenters/PendingUpload.h"

#include <functional>
#include <optional>
#include <unordered_set>
#include <vector>

namespace pbr {

/**
 * A transcript's rows as the chat view binds them: each entry's bubble / card / system line in
 * RML, with its asked question, reaction chips and badges. `facts` names senders, words control
 * lines and says what an attachment card can show. `mentions`: a group's roster, against which the
 * messages' mention / `@everyone` spans are highlighted (G015); none (a direct chat): they show as plain text.
 */
std::vector<MessageDisplayRow> RenderTranscript(const std::vector<TranscriptRow>& entries, const TranscriptFacts& facts,
                                                const std::optional<MentionRoster>& mentions = std::nullopt);

/** The size a picture shows at in its chat bubble, in dp. */
struct PictureBubbleSize {
  int width_dp = 0;
  int height_dp = 0;
  int image_height_dp = 0; ///< the drawn picture's height (== height_dp unless cropped)
  int image_offset_dp = 0; ///< how far above the clip's top the picture starts (0 unless cropped)
};

/** The phone's picture bubble box: about three quarters of a 390dp phone's transcript (Kenneth 2026-11-09: like
 *  WhatsApp, "two thirds to three quarters"), and no taller than about 1.25 of that. */
inline constexpr int kPictureBubbleMaxWidthDp = 292;
inline constexpr int kPictureBubbleMaxHeightDp = 360;
/** A small picture is enlarged just enough for its short side to reach this, never past the box. */
inline constexpr int kPictureBubbleMinShortSideDp = 120;

/**
 * A message's time as a bubble or the meta line shows it, with "Edited" before it when the message was edited
 * (DEV/PLAN-message-edit.md); `time_label` alone otherwise ("" stays "" unless edited).
 */
std::string EditedTimeLabel(const ThreadMessage& message, const std::string& time_label);

/**
 * A `width_px` x `height_px` picture laid out for the bubble: scaled to the box width (never enlarged past what its
 * short side needs to reach kPictureBubbleMinShortSideDp; at least 1dp a side). A picture taller than the box keeps
 * the full width and is cropped to the box height, its middle showing (`image_height_dp` > `height_dp`, the picture
 * drawn `image_offset_dp` above the clip). {0, 0} when the size is unknown.
 */
PictureBubbleSize FitPictureInBubble(int width_px, int height_px);

/**
 * A chat picture's clip box (B203), laid out for the picture's size (`view.image_width` x `image_height`): its preview
 * (or the picture itself when no longer than the preview) at `view.local_path`, or, with `view.picture_placeholder`,
 * an empty box of the same size (class chat-picture-placeholder) until the preview is made. A tap on either opens
 * the full picture (open_picture with the message id only: the open path is found from the message, never from the
 * bubble). The clip carries `pic-id` (the message) and `pic-hash` (its bytes, hex) for ReplacePictureClip.
 */
/** The click attribute of a picture that opens big: ` data-event-click="open_picture('<id>')"` (a chat's and an AI question's). */
std::string PictureTapAttr(const std::string& message_id);
std::string PictureBubbleClipRml(const std::string& message_id, const std::string& hash_hex,
                                 const TranscriptAttachmentView& view);
/**
 * The state part of a card that is not downloaded (Downloading: the ring; Pending: the Download button; Failed: the
 * failed line and Retry) as the element a tap on it redraws on its own: `dl-card` is the attachment key (so every card
 * of the same file is found), `dl-msg` the message the buttons name, `dl-disc` where a file's percent sits. The inner
 * markup alone is what DownloadCards puts in the element when the state changes (no row is rebuilt).
 */
std::string DownloadStateRml(const std::string& message_id, AttachmentFetchWorkflow::DownloadState state,
                             const std::string& key, int percent, bool percent_in_disc);
std::string DownloadStateInnerRml(const std::string& message_id, AttachmentFetchWorkflow::DownloadState state,
                                  const std::string& key, int percent, bool percent_in_disc);
/** Puts `clip_rml` in place of the picture clip of `message_id` in a row's RML; false when the row has none. */
bool ReplacePictureClip(std::string& rml, const std::string& message_id, const std::string& clip_rml);
/** The row shows the placeholder of the picture with these bytes (hex). */
bool RowShowsPicturePlaceholder(const MessageDisplayRow& row, const std::string& hash_hex);
struct ReadyPreviews {
  bool changed = false;    // some picture clips were replaced in their rows
  bool redraw_all = false; // a row must be built again (its card changes: a file card now)
};
/**
 * Previews made (or that cannot be made: `failed`) for the bytes `ready` (hex): each row showing one's placeholder
 * gets only its picture clip replaced (ReplacePictureClip) with what `view_of(message id)` says now; a failed one, a
 * message not found (nullopt) or a view with no picture asks for `redraw_all`; a view that is a placeholder again (a
 * lock meanwhile) is left as it is. Other rows are not touched.
 */
ReadyPreviews ApplyReadyPreviews(
    std::vector<MessageDisplayRow>& rows, const std::vector<std::string>& ready,
    const std::unordered_set<std::string>& failed,
    const std::function<std::optional<TranscriptAttachmentView>(const std::string& message_id)>& view_of);
/**
 * Every chat picture in a row's RML becomes its placeholder (its <img> taken out), a video's poster leaves its frame
 * empty and a sound file's cover becomes the music note: the lock wipes the files they show, and a drawing must not
 * ask for them again. True when something changed.
 */
bool DropPictureImages(std::string& rml);

/**
 * The picture being sent, drawn as our picture bubble while it uploads (DEV/PLAN-picture-upload-bubble.md): the same
 * card and clip box as the sent picture (FitPictureInBubble of `upload.pixels`), its thumbnail or a grey placeholder of
 * that size, and a 48dp dark disc in the middle — uploading: the ring fills with the percent, a ✕ cancels
 * (cancel_attachment_send), the percent under it; cancelling: it only spins; failed: it retries
 * (retry_attachment_send) and a ✕ in the top-right corner (a 44dp target) gives the picture up
 * (discard_attachment_send). No send mark, no other row event. A video (kind Video) draws the sent video's card and
 * frame instead: its poster, or the bare 200 x 112dp frame when there is none, the size line under it.
 */
std::string PendingPictureRml(const PendingUpload& upload);

/**
 * The ring's, the percent's and the thumbnail's elements of item `row_id` ("<row id>-ring" …): the progress refresh
 * writes into the first two only, the lock takes the third out. Each bubble has its own.
 */
std::string PendingRingElementId(const std::string& row_id);
std::string PendingPercentElementId(const std::string& row_id);
std::string PendingThumbElementId(const std::string& row_id);
/**
 * The one switch between the two ways of showing progress: true, the ring filled clockwise from 12 o'clock by the
 * percent (a conic-gradient decorator); false, the fallback — the ring spins (no amount) and the percent says it.
 */
inline constexpr bool kPendingProgressRing = true;
/**
 * A file being sent (DEV/PLAN-attachment-bubbles-multi-pick.md): the sent file card's layout (a 72dp type tile, the
 * name in two lines at most, the size, "…" until known) with the upload disc over the tile — the ring and the percent
 * in its middle; the disc cancels; failed: it retries and a 44dp ✕ at the tile's corner gives the file up.
 */
std::string PendingFileRml(const PendingUpload& upload);
/**
 * A voice message being sent: the finished voice bubble itself (same card, avatar, play button, waveform, length and
 * clock, in our colour), with the upload disc laid over the play button — the ring and the percent in its middle; the
 * disc cancels; failed: it retries and a 44dp ✕ at the card's corner gives it up. `facts` and `timestamp_ms` give the
 * avatar and the clock the sent bubble will have. The length is the one in the file's name (`upload.title`).
 */
std::string PendingVoiceRml(const PendingUpload& upload, const TranscriptFacts& facts, int64_t timestamp_ms);
/** The bubble of item `upload` by its kind: PendingFileRml for a file, PendingPictureRml for a picture or a video. */
std::string PendingUploadRml(const PendingUpload& upload);
/** The same, a voice message with the avatar and clock the transcript gives our own bubbles. */
std::string PendingUploadRml(const PendingUpload& upload, const TranscriptFacts& facts, int64_t timestamp_ms);
/** The type tile's text for a file name: its extension in capitals, at most 4 letters or digits; else empty (icon). */
std::string FileTypeTileLabel(const std::string& name);
/**
 * The colour family of a type tile label (FileTypeTileLabel's result, in capitals): "txt", "pdf", "zip", "doc", "xls",
 * or "other" (no label, or one with no family). The send preview paints its type badges by it (class `ps-kind--<kind>`).
 */
std::string FileTypeTileKind(const std::string& label);

/** The ring's `decorator` value at `percent`: none at 0 (no sliver at the seam), a whole circle at 100. */
std::string PendingRingDecorator(int percent);
/** The line under the disc: "67%". */
std::string PendingPercentText(int percent);

} // namespace pbr

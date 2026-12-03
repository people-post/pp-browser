#pragma once

#include "feature/presenters/PictureSendQueue.h"
#include "foundation/platform/ClipboardAttachments.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pbr {

/**
 * The one way files get into a chat's send preview on a computer (DEV/PLAN-desktop-drop-paste.md, A): the "+" menu's
 * pickers now, a drop and a paste later. Everything here is pure (no GUI, no thread of its own): the chat screen wires
 * the ports and shows what is asked.
 */

enum class AttachSource { Picker, Drop, Paste };

/** One file offered to the preview. `owned`: a file this app made for it (a pasted picture): deleted when it is not used. */
struct AttachCandidate {
  std::string path;
  bool owned = false;
  /** What the page calls it; empty = the path's file name (a pasted picture has a fixed name). */
  std::string display_name;
};

/** What decides whether files may come in now; the default is "all clear". */
struct AttachState {
  /** Unlocked and messaging up. */
  bool ready = true;
  bool chat_open = true;
  /** The chat has no "+" button now (a dissolved group is read-only; messaging or the mesh is not ready): files are not taken either. */
  bool attach_unavailable = false;
  /** The open composer is the AI's. */
  bool ai_composer = false;
  /** An AI conversation is open (it has a thread): a picture dropped or picked there goes to the assistant, one at a time. */
  bool ai_pictures = false;
  bool editing_message = false;
  bool input_disabled = false;
  /** The chat holds its sends (RefuseSendWhileHeld). */
  bool send_held = false;
  /** The send-preview page is already open. */
  bool preview_open = false;
  /** Another layer, a dialog, a PIN gate or a call's full-screen page is above the chat. */
  bool layer_above = false;
  /** A pasted picture is being written to disk (step D1; always false until then). */
  bool paste_in_flight = false;
  /** An attachment is being prepared or sent (a forward's upload counts). */
  bool attachment_busy = false;
};

/** Why files are not taken now, in the order the checks run (the first that holds). */
enum class AttachRefusal {
  None,
  NotReady,
  NoChat,
  AttachUnavailable,
  AiComposer,
  Editing,
  InputDisabled,
  SendHeld,
  PreviewOpen,
  LayerAbove,
  PasteInFlight,
  Busy,
};

AttachRefusal RefusalFor(const AttachState& state);

/** The locale key of the pill that says why; nullptr = say nothing (locked, or a paste already being written). */
const char* AttachRefusalKey(AttachRefusal refusal);

/** What a drop that ends at a place means (step C). */
enum class DropVerdict {
  /** Inside the chat and files are taken now: on to the preview. */
  Take,
  /** Inside the chat but not taken now: OpenAttachPreview says why with the same pill. */
  Refuse,
  /** Released somewhere else: nothing is taken ("Drop it onto the chat to send"). */
  Outside,
  /** The pointer's place is not known: nothing is taken, whatever else holds ("Drag and drop isn't available"). */
  NoPosition,
};

/** `has_position` first: a drop with no known place is never taken, even when the chat would take files. */
DropVerdict DecideDrop(bool has_position, bool inside_chat, AttachRefusal refusal);

/** What a paste key / menu Paste does (DEV/PLAN-desktop-drop-paste.md, D1). */
struct PasteAction {
  /** The paste is ours: the key is swallowed and the text paste does not run. */
  bool take_over = false;
  /** Copied files are to be read and handed to the preview (only with `take_over`, and only when files are accepted now). */
  bool read_files = false;
  /** A picture is to be read and written (only with `take_over`, and only when files are accepted now). */
  bool read_image = false;
  /** A pill to show when taken over without reading (nullptr = silent). */
  const char* pill_key = nullptr;
};

/**
 * The clipboard decides: copied files (taken over when ClipboardFilePasteEnabled; else, D1-style, only left to the text
 * field), then text (even with a picture), then a readable picture, then a
 * picture type we cannot read ("can't paste this image"). Taken over but refused now: swallowed with the refusal's pill.
 */
PasteAction DecidePaste(const ClipboardSummary& clipboard, AttachRefusal refusal);

/**
 * The one DEBUG line for a paste key: what the clipboard offered and what was decided, by type NAMES and flags only,
 * e.g. "paste: files=0 text=0 image=image/png unusable=0 -> take over". Never clipboard contents, text or file names.
 */
std::string DescribePasteDecision(const ClipboardSummary& clipboard, const PasteAction& action);

/** The hover hint's locale key: the "drop to send" line, a refusal's own line, or nullptr = no hint (outside the chat, or a refusal that says nothing). */
const char* DropHintKey(bool inside_chat, AttachRefusal refusal);

enum class FileStatus { Regular, Directory, Missing, Error };
/** What a file is by its head (PNG / JPEG / GIF / WebP) or, for a video, by its name; anything else is Other. */
enum class SniffedType { Png, Jpeg, Gif, Webp, Video, Other };

/** What the worker learns about one path. */
struct FileFacts {
  FileStatus status = FileStatus::Error;
  uint64_t size = 0;
  SniffedType sniffed = SniffedType::Other;
  /** Width × height from the head of a picture; 0 when unknown. */
  uint64_t pixels = 0;
};

/** Blocking file system work (status, size, the head of the file): call it off the UI thread. */
FileFacts GatherFileFacts(const std::string& path);

struct AttachPlannedItem {
  std::string path;
  PictureSendKind kind = PictureSendKind::File;
  uint64_t bytes = 0;
  uint64_t pixels = 0;
  bool owned = false;
  std::string display_name;
};

struct AttachPlan {
  std::vector<AttachPlannedItem> items;
  /** Offered folders, dropped. */
  int folders = 0;
  /** Missing, not a plain file, or not readable: dropped. */
  int unreadable = 0;
  /** More than `max_items` could be taken: the first ones were kept. */
  bool truncated = false;
  /** The owned candidates that did not make it into `items` (the caller deletes them). */
  std::vector<std::string> discarded_owned;
};

/** `facts[i]` belongs to `candidates[i]`. Dropped ones are counted, then the first `max_items` of the rest are kept. */
AttachPlan PlanAttachCandidates(const std::vector<AttachCandidate>& candidates, const std::vector<FileFacts>& facts,
                                size_t max_items);

/** What the screen says about a batch that is going on to the page: one pill at most (folders, then unreadable, then the cap). nullptr = nothing. */
const char* AttachPlanNoteKey(const AttachPlan& plan);

struct AttachIntakePorts {
  /** The state now (UI thread). */
  std::function<AttachState()> state;
  /** The open chat's id ("" = none) and a number that changes with every lock / unlock (UI thread). */
  std::function<std::string()> chat_id;
  std::function<uint64_t()> session;
  /** Run `work` on a worker thread / on the UI thread. */
  std::function<void(std::function<void()> work)> post_worker;
  std::function<void(std::function<void()> work)> post_ui;
  /** Defaults to GatherFileFacts. Worker thread. */
  std::function<FileFacts(const std::string& path)> gather;
  /** Show a pill: a locale key and, for the keys that count something, `n`. UI thread. */
  std::function<void(const char* key, int n)> say;
  /** Delete a file this app made for an attachment that is not used (a pasted picture). */
  std::function<void(const std::string& path)> release_owned;
  /** The batch goes on to the page, for chat `thread_id`. It owns the items from the call on: whatever it answers, it has released the owned ones the page did not take (false = the page could not open). */
  std::function<bool(const std::string& thread_id, std::vector<AttachPlannedItem> items)> open_page;
};

/** Candidates in, send-preview page out (or a pill saying why not). Pure apart from the ports. */
class AttachIntake {
public:
  static constexpr size_t kMaxItems = PictureSendQueue::kMaxItems;

  explicit AttachIntake(AttachIntakePorts ports);

  /** Takes the candidates in the chat open now. Refused: a pill, owned files released. Else the facts are read on a worker and the page opens. */
  void Open(std::vector<AttachCandidate> candidates, AttachSource source);

private:
  void Release(const std::vector<AttachCandidate>& candidates);
  void Finish(const std::string& thread_id, uint64_t session, const std::vector<AttachCandidate>& candidates,
              const std::vector<FileFacts>& facts);

  AttachIntakePorts ports_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
};

struct PastePorts {
  /** The state now, without the paste flag (PasteAttach adds its own). UI thread. */
  std::function<AttachState()> state;
  /** Types only. UI thread. */
  std::function<ClipboardSummary()> peek;
  /** The copied files' paths (UI thread). */
  std::function<std::vector<std::string>()> read_files;
  /** Read only when copied files read back empty: is there text to paste instead? (UI thread.) */
  std::function<bool()> has_text;
  /** The picture's bytes (UI thread; SDL's rule). */
  std::function<std::optional<ClipboardImage>()> read_image;
  std::function<std::string()> chat_id;
  std::function<uint64_t()> session;
  std::function<void(std::function<void()> work)> post_worker;
  std::function<void(std::function<void()> work)> post_ui;
  /** Writes the bytes to a new file of ours and returns its path; nullopt = failed, nothing left behind. Worker thread. */
  std::function<std::optional<std::string>(const std::string& bytes, const std::string& extension)> write;
  std::function<void(const char* key, int n)> say;
  std::function<void(const std::string& path)> release_owned;
  /** The written file (an owned candidate) or the copied files (not owned: they are the user's) on to the preview. UI thread. */
  std::function<void(std::vector<AttachCandidate> candidates)> open_preview;
};

/**
 * One paste of a picture: reads the clipboard, writes the file off the UI thread and hands it on. While a file is being
 * written a second paste of a picture or files is swallowed (no pill, no read); plain text still goes to the text
 * field. Pure apart from the ports.
 */
class PasteAttach {
public:
  /** What the page calls a pasted picture. */
  static constexpr const char* kDisplayName = "Pasted image.png";

  explicit PasteAttach(PastePorts ports);

  /** True = the paste was handled (the key is swallowed); false = leave it to the text field (also files that read back empty beside text). UI thread. */
  bool TryPaste();
  /** A file is being written: files are refused (RefusalFor's PasteInFlight). */
  bool InFlight() const { return in_flight_; }

private:
  PastePorts ports_;
  bool in_flight_ = false;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
};

} // namespace pbr

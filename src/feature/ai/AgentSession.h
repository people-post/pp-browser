#pragma once

#include "lib/messaging/AtAiParser.h"
#include "lib/ai/BriefAiClient.h"
#include "lib/ai/LocalActionPlanner.h"
#include "lib/ai/ToolRegistry.h"
#include "lib/ai/TurnPlan.h"
#include "lib/ai/TurnTrace.h"
#include "core/base/ShareableLine.h"
#include "lib/ai/conversation/ConversationTypes.h"
#include "lib/ai/mcp/McpClient.h"
#include "foundation/data/Config.h"
#include "foundation/data/ToolPermissions.h"
#include "common/Error.h"
#include "lib/ai/BriefTurnRunner.h"
#include "lib/ai/ParkedApproval.h"
#include "feature/ai/SharedMcpTools.h"
#include "feature/ai/TurnExecutor.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

class AiTurnPool;
class Conversation;
class IThreadStore;

using ToolRegistrationHook = std::function<void(ToolRegistry&)>;
using ToolPermissionsSaveFn = std::function<Roe<void>(const ToolPermissionsPrefs&)>;
/** The local contacts, flattened for the on-device app-action planner (called on a worker thread). */
using LocalContactsFn = std::function<std::vector<LocalPlanContact>()>;
/** A Bearer to ask again with after HTTP 401; `reused`: the stored key had already changed, nothing was minted. */
struct BriefKeyRenewal {
  std::string key;
  bool reused = false;
};
/**
 * How a brief turn recovers from HTTP 401 (B183). Every call runs on the turn's thread and may block.
 * `renew`: the gateway refused `rejected`; a key to ask again with (a guest key minted at `llm_base_url`, stored
 * beside the registered key, or the stored key when it already changed). `commit`: the retry was answered; drop
 * `rejected` for good and let the sessions take the new key. `stored_key`: the Bearer stored now ("" when none).
 */
struct BriefKeyPorts {
  /** `cancelled`: the turn's stop flag; a renewal that waits (for a mint in flight) gives up when it is set. */
  std::function<Roe<BriefKeyRenewal>(const std::string& rejected, const std::string& llm_base_url,
                                     const std::atomic<bool>& cancelled)>
      renew;
  std::function<void(const std::string& rejected)> commit;
  std::function<std::string()> stored_key;
};

enum class AgentEventType {
  LoadingChanged,
  ToolActivity,
  AssistantDelta, // text = accumulated streamed text so far
  AssistantReady,
  Error,
  /** A permission card ended: `entry_id` = the stored card message, `approval_id`, `thread_id`, `approval_outcome`. */
  ApprovalClosed,
};

struct AgentEvent {
  AgentEventType type = AgentEventType::LoadingChanged;
  bool loading = false;
  std::string tool_name;
  std::string status;
  std::string text;
  std::string message;
  std::string entry_id;
  std::string thread_id;
  std::string finish_reason;
  bool scoped_assist = false;
  AtAiMode shared_ai_mode = AtAiMode::None;
  ResponseGoal response_goal = ResponseGoal::General;
  RenderMode render_mode = RenderMode::Blocks;
  std::vector<BriefAiSource> sources; // AssistantReady of a streamed answer
  /** AssistantReady of a streamed answer: brief_AI's done.answer_kind ("news_pick", "news_digest", …; empty: none). */
  std::string answer_kind;
  /** AssistantReady: false only for blocks the host built itself; the GUI filters privileged payloads of the rest (PB-007). */
  bool from_model = true;
  /** Error: `thread_id` / `entry_id` name the turn it ended (Home's turn: no thread); both empty outside a turn. */
  bool retryable = false; // Error
  /** Error of an image turn the GUI words itself: "image_too_large" (HTTP 413) or "image_unsupported" (HTTP 400). */
  std::string error_kind;
  std::string approval_id;                                   // ApprovalClosed
  ApprovalOutcome approval_outcome = ApprovalOutcome::Stale; // ApprovalClosed
  /**
   * The session's turn this event belongs to (AgentSession::TurnGeneration when the step that pushed it was posted;
   * 0: not known). Home events carry no thread, so the UI tells a stopped turn's late events from the next turn's
   * by it.
   */
  uint64_t turn = 0;
};

/** Prefix of a stored user message that carried an image; later history sends it as plain text. */
inline constexpr const char* kAiImageTurnMarker = "[Image] ";

/**
 * One image sent with a question. `message_id` (optional) is the id the user message is stored under;
 * `ai_image_json` (optional) is stored on that message so the GUI can show the image again later.
 */
struct AgentImageTurn {
  BriefAiImage image;
  std::string message_id;
  std::string ai_image_json;
};

/** What a Submit* did with the question. */
enum class SubmitOutcome {
  Started,  // the turn runs (or starts as soon as this session finishes configuring)
  Full,     // AgentSessions: as many thread turns run as allowed; nothing was taken, the UI queues it
  BusyHere, // a turn already runs in this session (this thread); nothing was taken
  Ignored,  // nothing to run (empty text, a button tool outside the whitelist); logged
};

/**
 * What the sessions of one AgentSessions share: the threads their turns run on, the queue the UI polls their events
 * from (events carry their thread) and, per chat, the brief_AI role that answered its last turn (memory only). A
 * lone AgentSession has its own.
 */
struct AgentSessionShared {
  /**
   * Where turns run when `own_threads` (AgentSessions' pool, owned there: a turn never keeps it alive, so it is
   * never destroyed on one of its own threads; gone, a step is dropped). A lone session: the app's worker pool.
   */
  bool own_threads = false;
  std::weak_ptr<AiTurnPool> turn_pool;
  std::mutex event_mutex;
  std::vector<AgentEvent> pending_events;
  std::mutex last_role_mutex;
  std::unordered_map<std::string, std::string> last_role_by_thread;
  /** A 401 renewed the brief key (BriefKeyPorts) and no turn has been answered since: no second mint (B183). */
  std::atomic<bool> brief_key_renewed{false};
  /**
   * The MCP connection, made by the first turn that needs MCP tools and reused by the next ones (B210). Configure
   * connects nothing. AgentSessions::Configure invalidates it; a lone session's Configure does.
   */
  SharedMcpTools mcp_tools;
};

class AgentSession {
public:
  AgentSession();
  explicit AgentSession(std::shared_ptr<AgentSessionShared> shared);
  ~AgentSession();

  AgentSession(const AgentSession&) = delete;
  AgentSession& operator=(const AgentSession&) = delete;

  void Configure(const AppConfig& config);
  void SetToolRegistrationHook(ToolRegistrationHook hook);
  void SetToolPermissions(ToolPermissionsPrefs permissions);
  /** "Always allow" on a permission card saves through `saver` on the UI thread (posted there). */
  void SetToolPermissionsSaver(ToolPermissionsSaveFn saver);
  void SetThreadStore(IThreadStore* store);
  /** Replace the brief_AI stream (tests / fake server); otherwise built from the LLM config in Configure. */
  void SetBriefAiStream(BriefAiStreamFn fn);
  /**
   * A brief stream turn that gets HTTP 401 renews the key through `ports` and asks once more (B183). At most one
   * renewal until a turn is answered again (AgentSessionShared::brief_key_renewed); meanwhile a 401 asks again only
   * when the stored key is another one. Unset: a 401 is the turn's error.
   */
  void SetBriefKeyPorts(BriefKeyPorts ports);
  /**
   * How long a turn whose planned tool is missing waits for the promoted MCP server to list it, re-listing every
   * `poll` (default 10 s / 500 ms; tests shorten it).
   */
  void SetMissingToolWait(std::chrono::milliseconds total, std::chrono::milliseconds poll);
  /**
   * Where the on-device app-action planner reads contacts from (names are matched against remark and nickname
   * on the device; nothing of it is sent anywhere). Unset: no contacts.
   */
  void SetLocalContactsSource(LocalContactsFn source);
  /** How long a question the app asked back waits for its answer (default 2 min; tests shorten it). */
  void SetLocalAskTtl(std::chrono::milliseconds ttl);
  /**
   * A button the on-device flow rendered ({"type":"local_action",...}): runs `tool` with `args` on the device —
   * no classification, no model. Only open_conversation, start_conversation and search_people; anything else is
   * ignored with a warning. `user_text` is the button's label (stored as the user's turn in an AI thread).
   * `in_peer_chat`: the button sits in a person-to-person chat; the answer stays on this device there, like "@ai".
   */
  SubmitOutcome SubmitLocalAction(const std::string& thread_id, const std::string& user_text, const std::string& tool,
                                  Object args, bool in_peer_chat = false);
  /** A tool SubmitLocalAction runs (its whitelist). */
  static bool IsLocalActionTool(const std::string& tool);
  /**
   * Brief preset only: does `text` ask to operate the app (the wordlist hits a declared tool)? A shared "@ai+" /
   * "@ai++" with such a request is answered on the device and never relayed. Safe from the UI thread.
   */
  bool IsAppActionRequest(const std::string& text) const;
  SubmitOutcome Submit(const std::string& user_text, std::optional<std::string> user_payload = std::nullopt);
  /**
   * `image`: one prepared image sent with this question (brief preset only; any other preset fails the turn).
   * The thread stores the question as kAiImageTurnMarker + text, never the bytes.
   */
  SubmitOutcome SubmitToThread(const std::string& thread_id, const std::string& user_text,
                               std::optional<std::string> user_payload = std::nullopt,
                               std::optional<AgentImageTurn> image = std::nullopt);
  SubmitOutcome SubmitScopedAssist(const std::string& thread_id, const std::string& prompt,
                                   std::optional<std::string> user_payload = std::nullopt,
                                   AtAiMode mode = AtAiMode::Local);
  /**
   * A news item read in an AI thread (DEV/PLAN-news-inline-digest.md; brief preset only, else the turn fails).
   * `request_text` is the item's URL and the fixed sentence (NewsReadRequestText). The request is stored with
   * kNewsRequestGeneration; the answer with kNewsDigestGeneration, or kNewsFailedGeneration when brief_AI says the
   * article could not be read (done.answer_kind). An error or a stop stores no answer (the item stays unread). Its
   * text streams as AssistantDelta events for the reader (the chat screen keeps them out of the chat); only done's
   * response is stored. `title` (the item's, from the list) goes as client.news_title, data the
   * server checks the page against; never in the message. `retry`: started from the reader's "Try again" (counted in
   * the "ai.news_read" metrics line only).
   */
  SubmitOutcome SubmitNewsRead(const std::string& thread_id, const std::string& request_text,
                               const std::string& title = {}, bool retry = false);
  /**
   * Resume a parked tool-permission confirm from an in-chat choice payload.
   * decision: allow_once | allow_always | deny
   */
  Roe<void> ResumeToolPermission(const std::string& approval_id, const std::string& decision,
                                 const std::string& decision_label = {});
  /** The permission card waiting here (pending or being resumed) has this id. */
  bool HoldsApproval(const std::string& approval_id) const;
  /**
   * Closing this session loses nothing: no turn, no configure in flight, no permission card waiting and no
   * unexpired question the app asked back. UI thread.
   */
  bool CanClose() const;
  void PollEvents(std::vector<AgentEvent>& out);
  void Cancel();
  /** A turn runs in this session. */
  bool IsBusy() const;
  /** The generation of the session's newest turn (raised by every Submit*); events carry it (AgentEvent::turn). */
  uint64_t TurnGeneration() const;
  /** Block until in-flight ConfigureOnIO finishes (not callable from the IO thread). */
  void WaitForConfigureIdle();
  /**
   * The thread was cleared or deleted: forget the brief_AI role that answered its last turn, and (no turn running)
   * this session's permission card and question asked back in that thread. UI thread.
   */
  void ForgetThread(const std::string& thread_id);
  bool IsConfigured() const;
  const Conversation& conversation() const;

  /** Tests: runs on the turn's thread the instant a turn releases "busy" (nullptr: none). */
  static void SetTurnReleasedHookForTests(std::function<void()> hook);

  bool CompleteAssistantMessage(const std::string& entry_id, const std::string& assistant_raw);
  bool SetAssistantDisplay(const std::string& entry_id, const std::string& assistant_rml,
                           std::vector<TranscriptChatAction> chat_actions);

private:
  struct Impl;

  void BeginStreamTurn();
  /** Runs a step of a turn where turns run (AgentSessionShared::turn_pool). */
  static void PostTurnTask(const std::shared_ptr<Impl>& state, std::function<void()> task);
  static void ConfigureOnIO(const std::shared_ptr<Impl>& state);
  /**
   * The turn needs MCP tools (a payload plan, the model pipeline): attaches the shared connection's tools to this
   * session's registry, connecting first when no connection is kept. Turn thread; blocks while it connects.
   */
  static void EnsureMcpTools(const std::shared_ptr<Impl>& state);
  /**
   * StartTurn, once the question is stored: EnsureMcpTools when this turn reads MCP tools (not a streamed brief turn,
   * not an app-action button). False: the turn was stopped (ended here) or replaced meanwhile; nothing more to do.
   */
  static bool PrepareMcpTools(const std::shared_ptr<Impl>& state);
  /** Submit worker: true to start the turn now; false when ConfigureOnIO will start it, or (configure failed) it ended. */
  static bool StartNowOrWhenConfigured(const std::shared_ptr<Impl>& state);
  static void StartTurn(const std::shared_ptr<Impl>& state);
  /** Model pipeline (planner + synthesis). Never for the brief preset: its gateway has no completions route (B99). */
  static void RunTurnPipeline(const std::shared_ptr<Impl>& state);
  /** A turn that does not stream: the brief preset runs its payload plan only, other presets the model pipeline. */
  static void RunNonStreamTurn(const std::shared_ptr<Impl>& state);
  /** Brief preset, payload turn: the payload's plan on the device, no planner and no synthesis. */
  static void RunBriefPayloadTurn(const std::shared_ptr<Impl>& state);
  /** Runs a resolved plan through permissions and execution, then ContinueAfterExecution. */
  static void ExecutePlan(const std::shared_ptr<Impl>& state, TurnPlan plan);
  static bool UseBriefStream(const std::shared_ptr<Impl>& state);
  /** The brief preset with its stream wired and no tool payload on this turn. */
  static bool BriefStreamAvailable(const std::shared_ptr<Impl>& state);
  /** Tools brief_AI may hand a turn back for: the messaging and settings providers. */
  static std::vector<std::string> AppActionCapabilities(const std::shared_ptr<Impl>& state);
  /** Judges the pending text on the device; on a hit runs the local pipeline and returns true. */
  static bool TryLocalAppAction(const std::shared_ptr<Impl>& state);
  /** The answer to a question the app asked back (same thread, not expired): true when handled here. */
  static bool TryPendingLocalAnswer(const std::shared_ptr<Impl>& state);
  /**
   * brief_AI handed the turn back for `capability`: answered on the device, never streamed again. `reason` is the
   * server's ("app_action", "user_confirmed"); "user_confirmed" on open_support (the AI offered PP Support, the user
   * said yes) opens it without a card.
   */
  static void HandleHandoff(const std::shared_ptr<Impl>& state, const std::string& capability,
                            const std::string& reason);
  /** Acts on a local plan: execute, ask back, list candidates or say it cannot. `outcome` is the metric for a plan. */
  static void HandleLocalPlan(const std::shared_ptr<Impl>& state, LocalPlan plan, const std::string& tool,
                              ShareWord outcome, bool asked_twice = false);
  static void RunDirectAction(const std::shared_ptr<Impl>& state, const std::string& tool, const Object& args);
  static LocalPlanContext BuildLocalPlanContext(const std::shared_ptr<Impl>& state, const std::string& tool);
  /** Ends the turn with a host-built answer; `keep_out_of_history`: an app-action turn (never sent to a model). */
  static void FinishLocalAnswer(const std::shared_ptr<Impl>& state, const std::string& text, RenderMode mode,
                                bool keep_out_of_history = true);
  /** Template rendering of the executed plan's result; `failed`: the tool failed (`blocked`: by the user's permissions). */
  static void FinishLocalResult(const std::shared_ptr<Impl>& state, bool failed = false, bool blocked = false);
  static void MarkUserEntryLocal(const std::shared_ptr<Impl>& state);
  static void StreamBriefTurn(const std::shared_ptr<Impl>& state, std::vector<BriefAiHistoryTurn> history,
                              std::string summary);
  static void EmitStreamedAnswer(const std::shared_ptr<Impl>& state, const std::string& text,
                                 const std::string& finish_reason, const std::vector<BriefAiSource>& sources);
  /**
   * `cancelled` is set when the turn was stopped while resolving; the error then carries nothing to show.
   * `allow_model` false (brief preset): a turn without a payload plan sets `unplanned` instead of asking the
   * model planner.
   */
  static Roe<TurnPlan> ResolveTurnPlan(const std::shared_ptr<Impl>& state, bool& cancelled, bool allow_model,
                                       bool& unplanned);
  enum class FeedRelist { Listed, Unavailable, Cancelled };
  /**
   * A feed turn whose planned tool is not registered: re-lists the promoted MCP server (when there is one) until
   * a listing answers, the wait runs out or the turn is cancelled. Listed: every planned tool is now registered.
   */
  static FeedRelist RelistMissingFeedTools(const std::shared_ptr<Impl>& state, const TurnPlan& plan);
  static void ContinueAfterExecution(const std::shared_ptr<Impl>& state);
  static void RunSynthesisStep(const std::shared_ptr<Impl>& state);
  static void DispatchRefinementToolCalls(const std::shared_ptr<Impl>& state, const std::vector<ToolCall>& tool_calls,
                                          const std::string& assistant_content);
  static void HandleSynthesisResponse(const std::shared_ptr<Impl>& state, const ChatCompletionResponse& response);
  static void ValidateAndFinishAssistant(const std::shared_ptr<Impl>& state, const std::string& assistant_raw,
                                         const std::string& finish_reason, bool allow_repair, bool from_model = true);
  static void RunOutputRepair(const std::shared_ptr<Impl>& state, const std::string& raw_output,
                              const std::string& parse_error);
  static void FinishAssistantOutput(const std::shared_ptr<Impl>& state, const std::string& assistant_raw,
                                    const std::string& finish_reason, bool from_model = true);
  static void PersistAssistantToThread(const std::shared_ptr<Impl>& state, const std::string& assistant_raw,
                                       std::string* out_message_id = nullptr);
  static void InjectSynthesisPolicy(const std::shared_ptr<Impl>& state);
  static void PopulateTurnTraceFromPlan(const std::shared_ptr<Impl>& state);
  static std::vector<std::string> AllowedToolNames(const std::shared_ptr<Impl>& state);
  /** `only_thread`: cancel only when the parked request belongs to that thread (a turn elsewhere leaves it alone). */
  static void CancelParkedApproval(const std::shared_ptr<Impl>& state, ParkedApprovalState reason,
                                   const std::optional<std::string>& only_thread = std::nullopt);
  static void PushApprovalClosed(const std::shared_ptr<Impl>& state, const ParkedApproval& park,
                                 ApprovalOutcome outcome);
  static void RecordParkedCardEntry(const std::shared_ptr<Impl>& state, const std::string& entry_id);
  static void ParkForPermission(const std::shared_ptr<Impl>& state, TurnExecutionResult execution);
  static void ResumeToolPermissionOnWorker(const std::shared_ptr<Impl>& state, std::string approval_id,
                                           std::string decision, std::string decision_label);
  static ApprovalResumeError ValidateParkedResume(const std::optional<ParkedApproval>& park,
                                                  const std::string& approval_id, bool busy);

  /**
   * The step running on this thread belongs to a turn that was stopped (Cancel) and replaced by a newer Submit:
   * it must not touch the session's turn state, which is the newer turn's now. Logged with `where`. Outside a
   * turn step (UI thread, configure): false.
   */
  static bool StaleStep(const std::shared_ptr<Impl>& state, const char* where);
  static void PushEvent(const std::shared_ptr<Impl>& state, AgentEvent event);
  /** `thread_id`: the turn's thread (an ended turn passes it explicitly: pending_thread_id is cleared by then). */
  static void PushLoading(const std::shared_ptr<Impl>& state, bool loading, const std::string& thread_id = {});
  static ToolMeta MetaForTool(const std::shared_ptr<Impl>& state, const std::string& name);
  static void PushToolActivity(const std::shared_ptr<Impl>& state, const std::string& tool_name,
                               const std::string& status);
  static void PushAssistantReady(const std::shared_ptr<Impl>& state, const std::string& entry_id,
                                 const std::string& text, const std::string& finish_reason,
                                 std::vector<BriefAiSource> sources = {}, bool from_model = true);
  static void PushError(const std::shared_ptr<Impl>& state, const std::string& message, bool retryable = false,
                        const std::string& error_kind = {});
  static void PushError(const std::shared_ptr<Impl>& state, const Error& err);
  static void FinishTurn(const std::shared_ptr<Impl>& state);
  static void RefreshCompactionService(const std::shared_ptr<Impl>& state);

  std::shared_ptr<Impl> impl_;
};

} // namespace pbr

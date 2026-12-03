#pragma once

#include "foundation/platform/ScreenKeyboardGeometry.h"
#include "lib/ui/ContextMenuHost.h"
#include "lib/ui/NameWords.h"
#include "lib/ui/ShellTypes.h"
#include "foundation/data/UserPreferences.h"
#include "common/Module.h"
#include "gui/shell/CallKeyPress.h"
#include "gui/shell/CallPictureKeys.h"
#include "gui/shell/ShellAiDot.h"
#include "gui/shell/ShellHomeMascot.h"
#include "gui/shell/NotificationTapCover.h"
#include "gui/shell/SafeAreaSettle.h"
#include "gui/shell/ShellLayoutRml.h"
#include "gui/shell/ShellStatusbar.h"
#include "gui/shell/StatusbarText.h"
#include "gui/CallActionsPorts.h"
#include "gui/CallChromeSync.h"
#include "gui/FlowCoordinatorPorts.h"
#include "gui/PinGateActionPorts.h"
#include "gui/shell/ShellCallChromePorts.h"
#include "gui/shell/ShellCallChromeRml.h"
#include "gui/shell/ShellCallChromeGesture.h"
#include "gui/shell/ShellDrawerOpenGesture.h"
#include "lib/ui/ShellGestureAxis.h"
#include "gui/shell/ShellLargeTitleScroll.h"
#include "gui/shell/ShellFavoritesSnap.h"
#include "gui/shell/ShellNavBarScroll.h"
#include "gui/shell/ShellSplitterDrag.h"
#include "gui/shell/SessionSwipeGesture.h"
#include "gui/shell/ShellPageSheetGesture.h"
#include "gui/shell/ShellSwipeBackGesture.h"

#include <ui/data/DataModelHandle.h>
#include <ui/dom/Event.h>
#include <ui/base/Types.h>

#include <chrono>
#include <functional>
#include <optional>
#include <source_location>
#include <map>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace ui {
class Context;
class Element;
} // namespace ui

namespace pbr {

class ElementCallVideoTile;

enum class DismissStyle { Instant, Animated };

enum class DismissTarget {
  None,
  LocalBack,
  CompactChatOverlay,
  AuxiliarySheet,
  Transient,
  OverlayLayer,
  /** Phone Me / Contacts root page: back to the tab it was entered from (ShellHost::HiddenTabBack). */
  HiddenTab,
};

struct LocalBackEntry {
  std::string id;
  std::function<void()> commit;
};

class ShellHost : public Module {
public:
  /** Theme / appearance / chrome materials projected from ProfilePreferences. */
  struct ChromePrefs {
    std::string theme = "themes/base.rcss";
    std::string appearance = "system";
    bool reduce_transparency = false;
    bool compact_chrome_frost = true;
    /** Phone AI dot: shown or not, its look (`a`–`g`) and size (`s` / `m` / `l`). */
    bool ai_dot = true;
    std::string ai_dot_look = "auto";
    std::string ai_dot_size = "m";
    /** Me -> AI assistant -> Animated home logo. */
    bool home_animated_logo = true;

    bool operator==(const ChromePrefs& other) const {
      return theme == other.theme && appearance == other.appearance &&
             reduce_transparency == other.reduce_transparency && compact_chrome_frost == other.compact_chrome_frost &&
             ai_dot == other.ai_dot && ai_dot_look == other.ai_dot_look && ai_dot_size == other.ai_dot_size &&
             home_animated_logo == other.home_animated_logo;
    }
    bool operator!=(const ChromePrefs& other) const { return !(*this == other); }
  };

  /** Whether going from `previous` to `next` needs ShellHost::Apply (the material, the dot, the home logo). */
  static bool NeedsApply(const ChromePrefs& next, const ChromePrefs* previous) {
    return !previous || next.reduce_transparency != previous->reduce_transparency ||
           next.compact_chrome_frost != previous->compact_chrome_frost || next.ai_dot != previous->ai_dot ||
           next.ai_dot_look != previous->ai_dot_look || next.ai_dot_size != previous->ai_dot_size ||
           next.home_animated_logo != previous->home_animated_logo;
  }

  static ChromePrefs ProjectChrome(const ProfilePreferences& prefs);
  /** Apply material fields only (theme/appearance are Theme-owned). */
  void Apply(const ChromePrefs& prefs);

  ShellHost();

  void BindShellMessaging(MessagingShellPorts ports);
  /** Advanced settings shown or not (the status popover's network-settings link follows it). */
  void SetShowAdvancedSettings(bool shown);
  void BindPinGateActions(PinGateActionPorts ports);
  void BindFlowCoordinator(FlowCoordinatorPorts ports);
  void BindCallActions(CallActionsPorts ports);
  void BindScanAction(std::function<void()> action);

  void Initialize(ui::Context* context);
  void SyncLayout();
  /**
   * `reason` names the caller for the log and the shell.sync_layout_slow metric. Without one, the call
   * site (file:line) is used, so every request can be told apart.
   */
  void RequestSyncLayout(bool restore_focus_after = false, const char* reason = nullptr,
                         std::source_location where = std::source_location::current());
  /** Mount/clear call ring + in-call overlays without remounting the full shell tree.
   *  Defers to the next UI turn so Rml click handlers are not mid-dispatch on destroyed nodes. */
  void RemountCallChrome();
  /** Mount/clear alert/confirm/prompt into #shell-dialog-mount (not full SyncLayout). */
  void RemountDialogChrome();
  /** Mount/clear PIN gate into #shell-pin-gate-mount (not full SyncLayout). */
  void RemountPinGateChrome();
  /** Mount `body` into the overlay mount element `mount_id` (empty body clears). Deferred to the next UI turn. */
  void MountOverlayBody(const std::string& mount_id, const std::string& body);
  void Update(ui::Context* context);
  /** Call after ui::Context::Update so RequestNextUpdate is not cleared by it. Arms power-save. */
  void NotifyFrameEnd(ui::Context* context);

  ShellState& State() { return state_; }
  const ShellState& State() const { return state_; }

  void RegisterPane(const PaneSpec& spec);
  void SetAuxiliaryAvailable(bool available);
  void OpenAuxiliary();
  void CloseAuxiliary();
  void ToggleAuxiliary();
  /**
   * The wide layout's ask-AI side panel beside / over the open chat (DEV/DESIGN-desktop-ui.md step 3): the one
   * AskAiPanel view in the chat's right-hand slot. Opening, closing and the beside / drawer choice change classes on
   * that slot only (no remount of the conversation); the view is mounted while open. The choice follows the row's
   * measured width with a hysteresis (ShellLayout::AskSideIsDrawer) once per frame (NotifyFrameEnd).
   * Escape closes it after every layer, dialog and pushed page (HandleDismiss).
   */
  /** True when the panel is open after the call (it was open already, or the slot of a shown chat took it). */
  bool OpenAskSide();
  /** `by_user`: the user closed it (its X, Escape, the top bar button): the chat composer takes the focus back. */
  void CloseAskSide(bool by_user = false);
  bool AskSideOpen() const { return state_.ask_side_open; }
  /** After the panel's slot opened or closed by any path (the button, its X, Escape, a layout change). */
  void SetOnAskSideChanged(std::function<void(bool open)> callback) { on_ask_side_changed_ = std::move(callback); }
  /**
   * On phones, moving from a tab in the bar to a hidden tab (ShellLayout::IsHiddenTabOnCompact: Me, Contacts) by any
   * path remembers the tab left, for HiddenTabBack; a chat overlay open there stays open under the hidden tab's page.
   */
  void SelectNavTab(NavTab tab);
  /** A tab-bar click (the select_nav_tab event); a second tap on the AI tab stays put. */
  void OnNavTabClicked(const std::string& tab_name);
  /** Phone hidden tab's root page (its back, edge swipe, system back): the tab it was entered from (else Chats). */
  void HiddenTabBack();
  /** Phone Settings: a secret page (Move to a new device) is shown over a section; the tab bar is off while it is. */
  void SetSecretPageOpen(bool open);
  /**
   * Phone AI page: the AI conversation list slides in from the left (DEV/PLAN-minimal-nav.md C). Opening first lets
   * go of the composer (keyboard down, its inset back to the home indicator's). No-op on the desktop. The drawer is
   * closed again by its ✕ / scrim, a picked conversation (OpenCompactChat), a tab switch, the desktop layout, a call
   * screen or ring, a pushed page or layer, and the system back (HandleDismiss, before anything under it). Closing
   * lets go of the drawer's row swipes at once; its DOM goes on the next UI turn (RemountAiDrawer), never inside the
   * click that closed it.
   */
  void OpenAiDrawer();
  void CloseAiDrawer();
  /** Closes every overlay layer (dialogs excluded), top first: a reset of the profile leaves none of the old account's. */
  void CloseAllLayers();
  /** The desktop title strip's text (WindowTitleFor); no effect on a platform without the strip. */
  void SetWindowTitle(const std::string& title);
  /**
   * The drop hint over the chat pane: `text` shows it, empty hides it. `words` (the same sentence cut at the name) is
   * given only when dropping would send: the hint then has its "can drop" form (badge, the name in bold, the limit line);
   * without it it is a refusal's line. Dirties only on change.
   */
  void SetDropHint(const std::string& text, const std::optional<NameWords>& words = std::nullopt);
  /** How long until the drop hint should hide itself (empty = no wake needed); NotifyFrameEnd arms the idle wake from it. */
  void BindDropHintWake(std::function<std::optional<int64_t>()> ms_until_hide) {
    drop_hint_wake_ = std::move(ms_until_hide);
  }
  /** The drawer's rows have their swipe listeners (only while it is mounted). */
  bool AiDrawerRowSwipesAttached() const { return drawer_session_swipe_.Attached(); }
  /** Phone layout: the AI page (Home) shows with nothing over it (no chat, pushed page, layer or drawer). */
  bool HomeRootShown() const;
  /** Phone layout: the hidden tab's own root page is on top (nothing pushed over it, no settings page open). */
  bool HiddenTabRootShown() const;
  /** What a back (edge swipe, system back, the arrow) closes now: the one resolver they all go through. */
  DismissTarget BackTarget() const { return ResolveDismissTarget(); }
  /** Phone Settings home with no chat thread under it: a root page of the tab bar (no back arrow, no edge swipe). */
  bool SettingsHomeRootShown() const;
  /** Phone root pages: flips the large-title state; dirties the model only when it changes. */
  void SetLargeTitleCollapsed(bool collapsed);
  /** Chats header status line, event-driven (never polled): known=false shows nothing; else online/offline. Dirties only on change. */
  void SetChatsLink(ChatsLink link);
  void SetChatsLink(const bool known, const bool online) {
    SetChatsLink(!known ? ChatsLink::Unknown : (online ? ChatsLink::Online : ChatsLink::Offline));
  }
  /** `keep_compact_chat`: a chat overlay stays open (under a hidden tab, or again on the way back to it). */
  void ClearTabContext(bool keep_compact_chat = false);
  void SetPrimaryPane(const std::string& key);
  void ClearPrimaryPane();
  void OpenCompactChat();
  void CloseCompactChat();
  void PushTransient(const PaneSpec& spec);
  void PopTransient();
  int PushLayer(const PaneSpec& spec);
  void CloseLayer(int layer_id = -1);
  /** Layer `layer_id` (PushLayer) is still open: not closed by its X, the scrim, a swipe or code. */
  bool HasLayer(int layer_id) const;
  /** `closed` runs once, after layer `layer_id` is removed by any path (CloseLayer is the only way out). */
  void WatchLayerClosed(int layer_id, std::function<void()> closed);
  /** Closes every page sheet layer, top first (each owner hears its own close as for a swipe). */
  void ClosePageSheets();

  /**
   * Single dismiss entry for Escape, back buttons, and swipe gestures.
   * Animated style schedules CommitDismiss after the exit transition.
   * When `force` is set, that target is dismissed (sheet swipe ignores local back).
   */
  bool RequestDismiss(DismissStyle style = DismissStyle::Instant, DismissTarget force = DismissTarget::None);
  bool HandleDismiss();

  /** Nested back within the current interruption (e.g. settings list→detail). */
  void PushLocalBack(const std::string& id, std::function<void()> commit);
  bool ClearLocalBack(const std::string& id);
  bool HasLocalBack(const std::string& id) const;
  void RefreshDismissGestures();

  /** Full window-model refresh (e.g. after SyncLayout remount). Prefer domain helpers. */
  void DirtyWindow();
  /** Nav / layout / sheet / auxiliary / transient binding keys. */
  void DirtyNavChrome();
  /**
   * The wide layout's call marks outside the call cards: the Chats icon's green dot (a ring or a call is up and another
   * tab shows) and the Chats list's rows through SetOnCallRowsChanged. Reads only the call
   * chrome and the nav tab; dirties only what changed.
   */
  void RefreshCallIndicators();
  /** Banner / toast / dialog binding keys. */
  void DirtyFeedback();
  /** PIN gate + unlock_in_progress binding keys. */
  void DirtyPinGate();
  /** Activity / statusbar / titlebar / fonts_ready binding keys. */
  /** Call ring / in-progress window model keys (not nav/dialog/pin). */
  void DirtyCallChrome();
  /**
   * Copy presenter call-chrome snapshot into State, then Remount or DirtyCallChrome + force-frame.
   * Classification (None / DirtyOnly / Remount) is owned by CallController.
   */
  void ApplyCallChromeSnapshot(const CallChromeSnapshot& snapshot, CallChromeUpdate update);
  /** The call page's content height in dp (window less the status bar and the bottom inset); 0 before a window exists. */
  int CallPageHeightDp() const;
  /**
   * The call's picture is on screen, so its frames are worth copying and uploading (DEV/PLAN-desktop-call-ui.md C-2):
   * the phone, always; the wide layout, while the picture fills the window, or is in the call's chat (its main pane)
   * and not collapsed.
   */
  bool CallPictureOnScreen() const;
  /** The spotlit / 1:1 picture's fill <-> fit toggle (its corner button, the desktop's double click). */
  void CallSpotlightFit();
  /**
   * The people-tiles of the call's picture that can be seen right now (their stream ids): not those scrolled out of the
   * grid or the strip, not those with no size yet. Nullopt: not known to be a picture of tiles (the phone, no picture
   * mounted, collapsed, another page): the caller treats every stream as in view (it is gated by CallPictureOnScreen).
   * Reads the boxes the layout already has; a handful of elements.
   */
  std::optional<std::vector<uint32_t>> CallVisiblePeerStreams() const;
  /** Wide layout: sets the call picture's size (CallPicture) and remounts the call chrome. */
  void SetCallPicture(CallPicture picture);
  /** Fill window: hide or show the call's chat strip beside the picture (per call). */
  void SetCallStripHidden(bool hidden);
  /** The strip's toggle: Hide chat while it shows; else Show chat, opening the call's chat first when another page is open. */
  void ToggleCallStrip();
  /** Copy presenter PIN gate snapshot into State (binding target). */
  void ApplyPinGateState(const PinGateState& state);
  /**
   * Recompute startup_cover_visible from armed + unlock_in_progress + pin gate.
   * PIN input always wins (cover hides).
   */
  void ReconcileStartupCover();
  /** Clear the first-paint arm after deferred unlock has decided what to do. */
  void SettleStartupCoverArm();
  /**
   * A notification tap brought the app up for one chat (NotificationTapCover::ShouldArm, decided by Application): the
   * startup cover stands in for the page left behind until ReleaseTapCover, a ring or call screen, or the hold's end.
   * The PIN gate stays on top of it.
   */
  void ArmTapCover();
  /** The tapped chat (or the chat list) is open: the cover goes once the layout showing it is built. */
  void ReleaseTapCover();
  bool TapCoverArmed() const { return tap_cover_.Armed(); }
  /**
   * The one place the tap cover's clock runs (once per frame, from Update): the foreground starts the hold, its end or a
   * ring / call screen drops the cover. Reconciling the cover otherwise only reads the state.
   */
  void TickTapCover(NotificationTapCover::Clock::time_point now);
  /** The chat that opens next is the tapped one (OpenTappedThread brackets its select): its page is there at once. */
  void SetTappedChatOpening(bool opening) { tapped_chat_opening_ = opening; }
  /**
   * Phone: a tapped notification's chat opens with nothing left over it: every layer (page sheets, the scanner, a
   * picture; each owner hears its close), the pushed pages and the AI drawer go; on a hidden tab (Settings, Contacts)
   * the tab goes too, to Chats. The call screen is not a layer: it stays. Only while the tap's cover is armed (the app
   * came up for the tap and nothing showed yet); no-op otherwise and on the desktop.
   */
  void ClearForTappedChat();
  // Deferred remount of the nav rail (safe from click handlers). Use when badge counts change
  // and DirtyVariable alone may not refresh data-if views.
  void RequestRemountNavRail();
  void SetActivityVisible(bool visible);
  /** Busy indicator: top strip (compact/mobile) and status-bar activity text (desktop expanded). */
  void SetActivity(bool visible, const ui::String& message = {});
  void SetOnBeforeTransientMount(std::function<void(const std::string& key)> callback);
  void SetOnTransientMounted(std::function<void(const std::string& key)> callback);
  void SetOnTransientPopped(std::function<void(const std::string& key)> callback);
  void SetOnNavTabChanged(std::function<void(NavTab tab)> callback);
  /**
   * Phone: back from a hidden tab (Me, Contacts) to the tab it covered, where a chat overlay stayed open: the chat is
   * on screen again (after the tab-changed callback). Its messages are read now (ChatController).
   */
  void SetOnCompactChatShownAgain(std::function<void()> callback);
  void SetOnLayoutModeChanged(std::function<void(LayoutMode mode)> callback);
  /**
   * The chats a ring / a call belongs to, or the call's running time, or the layout changed (DEV/PLAN-desktop-call-ui.md
   * step E): the Chats list marks its rows again (ChatController::OnCallRowsChanged). Not fired for the level meters and
   * the other call updates that leave those alone.
   */
  void SetOnCallRowsChanged(std::function<void()> callback);
  /**
   * The wide layout's call's running time ticked (review F6(e)): the call row's one text is rewritten
   * (ChatController::OnCallClockChanged), no row is walked. Never on the phone layout (its list has no call marks).
   */
  void SetOnCallClockChanged(std::function<void()> callback);

  /** Secondary-pane prefs from disk (width is clamped). Remounts when they differ from the current state. */
  void SetSidebarPrefs(int width_dp, bool collapsed);
  /** Fired after the user resizes or collapses/expands the secondary pane (persist here). */
  void SetOnSidebarChanged(std::function<void(int width_dp, bool collapsed)> callback);
  /** Auxiliary-pane width from disk (clamped). Remounts when it differs from the current state. */
  void SetAuxiliaryWidthPref(int width_dp);
  /** Fired after the user resizes the auxiliary pane (persist here). */
  void SetOnAuxiliaryWidthChanged(std::function<void(int width_dp)> callback);
  /** Collapse/expand the secondary pane (expanded layout, tabs with a secondary pane only). */
  void ToggleSidebarCollapsed();
  void SetOnLayoutSynced(std::function<void()> callback);
  /** Runs when the window's size in pixels changes (a rotation, a resize), and once at the first tick. */
  void SetOnViewportResized(std::function<void()> callback);
  /** Called as each SyncLayout ends with its whole duration in ms (measurement: chat.open's layout_ms). */
  void SetOnSyncLayoutMeasured(std::function<void(int64_t ms)> callback);
  /** Phone Chats list: a swipe-row button (or a full swipe) was used on `thread_id`. */
  void SetOnSessionSwipeAction(SessionSwipeGesture::ActionCallback callback);
  /** Phone New chat page: a swipe-row button (`swipe-action` text as in new_chat.rml) was used on `contact_id`. */
  void SetOnNewChatSwipeAction(SessionSwipeGesture::NamedActionCallback callback);

  /** Seed safe-area insets from machine.json (used when SDL reports zero). */
  void SetSafeAreaInsetsFromPrefs(int top_dp, int bottom_dp);
  void RefreshSafeAreaInsets(ui::Context* context);

  /**
   * Mobile/compact IME-replacement bottom panel (no scrim, remount-only).
   * Dismisses the OSK and latches height from the last IME inset (or a default).
   * @return false when bottom-chrome presentation is not used (expanded desktop).
   */
  bool SetBottomChrome(const BottomChromeSpec& spec);
  void ClearBottomChrome();
  bool BottomChromeOpen() const { return bottom_chrome_open_; }
  bool UsesBottomChromePresentation() const;
  void SetOnBottomChromeDismissed(std::function<void()> callback);

  /** Sync compact chrome material prefs from profile; resyncs shell when changed. */
  void SyncChromeMaterialPrefs(bool reduce_transparency, bool compact_chrome_frost);

  /**
   * Phone AI dot (DESIGN-pp-ui §8.14): the Me → AI assistant switch, look (`a`–`d`) and size (`s` / `m` / `l`); takes
   * effect at once.
   */
  /** `look` is the pref: `auto` (the day's look, LookForDate) or `a`-`d`. */
  void SetAiDot(bool enabled, const std::string& look, const std::string& size);
  /** PP_DEBUG_MASCOT_ACT (a development aid, CONFIGURATION.md): ShellHomeMascot::SetDebugActDelayMs. */
  void SetDebugMascotActMs(int64_t ms) { home_mascot_.SetDebugActDelayMs(ms); }
  /** Settings -> Appearance -> Animated home logo (the AI Home's logo is the mascot, or the static icon). */
  void SetHomeAnimatedLogo(bool animated);
  /** Where the AI dot rests, from disk (side, height in its band 0–1000). */
  void SetAiDotPlace(bool left, int y_permille, bool tucked);
  /** A tap on the AI dot (open the ask-AI panel). */
  void SetOnAiDotTap(std::function<void()> callback);
  /** The user dragged the AI dot to a new resting place (persist it). */
  void SetOnAiDotMoved(std::function<void(bool left, int y_permille, bool tucked)> callback);
  /**
   * True while a page with secrets on it is up (Me → Account & security: change PIN, recovery phrase). The AI dot does
   * not sit on it, and neither it nor the PIN gate is in the OS's copies of the screen (SecureScreen).
   */
  void SetSecretPage(std::function<bool()> showing);
  /** The chat open in the wide layout's main pane ("" none): the call's picture shows in the call's own chat only. */
  void SetOpenChatThread(std::function<std::string()> thread_id);
  /** True while a secret can be read on screen (the recovery phrase shown): SecureScreen::SetSecretLegible. */
  void SetSecretLegible(std::function<bool()> showing);

  bool RegisterWindowModel(ui::Context* context);

  friend struct ShellHostTestAccess;     // tests press the call answer handlers
  friend struct ShellHostRingCardAccess; // tests drive the incoming-call card's tap guard clock

private:
  /** The picture's peer tile the fill / fit toggle is about (the spotlit card's, or the 1:1 peer's; null: none). */
  ElementCallVideoTile* SpotlitVideoTile();
  // Data-model events with more to them than one call.
  void DismissBanner();
  void DialogOk();
  void DialogCancel();
  void DialogToggleCheckbox();
  void DialogToggleNote();
  void PinGateSubmit();
  void PinGatePaste(); // read the clipboard into the transfer-code / phrase box (iOS has no paste menu there, B163)
  void PinGateClearPayload();
  /** The link page's "Copy as text": the offer to the clipboard (M027). */
  void PinGateCopyOffer(); // clear a pasted transfer code so the textarea comes back (B166)
  void PinGateCancel();
  void PinGateSetPin();
  void PinGateUseDefault();
  void PinGateIdentityNew();
  void PinGateIdentityLink();
  void PinGateIdentityPhrase();
  void PinGateUseSavedCopy();
  void PinGateForgotToggle();
  void PinGateUsePinInstead(); // "Enter PIN instead" while waiting for the phone's unlock (PIN grace window)
  void CallAccept();
  void CallAcceptVoice();
  void CallAcceptCharge();
  void CallDecline();
  void CallLeave();
  void CallRetry();
  void CallRedial();
  void CallMute();
  void CallCamera();
  void CallFlipCamera();
  void CallSpeaker();
  void CallInvite();
  void CallMinimize();
  void CallRestore();
  /** Wide in-call card: a click on its blank area opens the call's chat; one on a key is the key's alone. */
  void CallCardOpen(ui::Event& event);
  /** Wide in-call card / picture: "More" - add people, make a group, flip the camera (whichever the call offers). */
  void CallMore(ui::Event& event);
  /** What CallMore offers: the folded keys first while the slot's card is folded (review F2), then More's own. */
  std::vector<ContextMenuAction> CallMoreActions(const ui::Element* key);
  void CallDetails();
  void TitlebarMinimize();
  void TitlebarToggleMaximize();
  void TitlebarClose();

  ui::Element* ShellRoot() const;
  /** The shell's markup from its state now. */
  ShellLayoutRml Rml() const;
  const char* NavContentKey() const;
  void MountPaneBodies();
  void RemountBottomChrome();
  void FlushRemountBottomChrome();
  void RemountBottomChromeNow();
  void MountNavRail();
  void MountNavContent();
  void MountComposer();
  void DetachDismissGestures();
  void AttachSwipeBackGesture();
  void AttachSplitterDrag();
  void AttachLargeTitleScroll();
  void AttachAuxiliarySplitterDrag(ui::ElementDocument* doc);
  void NotifySidebarChanged();
  void DetachCallChromeGesture();
  void AttachCallChromeGesture();
  void AttachCallStorySheetGesture();
  void ApplyCallStorySheetDetent();
  void ApplyLayoutModeFromContext(ui::Context* context);
  void OnLayoutModeChanged();
  int AllocatePaneId();
  int AllocateOverlayId();
  const PaneState* FindPane(const std::string& key) const;
  void SaveFocus();
  void RestoreFocus();
  void FlushPendingSyncLayout();
  void RemountCallChromeNow();
  /** The call's chat strip beside the picture filling the window: ShellState::call_strip_shown and the body's class. */
  void ApplyCallStrip(ui::ElementDocument* doc);
  void FlushRemountCallChrome();
  /**
   * The incoming-call card (wide layout): into the current main pane's call slot, or - while that pane's top is covered
   * (CallRingCardCovered) - into #shell-call-ring-mount; the phone's ring page as before. Leaves a card already in place.
   */
  void MountRingCard(ui::ElementDocument* doc);
  /**
   * Wide layout: the in-call card, or the call's picture in the call's own chat (CallLiveSlotRml), into the current main
   * pane's call slot under the ring card; marks the slot and the pane while the picture is there (its size is the
   * RCSS's). Leaves markup already in place.
   */
  void MountLiveSlot(ui::ElementDocument* doc);
  /** The main pane shows the chat the call belongs to (wide layout). */
  bool InCallChat() const;
  /** What the current main pane's call slot holds now: CallSlotContentFor, or None while a pushed page covers it. */
  CallSlotContent CallSlotContentNow() const;
  /**
   * Review F2: the slot's cards follow the main pane's width (CallCardFitFor): `measure` reads the pane's laid-out
   * width (after a layout: NotifyFrameEnd), else the last one is used (a mount, before its first layout). Sets the
   * fits' classes on the slot's two mounts; true when a fit changed (one more frame lays the card out in its new form).
   */
  bool ApplyCallCardFits(ui::ElementDocument* doc, bool measure);
  /** The photo preview (#shell-photo-mount, z 56, over the ring's 53) is up. */
  bool PhotoViewerOpen() const;
  /** The ring tap guard: starts when a ring's card first shows (wide layout), clears itself after kCallRingTapGuard. */
  void StartRingTapGuard();
  void TickRingTapGuard();
  /** The wide call picture's keys fade when they have been still long enough (CallPictureKeys). */
  void TickPictureKeys();
  bool RingTapGuarded() const;
  std::chrono::steady_clock::time_point RingGuardNow() const {
    return ring_guard_now_ ? ring_guard_now_() : std::chrono::steady_clock::now();
  }
  /** #166: the call layer's and the minimised chip's heights as laid out, for the chip's markup (ShellState). */
  void MeasureCallChip(ui::ElementDocument* doc);
  /** #166 diagnostics (call.chip): one line per call chrome remount while the chip is up (and the one leaving it). */
  void DiagCallChipRemount(ui::ElementDocument* doc, bool held);
  void RemountDialogChromeNow();
  void FlushRemountDialogChrome();
  void RemountPinGateChromeNow();
  /** SyncLayout rebuilt the DOM: put every MountOverlayBody body back into its (now empty) mount. */
  void RemountOverlayBodiesNow();
  void FlushRemountPinGateChrome();
  void ResizeComputerLinkPage(ui::Context* context);
  /** The AI drawer's host (#shell-ai-drawer-host): deferred (safe from a click), or now (SyncLayout). */
  void RemountAiDrawer();
  void FlushRemountAiDrawer();
  void RemountAiDrawerNow();
  /** The `ai_drawer` view into #shell-ai-drawer-mount, then its rows' swipes (one attachment per list id). */
  void MountAiDrawer();
  /** The AI page's rightward drag (ShellDrawerOpenGesture) on its minimal block, when the AI page shows. */
  void AttachDrawerOpenGesture();
  /** Composer blurred, keyboard and emoji panel down, the keyboard's inset dropped (OpenAiDrawer). */
  void ReleaseKeyboard();
  DismissTarget ResolveDismissTarget() const;
  void BeginAnimatedDismiss(DismissTarget target);
  /** Compact only: the element that slides out (and in) for `target`; null when it has no page to slide. */
  ui::Element* PageElementFor(DismissTarget target) const;
  /** Phone and the top overlay is a page sheet (PaneSpec::page_sheet). */
  bool TopPageSheet() const;
  /** A released drag moved a page sheet (PaneSpec::page_sheet) to `detent`. */
  void SetSheetDetent(int layer_id, SheetDetent detent);
  /** Slide the element with this id in from the right (adds the shell-page-enter class). */
  void PlayPageEnter(const char* element_id);
  /** The startup logo is wanted: a cold start's first paint or its unlock, never over the PIN gate or a ring. */
  bool StartupLogoWanted() const;
  /** What the tap cover's rules see; `startup_shown`: the logo is up for the start. */
  TapCoverScreen TapCoverScreenNow(bool startup_shown) const;
  void FinishTapCoverRelease();
  void CommitDismiss(DismissTarget target);
  void ApplySafeAreaLayout();
  bool HomeDockApplies() const;
  const char* HomeDockWhy() const;
  void DiagHomeDock(float applied_lift_dp);
  void DiagHomeCache(const char* what, const char* why, float landing_h, float card_bottom);
  void SyncHomeDock(ui::ElementDocument* doc, bool dock);
  bool ChromeFrostEnabled() const;
  /** What is on screen now, for the AI dot (AiDotModel::Shown). */
  AiDotScene AiDotSceneNow() const;
  /** Tells SecureScreen when a secret comes on screen or goes (the PIN gate, the secret page). */
  void SyncSecureScreen();
  /** The AI dot's bound keys (ai_dot_*). */
  void DirtyAiDot();
  /** state_.ai_dot_look from the pref and today; true when it changed. */
  bool ResolveAiDotLook();
  struct SafeAreaFromSdl {
    int top_dp = 0;
    int bottom_dp = 0;
    int keyboard_win = 0;               // the on-screen keyboard's cover of our window, in window units (points on iOS)
    int keyboard_top_win = 0;           // the keyboard's top edge in the window (window height when there is none)
    int input_bottom_win = 0;           // the input's bottom edge before any lift, window units
    int focus_bottom_win = -1;          // iPad: the focused bar's / field's bottom edge as laid out now; -1 none
    const char* input_source = "shell"; // what input_bottom_win is: shell | bar | field | field_covered
    int bar_lift_win = 0;               // input_source "bar": the settled lift (SettleBarLift)
    int lift_win = 0;                   // how far the shell goes up so the input sits on the keyboard (KeyboardLift)
    int keyboard_dp = 0;                // lift_win in dp
    int window_w = 0;                   // SDL's window size, window units
    int window_h = 0;
  };
  SafeAreaFromSdl ReadSafeAreaFromSdl();
  /** iPad, keyboard up: input_bottom_win from the focused chat input bar's real box (or the focused field's). */
  void MeasureKeyboardInput(SafeAreaFromSdl& insets, float px_per_win);

  struct PendingDismiss {
    DismissTarget target = DismissTarget::None;
    std::chrono::steady_clock::time_point at;
  };

  ui::Context* context_ = nullptr;
  ShellState state_;
  ShellConfig config_;
  int safe_area_top_from_prefs_dp_ = 0;
  int safe_area_bottom_from_prefs_dp_ = 0;
  SafeAreaSettle safe_area_settle_;             // iPad: keeps frames coming while the window controls' inset settles
  int logged_keyboard_dp_ = -1;                 // the keyboard lift last written to the log (RefreshSafeAreaInsets)
  int keyboard_lift_applied_win_ = 0;           // the keyboard lift in the layout now (window units)
  const ui::Element* keyboard_field_ = nullptr; // iPad: the non-bar field the decision below is for (compared only)
  bool keyboard_field_covered_ = false;         // that field was under the keyboard when it got the focus
  std::string logged_input_source_ = "shell";   // the keyboard input source last written to the log
  /** iPad: what the chat input bar's lift was settled for; a change starts a new settling (MeasureKeyboardInput). */
  struct BarTarget {
    const ui::Element* bar = nullptr; // compared only
    int keyboard_top = -1;
    int bar_h = -1;
    LayoutMode mode = LayoutMode::Compact;
    int window_w = 0;
    int window_h = 0;
  };
  BarTarget bar_target_;
  BarLiftSettle bar_settle_;
  int layout_passes_ = 0; // finished layouts (NotifyFrameEnd): the settle takes at most one step per pass
  /** The AI Home measured with nothing up (SyncHomeDock): window height, landing height, card bottom (dp); 0 = unseen. */
  float home_cache_window_dp_ = 0.f;
  float home_cache_landing_h_dp_ = 0.f;
  float home_cache_card_bottom_dp_ = 0.f;
  std::string home_dock_last_diag_;
  std::string home_dock_last_cache_diag_;
  /** Last IME-sized bottom inset from SDL (latched while keyboard visible). */
  int last_ime_bottom_dp_ = 0;
  /** Synthetic bottom inset while bottom chrome (IME replacement) is open. */
  int bottom_chrome_height_dp_ = 0;
  /** The panel keeps a share of the window's height (BottomChromeSpec::height_share), not the keyboard's. */
  bool bottom_chrome_fixed_height_ = false;
  bool bottom_chrome_open_ = false;
  std::string bottom_chrome_key_;
  std::string bottom_chrome_rml_path_;
  bool remount_bottom_chrome_pending_ = false;
  std::function<void()> on_bottom_chrome_dismissed_;
  LayoutMode last_synced_mode_ = LayoutMode::Expanded;
  int next_pane_id_ = 1;
  int next_overlay_id_ = 1;
  float elapsed_ms_ = 0.f;
  std::optional<PendingDismiss> pending_dismiss_;
  /** Id of a page to slide in once the next SyncLayout has built it (transient page, chat overlay). */
  std::string page_enter_pending_id_;
  /** A page sheet just pushed: it gets .shell-page-sheet-enter (slide up) once the layout is built. */
  std::string sheet_enter_pending_id_;
  /** A swipe-back already started the slide-out; BeginAnimatedDismiss must not restart it. */
  bool slide_out_started_ = false;
  std::vector<LocalBackEntry> local_back_stack_;
  /** Phone: the tab-bar tab left for a hidden tab (Me, Contacts); HiddenTabBack returns to it. */
  NavTab tab_before_hidden_ = NavTab::Sessions;
  ui::String saved_focus_id_;
  bool sync_pending_ = false;
  /** Who asked for the pending / running SyncLayout (first request) and how many requests it merges. */
  std::string pending_sync_reason_;
  int pending_sync_requests_ = 0;
  std::string running_sync_reason_ = "direct";
  int running_sync_requests_ = 1;
  bool remount_call_chrome_pending_ = false;
  /** The markup last mounted for the wide incoming-call card ("" none): a remount that finds it in place does nothing. */
  std::string ring_card_markup_;
  /** The wide call slot's card / picture as last mounted ("" none), and what the slot was to hold then. */
  std::string live_slot_markup_;
  /** Review F2: the main pane's width (dp) as last laid out (0: not yet), and the slot's cards' forms. */
  float call_pane_dp_ = 0.f;
  CallCardFit ring_card_fit_ = CallCardFit::Full;
  CallCardFit live_card_fit_ = CallCardFit::Full;
  /** #shell-call-in-progress-mount's markup as last mounted, and whether that was on the wide layout. */
  std::string in_progress_markup_;
  bool in_progress_markup_wide_ = false;
  CallSlotContent live_slot_content_ = CallSlotContent::None;
  bool live_slot_in_call_chat_ = false; // the open chat was the call's when the slot was last mounted
  /** The call the picture's size belongs to: a new call starts at TwoThirds. */
  std::string call_picture_call_id_;
  std::function<std::string()> open_chat_thread_;
  /** The ring tap guard: whether it runs, which ring it is for, when it ends; the clock tests replace. */
  bool ring_guard_on_ = false;
  std::chrono::steady_clock::time_point ring_guard_until_{};
  std::function<std::chrono::steady_clock::time_point()> ring_guard_now_;
  /** The wide call picture's fading keys (on the ring guard's clock, which tests drive). */
  CallPictureKeys picture_keys_{[this]() { return RingGuardNow(); }, [this]() { return context_; }};
  /** Review F5: a press on a call key held across a rebuild of the key still clicks it on release. */
  CallKeyPress call_key_press_{[this]() { return RingGuardNow(); }};
  /** #166: a call chrome remount kept the minimised chip as it was (a drag still owned it): rebuild once it settles. */
  bool call_chip_rebuild_held_ = false;
  /** The chip's mode and place at the last call.chip remount line (its `reason`). */
  bool diag_chip_minimized_ = false;
  bool diag_chip_tucked_ = false;
  int diag_chip_side_ = 0;
  int diag_chip_y_ = 0;
  bool remount_dialog_chrome_pending_ = false;
  bool remount_pin_gate_chrome_pending_ = false;
  bool remount_ai_drawer_pending_ = false;
  /** The drawer was just opened: it slides in once mounted (not on a remount while it stays open). */
  bool drawer_enter_pending_ = false;
  /** Last body per overlay mount id (onboarding wizard); survives the full rebuild in SyncLayout. */
  std::map<std::string, std::string> overlay_bodies_;
  /** True from first paint until SettleStartupCoverArm (deferred unlock decision). */
  bool startup_cover_armed_ = true;
  /** Cleared after cold-start prepare ends — blocks mid-session unlock from re-showing the logo. */
  bool startup_cover_enabled_ = true;
  /** A notification tap's hold (ArmTapCover); shown through startup_cover_visible. */
  NotificationTapCover tap_cover_;
  /** ReleaseTapCover came while a SyncLayout was pending: the cover goes after it, not a frame before. */
  bool tap_cover_release_after_sync_ = false;
  /** The hold's clock and the app's foreground; tests replace them (ShellHostTestAccess). */
  std::function<NotificationTapCover::Clock::time_point()> tap_cover_now_;
  std::function<bool()> tap_cover_foreground_;
  /** A system modal is up (PlatformSystemModalUp by default); tests replace it. */
  std::function<bool()> tap_cover_os_modal_;
  /** Between OpenTappedThread's brackets: the next OpenCompactChat is the tapped chat's. */
  bool tapped_chat_opening_ = false;
  bool restore_focus_after_sync_ = false;
  ShellGestureAxisLock gesture_axis_lock_;
  ShellSwipeBackGesture swipe_back_gesture_;
  ShellPageSheetGesture page_sheet_gesture_;
  /** The phone call page's "how this call got through" sheet (#call-story-sheet) and the stop it stands at. */
  ShellPageSheetGesture call_story_sheet_gesture_;
  SheetDetent call_story_sheet_detent_ = SheetDetent::Large;
  ShellCallChromeGesture call_chrome_gesture_;
  ShellSplitterDrag splitter_drag_;
  ShellSplitterDrag aux_splitter_drag_;
  std::function<void(bool)> on_ask_side_changed_;
  /** The slot's classes, the mounted view and the beside / drawer choice follow `ask_side_open` (UI thread). */
  void RefreshAskSide(bool opening, bool refocus_chat = false);
  void CloseAskSideWhenNoChat();
  bool ApplyAskSideFit(ui::ElementDocument* doc, bool opening);
  bool AskSideSlotShown() const;
  /** A drawer's inline right / bottom (dp) measured from the conversation and its composer strip; {-1, -1}: none. */
  bool ApplyAskSideDrawerEdges(ui::Element* slot, ui::Element* conversation, float ratio);
  ShellLargeTitleScroll large_title_scroll_;
  /** Phone chat header and pushed pages: their bars collapse while the content scrolls. */
  ShellNavBarScroll nav_bar_scroll_;
  /** Home's 关注联系人 row: eases onto a whole person once its scroll is at rest. */
  ShellFavoritesSnap favorites_snap_;
  SessionSwipeGesture session_swipe_;
  /** The AI drawer's list (#ai-drawer-sessions): attached while the drawer is mounted, released when it closes. */
  SessionSwipeGesture drawer_session_swipe_;
  /** The New chat page's contact list (#new-chat-list): attached while that page is the top one, released with it. */
  SessionSwipeGesture new_chat_swipe_{ContactRowSwipeConfig()};
  ShellDrawerOpenGesture drawer_open_gesture_;
  std::function<void()> on_compact_chat_shown_again_;
  SessionSwipeGesture::ActionCallback on_session_swipe_action_;
  SessionSwipeGesture::NamedActionCallback on_new_chat_swipe_action_;
  std::function<void(const std::string&)> on_before_transient_mount_;
  std::function<void(const std::string&)> on_transient_mounted_;
  std::function<void(const std::string&)> on_transient_popped_;
  std::function<void(NavTab)> on_nav_tab_changed_;
  std::function<void(LayoutMode)> on_layout_mode_changed_;
  std::function<void()> on_call_rows_changed_;
  std::function<void()> on_call_clock_changed_;
  /** What on_call_rows_changed_ last fired for (chat ids and time as one string, never logged). */
  std::string call_rows_key_;
  /** The call's running time on_call_clock_changed_ last fired for ("" none). */
  std::string call_clock_key_;
  /** The open chat as the frame loop last saw it during a wide call (review F6(b)). */
  std::string call_open_chat_seen_;
  std::function<void(int, bool)> on_sidebar_changed_;
  std::function<void(int)> on_auxiliary_width_changed_;
  std::function<void()> on_layout_synced_;
  std::multimap<int, std::function<void()>> layer_closed_watchers_;
  std::function<void()> on_viewport_resized_;
  int viewport_width_px_ = 0;
  int viewport_height_px_ = 0;
  std::function<void(int64_t ms)> on_sync_layout_measured_;
  MessagingShellPorts shell_messaging_ports_;
  ShellStatusbar statusbar_{state_, context_, shell_messaging_ports_, [this]() { ApplySafeAreaLayout(); }};
  PinGateActionPorts pin_gate_actions_;
  FlowCoordinatorPorts flow_coordinator_;
  CallActionsPorts call_actions_;
  std::function<void()> scan_action_;
  std::function<std::optional<int64_t>()> drop_hint_wake_;
  ShellAiDot ai_dot_{state_};
  ShellHomeMascot home_mascot_;
  /** The look pref (`auto`, `a`-`d`) and when `auto` was last resolved to state_.ai_dot_look (a day can turn over). */
  std::string ai_dot_look_pref_ = "auto";
  int64_t ai_dot_look_checked_ms_ = 0;
  std::function<void()> on_ai_dot_tap_;
  std::function<void(bool, int, bool)> on_ai_dot_moved_;
  std::function<bool()> secret_page_;
  std::function<bool()> secret_legible_;
  /** What SecureScreen was last told. */
  bool secret_on_screen_ = false;
  bool secret_legible_on_ = false;
};

} // namespace pbr

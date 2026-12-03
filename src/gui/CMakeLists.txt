# Product GUI layer (Rml/SDL presenters + shell). See projects/feature-layer-reorg/ (F008).
# Depends on feature; feature must not depend on gui.
include(PpBrowserFeature)

# The view sources: they include nothing from lib/ (other than lib/ui), domain/, feature/ or the capabilities, and
# link only the UI engine and the base. Their tests build apart (tests/view), without the feature layer.
# scripts/check/check_gui_view_includes.py keeps this list clean; pp_gui_view_closure_check keeps it linkable.
set(PP_GUI_VIEW_SOURCES
    BadgeAggregator.cpp
    CallChromeSync.cpp
    ChatChromeSync.cpp
    FlowCoordinator.cpp
    QrBrightness.cpp
    QrDisplay.cpp
    avatar/AvatarViewController.cpp
    chat/ChatActionLabel.cpp
    chat/DropPane.cpp
    chat/MessageTimeLabel.cpp
    chat/PasteTrigger.cpp
    chat/RegistrationRecovery.cpp
    chat/WorkingSetController.cpp
    contacts/ContactsChromeSync.cpp
    contacts/PeoplePickerChromeSync.cpp
    scan/ElementScanPreview.cpp
    shell/DataModelHost.cpp
    shell/MascotFigure.cpp
    shell/MascotPack.cpp
    shell/SessionSwipeGesture.cpp
    shell/ShellAiDot.cpp
    shell/ShellCallChromeGesture.cpp
    shell/ShellDrawerOpenGesture.cpp
    shell/ShellFavoritesSnap.cpp
    shell/ShellFeedback.cpp
    shell/ShellHomeMascot.cpp
    shell/ShellLargeTitleScroll.cpp
    shell/ShellLayoutRml.cpp
    shell/ShellNavBarScroll.cpp
    shell/ShellPageSheetGesture.cpp
    shell/ShellSplitterDrag.cpp
    shell/ShellSwipeBackGesture.cpp
)

add_library(pp_gui_view STATIC ${PP_GUI_VIEW_SOURCES})
pp_browser_own_include_root(_pp_own_root)
target_include_directories(pp_gui_view PUBLIC ${_pp_own_root})
target_link_libraries(pp_gui_view PUBLIC
  pp_core_base
  pp_lib_ui
  pp_foundation_platform
  pp_foundation_i18n
  ui::core)
pp_browser_apply_warnings(pp_gui_view)

pp_browser_add_feature_library(pp_gui
  SOURCES
    shell/DocumentLoader.cpp
    UiPerfTestController.cpp
    UserFeedback.cpp
    PinGateController.cpp
    EmojiPickerController.cpp
    LinkDeviceText.cpp
    avatar/AvatarCropController.cpp
    avatar/AvatarCropMesh.cpp
    avatar/AvatarCropTouch.cpp
    avatar/ElementAvatarCrop.cpp
    CallController.cpp
    CallDemoScenes.cpp
    chat/AgentTurnController.cpp
    chat/AskAiPanel.cpp
    chat/AttachCardMenu.cpp
    chat/ChatMenus.cpp
    chat/ContactCardFlow.cpp
    chat/ForwardFlow.cpp
    chat/ForwardPreview.cpp
    chat/ForwardProgressController.cpp
    chat/ChatMentionPicker.cpp
    chat/ChatPeerSheet.cpp
    chat/ChatController.cpp
    chat/PictureSendController.cpp
    chat/ChatPictureTextures.cpp
    chat/ChatDataModel.cpp
    chat/ChatThreadChrome.cpp
    chat/ChatTranscriptScroller.cpp
    chat/ActionNoticeText.cpp
    chat/DeliveryNoticeText.cpp
    chat/DownloadRings.cpp
    chat/MessagingReadyTasks.cpp
    chat/OutgoingAttachmentPrep.cpp
    chat/PendingUploadRows.cpp
    chat/SendFailureFix.cpp
    chat/TranscriptRml.cpp
    chat/VoiceBubble.cpp
    chat/VoiceComposer.cpp
    chat/VoicePlayback.cpp
    chat/ChatWidgetHost.cpp
    chat/ChatWidgetStateBuilder.cpp
    chat/GroupInfoSheet.cpp
    chat/GroupLeaveSheet.cpp
    chat/GroupJoinPrompt.cpp
    chat/GroupLinkSheet.cpp
    ClientCompatController.cpp
    MascotPackController.cpp
    contacts/ContactsController.cpp
    contacts/PeoplePickerController.cpp
    scan/QrScanController.cpp
    onboarding/OnboardingController.cpp
    ProfileSettingsSection.cpp
    SecuritySettingsSection.cpp
    SettingsCasLibrary.cpp
    SettingsMyRelays.cpp
    SettingsOwnDevices.cpp
    SettingsController.cpp
    SettingsProfileActions.cpp
    SettingsRunLogsActions.cpp
    SettingsSecurityActions.cpp
    StorageManagerController.cpp
    shell/DeferredStartup.cpp
    shell/MascotPackCache.cpp
    shell/MascotPackFile.cpp
    shell/MascotPackRules.cpp
    shell/RmlMount.cpp
    shell/ShellCallChromeRml.cpp
    shell/ShellStatusbar.cpp
    shell/ShellCallChromePorts.cpp
    shell/ShellChromeApplyPorts.cpp
    shell/ShellFeedbackPorts.cpp
    shell/ShellHost.cpp
    shell/StatusbarText.cpp
    shell/ShellNavigationPorts.cpp
    shell/ShellPinGatePorts.cpp
    shell/ShellSetupPorts.cpp
    BlobQuotaRecoveryFlow.cpp
    ChatStoreRecovery.cpp
  PUBLIC_LIBS
    pp_gui_view
    pp_feature_settings
    pp_feature_ai
    pp_feature_calls
    pp_feature_conversations
    pp_feature_product
    pp_feature_presenters
    pp_foundation_platform
    pp_lib_ui
    ui::core)

if(PP_BROWSER_BUILD_TESTS)
  # Links the whole pp_gui_view archive into an empty main, with only the libraries pp_gui_view names: a view source
  # that needs the feature layer or pp_gui (a symbol only they define) fails here, on every platform, even if no
  # test happens to reach it. Move such a file from PP_GUI_VIEW_SOURCES back to pp_gui.
  file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/gui_view_closure_check_main.cpp "int main() { return 0; }\n")
  add_executable(pp_gui_view_closure_check ${CMAKE_CURRENT_BINARY_DIR}/gui_view_closure_check_main.cpp)
  target_link_libraries(pp_gui_view_closure_check PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,pp_gui_view>")
  # The app's mascot look pack checks as a command, for scripts/mascot/pack_mascot.py (desktop builds with tests).
  if(NOT PP_BROWSER_IS_MOBILE)
    add_executable(pp_mascot_pack_check tools/MascotPackCheckMain.cpp)
    target_link_libraries(pp_mascot_pack_check PRIVATE pp_gui)
    include(pp_lib_rmlui)
    pp_browser_link_rmlui_core(pp_mascot_pack_check)
    pp_browser_apply_warnings(pp_mascot_pack_check)
  endif()
  pp_add_test_subdirectory(tests)
endif()

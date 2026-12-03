#pragma once

#include "lib/ui/ChatWidgetTypes.h"

#include <ui/base/Types.h>

#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/** One emoji of the wide layout's hover bar on a message (the reactions used most). */
struct BarEmojiRow {
  ui::String emoji;
};

/** One person on a message's reactions sheet: the emoji they reacted with, their name and avatar. */
struct ReactorDisplayRow {
  ui::String emoji;
  ui::String title;
  ui::String avatar_letter;
  int avatar_tone = 0;
  bool has_icon = false;
  ui::String icon_src;
  /** This device's own reaction: its row says "Tap to remove" and takes the reaction back. */
  bool is_self = false;
};

/** The chat screen's data model ("chat"): what the GUI binds; ChatController and its parts write it. */
struct ChatScreenState {
  ui::String draft;
  ui::String draft_placeholder;
  ui::String status;
  ui::String thread_title;
  ui::String thread_subtitle;
  /** Phone header: groups only, the member count ("12 members"); empty for direct and AI chats. */
  ui::String thread_phone_subtitle;
  ui::String peer_link_status;
  ui::String peer_link_banner;
  bool show_peer_link = false;
  bool show_peer_link_banner = false;
  bool peer_link_direct = false;
  bool peer_link_via_hop = false;
  bool peer_link_via_relay = false;
  bool peer_link_connecting = false;
  bool peer_link_degraded = false;
  bool peer_link_failed = false;
  bool peer_link_ready = false;
  bool show_retry_peer_dial = false;
  bool thread_encrypted = false;
  bool thread_is_ai = false;
  bool thread_is_private = false;
  bool thread_is_public = false;
  bool thread_is_group = false;
  /** Phone chat title bar: the avatar of the chat list row (first letter of the title, colour index 0..7). */
  ui::String thread_avatar_letter;
  int thread_avatar_tone = 0;
  /** The person's own cached profile photo (local file), when there is one; else the letter avatar shows. */
  ui::String thread_icon_src;
  bool thread_has_icon = false;
  bool compose_disabled = false;
  bool composer_input_disabled = false;
  /** The plus, the camera and the microphone are off: the input is, or an attachment is in flight / failed here. */
  bool attach_disabled = false;
  bool show_attach_button = false;
  bool attachment_uploading = false;
  ui::String attachment_draft_name;
  /** The chip's line while sending ("Uploading 37%") and after a failure; empty falls back to "Uploading…". */
  ui::String attachment_status;
  /** A send did not finish: the chip offers Retry / Discard (the staged ciphertext is kept). */
  bool attachment_failed = false;
  /** The upload card: the bar's fill ("37%"), a small picture of what is sent (picture / video; empty: the type
   *  badge instead), the badge's text ("MP3", as on the storage page), and Cancel pressed (bar stops, the ✕ dims). */
  ui::String attachment_progress_width = "0%";
  /** The same amount as the upload ring's conic-gradient decorator (PendingRingDecorator), "none" at 0. */
  ui::String attachment_ring_decor = "none";
  ui::String attachment_thumb;
  ui::String attachment_type_label;
  bool attachment_cancelling = false;
  /** The camera icon in the composer pill (phones; see ShowCaptureEntry). */
  bool show_capture = false;
  /** The microphone button: this chat can take a voice message (peer or group chat, voice supported here). */
  bool show_voice = false;
  /** A picture bubble is in this chat's transcript: the microphone stays in its place, greyed (not hidden), so the
   *  composer still looks like one; voice waits until the picture's send ends. */
  bool voice_entry_off = false;
  /** A call (or ringing) has the microphone: the button is grey and its tooltip says why. */
  bool voice_blocked = false;
  /** The microphone toggle (text mode) is off: recording, a message being edited or the composer disabled. Not for an upload in flight. */
  bool voice_toggle_disabled = false;
  bool voice_recording = false;
  /** Released to send (or the limit ran out) and the file is still being written: the bar says "Sending…". */
  bool voice_finishing = false;
  /** A picked / captured file is being copied before the upload starts (iOS): the chip says "Sending…". */
  bool attachment_preparing = false;
  /** The chip's condition: an attachment is preparing / uploading / failed in the chat open now (not in another one). */
  bool attachment_here = false;
  /** The picture being sent shows as a bubble in the open chat's transcript: the upload card and chip stay hidden. */
  bool attachment_in_transcript = false;
  /** The centred "Preparing…" overlay between a pick and its choice / bubble (AttachmentPicks), and its second line. */
  bool picking_busy = false;
  bool picking_busy_slow = false;
  /** Voice mode (WeChat style): a "hold to talk" bar replaces the text input. Per app session; off whenever show_voice is. */
  bool voice_mode = false;
  /** Desktop: a click starts, and Send / Cancel buttons end it. Phones: hold, release sends, slide up cancels. */
  bool voice_click_mode = false;
  /** The finger slid far enough up that releasing now cancels. */
  bool voice_cancel_zone = false;
  /** The last seconds before the limit: the timer counts down. */
  bool voice_countdown = false;
  ui::String voice_timer;
  /** The bubble's first line when it is not the timer: the countdown ("N s left") or the limit text. Desktop: the bar's hint. */
  ui::String voice_hint;
  /** The recording's loudness as a bar width ("0%".. "100%"): the wide composer's level meter. */
  ui::String voice_level_width = "0%";
  ui::String voice_title;
  /** Phones: the floating bubble shows (a hold is on). Its box: left / top in dp from the chat overlay's corner ("123dp"),
   *  Strings are tiny; they change by 1dp or more. */
  bool voice_bubble = false;
  ui::String voice_bubble_left = "12dp";
  ui::String voice_bubble_top = "0dp";
  /** The recorder stopped at its limit and the finger is still down: releasing sends, sliding up cancels. */
  bool voice_limit = false;
  /** The level bars' heights ("4dp".."20dp"), newest last. Written on the UI thread only. */
  static constexpr int kVoiceLevelBars = 12;
  ui::String voice_lv[kVoiceLevelBars];
  /** AI image chip: an image is being prepared (image_preparing) or waits for the question. */
  bool image_chip = false;
  bool image_preparing = false;
  bool image_thumb_ready = false;
  ui::String image_thumb_src;
  ui::String image_draft_name;
  /** A reply is being written to a quoted message: the bar above the composer input. */
  bool quote_reply = false;
  /** The open chat is editing one of our messages (the "Edit message" bar; attach / voice off). */
  bool editing_message = false;
  ui::String quote_reply_text;
  bool show_thread_actions = false;
  bool show_peer_sheet = false;
  /** A first message from someone not yet a contact: the bar with Add / Block above the transcript. */
  bool show_stranger_bar = false;
  ui::String stranger_bar_text;
  bool show_call_actions = false;
  /** A group call goes on here that this device may join: the call button reads "Join" (V053). */
  bool call_joinable = false;
  /** Phones: the bar under the header while that call may be joined ("" = no bar). */
  ui::String call_bar_text;
  bool show_forget_memory = false;
  bool show_sync_with_peer = false;
  bool show_thread_menu = false;
  /** The "⋯" menu offers "Search" (a chat is open and messaging is ready). */
  bool show_search = false;
  /** Wide layout only (chat_wide.rml): the top bar's "Ask AI" button shows (a chat with people, messaging ready), and
   *  the side panel it toggles is open. */
  bool show_ask_ai_side = false;
  bool ask_ai_side_open = false;
  /** Search inside the open chat: the search box replaces the header, the step bar replaces the composer. */
  /** Choosing messages to forward (phones): the title bar says how many, the composer gives way to the Forward button. */
  bool forward_selecting = false;
  ui::String forward_count_label;
  bool forward_can_next = false;
  bool search_open = false;
  /** The first index is being built ("Searching…"). */
  bool search_indexing = false;
  ui::String search_query;
  /** "Searching…", "No results" or "3 of 12"; empty while nothing is typed. */
  ui::String search_count_label;
  bool search_has_hits = false;
  bool search_can_older = false;
  bool search_can_newer = false;
  bool show_gap_banner = false;
  bool show_compromised_banner = false;
  bool show_locked_out_banner = false;
  bool show_psk_setup_banner = false;
  bool show_psk_import = false;
  bool psk_has_key = false;
  bool psk_verified = false;
  ui::String psk_fingerprint;
  ui::String psk_export_b64;
  ui::String psk_import_text;
  bool sync_in_progress = false;
  bool show_older_history_hint = false;
  bool show_jump_to_latest = false;
  /** Messages that arrived while scrolled up ("99+" capped); empty when none. */
  ui::String jump_to_latest_count;
  std::vector<TranscriptDisplayRow> turns;
  std::vector<MessageDisplayRow> messages;
  /** The reactions sheet (a tap on a message's emoji): who reacted, grouped by emoji. */
  std::vector<ReactorDisplayRow> reactor_rows;
  /** The hover bar's reactions: the message menu's quick row, the first five of it. */
  std::vector<BarEmojiRow> bar_emojis;
  /** The news reader sheet (view "news_reader"): the item's title, loading / failed, the digest (bound only while it
   *  shows) and Previous / Next for a list. */
  ui::String news_reader_title;
  bool news_reader_translated = false; // the digest shown is an AI translation: one line under the title says so
  bool news_reader_loading = false;
  bool news_reader_failed = false;
  bool news_reader_can_retry = false; // "Try again" under the failure line (event news_reader_retry())
  ui::String news_reader_body_rml;
  bool news_reader_has_nav = false;
  bool news_reader_can_prev = false;
  bool news_reader_can_next = false;
  bool use_messages_layout = true;
  bool loading = false; // a turn runs in THIS thread (thinking + stop key); other threads keep sending (B112)
  bool has_turns = false;
  bool has_queued = false;     // this thread has an AI send waiting for a free turn
  bool busy_elsewhere = false; // other chats take every turn: a question here would wait (shown above the composer)
  ui::String queued_text;      // its text, shown as a dimmed "me" bubble with "queued" and a cancel link
  ui::String queued_note;      // the line under it: why it waits ("Up to 3 chats answer at once — queued")
};

/** One headline of the phone Today page's "Today's briefs" widget. */
struct HomeBriefRow {
  ui::String title;
  /** "site · 08:00". */
  ui::String meta;
};

/** One widget drawn on the phone Home, in the user's order: wide (a row) or small (half a row). */
struct HomeWidgetSlot {
  ui::String id;
  bool wide = false;
};

/** One person in Home's Favorites widget (avatar and name; a tap opens the chat). */
struct HomeFavoriteRow {
  ui::String contact_id;
  ui::String title;
  ui::String avatar_letter;
  int avatar_tone = 0;
  bool has_icon = false;
  ui::String icon_src;
  /** Not starred: a suggestion filling the first row (marked). */
  bool suggested = false;
};

/** One row of the Edit Home sheet: a widget's name and its size note ("Wide" / "Small"). */
struct HomeEditRow {
  ui::String id;
  ui::String name;
  ui::String size;
};

/** The shell's chat side of its data model ("shell"): the chats list and the working set panel. */
struct ChatShellState {
  std::vector<SessionDisplayRow> sessions;
  /** AI conversations for the AI 助手 page (ThreadKind::Ai). Same row shape as `sessions`. */
  std::vector<SessionDisplayRow> ai_sessions;
  /** Archived threads are kept out of the list; the entry row above it opens them. */
  int archived_count = 0;
  bool showing_archived = false;
  /** The PP助手 page's own archived AI conversations (apart from the Chats ones above). */
  int archived_count_ai = 0;
  bool showing_archived_ai = false;
  ui::String archived_entry_label_ai;
  ui::String archived_entry_label;
  /** B216: the relay does not know this account and only the user can fix it: the "tap to reconnect" row. */
  bool show_reconnect_banner = false;
  /** Rows remain beyond the window the sidebar draws (the "Loading…" line). */
  bool sessions_more = false;
  /** The in-call row's words ("In call 02:14", SessionCallRows.h) as a scalar of its own: the clock ticks this alone,
   *  so a second passing never dirties the list (DEV/PLAN-desktop-call-ui.md step E). */
  ui::String call_row_text;
  /** An imported account's contacts have not come over yet (spinner line) / the first sync is late (plain line). */
  bool account_sync_syncing = false;
  bool account_sync_delayed = false;
  /** The search box above the list: rows are kept when their title or preview contains it. */
  ui::String sessions_query;
  /** The phone AI drawer's search box: the same match on the AI conversations (ai_sessions). */
  ui::String ai_sessions_query;
  /** The drawer strip's count line ("23 conversations"): all conversations in the list, not the search's matches. */
  ui::String ai_sessions_count_label;
  /**
   * Phone Today page (DESIGN-pp-ui 8.16, mockup 10-home-widgets): the date line and the widgets drawn, in the user's
   * order (home_widgets), each with its own data below. A widget shows only when it has something (Favorites always).
   */
  ui::String home_date_label;
  std::vector<HomeWidgetSlot> home_widgets;
  std::vector<HomeFavoriteRow> home_favorites;
  /** The 关注联系人 avatar's diameter and corner, e.g. "64dp" / "32dp" (FavoritesRowModel::AvatarDp of the window). */
  ui::String home_fav_avatar = "64dp";
  ui::String home_fav_avatar_radius = "32dp";
  std::vector<SessionDisplayRow> home_recent;
  int home_missed_calls = 0;
  /** "Latest: Hongwei · Video · 16:20". */
  ui::String home_calls_latest;
  int home_mentions = 0;
  /** "Hiking group · Fang: @you what time on Saturday?". */
  ui::String home_mentions_where;
  int home_new_people = 0;
  /** Home's Security widget: the recovery phrase has been opened once (else it asks to write it down). */
  bool home_security_ok = false;
  /** Chats page: this device was taken off its account (DeviceRemovedNotice), above the other cards. */
  bool device_removed_notice = false;
  /** Chats page: the "save your recovery phrase" card (RecoveryReminder.h). */
  bool recovery_reminder = false;
  /** Chats page: the "new version is available" card (UpdateCard.h), below the recovery card; with its Update button. */
  bool update_card = false;
  bool update_card_link = false;
  /** The relay's own note under the card's line (UpdateServerNote; plain text), when it sent one. */
  bool update_card_note_shown = false;
  ui::String update_card_note;
  /** The org's relay refuses this app (UpdateAdvice::held, T14): the card stays up, without its "Later" button. */
  bool update_card_held = false;
  /** Phone Home shows the 动态 widgets section (date, title, grid); off = minimal AI-first Home. */
  bool home_show_dynamic = false;
  std::vector<HomeBriefRow> home_brief;
  /** Edit Home: the widgets on Home (in order) and the ones that can be added. */
  std::vector<HomeEditRow> home_edit_on;
  std::vector<HomeEditRow> home_edit_off;
  /** The widget whose handle is being dragged in Edit Home ("" = none): its row is lifted. */
  ui::String home_edit_dragging;
  bool working_set_active = false;
  ui::String working_set_title;
  ui::String working_set_subtitle;
  ui::String working_set_rml;
  TurnWidgetState working_set;
};

} // namespace pbr

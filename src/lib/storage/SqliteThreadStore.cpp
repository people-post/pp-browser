#include "lib/storage/SqliteThreadStore.h"

#include "lib/storage/SqliteThreadSchema.h"
#include "foundation/crypto/CryptoUtil.h"
#include "foundation/error/AppError.h"
#include "lib/delivery/ChatPayloadCodec.h"
#include "lib/delivery/DeliveryNotice.h"
#include "common/chat/ChatPayloadTypes.h"
#include "lib/messaging/ConversationSummaryCodec.h"
#include "lib/messaging/EditMessage.h"
#include "lib/conversation/GroupMembershipCodec.h"
#include "lib/storage/SqliteGroupRosterStore.h"
#include "common/chat/MessagingJson.h"
#include "common/thread/ThreadJson.h"
#include "common/chat/MessagingLimits.h"
#include "lib/messaging/SyncStateCodec.h"
#include "lib/messaging/TranscriptBodyCodec.h"
#include "lib/messaging/TranscriptCipher.h"

#include "common/Utilities.h"

#include <sqlite3.h>
#include <sodium.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "common/ValueJson.h"
#include "common/PbrCompat.h"

namespace pbr {

namespace {

std::optional<std::string> ControlTypeForDb(const ThreadMessage& message) {
  if (message.content_type != ChatContentType::System) {
    return std::nullopt;
  }
  auto payload = TryParseObject(message.payload_json);
  if (auto control_type = payload ? payload->getString("control_type") : std::nullopt) {
    return *control_type;
  }
  return std::string("system");
}

/** sqlite3_column_text NULL → empty; never construct std::string from nullptr. */
std::string SqlText(sqlite3_stmt* stmt, const int index) {
  const unsigned char* text = sqlite3_column_text(stmt, index);
  return text ? reinterpret_cast<const char*>(text) : std::string{};
}

std::optional<std::string> SqlTextOpt(sqlite3_stmt* stmt, const int index) {
  if (sqlite3_column_type(stmt, index) == SQLITE_NULL) {
    return std::nullopt;
  }
  return SqlText(stmt, index);
}

std::string ContentTypeToDb(ChatContentType type) {
  return ChatContentTypeToDb(type);
}

ChatContentType ContentTypeFromDb(const std::string& value) {
  return ChatContentTypeFromDb(value);
}

} // namespace

SqliteThreadStore::SqliteThreadStore(std::string data_dir) : db_(std::move(data_dir)) {
  redirectLogger("SqliteThreadStore");
}

Roe<void> SqliteThreadStore::SetDek(ByteVector dek) {
  return db_.SetDek(std::move(dek));
}

void SqliteThreadStore::ClearDek() {
  db_.ClearDek();
}

void SqliteThreadStore::Flush() {
  db_.Flush();
}

Roe<void> SqliteThreadStore::Open() const {
  return db_.EnsureInitialized();
}

std::string SqliteThreadStore::ProfileDbPath() const {
  return db_.ProfileDbPath();
}

Roe<ThreadMessage> SqliteThreadStore::ReadMessageRow(const std::string& thread_id, sqlite3_stmt* stmt) const {
  if (auto dek = db_.RequireDek(); !dek) {
    return dek.error();
  }
  ThreadMessage message;
  message.id = SqlText(stmt, 0);
  message.display_order = sqlite3_column_int64(stmt, 1);
  message.sender_contact_id = SqlText(stmt, 2);
  const void* blob = sqlite3_column_blob(stmt, 3);
  const int blob_size = sqlite3_column_bytes(stmt, 3);
  if (!blob || blob_size <= 0) {
    return Error("Missing encrypted message body");
  }
  ByteVector ciphertext(static_cast<const uint8_t*>(blob), static_cast<const uint8_t*>(blob) + blob_size);
  ByteVector dek_copy = db_.CopyDek();
  auto plaintext = TranscriptCipher::DecryptMessageBody(dek_copy, db_.profile_id(), thread_id, message.id, ciphertext);
  if (!plaintext) {
    return plaintext.error();
  }
  auto body = TranscriptBodyCodec::Decode(*plaintext);
  if (!body) {
    return body.error();
  }
  const ChatContentType row_type = ContentTypeFromDb(SqlText(stmt, 4));
  message.timestamp = sqlite3_column_int64(stmt, 6);
  message.relay_visible = sqlite3_column_int(stmt, 7) != 0;
  message.delivery = MessageDeliveryFromString(SqlText(stmt, 8));
  if (sqlite3_column_type(stmt, 9) != SQLITE_NULL) {
    message.transport = MessageTransportFromString(SqlText(stmt, 9));
  }
  if (sqlite3_column_type(stmt, 10) != SQLITE_NULL) {
    message.sender_seq = static_cast<uint64_t>(sqlite3_column_int64(stmt, 10));
  }
  if (sqlite3_column_type(stmt, 11) != SQLITE_NULL) {
    message.session_epoch = static_cast<uint32_t>(sqlite3_column_int(stmt, 11));
  }
  message.target_message_id = SqlTextOpt(stmt, 12);
  message.generation = SqlTextOpt(stmt, 13);
  message.seq_owner_contact_id = SqlTextOpt(stmt, 14);
  message.ai_invoke_mode = SqlTextOpt(stmt, 15);
  message.sender_device = SqlTextOpt(stmt, 16);
  message.content_type = row_type;
  if (auto applied = TranscriptBodyCodec::ApplyToMessage(*body, message); !applied) {
    return applied.error();
  }
  // A tombstone's body decodes as empty text; the row's own type wins so readers see the deletion.
  if (row_type == ChatContentType::Deleted) {
    message.content_type = ChatContentType::Deleted;
    message.text.clear();
    message.payload_json.clear();
  }
  return message;
}

Roe<ByteVector> SqliteThreadStore::EncryptMessageContent(const std::string& thread_id,
                                                         const ThreadMessage& message) const {
  if (auto dek = db_.RequireDek(); !dek) {
    return dek.error();
  }
  auto body = TranscriptBodyCodec::FromMessage(message);
  if (!body) {
    return body.error();
  }
  auto encoded = TranscriptBodyCodec::Encode(*body);
  if (!encoded) {
    return encoded.error();
  }
  ByteVector dek_copy = db_.CopyDek();
  return TranscriptCipher::EncryptMessageBody(dek_copy, db_.profile_id(), thread_id, message.id, *encoded);
}

Roe<std::optional<ByteVector>> SqliteThreadStore::EncryptPreviewBlob(const std::string& thread_id,
                                                                     const std::string& preview) const {
  if (preview.empty()) {
    return std::optional<ByteVector>{};
  }
  if (auto dek = db_.RequireDek(); !dek) {
    return dek.error();
  }
  ByteVector dek_copy = db_.CopyDek();
  auto encrypted = TranscriptCipher::EncryptPreview(dek_copy, db_.profile_id(), thread_id, preview);
  if (!encrypted) {
    return encrypted.error();
  }
  return std::optional<ByteVector>{std::move(*encrypted)};
}

Roe<std::string> SqliteThreadStore::DecryptPreviewBlob(const std::string& thread_id, const void* blob,
                                                       const int blob_size) const {
  if (!blob || blob_size <= 0) {
    return std::string{};
  }
  if (auto dek = db_.RequireDek(); !dek) {
    return dek.error();
  }
  ByteVector ciphertext(static_cast<const uint8_t*>(blob), static_cast<const uint8_t*>(blob) + blob_size);
  ByteVector dek_copy = db_.CopyDek();
  return TranscriptCipher::DecryptPreview(dek_copy, db_.profile_id(), thread_id, ciphertext);
}

Roe<void> SqliteThreadStore::BindMessageInsert(sqlite3_stmt* stmt, const std::string& thread_id,
                                               const ThreadMessage& message, const ByteVector& content_enc) const {
  sqlite3_bind_text(stmt, 1, message.id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(stmt, 2, message.display_order);
  sqlite3_bind_text(stmt, 3, message.sender_contact_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_blob(stmt, 4, content_enc.data(), static_cast<int>(content_enc.size()), SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 5, ContentTypeToDb(message.content_type).c_str(), -1, SQLITE_TRANSIENT);
  if (auto control_type = ControlTypeForDb(message)) {
    sqlite3_bind_text(stmt, 6, control_type->c_str(), -1, SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 6);
  }
  sqlite3_bind_int64(stmt, 7, message.timestamp);
  sqlite3_bind_int(stmt, 8, message.relay_visible ? 1 : 0);
  sqlite3_bind_text(stmt, 9, MessageDeliveryToString(message.delivery).c_str(), -1, SQLITE_TRANSIENT);
  if (message.transport) {
    sqlite3_bind_text(stmt, 10, MessageTransportToString(*message.transport).c_str(), -1, SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 10);
  }
  if (message.sender_seq) {
    sqlite3_bind_int64(stmt, 11, static_cast<sqlite3_int64>(*message.sender_seq));
  } else {
    sqlite3_bind_null(stmt, 11);
  }
  if (message.session_epoch) {
    sqlite3_bind_int(stmt, 12, static_cast<int>(*message.session_epoch));
  } else {
    sqlite3_bind_null(stmt, 12);
  }
  if (message.target_message_id) {
    sqlite3_bind_text(stmt, 13, message.target_message_id->c_str(), -1, SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 13);
  }
  if (message.generation) {
    sqlite3_bind_text(stmt, 14, message.generation->c_str(), -1, SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 14);
  }
  if (message.seq_owner_contact_id) {
    sqlite3_bind_text(stmt, 15, message.seq_owner_contact_id->c_str(), -1, SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 15);
  }
  if (message.ai_invoke_mode) {
    sqlite3_bind_text(stmt, 16, message.ai_invoke_mode->c_str(), -1, SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 16);
  }
  if (message.sender_device) {
    sqlite3_bind_text(stmt, 17, message.sender_device->c_str(), -1, SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 17);
  }
  return {};
}

Roe<void> SqliteThreadStore::BindMessageUpdate(sqlite3_stmt* stmt, const std::string& thread_id,
                                               const ThreadMessage& message, const ByteVector& content_enc) const {
  sqlite3_bind_text(stmt, 1, message.sender_contact_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_blob(stmt, 2, content_enc.data(), static_cast<int>(content_enc.size()), SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 3, ContentTypeToDb(message.content_type).c_str(), -1, SQLITE_TRANSIENT);
  if (auto control_type = ControlTypeForDb(message)) {
    sqlite3_bind_text(stmt, 4, control_type->c_str(), -1, SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 4);
  }
  sqlite3_bind_int64(stmt, 5, message.timestamp);
  sqlite3_bind_int(stmt, 6, message.relay_visible ? 1 : 0);
  sqlite3_bind_text(stmt, 7, MessageDeliveryToString(message.delivery).c_str(), -1, SQLITE_TRANSIENT);
  if (message.transport) {
    sqlite3_bind_text(stmt, 8, MessageTransportToString(*message.transport).c_str(), -1, SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 8);
  }
  if (message.sender_seq) {
    sqlite3_bind_int64(stmt, 9, static_cast<sqlite3_int64>(*message.sender_seq));
  } else {
    sqlite3_bind_null(stmt, 9);
  }
  if (message.session_epoch) {
    sqlite3_bind_int(stmt, 10, static_cast<int>(*message.session_epoch));
  } else {
    sqlite3_bind_null(stmt, 10);
  }
  if (message.target_message_id) {
    sqlite3_bind_text(stmt, 11, message.target_message_id->c_str(), -1, SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 11);
  }
  if (message.generation) {
    sqlite3_bind_text(stmt, 12, message.generation->c_str(), -1, SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 12);
  }
  if (message.seq_owner_contact_id) {
    sqlite3_bind_text(stmt, 13, message.seq_owner_contact_id->c_str(), -1, SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 13);
  }
  if (message.ai_invoke_mode) {
    sqlite3_bind_text(stmt, 14, message.ai_invoke_mode->c_str(), -1, SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 14);
  }
  if (message.sender_device) {
    sqlite3_bind_text(stmt, 15, message.sender_device->c_str(), -1, SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 15);
  }
  sqlite3_bind_text(stmt, 16, message.id.c_str(), -1, SQLITE_TRANSIENT);
  (void)thread_id;
  return {};
}

Roe<int64_t> SqliteThreadStore::NextDisplayOrder(sqlite3* thread_db) const {
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(thread_db, "SELECT COALESCE(MAX(display_order), 0) + 1 FROM messages;", -1, &stmt, nullptr) !=
      SQLITE_OK) {
    return Error("Failed to prepare display_order query");
  }
  int64_t next = 1;
  if (sqlite3_step(stmt) == SQLITE_ROW) {
    next = sqlite3_column_int64(stmt, 0);
  }
  sqlite3_finalize(stmt);
  return next;
}

Roe<void> SqliteThreadStore::UpdateThreadCatalogFromMessage(const ThreadMessage& message,
                                                            const bool increment_unread) const {
  // A local "this message did not go out" line is a note under the message, not a new message: the chat's
  // preview and place in the list stay as the failed message left them.
  if (SendFailureRowReason(message) || StrangerHeldRowProbe(message)) {
    return {}; // ... and a "held" line (B236) is a note too
  }
  // An edit is not a new message (DEV/PLAN-message-edit.md): the chat keeps its place, and its preview changes only
  // when the edited message is the newest (InboxController::AfterMessageEdited).
  if (IsEditAnnotation(message)) {
    return {};
  }
  // A news item read in an AI chat is not drawn there: the chat keeps its preview and its place in the list.
  if (IsHiddenNewsMessage(message)) {
    return {};
  }
  std::lock_guard lock(db_.profile_mutex());
  // A membership event in a direct chat is not something to read there: it neither moves the chat up the list
  // nor becomes its preview (the last message the user can see stays).
  if (GroupMembershipCodec::IsHiddenInDirectThread(message)) {
    sqlite3_stmt* kind_stmt = nullptr;
    bool direct = false;
    if (sqlite3_prepare_v2(db_.profile_db(), "SELECT kind FROM threads WHERE id = ?;", -1, &kind_stmt, nullptr) ==
        SQLITE_OK) {
      sqlite3_bind_text(kind_stmt, 1, message.thread_id.c_str(), -1, SQLITE_TRANSIENT);
      direct =
          sqlite3_step(kind_stmt) == SQLITE_ROW && ThreadKindFromString(SqlText(kind_stmt, 0)) == ThreadKind::Direct;
    }
    sqlite3_finalize(kind_stmt);
    if (direct) {
      return {};
    }
  }
  auto preview_enc = EncryptPreviewBlob(message.thread_id, message.text);
  if (!preview_enc) {
    return preview_enc.error();
  }
  sqlite3_stmt* stmt = nullptr;
  const char* sql =
      "UPDATE threads SET updated_at = ?, preview_enc = ?, unread_count = unread_count + ?, listed = 1 WHERE id = ?;";
  if (sqlite3_prepare_v2(db_.profile_db(), sql, -1, &stmt, nullptr) != SQLITE_OK) {
    return Error(std::string("Failed to prepare catalog update: ") + sqlite3_errmsg(db_.profile_db()));
  }
  sqlite3_bind_int64(stmt, 1, message.timestamp);
  if (preview_enc->has_value()) {
    sqlite3_bind_blob(stmt, 2, preview_enc->value().data(), static_cast<int>(preview_enc->value().size()),
                      SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 2);
  }
  sqlite3_bind_int(stmt, 3, increment_unread ? 1 : 0);
  sqlite3_bind_text(stmt, 4, message.thread_id.c_str(), -1, SQLITE_TRANSIENT);
  const int rc = sqlite3_step(stmt);
  if (rc != SQLITE_DONE) {
    const std::string err = sqlite3_errmsg(db_.profile_db());
    sqlite3_finalize(stmt);
    return Error("Failed to update thread catalog: " + err);
  }
  sqlite3_finalize(stmt);
  return {};
}

Roe<std::vector<Thread>> SqliteThreadStore::ListThreads() const {
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  std::lock_guard lock(db_.profile_mutex());
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(
          db_.profile_db(),
          "SELECT id, kind, channel, title, participant_contact_ids, updated_at, unread_count, "
          "preview_enc, peer_identity_kind, peer_identity_value, group_id, local_title, listed FROM threads "
          "ORDER BY updated_at DESC;",
          -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to list threads");
  }
  std::vector<Thread> threads;
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    auto thread = ReadThreadRow(stmt);
    if (!thread) {
      sqlite3_finalize(stmt);
      return thread.error();
    }
    threads.push_back(std::move(*thread));
  }
  sqlite3_finalize(stmt);
  return threads;
}

Roe<Thread> SqliteThreadStore::ReadThreadRow(sqlite3_stmt* stmt) const {
  Thread thread;
  thread.id = SqlText(stmt, 0);
  thread.kind = ThreadKindFromString(SqlText(stmt, 1));
  if (sqlite3_column_type(stmt, 2) != SQLITE_NULL) {
    thread.channel = ThreadChannelFromString(SqlText(stmt, 2));
  }
  thread.title = SqlText(stmt, 3);
  auto participants = ParseValue(SqlText(stmt, 4));
  if (participants) {
    if (const Array* arr = asArray(*participants)) {
      for (const Value& item : arr->elements) {
        if (auto s = asString(item)) {
          thread.participant_contact_ids.push_back(*s);
        }
      }
    }
  }
  thread.updated_at = sqlite3_column_int64(stmt, 5);
  thread.unread_count = sqlite3_column_int(stmt, 6);
  const void* preview_blob = sqlite3_column_blob(stmt, 7);
  const int preview_size = sqlite3_column_bytes(stmt, 7);
  if (auto preview = DecryptPreviewBlob(thread.id, preview_blob, preview_size); preview) {
    thread.preview = std::move(*preview);
  } else {
    return preview.error();
  }
  thread.peer_identity_kind = SqlText(stmt, 8);
  thread.peer_identity_value = SqlText(stmt, 9);
  if (auto group_id = SqlTextOpt(stmt, 10)) {
    thread.group_id = std::move(*group_id);
  }
  thread.local_title = SqlText(stmt, 11);
  thread.listed = sqlite3_column_int(stmt, 12) != 0;
  thread.encrypted = thread.kind == ThreadKind::Group || ThreadChannelIsE2e(thread.channel);
  return thread;
}

Roe<std::optional<Thread>> SqliteThreadStore::GetThread(const std::string& thread_id) const {
  auto threads = ListThreads();
  if (!threads) {
    return threads.error();
  }
  for (const Thread& thread : *threads) {
    if (thread.id == thread_id) {
      return Roe<std::optional<Thread>>(thread);
    }
  }
  return Roe<std::optional<Thread>>(std::optional<Thread>{});
}

Roe<Thread> SqliteThreadStore::UpsertThread(const Thread& thread) {
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  if (auto thread_db = db_.OpenThreadDb(thread.id); !thread_db) {
    return thread_db.error();
  }

  std::lock_guard lock(db_.profile_mutex());
  std::vector<Value> participant_values;
  participant_values.reserve(thread.participant_contact_ids.size());
  for (const std::string& id : thread.participant_contact_ids) {
    participant_values.push_back(Value(id));
  }
  const std::string participants_json = DumpJson(ArrayValue(std::move(participant_values)));
  sqlite3_stmt* stmt = nullptr;
  const std::string channel_text = ThreadChannelToString(thread.channel);
  const char* sql =
      "INSERT INTO threads (id, kind, channel, title, local_title, participant_contact_ids, preview_enc, updated_at, "
      "unread_count, peer_identity_kind, peer_identity_value, group_id, listed) "
      "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
      "ON CONFLICT(id) DO UPDATE SET kind=excluded.kind, channel=excluded.channel, title=excluded.title, "
      "local_title=excluded.local_title, "
      "participant_contact_ids=excluded.participant_contact_ids, preview_enc=excluded.preview_enc, "
      "updated_at=excluded.updated_at, unread_count=excluded.unread_count, "
      "peer_identity_kind=excluded.peer_identity_kind, peer_identity_value=excluded.peer_identity_value, "
      "group_id=excluded.group_id, listed=MAX(threads.listed, excluded.listed);";
  if (sqlite3_prepare_v2(db_.profile_db(), sql, -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to upsert thread");
  }
  auto preview_enc = EncryptPreviewBlob(thread.id, thread.preview);
  if (!preview_enc) {
    return preview_enc.error();
  }
  sqlite3_bind_text(stmt, 1, thread.id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, ThreadKindToString(thread.kind).c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 3, channel_text.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 4, thread.title.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 5, thread.local_title.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 6, participants_json.c_str(), -1, SQLITE_TRANSIENT);
  if (preview_enc->has_value()) {
    sqlite3_bind_blob(stmt, 7, preview_enc->value().data(), static_cast<int>(preview_enc->value().size()),
                      SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 7);
  }
  sqlite3_bind_int64(stmt, 8, thread.updated_at);
  sqlite3_bind_int(stmt, 9, thread.unread_count);
  sqlite3_bind_text(stmt, 10, thread.peer_identity_kind.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 11, thread.peer_identity_value.c_str(), -1, SQLITE_TRANSIENT);
  if (thread.group_id) {
    sqlite3_bind_text(stmt, 12, thread.group_id->c_str(), -1, SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 12);
  }
  sqlite3_bind_int(stmt, 13, thread.listed ? 1 : 0);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    sqlite3_finalize(stmt);
    return Error("Failed to upsert thread row");
  }
  sqlite3_finalize(stmt);
  return thread;
}

Roe<std::vector<ThreadMessage>> SqliteThreadStore::QueryMessages(const std::string& thread_id, const char* sql,
                                                                 std::optional<int64_t> before_display_order,
                                                                 size_t limit) const {
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(*thread_db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare message query");
  }
  int bind_index = 1;
  if (before_display_order.has_value()) {
    sqlite3_bind_int64(stmt, bind_index++, *before_display_order);
  }
  sqlite3_bind_int64(stmt, bind_index, static_cast<int64_t>(limit));

  if (auto dek = db_.RequireDek(); !dek) {
    sqlite3_finalize(stmt);
    return dek.error(); // a locked store reads nothing: that is an error, not a row to skip
  }
  std::vector<ThreadMessage> messages;
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    auto message = ReadMessageRow(thread_id, stmt);
    if (!message) {
      // One unreadable row must not blank the chat: the rest of the page still reads. The row stays.
      log().warning << "Message not read, skipped thread_id=" << thread_id << " message_id=" << SqlText(stmt, 0) << ": "
                    << message.error().message;
      continue;
    }
    message->thread_id = thread_id;
    messages.push_back(std::move(*message));
  }
  sqlite3_finalize(stmt);
  return messages;
}

Roe<std::vector<ThreadMessage>> SqliteThreadStore::GetMessagesPage(const std::string& thread_id,
                                                                   std::optional<int64_t> before_display_order,
                                                                   size_t limit) const {
  if (limit == 0) {
    limit = kDefaultMessagesPageSize;
  }
  const std::string select_prefix = std::string("SELECT ") + kSqliteThreadMessageSelectColumns + " FROM messages ";
  const std::string sql = before_display_order.has_value()
                              ? select_prefix + "WHERE display_order < ? ORDER BY display_order DESC LIMIT ?;"
                              : select_prefix + "ORDER BY display_order DESC LIMIT ?;";
  auto page = QueryMessages(thread_id, sql.c_str(), before_display_order, limit);
  if (!page) {
    return page.error();
  }
  std::reverse(page->begin(), page->end());
  return page;
}

Roe<std::vector<ThreadMessage>> SqliteThreadStore::GetMessages(const std::string& thread_id) const {
  return GetMessagesPage(thread_id, std::nullopt, 1000000);
}

Roe<std::vector<ThreadMessage>> SqliteThreadStore::GetMessagesForContext(const std::string& thread_id,
                                                                         const ContextBudget& budget) const {
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }

  int64_t compaction_cursor = 0;
  if (auto memory = GetThreadMemory(thread_id)) {
    if (memory->has_value() && memory->value().compacted_through_display_order.has_value()) {
      compaction_cursor = *memory->value().compacted_through_display_order;
    }
  } else {
    return memory.error();
  }

  sqlite3_stmt* stmt = nullptr;
  const std::string context_sql = std::string("SELECT ") + kSqliteThreadMessageSelectColumns +
                                  " FROM messages WHERE content_type IN ('text', 'system') AND display_order > ? "
                                  "ORDER BY display_order DESC;";
  if (sqlite3_prepare_v2(*thread_db, context_sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare context query");
  }
  sqlite3_bind_int64(stmt, 1, compaction_cursor);

  std::vector<ThreadMessage> fetched;
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    auto message = ReadMessageRow(thread_id, stmt);
    if (!message) {
      sqlite3_finalize(stmt);
      return message.error();
    }
    message->thread_id = thread_id;
    if (StrangerHeldRowProbe(*message)) {
      continue; // a local "held" line (B236) is this device's note, never something the AI is given
    }
    fetched.push_back(std::move(*message));
  }
  sqlite3_finalize(stmt);

  const size_t min_keep = static_cast<size_t>(kCompactionMinTurnsKept * 2);
  std::vector<ThreadMessage> selected;
  int char_budget = budget.max_recent_chars;
  for (size_t i = 0; i < fetched.size(); ++i) {
    const ThreadMessage& message = fetched[i];
    const bool below_min = selected.size() < min_keep;
    if (!below_min && static_cast<int>(selected.size()) >= budget.max_turn_pairs * 2) {
      break;
    }
    const int line_size = static_cast<int>(message.text.size() + message.sender_contact_id.size() + 2);
    if (!below_min && char_budget - line_size < 0) {
      break;
    }
    char_budget -= line_size;
    selected.push_back(message);
  }
  std::reverse(selected.begin(), selected.end());
  return selected;
}

Roe<std::optional<ConversationSummary>> SqliteThreadStore::GetThreadMemory(const std::string& thread_id) const {
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(*thread_db, "SELECT value_enc FROM memory WHERE key = ? LIMIT 1;", -1, &stmt, nullptr) !=
      SQLITE_OK) {
    return Error("Failed to prepare memory read");
  }
  sqlite3_bind_text(stmt, 1, ConversationSummaryCodec::kSummaryKey, -1, SQLITE_STATIC);
  std::optional<ConversationSummary> summary;
  if (sqlite3_step(stmt) == SQLITE_ROW) {
    const void* blob = sqlite3_column_blob(stmt, 0);
    const int blob_size = sqlite3_column_bytes(stmt, 0);
    if (blob && blob_size > 0) {
      if (auto dek = db_.RequireDek(); !dek) {
        sqlite3_finalize(stmt);
        return dek.error();
      }
      ByteVector ciphertext(static_cast<const uint8_t*>(blob), static_cast<const uint8_t*>(blob) + blob_size);
      ByteVector dek_copy = db_.CopyDek();
      auto value_text = TranscriptCipher::DecryptMemoryValue(dek_copy, db_.profile_id(), thread_id,
                                                             ConversationSummaryCodec::kSummaryKey, ciphertext);
      if (!value_text) {
        sqlite3_finalize(stmt);
        return value_text.error();
      }
      auto decoded = ConversationSummaryCodec::Decode(*value_text);
      if (!decoded) {
        sqlite3_finalize(stmt);
        return decoded.error();
      }
      summary = std::move(*decoded);
    }
  }
  sqlite3_finalize(stmt);
  return summary;
}

Roe<void> SqliteThreadStore::SetThreadMemory(const std::string& thread_id, const ConversationSummary& summary) {
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  auto encoded = ConversationSummaryCodec::Encode(summary);
  if (!encoded) {
    return encoded.error();
  }
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  if (auto dek = db_.RequireDek(); !dek) {
    return dek.error();
  }
  ByteVector dek_copy = db_.CopyDek();
  auto value_enc = TranscriptCipher::EncryptMemoryValue(dek_copy, db_.profile_id(), thread_id,
                                                        ConversationSummaryCodec::kSummaryKey, *encoded);
  if (!value_enc) {
    return value_enc.error();
  }
  sqlite3_stmt* stmt = nullptr;
  const char* sql =
      "INSERT INTO memory (key, value_enc) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET value_enc = "
      "excluded.value_enc;";
  if (sqlite3_prepare_v2(*thread_db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare memory write");
  }
  sqlite3_bind_text(stmt, 1, ConversationSummaryCodec::kSummaryKey, -1, SQLITE_STATIC);
  sqlite3_bind_blob(stmt, 2, value_enc->data(), static_cast<int>(value_enc->size()), SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    sqlite3_finalize(stmt);
    return Error("Failed to write memory");
  }
  sqlite3_finalize(stmt);
  return {};
}

Roe<void> SqliteThreadStore::ClearThreadMemory(const std::string& thread_id) {
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(*thread_db, "DELETE FROM memory WHERE key = ?;", -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare memory clear");
  }
  sqlite3_bind_text(stmt, 1, ConversationSummaryCodec::kSummaryKey, -1, SQLITE_STATIC);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    sqlite3_finalize(stmt);
    return Error("Failed to clear memory");
  }
  sqlite3_finalize(stmt);
  return {};
}

Roe<int64_t> SqliteThreadStore::CountContextEligibleMessagesAfter(const std::string& thread_id,
                                                                  const int64_t after_display_order) const {
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  sqlite3_stmt* stmt = nullptr;
  const char* sql = "SELECT COUNT(*) FROM messages WHERE content_type IN ('text', 'system') AND display_order > ?;";
  if (sqlite3_prepare_v2(*thread_db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare compaction count");
  }
  sqlite3_bind_int64(stmt, 1, after_display_order);
  int64_t count = 0;
  if (sqlite3_step(stmt) == SQLITE_ROW) {
    count = sqlite3_column_int64(stmt, 0);
  }
  sqlite3_finalize(stmt);
  return count;
}

Roe<std::vector<ThreadMessage>> SqliteThreadStore::GetContextEligibleMessagesAfter(
    const std::string& thread_id, const int64_t after_display_order) const {
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  sqlite3_stmt* stmt = nullptr;
  const std::string compaction_sql = std::string("SELECT ") + kSqliteThreadMessageSelectColumns +
                                     " FROM messages WHERE content_type IN ('text', 'system') AND display_order > ? "
                                     "ORDER BY display_order ASC;";
  if (sqlite3_prepare_v2(*thread_db, compaction_sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare compaction query");
  }
  sqlite3_bind_int64(stmt, 1, after_display_order);

  std::vector<ThreadMessage> messages;
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    auto message = ReadMessageRow(thread_id, stmt);
    if (!message) {
      sqlite3_finalize(stmt);
      return message.error();
    }
    message->thread_id = thread_id;
    messages.push_back(std::move(*message));
  }
  sqlite3_finalize(stmt);
  return messages;
}

Roe<ThreadMessage> SqliteThreadStore::AppendMessage(const ThreadMessage& message) {
  return AppendMessageImpl(message, false);
}

Roe<ThreadMessage> SqliteThreadStore::UpsertMessage(const ThreadMessage& message) {
  return AppendMessageImpl(message, true);
}

Roe<ThreadMessage> SqliteThreadStore::AppendMessageImpl(const ThreadMessage& message, const bool upsert) {
  if (message.text.size() > kMaxComposeTextBytes) {
    return Error("Message text exceeds compose limit");
  }
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  {
    auto thread = GetThread(message.thread_id);
    const std::string sender =
        thread && *thread ? RemovedMessageSenderOfRow(**thread, message.sender_contact_id) : message.sender_contact_id;
    if (auto removed = WasMessageRemoved(sender, message.id); removed && *removed) {
      return Error("Message was removed here with its chat"); // a copy that came again (WasMessageRemoved)
    }
  }
  auto thread_db = db_.OpenThreadDb(message.thread_id);
  if (!thread_db) {
    return thread_db.error();
  }

  ThreadMessage stored = message;
  if (stored.display_order <= 0) {
    auto next = NextDisplayOrder(*thread_db);
    if (!next) {
      return next.error();
    }
    stored.display_order = *next;
  }

  auto content_enc = EncryptMessageContent(message.thread_id, stored);
  if (!content_enc) {
    return content_enc.error();
  }

  // An upsert over a row that exists rewrites it in place: the thread's preview and order stay as they are.
  bool existed = false;
  if (upsert) {
    sqlite3_stmt* probe = nullptr;
    if (sqlite3_prepare_v2(*thread_db, "SELECT 1 FROM messages WHERE id = ?;", -1, &probe, nullptr) == SQLITE_OK) {
      sqlite3_bind_text(probe, 1, stored.id.c_str(), -1, SQLITE_TRANSIENT);
      existed = sqlite3_step(probe) == SQLITE_ROW;
    }
    sqlite3_finalize(probe);
  }

  sqlite3_stmt* stmt = nullptr;
  // Upsert: one statement, so two writers of the same id cannot both insert (the row keeps its place;
  // a tombstone stays final).
  const std::string sql =
      std::string(
          "INSERT INTO messages (id, display_order, sender_contact_id, content_enc, content_type, "
          "control_type, timestamp, relay_visible, delivery, transport, sender_seq, session_epoch, "
          "target_message_id, generation, seq_owner_contact_id, ai_invoke_mode, sender_device) "
          "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)") +
      (upsert ? " ON CONFLICT(id) DO UPDATE SET sender_contact_id = excluded.sender_contact_id, "
                "content_enc = excluded.content_enc, content_type = excluded.content_type, "
                "control_type = excluded.control_type, timestamp = excluded.timestamp, "
                "relay_visible = excluded.relay_visible, delivery = excluded.delivery, "
                "transport = excluded.transport, sender_seq = excluded.sender_seq, "
                "session_epoch = excluded.session_epoch, target_message_id = excluded.target_message_id, "
                "generation = excluded.generation, seq_owner_contact_id = excluded.seq_owner_contact_id, "
                "ai_invoke_mode = excluded.ai_invoke_mode, sender_device = excluded.sender_device "
                "WHERE messages.content_type != 'deleted'"
              : "") +
      ";";
  if (sqlite3_prepare_v2(*thread_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare append");
  }
  if (auto bound = BindMessageInsert(stmt, message.thread_id, stored, *content_enc); !bound) {
    sqlite3_finalize(stmt);
    return bound.error();
  }
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    sqlite3_finalize(stmt);
    return Error("Failed to append message");
  }
  sqlite3_finalize(stmt);
  if (existed) {
    return stored;
  }

  // Catalog is UX-only; never fail call-control / E2E sends on a busy/missing catalog row
  // (Samsung↔moto dogfood: FanOut roster / CallMediaKey aborted with catalog errors).
  if (auto catalog = UpdateThreadCatalogFromMessage(stored, false); !catalog) {
    // Keep going — message row is durable.
  }
  if (stored.delivery == MessageDelivery::Pending && stored.relay_visible) {
    if (auto outbox = UpsertOutboxRow(stored.id, stored.thread_id); !outbox) {
      return outbox.error();
    }
  }
  return stored;
}

Roe<bool> SqliteThreadStore::UpdateMessage(const ThreadMessage& message) {
  auto thread_db = db_.OpenThreadDb(message.thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  auto content_enc = EncryptMessageContent(message.thread_id, message);
  if (!content_enc) {
    return content_enc.error();
  }

  sqlite3_stmt* stmt = nullptr;
  const char* sql =
      "UPDATE messages SET sender_contact_id = ?, content_enc = ?, content_type = ?, control_type = ?, timestamp = ?, "
      "relay_visible = ?, delivery = ?, transport = ?, sender_seq = ?, session_epoch = ?, target_message_id = ?, "
      "generation = ?, seq_owner_contact_id = ?, ai_invoke_mode = ?, sender_device = ? WHERE id = ? "
      "AND (content_type != 'deleted' OR ? = 'deleted');"; // a tombstone is final (a late send result cannot undo it)
  if (sqlite3_prepare_v2(*thread_db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    return false;
  }
  if (auto bound = BindMessageUpdate(stmt, message.thread_id, message, *content_enc); !bound) {
    sqlite3_finalize(stmt);
    return bound.error();
  }
  sqlite3_bind_text(stmt, 17, ContentTypeToDb(message.content_type).c_str(), -1, SQLITE_TRANSIENT);
  const bool updated = sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(*thread_db) > 0;
  sqlite3_finalize(stmt);
  if (updated && message.delivery != MessageDelivery::Pending) {
    (void)RemoveOutboxRow(message.id);
  }
  return updated;
}

Roe<bool> SqliteThreadStore::UpdateMessageDelivery(const std::string& thread_id, const std::string& message_id,
                                                   const MessageDelivery delivery,
                                                   const std::optional<MessageTransport> transport,
                                                   const bool unless_delivered) {
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  // Queued again (sent again with its own id, B236): its outbox record first — the outbox (profile.db) and the row (the
  // thread's db) are two databases, so no one transaction holds both. A failure here leaves the row as it was; a
  // record left over by a row that did not change is dropped below (or by the next start's ReconcileOutbox).
  if (delivery == MessageDelivery::Pending) {
    if (auto outbox = UpsertOutboxRow(message_id, thread_id); !outbox) {
      return outbox.error();
    }
  }
  sqlite3_stmt* stmt = nullptr;
  const char* sql =
      "UPDATE messages SET delivery = ?, transport = COALESCE(?, transport) WHERE id = ? "
      "AND (? = 0 OR delivery != ?);";
  if (sqlite3_prepare_v2(*thread_db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare delivery update");
  }
  sqlite3_bind_text(stmt, 1, MessageDeliveryToString(delivery).c_str(), -1, SQLITE_TRANSIENT);
  if (transport) {
    sqlite3_bind_text(stmt, 2, MessageTransportToString(*transport).c_str(), -1, SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(stmt, 2);
  }
  sqlite3_bind_text(stmt, 3, message_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(stmt, 4, unless_delivered ? 1 : 0);
  sqlite3_bind_text(stmt, 5, MessageDeliveryToString(MessageDelivery::Relayed).c_str(), -1, SQLITE_TRANSIENT);
  const bool updated = sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(*thread_db) > 0;
  sqlite3_finalize(stmt);
  if (updated && delivery != MessageDelivery::Pending) {
    (void)RemoveOutboxRow(message_id); // as UpdateMessage does
  } else if (!updated && delivery == MessageDelivery::Pending) {
    // Not queued again (delivered meanwhile, or no such row): its record goes unless the row is still pending.
    auto row = GetMessage(thread_id, message_id);
    if (row && (!*row || (*row)->delivery != MessageDelivery::Pending)) {
      (void)RemoveOutboxRow(message_id);
    }
  }
  return updated;
}

Roe<std::optional<ThreadMessage>> SqliteThreadStore::GetMessage(const std::string& thread_id,
                                                                const std::string& message_id) const {
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  sqlite3_stmt* stmt = nullptr;
  const std::string sql =
      std::string("SELECT ") + kSqliteThreadMessageSelectColumns + " FROM messages WHERE id = ? LIMIT 1;";
  if (sqlite3_prepare_v2(*thread_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare message lookup");
  }
  sqlite3_bind_text(stmt, 1, message_id.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) != SQLITE_ROW) {
    sqlite3_finalize(stmt);
    return std::optional<ThreadMessage>();
  }
  auto message = ReadMessageRow(thread_id, stmt);
  sqlite3_finalize(stmt);
  if (!message) {
    return message.error();
  }
  message->thread_id = thread_id;
  return std::optional<ThreadMessage>(std::move(*message));
}

Roe<std::vector<ThreadMessage>> SqliteThreadStore::GetMessagesByGeneration(
    const std::string& thread_id, const std::vector<std::string>& generations) const {
  if (generations.empty()) {
    return std::vector<ThreadMessage>{};
  }
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  // Selected by the plain `generation` column: only these rows are decrypted.
  std::string sql = std::string("SELECT ") + kSqliteThreadMessageSelectColumns + " FROM messages WHERE generation IN (";
  for (size_t i = 0; i < generations.size(); ++i) {
    sql += i == 0 ? "?" : ", ?";
  }
  sql += ") ORDER BY display_order ASC;";
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(*thread_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare generation lookup");
  }
  for (size_t i = 0; i < generations.size(); ++i) {
    sqlite3_bind_text(stmt, static_cast<int>(i) + 1, generations[i].c_str(), -1, SQLITE_TRANSIENT);
  }
  if (auto dek = db_.RequireDek(); !dek) {
    sqlite3_finalize(stmt);
    return dek.error(); // a locked store reads nothing
  }
  std::vector<ThreadMessage> out;
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    if (auto message = ReadMessageRow(thread_id, stmt)) {
      message->thread_id = thread_id;
      out.push_back(std::move(*message));
    }
  }
  sqlite3_finalize(stmt);
  return out;
}

Roe<std::vector<ThreadMessage>> SqliteThreadStore::GetAnnotationsForTarget(const std::string& thread_id,
                                                                           const std::string& target_message_id) const {
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  sqlite3_stmt* stmt = nullptr;
  const std::string sql = std::string("SELECT ") + kSqliteThreadMessageSelectColumns +
                          " FROM messages WHERE content_type = 'annotation' AND target_message_id = ? "
                          "ORDER BY display_order ASC;";
  if (sqlite3_prepare_v2(*thread_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare annotation lookup");
  }
  sqlite3_bind_text(stmt, 1, target_message_id.c_str(), -1, SQLITE_TRANSIENT);
  std::vector<ThreadMessage> out;
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    if (auto message = ReadMessageRow(thread_id, stmt)) {
      message->thread_id = thread_id;
      out.push_back(std::move(*message));
    }
  }
  sqlite3_finalize(stmt);
  return out;
}

Roe<bool> SqliteThreadStore::HasMessageId(const std::string& thread_id, const std::string& message_id) const {
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(*thread_db, "SELECT 1 FROM messages WHERE id = ? LIMIT 1;", -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare dedup query");
  }
  sqlite3_bind_text(stmt, 1, message_id.c_str(), -1, SQLITE_TRANSIENT);
  const bool found = sqlite3_step(stmt) == SQLITE_ROW;
  sqlite3_finalize(stmt);
  return found;
}

Roe<bool> SqliteThreadStore::WasMessageRemoved(const std::string& sender, const std::string& message_id) const {
  if (sender.empty() || message_id.empty()) {
    return false;
  }
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  std::lock_guard lock(db_.profile_mutex());
  return WasMessageRemovedUnlocked(sender, message_id);
}

bool SqliteThreadStore::WasMessageRemovedUnlocked(const std::string& sender, const std::string& message_id) const {
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db_.profile_db(),
                         "SELECT 1 FROM removed_message_ids WHERE sender = ? AND message_id = ? LIMIT 1;", -1, &stmt,
                         nullptr) != SQLITE_OK) {
    return false;
  }
  sqlite3_bind_text(stmt, 1, sender.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, message_id.c_str(), -1, SQLITE_TRANSIENT);
  const bool found = sqlite3_step(stmt) == SQLITE_ROW;
  sqlite3_finalize(stmt);
  return found;
}

Roe<void> SqliteThreadStore::RememberRemovedRowsUnlocked(const Thread& thread, sqlite3* thread_db) const {
  // What a relay or a peer may send again: a 1:1 chat's or a group's messages. An AI chat's never come from anyone.
  const bool from_others =
      thread.kind == ThreadKind::Group || (thread.kind == ThreadKind::Direct && ThreadChannelIsE2e(thread.channel));
  if (!from_others) {
    return {};
  }
  const int64_t now_ms = util::NowUnixMs();
  std::vector<std::pair<std::string, std::string>> ids; // (sender, id)
  sqlite3_stmt* read = nullptr;
  if (sqlite3_prepare_v2(thread_db, "SELECT sender_contact_id, id FROM messages WHERE timestamp >= ?;", -1, &read,
                         nullptr) != SQLITE_OK) {
    return Error("Failed to read the messages of a chat being removed");
  }
  sqlite3_bind_int64(read, 1, now_ms - kRemovedMessageRowHorizonMs);
  while (sqlite3_step(read) == SQLITE_ROW) {
    const std::string sender = RemovedMessageSenderOfRow(thread, SqlText(read, 0));
    if (std::string id = SqlText(read, 1); !sender.empty() && !id.empty()) {
      ids.emplace_back(sender, std::move(id));
    }
  }
  sqlite3_finalize(read);

  sqlite3* profile = db_.profile_db();
  if (sqlite3_exec(profile, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK) {
    return Error("Failed to begin removed_message_ids txn");
  }
  sqlite3_stmt* prune = nullptr;
  if (sqlite3_prepare_v2(profile, "DELETE FROM removed_message_ids WHERE removed_at < ?;", -1, &prune, nullptr) ==
      SQLITE_OK) {
    sqlite3_bind_int64(prune, 1, now_ms - kRemovedMessageIdKeepMs);
    (void)sqlite3_step(prune);
  }
  sqlite3_finalize(prune);
  sqlite3_stmt* insert = nullptr;
  if (sqlite3_prepare_v2(
          profile, "INSERT OR REPLACE INTO removed_message_ids (sender, message_id, removed_at) VALUES (?, ?, ?);", -1,
          &insert, nullptr) != SQLITE_OK) {
    sqlite3_exec(profile, "ROLLBACK;", nullptr, nullptr, nullptr);
    return Error("Failed to prepare removed_message_ids insert");
  }
  for (const auto& [sender, id] : ids) {
    sqlite3_reset(insert);
    sqlite3_bind_text(insert, 1, sender.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(insert, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(insert, 3, now_ms);
    if (sqlite3_step(insert) != SQLITE_DONE) {
      sqlite3_finalize(insert);
      sqlite3_exec(profile, "ROLLBACK;", nullptr, nullptr, nullptr);
      return Error("Failed to remember a removed message");
    }
  }
  sqlite3_finalize(insert);
  if (sqlite3_exec(profile, "COMMIT;", nullptr, nullptr, nullptr) != SQLITE_OK) {
    sqlite3_exec(profile, "ROLLBACK;", nullptr, nullptr, nullptr);
    return Error("Failed to commit removed_message_ids");
  }
  return {};
}

Roe<int64_t> SqliteThreadStore::CountAnnotationsForTarget(const std::string& thread_id,
                                                          const std::string& target_message_id) const {
  if (target_message_id.empty()) {
    return int64_t{0};
  }
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(*thread_db,
                         "SELECT COUNT(*) FROM messages WHERE content_type = 'annotation' AND "
                         "target_message_id = ?;",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare annotation count query");
  }
  sqlite3_bind_text(stmt, 1, target_message_id.c_str(), -1, SQLITE_TRANSIENT);
  int64_t count = 0;
  if (sqlite3_step(stmt) == SQLITE_ROW) {
    count = sqlite3_column_int64(stmt, 0);
  }
  sqlite3_finalize(stmt);
  return count;
}

Roe<void> SqliteThreadStore::ClearMessages(const std::string& thread_id, const ClearMessagesOptions& options) {
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }

  auto thread = GetThread(thread_id);
  if (!thread) {
    return thread.error();
  }
  if (!*thread) {
    return Error("Thread not found");
  }

  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }

  if ((*thread)->kind == ThreadKind::Direct && ThreadChannelIsE2e((*thread)->channel)) {
    auto session_epoch = GetChatTargetSessionEpoch(thread_id);
    if (session_epoch) {
      uint64_t loaded_max_seq = 0;
      sqlite3_stmt* max_stmt = nullptr;
      if (sqlite3_prepare_v2(*thread_db,
                             "SELECT MAX(sender_seq) FROM messages WHERE sender_contact_id != ? AND sender_seq IS "
                             "NOT NULL AND session_epoch = ?;",
                             -1, &max_stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(max_stmt, 1, kLocalSelfContactId, -1, SQLITE_STATIC);
        sqlite3_bind_int(max_stmt, 2, static_cast<int>(*session_epoch));
        if (sqlite3_step(max_stmt) == SQLITE_ROW && sqlite3_column_type(max_stmt, 0) != SQLITE_NULL) {
          loaded_max_seq = static_cast<uint64_t>(sqlite3_column_int64(max_stmt, 0));
        }
        sqlite3_finalize(max_stmt);
      }

      auto sync_state = GetPeerSyncState(thread_id, *session_epoch);
      if (sync_state) {
        PeerSyncState updated = *sync_state;
        updated.history_floor_seq = loaded_max_seq;
        updated.contiguous_peer_seq = 0;
        updated.loaded_min_seq = 0;
        updated.loaded_max_seq = 0;
        updated.phase = PeerSyncPhase::Ok;
        updated.empty_closed_seqs.clear();
        updated.empty_closed_ranges.clear();
        (void)SetPeerSyncState(thread_id, *session_epoch, updated);
      }
    }
  }

  {
    std::lock_guard profile_lock(db_.profile_mutex()); // profile.db, then the chat's rows (SqliteThreadDb's order)
    if (auto remembered = RememberRemovedRowsUnlocked(**thread, *thread_db); !remembered) {
      return remembered.error(); // cleared without it, the relay's copies would bring the messages back
    }
    if (sqlite3_exec(*thread_db, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK) {
      return Error("Failed to begin thread txn");
    }
    if (sqlite3_exec(*thread_db, "DELETE FROM messages;", nullptr, nullptr, nullptr) != SQLITE_OK) {
      sqlite3_exec(*thread_db, "ROLLBACK;", nullptr, nullptr, nullptr);
      return Error("Failed to clear messages");
    }
    if (options.forget_memory) {
      if (sqlite3_exec(*thread_db, "DELETE FROM memory;", nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_exec(*thread_db, "ROLLBACK;", nullptr, nullptr, nullptr);
        return Error("Failed to clear memory");
      }
    }
    if (sqlite3_exec(*thread_db, "COMMIT;", nullptr, nullptr, nullptr) != SQLITE_OK) {
      return Error("Failed to commit clear");
    }
  }

  {
    std::lock_guard profile_lock(db_.profile_mutex());
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_.profile_db(), "DELETE FROM outbox WHERE thread_id = ?;", -1, &stmt, nullptr) ==
        SQLITE_OK) {
      sqlite3_bind_text(stmt, 1, thread_id.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_step(stmt);
      sqlite3_finalize(stmt);
    }
    if (sqlite3_prepare_v2(db_.profile_db(), "UPDATE threads SET preview_enc = NULL, unread_count = 0 WHERE id = ?;",
                           -1, &stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_text(stmt, 1, thread_id.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_step(stmt);
      sqlite3_finalize(stmt);
    }
  }
  (void)SqliteThreadExecSql(*thread_db, "PRAGMA wal_checkpoint(PASSIVE);");
  return {};
}

Roe<bool> SqliteThreadStore::DeleteThread(const std::string& thread_id) {
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  auto thread = GetThread(thread_id);
  if (!thread) {
    return thread.error();
  }
  std::lock_guard profile_lock(db_.profile_mutex());
  if (*thread) {
    auto thread_db = db_.OpenThreadDb(thread_id);
    if (!thread_db) {
      return thread_db.error();
    }
    if (auto remembered = RememberRemovedRowsUnlocked(**thread, *thread_db); !remembered) {
      return remembered.error(); // deleted without it, the relay's copies would bring the chat back
    }
  }
  ClearChatTargetThreadLinkUnlocked(thread_id);
  {
    SqliteGroupRosterStore roster(SqliteThreadProfileDbFile(db_.data_dir()));
    (void)roster.ClearGroupTargetByThreadId(thread_id);
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db_.profile_db(), "DELETE FROM threads WHERE id = ?;", -1, &stmt, nullptr) == SQLITE_OK) {
    sqlite3_bind_text(stmt, 1, thread_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
  }
  if (sqlite3_prepare_v2(db_.profile_db(), "DELETE FROM outbox WHERE thread_id = ?;", -1, &stmt, nullptr) ==
      SQLITE_OK) {
    sqlite3_bind_text(stmt, 1, thread_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
  }

  db_.CloseThreadDb(thread_id);
  std::error_code ec;
  std::filesystem::remove_all(SqliteThreadDir(db_.data_dir(), thread_id), ec);
  return true;
}

Roe<void> SqliteThreadStore::UpsertChatTarget(const DirectChatTarget& target, const std::string& participant_contact_id,
                                              const std::string& local_thread_id) const {
  std::lock_guard lock(db_.profile_mutex());
  sqlite3_stmt* stmt = nullptr;
  const char* sql =
      "INSERT INTO chat_targets (peer_identity_kind, peer_identity_value, channel, participant_contact_id, "
      "local_thread_id, session_epoch, next_outgoing_seq) "
      "VALUES (?, ?, ?, ?, ?, 1, 1) "
      "ON CONFLICT(peer_identity_kind, peer_identity_value, channel) DO UPDATE SET "
      "participant_contact_id=excluded.participant_contact_id, local_thread_id=excluded.local_thread_id;";
  if (sqlite3_prepare_v2(db_.profile_db(), sql, -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare chat_targets upsert");
  }
  const std::string channel = ThreadChannelToString(target.channel);
  sqlite3_bind_text(stmt, 1, target.peer_identity_kind.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, target.peer_identity_value.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 3, channel.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 4, participant_contact_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 5, local_thread_id.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    sqlite3_finalize(stmt);
    return Error("Failed to upsert chat_targets");
  }
  sqlite3_finalize(stmt);
  return {};
}

Roe<void> SqliteThreadStore::ClearChatTargetThreadLink(const std::string& thread_id) const {
  std::lock_guard lock(db_.profile_mutex());
  ClearChatTargetThreadLinkUnlocked(thread_id);
  return {};
}

void SqliteThreadStore::ClearChatTargetThreadLinkUnlocked(const std::string& thread_id) const {
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db_.profile_db(), "UPDATE chat_targets SET local_thread_id = '' WHERE local_thread_id = ?;",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    return;
  }
  sqlite3_bind_text(stmt, 1, thread_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_step(stmt);
  sqlite3_finalize(stmt);
}

Roe<void> SqliteThreadStore::UpsertOutboxRow(const std::string& message_id, const std::string& thread_id) const {
  std::lock_guard lock(db_.profile_mutex());
  sqlite3_stmt* stmt = nullptr;
  const char* sql =
      "INSERT INTO outbox (message_id, thread_id, delivery, updated_at) VALUES (?, ?, 'pending', ?) "
      "ON CONFLICT(message_id) DO UPDATE SET thread_id=excluded.thread_id, delivery='pending', "
      "updated_at=excluded.updated_at;";
  if (sqlite3_prepare_v2(db_.profile_db(), sql, -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare outbox upsert");
  }
  sqlite3_bind_text(stmt, 1, message_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, thread_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(stmt, 3, util::NowUnixMs());
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    sqlite3_finalize(stmt);
    return Error("Failed to upsert outbox row");
  }
  sqlite3_finalize(stmt);
  return {};
}

Roe<void> SqliteThreadStore::RemoveOutboxRow(const std::string& message_id) const {
  std::lock_guard lock(db_.profile_mutex());
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db_.profile_db(), "DELETE FROM outbox WHERE message_id = ?;", -1, &stmt, nullptr) !=
      SQLITE_OK) {
    return Error("Failed to prepare outbox delete");
  }
  sqlite3_bind_text(stmt, 1, message_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_step(stmt);
  sqlite3_finalize(stmt);
  return {};
}

Roe<std::optional<Thread>> SqliteThreadStore::FindDirectThread(const DirectChatTarget& target) const {
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  std::optional<std::string> thread_id;
  {
    std::lock_guard lock(db_.profile_mutex());
    sqlite3_stmt* stmt = nullptr;
    const char* sql =
        "SELECT local_thread_id FROM chat_targets WHERE peer_identity_kind = ? AND peer_identity_value = ? AND "
        "channel = ? AND local_thread_id != '' LIMIT 1;";
    if (sqlite3_prepare_v2(db_.profile_db(), sql, -1, &stmt, nullptr) != SQLITE_OK) {
      return Error("Failed to prepare chat_targets lookup");
    }
    const std::string channel = ThreadChannelToString(target.channel);
    sqlite3_bind_text(stmt, 1, target.peer_identity_kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, target.peer_identity_value.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, channel.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_text(stmt, 0)) {
      thread_id = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
    }
    sqlite3_finalize(stmt);
  }
  if (!thread_id) {
    return Roe<std::optional<Thread>>(std::optional<Thread>{});
  }
  return GetThread(*thread_id);
}

Roe<Thread> SqliteThreadStore::FindOrCreateDirectThread(const DirectChatTarget& target,
                                                        const std::string& participant_contact_id,
                                                        const std::string& title) {
  if (auto existing = FindDirectThread(target)) {
    if (!existing) {
      return existing.error();
    }
    if (*existing) {
      Thread thread = **existing;
      // Stranger DMs are created with empty participants; bind contact when one is provided later.
      if (!participant_contact_id.empty() && thread.participant_contact_ids.empty()) {
        thread.participant_contact_ids = {participant_contact_id};
        if (!title.empty()) {
          thread.title = title;
        }
        thread.updated_at = util::NowUnixMs();
        if (auto saved = UpsertThread(thread)) {
          thread = *saved;
        }
      }
      if (!participant_contact_id.empty()) {
        (void)UpsertChatTarget(target, participant_contact_id, thread.id);
      }
      if (ThreadChannelIsE2e(target.channel)) {
        if (auto epoch = GetChatTargetSessionEpoch(thread.id)) {
          (void)EnsurePeerSyncState(thread.id, target, *epoch);
        }
      }
      return thread;
    }
  }

  Thread thread;
  thread.id = util::GenerateUuid();
  thread.kind = ThreadKind::Direct;
  thread.channel = target.channel;
  thread.peer_identity_kind = target.peer_identity_kind;
  thread.peer_identity_value = target.peer_identity_value;
  if (!participant_contact_id.empty()) {
    thread.participant_contact_ids = {participant_contact_id};
  }
  thread.title = title;
  thread.encrypted = ThreadChannelIsE2e(target.channel);
  thread.updated_at = util::NowUnixMs();
  thread.listed = false; // listed once something readable is in it, or the user opens it

  auto saved = UpsertThread(thread);
  if (!saved) {
    return saved.error();
  }

  if (auto target_row = UpsertChatTarget(target, participant_contact_id, saved->id); !target_row) {
    return target_row.error();
  }
  if (ThreadChannelIsE2e(target.channel)) {
    if (auto epoch = GetChatTargetSessionEpoch(saved->id)) {
      if (auto sync = EnsurePeerSyncState(saved->id, target, *epoch); !sync) {
        return sync.error();
      }
    }
  }
  return *saved;
}

Roe<std::optional<Thread>> SqliteThreadStore::FindGroupThread(const std::string& group_id) const {
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  SqliteGroupRosterStore roster(SqliteThreadProfileDbFile(db_.data_dir()));
  auto mapped_thread_id = roster.FindThreadIdForGroup(group_id);
  if (!mapped_thread_id) {
    return mapped_thread_id.error();
  }
  std::optional<std::string> thread_id = mapped_thread_id.value();
  if (!thread_id) {
    std::lock_guard lock(db_.profile_mutex());
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_.profile_db(), "SELECT id FROM threads WHERE group_id = ? LIMIT 1;", -1, &stmt,
                           nullptr) != SQLITE_OK) {
      return Error("Failed to prepare group thread lookup");
    }
    sqlite3_bind_text(stmt, 1, group_id.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_text(stmt, 0)) {
      thread_id = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
    }
    sqlite3_finalize(stmt);
  }
  if (!thread_id) {
    return Roe<std::optional<Thread>>(std::optional<Thread>{});
  }
  return GetThread(*thread_id);
}

Roe<Thread> SqliteThreadStore::FindOrCreateGroupThread(const std::string& group_id, const std::string& title,
                                                       const std::vector<std::string>& participant_contact_ids) {
  if (auto existing = FindGroupThread(group_id)) {
    if (!existing) {
      return existing.error();
    }
    if (*existing) {
      return **existing;
    }
  }

  Thread thread;
  thread.id = util::GenerateUuid();
  thread.kind = ThreadKind::Group;
  thread.channel = ThreadChannel::None;
  thread.group_id = group_id;
  thread.participant_contact_ids = participant_contact_ids;
  thread.title = title;
  thread.encrypted = true;
  thread.updated_at = util::NowUnixMs();

  auto saved = UpsertThread(thread);
  if (!saved) {
    return saved.error();
  }

  SqliteGroupRosterStore roster(SqliteThreadProfileDbFile(db_.data_dir()));
  if (auto target = roster.UpsertGroupTarget(group_id, saved->id, 1, 1); !target) {
    return target.error();
  }
  return *saved;
}

Roe<std::vector<ThreadMessage>> SqliteThreadStore::ExportMessagesUpTo(
    const std::string& thread_id, const std::optional<std::string>& max_message_id) const {
  auto messages = GetMessages(thread_id);
  if (!messages) {
    return messages.error();
  }
  std::vector<ThreadMessage> exported; // a deleted message is not exported, but still ends the range
  for (const ThreadMessage& message : *messages) {
    if (message.content_type != ChatContentType::Deleted) {
      exported.push_back(message);
    }
    if (max_message_id && message.id == *max_message_id) {
      break;
    }
  }
  return exported;
}

Roe<uint64_t> SqliteThreadStore::AllocateSenderSeq(const std::string& thread_id) {
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  auto thread = GetThread(thread_id);
  if (!thread) {
    return thread.error();
  }
  if (!*thread) {
    return Error("Thread not found");
  }
  if ((*thread)->kind == ThreadKind::Group && (*thread)->group_id) {
    SqliteGroupRosterStore roster(SqliteThreadProfileDbFile(db_.data_dir()));
    return roster.AllocateGroupSenderSeq(*(*thread)->group_id);
  }
  std::lock_guard lock(db_.profile_mutex());
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db_.profile_db(),
                         "SELECT next_outgoing_seq FROM chat_targets WHERE local_thread_id = ? LIMIT 1;", -1, &stmt,
                         nullptr) != SQLITE_OK) {
    return Error("Failed to prepare sender seq lookup");
  }
  sqlite3_bind_text(stmt, 1, thread_id.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) != SQLITE_ROW) {
    sqlite3_finalize(stmt);
    return Error("No chat target for thread");
  }
  const uint64_t seq = static_cast<uint64_t>(sqlite3_column_int64(stmt, 0));
  sqlite3_finalize(stmt);

  if (sqlite3_prepare_v2(db_.profile_db(),
                         "UPDATE chat_targets SET next_outgoing_seq = next_outgoing_seq + 1 WHERE "
                         "local_thread_id = ?;",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare sender seq bump");
  }
  sqlite3_bind_text(stmt, 1, thread_id.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    sqlite3_finalize(stmt);
    return Error("Failed to bump sender seq");
  }
  sqlite3_finalize(stmt);
  return seq;
}

Roe<uint32_t> SqliteThreadStore::GetChatTargetSessionEpoch(const std::string& thread_id) const {
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  auto thread = GetThread(thread_id);
  if (!thread) {
    return thread.error();
  }
  if (!*thread) {
    return Error("Thread not found");
  }
  if ((*thread)->kind == ThreadKind::Group && (*thread)->group_id) {
    SqliteGroupRosterStore roster(SqliteThreadProfileDbFile(db_.data_dir()));
    return roster.GetGroupSessionEpoch(*(*thread)->group_id);
  }
  std::lock_guard lock(db_.profile_mutex());
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db_.profile_db(), "SELECT session_epoch FROM chat_targets WHERE local_thread_id = ? LIMIT 1;",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare session epoch lookup");
  }
  sqlite3_bind_text(stmt, 1, thread_id.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) != SQLITE_ROW) {
    sqlite3_finalize(stmt);
    return Error("No chat target for thread");
  }
  const uint32_t epoch = static_cast<uint32_t>(sqlite3_column_int(stmt, 0));
  sqlite3_finalize(stmt);
  return epoch;
}

Roe<DirectChatTarget> SqliteThreadStore::DirectTargetForThread(const Thread& thread) const {
  if (thread.kind != ThreadKind::Direct) {
    return Error("Not a direct thread");
  }
  if (thread.peer_identity_kind.empty() || thread.peer_identity_value.empty()) {
    return Error("Direct thread missing peer identity");
  }
  DirectChatTarget target;
  target.peer_identity_kind = thread.peer_identity_kind;
  target.peer_identity_value = thread.peer_identity_value;
  target.channel = thread.channel;
  return target;
}

Roe<void> SqliteThreadStore::EnsurePeerSyncState(const std::string& thread_id, const DirectChatTarget& target,
                                                 const uint32_t session_epoch) const {
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(*thread_db,
                         "SELECT 1 FROM sync_state WHERE peer_identity_kind = ? AND peer_identity_value = ? AND "
                         "session_epoch = ? LIMIT 1;",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare sync_state lookup");
  }
  sqlite3_bind_text(stmt, 1, target.peer_identity_kind.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, target.peer_identity_value.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(stmt, 3, static_cast<int>(session_epoch));
  const bool exists = sqlite3_step(stmt) == SQLITE_ROW;
  sqlite3_finalize(stmt);
  if (exists) {
    return {};
  }

  const std::string state_json = PeerSyncStateToJson(DefaultPeerSyncState());
  if (sqlite3_prepare_v2(*thread_db,
                         "INSERT INTO sync_state (peer_identity_kind, peer_identity_value, session_epoch, state_json) "
                         "VALUES (?, ?, ?, ?);",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare sync_state insert");
  }
  sqlite3_bind_text(stmt, 1, target.peer_identity_kind.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, target.peer_identity_value.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(stmt, 3, static_cast<int>(session_epoch));
  sqlite3_bind_text(stmt, 4, state_json.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    sqlite3_finalize(stmt);
    return Error("Failed to insert sync_state");
  }
  sqlite3_finalize(stmt);
  return {};
}

namespace {

/** Whose numbering a sync_state row tracks: the peer account, or one of its devices (M021). */
std::string SyncStateOwner(const std::string& peer_identity_value, const std::string& sender_device) {
  return sender_device.empty() ? peer_identity_value : peer_identity_value + "/" + sender_device;
}

} // namespace

Roe<PeerSyncState> SqliteThreadStore::GetPeerSyncState(const std::string& thread_id, const uint32_t session_epoch,
                                                       const std::string& sender_device) const {
  auto thread = GetThread(thread_id);
  if (!thread) {
    return thread.error();
  }
  if (!*thread) {
    return Error("Thread not found");
  }
  auto target = DirectTargetForThread(**thread);
  if (!target) {
    return target.error();
  }

  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(*thread_db,
                         "SELECT state_json FROM sync_state WHERE peer_identity_kind = ? AND peer_identity_value = ? "
                         "AND session_epoch = ? LIMIT 1;",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare sync_state read");
  }
  const std::string owner = SyncStateOwner(target->peer_identity_value, sender_device);
  sqlite3_bind_text(stmt, 1, target->peer_identity_kind.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, owner.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(stmt, 3, static_cast<int>(session_epoch));
  if (sqlite3_step(stmt) != SQLITE_ROW) {
    sqlite3_finalize(stmt);
    return Error("sync_state not found");
  }
  const std::string json = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
  sqlite3_finalize(stmt);
  return PeerSyncStateFromJson(json);
}

Roe<void> SqliteThreadStore::SetPeerSyncState(const std::string& thread_id, const uint32_t session_epoch,
                                              const PeerSyncState& state, const std::string& sender_device) {
  auto thread = GetThread(thread_id);
  if (!thread) {
    return thread.error();
  }
  if (!*thread) {
    return Error("Thread not found");
  }
  auto target = DirectTargetForThread(**thread);
  if (!target) {
    return target.error();
  }

  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  const std::string state_json = PeerSyncStateToJson(state);
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(*thread_db,
                         "INSERT INTO sync_state (peer_identity_kind, peer_identity_value, session_epoch, state_json) "
                         "VALUES (?, ?, ?, ?) "
                         "ON CONFLICT(peer_identity_kind, peer_identity_value, session_epoch) DO UPDATE SET "
                         "state_json=excluded.state_json;",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare sync_state upsert");
  }
  const std::string owner = SyncStateOwner(target->peer_identity_value, sender_device);
  sqlite3_bind_text(stmt, 1, target->peer_identity_kind.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, owner.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(stmt, 3, static_cast<int>(session_epoch));
  sqlite3_bind_text(stmt, 4, state_json.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    sqlite3_finalize(stmt);
    return Error("Failed to upsert sync_state");
  }
  sqlite3_finalize(stmt);
  return {};
}

Roe<void> SqliteThreadStore::CancelOldEpochPendingUnlocked(sqlite3* thread_db, const std::string& thread_id,
                                                           const uint32_t old_session_epoch) const {
  std::vector<std::string> message_ids;
  sqlite3_stmt* select_stmt = nullptr;
  const char* select_sql =
      "SELECT id FROM messages WHERE relay_visible = 1 AND session_epoch = ? AND delivery IN ('pending', 'failed');";
  if (sqlite3_prepare_v2(thread_db, select_sql, -1, &select_stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare old-epoch pending select");
  }
  sqlite3_bind_int(select_stmt, 1, static_cast<int>(old_session_epoch));
  while (sqlite3_step(select_stmt) == SQLITE_ROW) {
    if (sqlite3_column_text(select_stmt, 0)) {
      message_ids.emplace_back(reinterpret_cast<const char*>(sqlite3_column_text(select_stmt, 0)));
    }
  }
  sqlite3_finalize(select_stmt);

  for (const std::string& message_id : message_ids) {
    sqlite3_stmt* outbox_stmt = nullptr;
    if (sqlite3_prepare_v2(db_.profile_db(), "DELETE FROM outbox WHERE message_id = ?;", -1, &outbox_stmt, nullptr) ==
        SQLITE_OK) {
      sqlite3_bind_text(outbox_stmt, 1, message_id.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_step(outbox_stmt);
      sqlite3_finalize(outbox_stmt);
    }
  }

  sqlite3_stmt* delete_stmt = nullptr;
  const char* delete_sql =
      "DELETE FROM messages WHERE relay_visible = 1 AND session_epoch = ? AND delivery IN ('pending', 'failed');";
  if (sqlite3_prepare_v2(thread_db, delete_sql, -1, &delete_stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare old-epoch pending delete");
  }
  sqlite3_bind_int(delete_stmt, 1, static_cast<int>(old_session_epoch));
  if (sqlite3_step(delete_stmt) != SQLITE_DONE) {
    sqlite3_finalize(delete_stmt);
    return Error("Failed to delete old-epoch pending messages");
  }
  sqlite3_finalize(delete_stmt);
  (void)thread_id;
  return {};
}

Roe<void> SqliteThreadStore::AdoptChatTargetEpochUnlocked(const std::string& thread_id,
                                                          const uint32_t new_session_epoch) const {
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db_.profile_db(),
                         "UPDATE chat_targets SET session_epoch = ?, next_outgoing_seq = 1 WHERE local_thread_id = ?;",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare chat_targets epoch adopt");
  }
  sqlite3_bind_int(stmt, 1, static_cast<int>(new_session_epoch));
  sqlite3_bind_text(stmt, 2, thread_id.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    sqlite3_finalize(stmt);
    return Error("Failed to adopt chat target epoch");
  }
  sqlite3_finalize(stmt);

  if (sqlite3_prepare_v2(db_.profile_db(), "UPDATE threads SET session_epoch = ? WHERE id = ?;", -1, &stmt, nullptr) !=
      SQLITE_OK) {
    return Error("Failed to prepare threads epoch cache update");
  }
  sqlite3_bind_int(stmt, 1, static_cast<int>(new_session_epoch));
  sqlite3_bind_text(stmt, 2, thread_id.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    sqlite3_finalize(stmt);
    return Error("Failed to update threads epoch cache");
  }
  sqlite3_finalize(stmt);
  return {};
}

Roe<void> SqliteThreadStore::UpsertPeerSyncStateUnlocked(sqlite3* thread_db, const DirectChatTarget& target,
                                                         const uint32_t session_epoch,
                                                         const PeerSyncState& state) const {
  const std::string state_json = PeerSyncStateToJson(state);
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(thread_db,
                         "INSERT INTO sync_state (peer_identity_kind, peer_identity_value, session_epoch, state_json) "
                         "VALUES (?, ?, ?, ?) "
                         "ON CONFLICT(peer_identity_kind, peer_identity_value, session_epoch) DO UPDATE SET "
                         "state_json=excluded.state_json;",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare sync_state upsert");
  }
  sqlite3_bind_text(stmt, 1, target.peer_identity_kind.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, target.peer_identity_value.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(stmt, 3, static_cast<int>(session_epoch));
  sqlite3_bind_text(stmt, 4, state_json.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    sqlite3_finalize(stmt);
    return Error("Failed to upsert sync_state");
  }
  sqlite3_finalize(stmt);
  return {};
}

Roe<void> SqliteThreadStore::CancelOldEpochPending(const std::string& thread_id, const uint32_t old_session_epoch) {
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  std::lock_guard profile_lock(db_.profile_mutex());
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  return CancelOldEpochPendingUnlocked(*thread_db, thread_id, old_session_epoch);
}

Roe<bool> SqliteThreadStore::RemoveUnsentMessage(const std::string& thread_id, const std::string& message_id) {
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  std::lock_guard profile_lock(db_.profile_mutex());
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }
  // As CancelOldEpochPendingUnlocked, for one row: ours, meant for the wire, not delivered.
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(*thread_db,
                         "DELETE FROM messages WHERE id = ? AND sender_contact_id = ? AND relay_visible = 1 AND "
                         "delivery IN ('pending', 'failed');",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare unsent message delete");
  }
  sqlite3_bind_text(stmt, 1, message_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, kLocalSelfContactId, -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    sqlite3_finalize(stmt);
    return Error("Failed to delete unsent message");
  }
  sqlite3_finalize(stmt);
  if (sqlite3_changes(*thread_db) == 0) {
    return false;
  }
  // Its "did not go out" lines go with it. A failure here leaves an orphan, not a wrong state: logged, not returned.
  bool notices_gone = false;
  if (sqlite3_prepare_v2(*thread_db, "DELETE FROM messages WHERE id IN (?, ?);", -1, &stmt, nullptr) == SQLITE_OK) {
    const std::string notice = SendFailureRowId(message_id, "");
    const std::string group_notice = SendFailureRowId(message_id, kGroupMembersMissedWire);
    sqlite3_bind_text(stmt, 1, notice.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, group_notice.c_str(), -1, SQLITE_TRANSIENT);
    notices_gone = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
  }
  if (!notices_gone) {
    log().warning << "RemoveUnsentMessage: its notice rows were not deleted message_id=" << message_id;
  }
  bool outbox_gone = false;
  if (sqlite3_prepare_v2(db_.profile_db(), "DELETE FROM outbox WHERE message_id = ?;", -1, &stmt, nullptr) ==
      SQLITE_OK) {
    sqlite3_bind_text(stmt, 1, message_id.c_str(), -1, SQLITE_TRANSIENT);
    outbox_gone = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
  }
  if (!outbox_gone) {
    log().warning << "RemoveUnsentMessage: its outbox record was not deleted message_id=" << message_id;
  }
  return true;
}

Roe<void> SqliteThreadStore::AdoptChatTargetEpoch(const std::string& thread_id, const uint32_t new_session_epoch) {
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  std::lock_guard profile_lock(db_.profile_mutex());
  return AdoptChatTargetEpochUnlocked(thread_id, new_session_epoch);
}

Roe<ThreadMessage> SqliteThreadStore::AppendMessageWithPassiveEpochAdopt(const ThreadMessage& message,
                                                                         const uint32_t old_session_epoch,
                                                                         const uint32_t new_session_epoch,
                                                                         const PeerSyncState& new_sync_state) {
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  auto thread = GetThread(message.thread_id);
  if (!thread) {
    return thread.error();
  }
  if (!*thread) {
    return Error("Thread not found");
  }
  auto target = DirectTargetForThread(**thread);
  if (!target) {
    return target.error();
  }

  ThreadMessage stored = message;
  {
    std::lock_guard profile_lock(db_.profile_mutex());
    if (WasMessageRemovedUnlocked(RemovedMessageSenderOfRow(**thread, message.sender_contact_id), message.id)) {
      return Error("Message was removed here with its chat"); // as AppendMessage
    }
    auto thread_db = db_.OpenThreadDb(message.thread_id);
    if (!thread_db) {
      return thread_db.error();
    }

    if (auto cancelled = CancelOldEpochPendingUnlocked(*thread_db, message.thread_id, old_session_epoch); !cancelled) {
      return cancelled.error();
    }
    if (auto adopted = AdoptChatTargetEpochUnlocked(message.thread_id, new_session_epoch); !adopted) {
      return adopted.error();
    }
    if (auto sync = UpsertPeerSyncStateUnlocked(*thread_db, *target, new_session_epoch, new_sync_state); !sync) {
      return sync.error();
    }

    if (stored.display_order <= 0) {
      auto next = NextDisplayOrder(*thread_db);
      if (!next) {
        return next.error();
      }
      stored.display_order = *next;
    }

    auto content_enc = EncryptMessageContent(message.thread_id, stored);
    if (!content_enc) {
      return content_enc.error();
    }

    sqlite3_stmt* stmt = nullptr;
    const char* sql =
        "INSERT INTO messages (id, display_order, sender_contact_id, content_enc, content_type, control_type, "
        "timestamp, relay_visible, delivery, transport, sender_seq, session_epoch, target_message_id, generation, "
        "seq_owner_contact_id, ai_invoke_mode, sender_device) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);";
    if (sqlite3_prepare_v2(*thread_db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
      return Error("Failed to prepare passive-adopt append");
    }
    if (auto bound = BindMessageInsert(stmt, message.thread_id, stored, *content_enc); !bound) {
      sqlite3_finalize(stmt);
      return bound.error();
    }
    if (sqlite3_step(stmt) != SQLITE_DONE) {
      sqlite3_finalize(stmt);
      return Error("Failed to append message during passive adopt");
    }
    sqlite3_finalize(stmt);
  }

  if (auto catalog = UpdateThreadCatalogFromMessage(stored, false); !catalog) {
    // Best-effort — same as AppendMessage.
  }
  return stored;
}

Roe<uint32_t> SqliteThreadStore::BumpLocalChatTargetEpoch(const std::string& thread_id) {
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  auto thread = GetThread(thread_id);
  if (!thread) {
    return thread.error();
  }
  if (!*thread) {
    return Error("Thread not found");
  }
  auto target = DirectTargetForThread(**thread);
  if (!target) {
    return target.error();
  }

  const auto old_epoch = GetChatTargetSessionEpoch(thread_id);
  if (!old_epoch) {
    return old_epoch.error();
  }
  const uint32_t new_epoch = *old_epoch + 1;

  std::lock_guard profile_lock(db_.profile_mutex());
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }

  if (auto cancelled = CancelOldEpochPendingUnlocked(*thread_db, thread_id, *old_epoch); !cancelled) {
    return cancelled.error();
  }
  if (auto adopted = AdoptChatTargetEpochUnlocked(thread_id, new_epoch); !adopted) {
    return adopted.error();
  }
  if (auto sync = UpsertPeerSyncStateUnlocked(*thread_db, *target, new_epoch, DefaultPeerSyncState()); !sync) {
    return sync.error();
  }
  return new_epoch;
}

Roe<std::vector<ThreadMessage>> SqliteThreadStore::GetMessagesBySeqRange(const std::string& thread_id,
                                                                         const SeqRangeQuery& query) const {
  auto thread_db = db_.OpenThreadDb(thread_id);
  if (!thread_db) {
    return thread_db.error();
  }

  const char* order_clause = query.ascending ? "ASC" : "DESC";
  std::string sql = std::string("SELECT ") + kSqliteThreadMessageSelectColumns +
                    " FROM messages WHERE relay_visible = 1 AND session_epoch = ? AND sender_contact_id = ? AND "
                    "IFNULL(sender_device, '') = ? AND sender_seq IS NOT NULL";
  if (query.min_sender_seq) {
    sql += " AND sender_seq >= ?";
  }
  if (query.max_sender_seq) {
    sql += " AND sender_seq <= ?";
  }
  sql += " ORDER BY sender_seq ";
  sql += order_clause;
  sql += " LIMIT ?;";

  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(*thread_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to prepare seq range query");
  }
  int bind_index = 1;
  sqlite3_bind_int(stmt, bind_index++, static_cast<int>(query.session_epoch));
  sqlite3_bind_text(stmt, bind_index++, query.seq_owner_contact_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, bind_index++, query.sender_device.c_str(), -1, SQLITE_TRANSIENT);
  if (query.min_sender_seq) {
    sqlite3_bind_int64(stmt, bind_index++, static_cast<sqlite3_int64>(*query.min_sender_seq));
  }
  if (query.max_sender_seq) {
    sqlite3_bind_int64(stmt, bind_index++, static_cast<sqlite3_int64>(*query.max_sender_seq));
  }
  sqlite3_bind_int64(stmt, bind_index, static_cast<sqlite3_int64>(query.limit));

  std::vector<ThreadMessage> messages;
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    auto message = ReadMessageRow(thread_id, stmt);
    if (!message) {
      sqlite3_finalize(stmt);
      return message.error();
    }
    message->thread_id = thread_id;
    messages.push_back(std::move(*message));
  }
  sqlite3_finalize(stmt);
  return messages;
}

Roe<void> SqliteThreadStore::ReconcileOutbox() {
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  auto pending_rows = ListPendingOutbox();
  if (!pending_rows) {
    return pending_rows.error();
  }
  for (const auto& [message_id, thread_id] : *pending_rows) {
    auto messages = GetMessagesPage(thread_id, std::nullopt, 10000);
    bool found = false;
    MessageDelivery delivery = MessageDelivery::Pending;
    if (messages) {
      for (const ThreadMessage& message : *messages) {
        if (message.id == message_id) {
          found = true;
          delivery = message.delivery;
          break;
        }
      }
    }
    if (!found || delivery == MessageDelivery::Relayed || delivery == MessageDelivery::Failed) {
      (void)RemoveOutboxRow(message_id);
    }
  }

  auto threads = ListThreads();
  if (!threads) {
    return threads.error();
  }
  for (const Thread& thread : *threads) {
    if (thread.kind != ThreadKind::Direct && thread.kind != ThreadKind::Group) {
      continue; // a group's pending row too: one queued again by a resend (B236) is resumed after a start
    }
    auto messages = GetMessagesPage(thread.id, std::nullopt, 10000);
    if (!messages) {
      continue;
    }
    for (const ThreadMessage& message : *messages) {
      if (message.delivery != MessageDelivery::Pending || !message.relay_visible) {
        continue;
      }
      bool in_outbox = false;
      if (pending_rows) {
        for (const auto& row : *pending_rows) {
          if (row.first == message.id) {
            in_outbox = true;
            break;
          }
        }
      }
      if (!in_outbox) {
        if (auto outbox = UpsertOutboxRow(message.id, thread.id); !outbox) {
          return outbox.error();
        }
      }
    }
  }
  return {};
}
Roe<std::vector<std::pair<std::string, std::string>>> SqliteThreadStore::ListPendingOutbox() const {
  if (auto init = db_.EnsureInitialized(); !init) {
    return init.error();
  }
  std::lock_guard lock(db_.profile_mutex());
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db_.profile_db(), "SELECT message_id, thread_id FROM outbox ORDER BY updated_at ASC;", -1,
                         &stmt, nullptr) != SQLITE_OK) {
    return Error("Failed to list outbox");
  }
  std::vector<std::pair<std::string, std::string>> rows;
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    rows.emplace_back(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)),
                      reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)));
  }
  sqlite3_finalize(stmt);
  return rows;
}

} // namespace pbr

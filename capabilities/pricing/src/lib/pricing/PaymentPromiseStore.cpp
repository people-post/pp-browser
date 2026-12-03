#include "lib/pricing/PaymentPromiseStore.h"
#include "core/types/PlatformLimits.h"
#include "core/base/BoundedRead.h"

#include "common/AtomicFileWrite.h"
#include "lib/pricing/PaymentPromiseCodec.h"
#include "common/ValueJson.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

PaymentPromiseStore::PaymentPromiseStore(std::string data_dir) : data_dir_(std::move(data_dir)) {
  redirectLogger("PaymentPromiseStore");
}

std::string PaymentPromiseStore::Path() const {
  return (std::filesystem::path(data_dir_) / "payment_promises.json").string();
}

Roe<void> PaymentPromiseStore::DecodeArrayInto(const Array* arr, std::unordered_map<std::string, PaymentPromise>& out) {
  if (!arr) {
    return {};
  }
  for (const Value& entry : arr->elements) {
    const Object* obj = asObject(entry);
    if (!obj) {
      continue;
    }
    auto decoded = PaymentPromiseCodec::Decode(DumpJson(*obj));
    if (!decoded) {
      return decoded.error();
    }
    out[decoded->promise_id] = std::move(*decoded);
  }
  return {};
}

Roe<void> PaymentPromiseStore::Load() {
  std::lock_guard lock(mutex_);
  rows_.clear();
  pending_inbound_.clear();
  refused_.reset();
  auto loaded = LoadUnlocked();
  if (!loaded) {
    // The file is kept as it is: this run's receipts live in memory only (a newer app's, or a file to look at).
    rows_.clear();
    pending_inbound_.clear();
    refused_ = loaded.error().message;
    log().warning << "payment_promises.json not read, so not written: " << *refused_;
  }
  return loaded;
}

Roe<void> PaymentPromiseStore::LoadUnlocked() {
  const std::string path = Path();
  if (!std::filesystem::exists(path)) {
    return {};
  }
  std::ifstream in(path);
  if (!in) {
    return Error("Failed to open payment_promises.json");
  }
  // An oversized file reads as unparseable (PB-063).
  const auto text = ReadBounded(in, kMaxProfileJsonFileBytes);
  const auto root = text ? TryParseObject(*text) : std::nullopt;
  if (!root) {
    return Error("Invalid payment_promises.json");
  }
  const std::optional<uint64_t> version = root->getNonNegInt("schema_version");
  if (version != kSchemaVersion) {
    return Error("Unsupported schema version " + (version ? std::to_string(*version) : std::string("(none)")) +
                 " in payment_promises.json");
  }
  const Array* promises = root->getArray("promises");
  if (!promises) {
    return Error("payment_promises.json missing promises array");
  }
  if (auto loaded = DecodeArrayInto(promises, rows_); !loaded) {
    return loaded.error();
  }
  // Optional; a missing key → nothing pending.
  if (auto pending = DecodeArrayInto(root->getArray("pending_inbound"), pending_inbound_); !pending) {
    return pending.error();
  }
  return {};
}

Roe<void> PaymentPromiseStore::SaveUnlocked() const {
  if (refused_) {
    return Error("payment_promises.json was not read (" + *refused_ + "): not written over");
  }
  auto encode_map = [](const std::unordered_map<std::string, PaymentPromise>& map) -> Roe<std::vector<Value>> {
    std::vector<Value> values;
    values.reserve(map.size());
    for (const auto& [id, row] : map) {
      (void)id;
      auto encoded = PaymentPromiseCodec::Encode(row);
      if (!encoded) {
        return encoded.error();
      }
      auto obj = TryParseObject(*encoded);
      if (!obj) {
        return Error("Failed to re-parse encoded payment promise");
      }
      values.push_back(ObjectValue(std::move(*obj)));
    }
    return values;
  };

  auto promise_values = encode_map(rows_);
  if (!promise_values) {
    return promise_values.error();
  }
  auto pending_values = encode_map(pending_inbound_);
  if (!pending_values) {
    return pending_values.error();
  }

  Object root;
  root.setJsonUInt("schema_version", kSchemaVersion);
  root.set("promises", ArrayValue(std::move(*promise_values)));
  root.set("pending_inbound", ArrayValue(std::move(*pending_values)));
  return AtomicFileWrite::Write(Path(), DumpJson(root, 2));
}

Roe<void> PaymentPromiseStore::Save() const {
  std::lock_guard lock(mutex_);
  return SaveUnlocked();
}

Roe<std::optional<PaymentPromise>> PaymentPromiseStore::Get(const std::string& promise_id) const {
  std::lock_guard lock(mutex_);
  const auto it = rows_.find(promise_id);
  if (it == rows_.end()) {
    return std::optional<PaymentPromise>{};
  }
  return std::optional<PaymentPromise>{it->second};
}

Roe<std::vector<PaymentPromise>> PaymentPromiseStore::List() const {
  std::lock_guard lock(mutex_);
  std::vector<PaymentPromise> out;
  out.reserve(rows_.size());
  for (const auto& [id, row] : rows_) {
    (void)id;
    out.push_back(row);
  }
  return out;
}

Roe<std::vector<PaymentPromise>> PaymentPromiseStore::ListForAccount(const std::string& account_id) const {
  std::lock_guard lock(mutex_);
  std::vector<PaymentPromise> out;
  for (const auto& [id, row] : rows_) {
    (void)id;
    if (row.payer_account_id == account_id || row.payee_account_id == account_id) {
      out.push_back(row);
    }
  }
  return out;
}

Roe<void> PaymentPromiseStore::Upsert(PaymentPromise promise) {
  if (promise.promise_id.empty()) {
    return Error("promise_id required");
  }
  std::lock_guard lock(mutex_);
  rows_[promise.promise_id] = std::move(promise);
  return SaveUnlocked();
}

Roe<bool> PaymentPromiseStore::Remove(const std::string& promise_id) {
  std::lock_guard lock(mutex_);
  const auto erased = rows_.erase(promise_id);
  if (erased == 0) {
    return false;
  }
  auto saved = SaveUnlocked();
  if (!saved) {
    return saved.error();
  }
  return true;
}

Roe<void> PaymentPromiseStore::StageInbound(PaymentPromise promise) {
  if (promise.promise_id.empty()) {
    return Error("promise_id required");
  }
  std::lock_guard lock(mutex_);
  pending_inbound_[promise.promise_id] = std::move(promise);
  return SaveUnlocked();
}

Roe<std::optional<PaymentPromise>> PaymentPromiseStore::GetPendingInbound(const std::string& promise_id) const {
  std::lock_guard lock(mutex_);
  const auto it = pending_inbound_.find(promise_id);
  if (it == pending_inbound_.end()) {
    return std::optional<PaymentPromise>{};
  }
  return std::optional<PaymentPromise>{it->second};
}

Roe<std::vector<PaymentPromise>> PaymentPromiseStore::ListPendingInbound() const {
  std::lock_guard lock(mutex_);
  std::vector<PaymentPromise> out;
  out.reserve(pending_inbound_.size());
  for (const auto& [id, row] : pending_inbound_) {
    (void)id;
    out.push_back(row);
  }
  return out;
}

Roe<void> PaymentPromiseStore::CommitInbound(PaymentPromise row) {
  if (row.promise_id.empty()) {
    return Error("promise_id required");
  }
  std::lock_guard lock(mutex_);
  pending_inbound_.erase(row.promise_id);
  rows_[row.promise_id] = std::move(row);
  return SaveUnlocked();
}

Roe<bool> PaymentPromiseStore::IgnoreInbound(const std::string& promise_id) {
  std::lock_guard lock(mutex_);
  const auto erased = pending_inbound_.erase(promise_id);
  if (erased == 0) {
    return false;
  }
  auto saved = SaveUnlocked();
  if (!saved) {
    return saved.error();
  }
  return true;
}

Roe<void> PaymentPromiseStore::MarkLocalAvoid(const std::string& promise_id, const bool avoided) {
  std::lock_guard lock(mutex_);
  const auto it = rows_.find(promise_id);
  if (it == rows_.end()) {
    return Error("payment promise not found");
  }
  it->second.local_avoid = avoided;
  return SaveUnlocked();
}

bool PaymentPromiseStore::HasLocalAvoidAgainst(const std::string& local_account_id,
                                               const std::string& other_account_id) const {
  std::lock_guard lock(mutex_);
  for (const auto& [id, row] : rows_) {
    (void)id;
    if (!row.local_avoid) {
      continue;
    }
    const bool local_is_payer = row.payer_account_id == local_account_id;
    const bool local_is_payee = row.payee_account_id == local_account_id;
    if (!local_is_payer && !local_is_payee) {
      continue;
    }
    const std::string& counterparty = local_is_payer ? row.payee_account_id : row.payer_account_id;
    if (counterparty == other_account_id) {
      return true;
    }
  }
  return false;
}

} // namespace pbr

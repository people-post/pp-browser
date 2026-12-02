#include "domain/call_media/testing/SimEngine.h"

#include "common/media/MediaSessionsOwner.h"
#include "common/runtime/AppRuntime.h"

#include <utility>

namespace pbr::live_testing {
namespace {

constexpr char kPayloadTag[] = "sim|";

/** A fixed, non-zero instance per sender (FNV-1a of its name): same run, same nonces. */
uint64_t InstanceFor(const std::string& who) {
  uint64_t hash = 0xcbf29ce484222325ULL;
  for (const char c : who) {
    hash = (hash ^ static_cast<uint8_t>(c)) * 0x100000001b3ULL;
  }
  return hash == 0 ? 1 : hash;
}

} // namespace

// --- SimSender ---------------------------------------------------------------------------------------------------

SimSender::SimSender(LiveSim& sim, std::string who, SendFn send, int64_t interval_ms)
    : sim_(sim),
      who_(std::move(who)),
      send_(std::move(send)),
      interval_ms_(interval_ms),
      instance_(InstanceFor(who_)) {}

SimSender::~SimSender() {
  alive_.reset();
}

void SimSender::Start() {
  if (running_) {
    return;
  }
  running_ = true;
  started_ms_ = sim_.NowMs();
  sim_.Note(who_, "sending");
  const uint64_t run = ++run_;
  std::weak_ptr<bool> alive = alive_;
  sim_.Step(0, [this, alive, run]() {
    if (alive.lock()) {
      Tick(run);
    }
  });
}

void SimSender::Stop() {
  if (!running_) {
    return;
  }
  running_ = false;
  ++run_;
  sim_.Note(who_, "stopped sending");
}

void SimSender::Tick(uint64_t run) {
  if (!running_ || run != run_) {
    return;
  }
  SimPacket packet;
  packet.channel = 0;
  packet.seq = ++seq_;
  packet.instance = instance_;
  packet.capture_ts = static_cast<uint32_t>(sim_.NowMs() - started_ms_);
  packet.payload = PayloadFor(who_, packet.seq);
  if (send_) {
    send_(packet);
  }
  std::weak_ptr<bool> alive = alive_;
  sim_.Step(interval_ms_, [this, alive, run]() {
    if (alive.lock()) {
      Tick(run);
    }
  });
}

std::vector<uint8_t> SimSender::PayloadFor(const std::string& who, uint32_t seq) {
  const std::string text = kPayloadTag + who + "|" + std::to_string(seq);
  return std::vector<uint8_t>(text.begin(), text.end());
}

bool SimSender::ParsePayload(const std::vector<uint8_t>& payload, std::string& who, uint32_t& seq) {
  const std::string text(payload.begin(), payload.end());
  const std::string tag = kPayloadTag;
  if (text.compare(0, tag.size(), tag) != 0) {
    return false;
  }
  const size_t bar = text.rfind('|');
  if (bar == std::string::npos || bar < tag.size() || bar + 1 >= text.size()) {
    return false;
  }
  uint64_t value = 0;
  for (size_t i = bar + 1; i < text.size(); ++i) {
    if (text[i] < '0' || text[i] > '9') {
      return false;
    }
    value = value * 10 + static_cast<uint64_t>(text[i] - '0');
  }
  who = text.substr(tag.size(), bar - tag.size());
  seq = static_cast<uint32_t>(value);
  return true;
}

// --- SimReceiver -------------------------------------------------------------------------------------------------

void SimReceiver::Deliver(const std::vector<uint8_t>& payload) {
  std::string from;
  uint32_t seq = 0;
  ++total_;
  if (!SimSender::ParsePayload(payload, from, seq)) {
    sim_.Note(who_, "got ?");
    seqs_["?"].push_back(0);
    return;
  }
  seqs_[from].push_back(seq);
  sim_.Note(who_, "got " + from + " #" + std::to_string(seq));
}

void SimReceiver::NoteUnopened() {
  ++unopened_;
  sim_.Note(who_, "unopened");
}

size_t SimReceiver::From(const std::string& sender) const {
  auto it = seqs_.find(sender);
  return it == seqs_.end() ? 0 : it->second.size();
}

std::vector<uint32_t> SimReceiver::SeqsFrom(const std::string& sender) const {
  auto it = seqs_.find(sender);
  return it == seqs_.end() ? std::vector<uint32_t>{} : it->second;
}

void SimReceiver::Tally() {
  std::string what = "frames";
  for (const auto& [sender, seqs] : seqs_) {
    const size_t before = tallied_[sender];
    if (seqs.size() > before) {
      what += " " + sender + ":" + std::to_string(seqs.size() - before);
    }
    tallied_[sender] = seqs.size();
  }
  if (what == "frames") {
    what += " none";
  }
  if (unopened_ > unopened_tallied_) {
    what += " unopened:" + std::to_string(unopened_ - unopened_tallied_);
    unopened_tallied_ = unopened_;
  }
  sim_.Note(who_, what);
}

// --- SimAppRuntime -----------------------------------------------------------------------------------------------

SimAppRuntime::SimAppRuntime(LiveSim& sim) : sim_(sim) {
  AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
  AppRuntime::InitializeUI();
  sim_.SetExtraDrain([]() {
    size_t ran = AppRuntime::RunAllOwnerTasks();
    if (AppRuntime::HasPendingUITasks()) {
      AppRuntime::RunUITasks();
      ++ran;
    }
    return ran;
  });
  sim_.SetOwnerScope([](const std::function<void()>& task) { AppRuntime::RunAndWait(kMediaSessionsOwner, task); });
}

SimAppRuntime::~SimAppRuntime() {
  sim_.SetExtraDrain(nullptr);
  sim_.SetOwnerScope(nullptr);
  AppRuntime::Shutdown();
  AppRuntime::ShutdownUI();
}

} // namespace pbr::live_testing

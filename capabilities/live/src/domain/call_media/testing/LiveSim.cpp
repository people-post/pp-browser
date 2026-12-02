#include "domain/call_media/testing/LiveSim.h"

#include <algorithm>
#include <utility>

namespace pbr::live_testing {

uint64_t SimRandom::Next() {
  uint64_t z = (state_ += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

uint64_t SimRandom::Below(uint64_t n) {
  return n == 0 ? 0 : Next() % n;
}

bool SimRandom::Chance(uint32_t per_mille) {
  return per_mille > 0 && Below(1000) < per_mille;
}

/** The owner as the components see it: their posts and timers wait in the simulation's queue. */
class LiveSim::SimOwner final : public pp::OwnerExecutor {
public:
  explicit SimOwner(LiveSim& sim) : sim_(sim) {}
  void Post(std::function<void()> task) override { sim_.Queue(Kind::Owner, 0, std::move(task)); }
  void PostFront(std::function<void()> task) override { sim_.Queue(Kind::Owner, 0, std::move(task), true); }
  TimerId After(std::chrono::milliseconds delay, std::function<void()> task) override {
    return sim_.Queue(Kind::Owner, std::max<int64_t>(0, delay.count()), std::move(task));
  }
  void Cancel(TimerId id) override { sim_.Cancel(id); }
  bool IsCurrent() const override { return sim_.OnDriver(); }
  void RunAndWait(const std::function<void()>& task) override {
    if (sim_.owner_scope_) {
      sim_.owner_scope_(task);
    } else {
      task();
    }
  }

private:
  LiveSim& sim_;
};

/** The mesh's io lane as a reach sees it: its posts and timers wait in the simulation's queue. */
class LiveSim::SimLane final : public pp::SerialExecutor {
public:
  explicit SimLane(LiveSim& sim) : sim_(&sim) {}
  void Post(Task task) override {
    if (LiveSim* sim = Sim()) {
      sim->Queue(Kind::Lane, 0, std::move(task));
    }
  }
  TimerId PostAfter(std::chrono::milliseconds delay, Task task) override {
    LiveSim* sim = Sim();
    return sim ? sim->Queue(Kind::Lane, std::max<int64_t>(0, delay.count()), std::move(task)) : 0;
  }
  void CancelTimer(TimerId id) override {
    if (LiveSim* sim = Sim()) {
      sim->Cancel(id);
    }
  }
  bool RunsTasksOnCurrentThread() const override {
    LiveSim* sim = Sim();
    return sim && sim->OnDriver();
  }
  void RunAndWait(const Task& task) override { task(); }
  /** The simulation is going: whoever still holds the lane posts into nothing. */
  void Detach() {
    std::lock_guard lock(mu_);
    sim_ = nullptr;
  }

private:
  LiveSim* Sim() const {
    std::lock_guard lock(mu_);
    return sim_;
  }
  mutable std::mutex mu_;
  LiveSim* sim_;
};

LiveSim::LiveSim(uint64_t seed, int64_t start_ms)
    : clock_(start_ms),
      start_ms_(start_ms),
      random_(seed),
      driver_(std::this_thread::get_id()),
      owner_(std::make_unique<SimOwner>(*this)),
      lane_(std::make_shared<SimLane>(*this)) {}

pp::OwnerExecutor& LiveSim::Owner() {
  return *owner_;
}

std::shared_ptr<pp::SerialExecutor> LiveSim::Lane() {
  return lane_;
}

LiveSim::~LiveSim() {
  lane_->Detach();
  std::map<Key, Entry> dropped;
  {
    std::lock_guard lock(mu_);
    closed_ = true;
    dropped.swap(queue_);
  }
  // `dropped` goes here, outside the lock: a task's captures may post again (into nothing).
}

uint64_t LiveSim::Queue(Kind kind, int64_t delay_ms, std::function<void()> task, bool front) {
  std::lock_guard lock(mu_);
  if (closed_ || !task) {
    return 0;
  }
  const uint64_t id = ++next_id_;
  const Key key{clock_.NowMs() + delay_ms, front ? --front_seq_ : ++next_seq_};
  queue_.emplace(key, Entry{kind, id, std::move(task)});
  return id;
}

void LiveSim::Step(int64_t delay_ms, std::function<void()> step) {
  Queue(Kind::Step, std::max<int64_t>(0, delay_ms), std::move(step));
}

void LiveSim::Cancel(uint64_t id) {
  if (id == 0) {
    return;
  }
  std::lock_guard lock(mu_);
  cancelled_.insert(id);
}

bool LiveSim::TakeDue(Entry& out) {
  std::lock_guard lock(mu_);
  while (!queue_.empty()) {
    auto first = queue_.begin();
    if (cancelled_.erase(first->second.id) > 0) {
      queue_.erase(first);
      continue;
    }
    if (first->first.due_ms > clock_.NowMs()) {
      return false;
    }
    out = std::move(first->second);
    queue_.erase(first);
    return true;
  }
  return false;
}

void LiveSim::Run(Entry& entry) {
  if (entry.kind == Kind::Owner && owner_scope_) {
    owner_scope_(entry.task);
  } else {
    entry.task();
  }
}

size_t LiveSim::RunUntilIdle() {
  // A bound, not a budget: a scenario that loops on itself at one instant stops here instead of hanging the test.
  constexpr size_t kMaxStepsPerDrain = 1'000'000;
  size_t ran = 0;
  while (ran < kMaxStepsPerDrain) {
    Entry entry;
    if (TakeDue(entry)) {
      Run(entry);
      ++ran;
      continue;
    }
    if (extra_drain_ && extra_drain_() > 0) {
      ++ran;
      continue;
    }
    break;
  }
  if (ran >= kMaxStepsPerDrain) {
    Note("sim", "drain bound reached");
  }
  return ran;
}

void LiveSim::Advance(int64_t ms) {
  const int64_t target = clock_.NowMs() + std::max<int64_t>(0, ms);
  RunUntilIdle();
  for (;;) {
    int64_t next = 0;
    {
      std::lock_guard lock(mu_);
      auto it = std::find_if(queue_.begin(), queue_.end(),
                             [this](const auto& item) { return cancelled_.count(item.second.id) == 0; });
      if (it == queue_.end()) {
        break;
      }
      next = it->first.due_ms;
    }
    if (next > target) {
      break;
    }
    if (next > clock_.NowMs()) {
      clock_.Set(next);
    }
    RunUntilIdle();
  }
  clock_.Set(target);
  RunUntilIdle();
}

void LiveSim::Jump(int64_t ms) {
  RunUntilIdle();
  clock_.Set(clock_.NowMs() + std::max<int64_t>(0, ms));
  RunUntilIdle();
}

bool LiveSim::AdvanceUntil(const std::function<bool()>& done, int64_t budget_ms, int64_t step_ms) {
  RunUntilIdle();
  const int64_t until = clock_.NowMs() + budget_ms;
  while (!done()) {
    if (clock_.NowMs() >= until) {
      return false;
    }
    Advance(std::min(std::max<int64_t>(1, step_ms), until - clock_.NowMs()));
  }
  return true;
}

size_t LiveSim::Pending() const {
  std::lock_guard lock(mu_);
  size_t n = 0;
  for (const auto& [key, entry] : queue_) {
    (void)key;
    n += cancelled_.count(entry.id) == 0 ? 1 : 0;
  }
  return n;
}

} // namespace pbr::live_testing

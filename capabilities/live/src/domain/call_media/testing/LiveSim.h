#pragma once

#include "domain/call_media/testing/SimTrace.h"
#include "amp/L1/Clock.h"
#include "common/SerialExecutor.h"
#include "common/runtime/OwnerTasks.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_set>
#include "common/PbrCompat.h"

namespace pbr::live_testing {

/**
 * Same seed, same numbers, on every platform: splitmix64 (the standard library's distributions differ between
 * libraries, so a scenario's losses would too). Every random choice of a simulation comes from its one instance.
 */
class SimRandom {
public:
  explicit SimRandom(uint64_t seed) : state_(seed) {}
  uint64_t Next();
  /** In [0, n); 0 when n is 0. */
  uint64_t Below(uint64_t n);
  /** True `per_mille` times in a thousand. */
  bool Chance(uint32_t per_mille);

private:
  uint64_t state_;
};

/**
 * The deterministic simulator's clock and threads (live-sessions S2, DESIGN § The fake-network simulator): one manual
 * clock and one queue of work, run step by step on the test's thread. No real thread and no sleep: whatever the
 * components under test post or schedule — on their owner (`Owner()`), on the mesh's io lane (`Lane()`), as a data
 * plane step (`Step()`: a frame on the relay's I/O, a hello on the pair transport's) — waits here for its due time on
 * the manual clock, and runs in due order, ties in the order they were queued (TEST_STRATEGY § Deterministic tests: one
 * drain is one hop). `Advance` moves the clock to each due time in turn, so a timer fires at exactly its time.
 *
 * Same seed, same order, same trace. Work queued from another thread (a real engine's capture thread, if a test keeps
 * one) is taken too, but its arrival is not deterministic: the simulator's fakes drop such sends and count them
 * (`OnDriver`).
 */
class LiveSim {
public:
  explicit LiveSim(uint64_t seed, int64_t start_ms = 1'000'000);
  ~LiveSim();
  LiveSim(const LiveSim&) = delete;
  LiveSim& operator=(const LiveSim&) = delete;

  /** The manual clock: the components' `pp::adp::Clock`. Only `Advance` moves it. */
  pp::adp::VirtualClock& Clock() { return clock_; }
  int64_t NowMs() const { return clock_.NowMs(); }
  /** Time since the simulation began (the trace's times). */
  int64_t ElapsedMs() const { return clock_.NowMs() - start_ms_; }
  SimRandom& Random() { return random_; }
  SimTrace& Trace() { return trace_; }
  /** Adds to the trace at the current time. */
  void Note(const std::string& who, const std::string& what) { trace_.Add(ElapsedMs(), who, what); }

  /** The owner the components under test run on (posts, timers on the manual clock; RunAndWait inline). */
  pp::OwnerExecutor& Owner();
  /** A serial lane standing in for the mesh's io lane (`mesh::PeerReachPorts::lane`), on the manual clock. */
  std::shared_ptr<pp::SerialExecutor> Lane();
  /** The lane's clock as `mesh::PeerReachPorts::now_ms` takes it. */
  std::function<int64_t()> NowFn() {
    return [this]() { return NowMs(); };
  }

  /** A data plane step (a frame on a link, a relay's reply) after `delay_ms` of manual time. */
  void Step(int64_t delay_ms, std::function<void()> step);

  /**
   * Everything due now, in order, until nothing due is left (work queued meanwhile for now runs too). Returns the
   * steps run.
   */
  size_t RunUntilIdle();
  /** `ms` of manual time: each timer at its due time, then a drain; ends at now + `ms`, drained. */
  void Advance(int64_t ms);
  /**
   * The clock jumps `ms` at once with nothing run in between, then whatever fell due runs late, in due order: a device
   * asleep or frozen (V067 6). The whole simulation jumps: scripted peers skip that time too.
   */
  void Jump(int64_t ms);
  /** `step_ms` at a time until `done()` (checked after each drain) or `budget_ms` passed; true when done. */
  bool AdvanceUntil(const std::function<bool()>& done, int64_t budget_ms, int64_t step_ms = 10);
  /** Whatever is queued, due or not (a scenario that should have settled: 0 or only periodic timers). */
  size_t Pending() const;

  /**
   * Hooks for a host runtime the components also reach (calls' tests: AppRuntime in Manual mode, `SimAppRuntime`).
   * `extra_drain` runs in every drain until it reports no work; `owner_scope` wraps each owner task (so the task runs
   * "on" the product's owner thread and its owner asserts hold).
   */
  void SetExtraDrain(std::function<size_t()> extra_drain) { extra_drain_ = std::move(extra_drain); }
  void SetOwnerScope(std::function<void(const std::function<void()>&)> owner_scope) {
    owner_scope_ = std::move(owner_scope);
  }

  /** The thread that drives the simulation (the test's). */
  bool OnDriver() const { return std::this_thread::get_id() == driver_; }

private:
  class SimOwner;
  class SimLane;
  enum class Kind : uint8_t { Owner, Lane, Step };
  struct Key {
    int64_t due_ms = 0;
    int64_t seq = 0;
    bool operator<(const Key& other) const { return std::tie(due_ms, seq) < std::tie(other.due_ms, other.seq); }
  };
  struct Entry {
    Kind kind = Kind::Step;
    uint64_t id = 0;
    std::function<void()> task;
  };

  uint64_t Queue(Kind kind, int64_t delay_ms, std::function<void()> task, bool front = false);
  void Cancel(uint64_t id);
  /** The next entry due at or before now, if any (removed from the queue). */
  bool TakeDue(Entry& out);
  void Run(Entry& entry);

  pp::adp::VirtualClock clock_;
  const int64_t start_ms_;
  SimRandom random_;
  SimTrace trace_;
  const std::thread::id driver_;
  std::unique_ptr<SimOwner> owner_;
  std::shared_ptr<SimLane> lane_;
  std::function<size_t()> extra_drain_;
  std::function<void(const std::function<void()>&)> owner_scope_;

  mutable std::mutex mu_;
  std::map<Key, Entry> queue_;
  std::unordered_set<uint64_t> cancelled_;
  int64_t next_seq_ = 0;
  int64_t front_seq_ = 0;
  uint64_t next_id_ = 0;
  bool closed_ = false;
};

} // namespace pbr::live_testing

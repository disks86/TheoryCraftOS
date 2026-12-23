/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// Host test of the amdgpu core's job scheduler (AmdgpuCore.md 10.6, 15.2, 15.4): emission with at most hw_submissions in flight,
// retirement in ring order, priorities (kernel first, FIFO and round robin), dependencies, a ring without room, the time-out and its
// re-arming on progress, the handler with guilty marking, karma and the hang limit, resubmission after a reset (cancelled for a guilty
// context or lost VRAM), soft recovery and queue reset errors, a killed scheduler, entity destruction, out of memory, the CTX priority
// rules, and pushes from several threads against a completion thread. The time-out handler of the recovery ladder (AmdCoreJobTimeout)
// runs end to end against a platform model.
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <functional>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRecovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreScheduler.hpp"

using namespace hardware::amd_core;
using namespace hardware::amd_core::sched_err;
using hardware::driver::FenceStatus;
using hardware::driver::FenceTimeline;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// Host heap; fails every allocation once `fail_after` more have succeeded (negative: never).
class TestAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (size == 0) return nullptr;
    if (fail_after == 0) return nullptr;
    if (fail_after > 0) --fail_after;
    void* p = nullptr;
    if (posix_memalign(&p, alignment < sizeof(void*) ? sizeof(void*) : alignment, size) != 0) return nullptr;
    return p;
  }
  void deallocate(void* ptr) override { free(ptr); }
  int fail_after = -1;
};

struct Emitted {
  uint64_t job;
  bool cancelled;
  uint64_t sequence;
};

// The ring: sequence numbers from 1, a settable "signalled" value, room on demand.
struct FakeRing final : ISchedulerRing {
  Optional<uint64_t> emit(uint64_t job, bool cancelled) override {
    std::lock_guard<std::mutex> g(m);
    if (!room) return {};
    if (room_left >= 0) {
      if (room_left == 0) return {};
      --room_left;
    }
    ++sequence;
    emitted.push_back({job, cancelled, sequence});
    return sequence;
  }
  uint64_t signalled() override {
    std::lock_guard<std::mutex> g(m);
    if (complete_on_read > 0 && --complete_on_read == 0) done = sequence;   // the engine finishes while someone polls
    return done;
  }
  void force_completion() override {
    std::lock_guard<std::mutex> g(m);
    ++forced;
    done = sequence;
  }
  uint32_t vram_lost_counter() override { return vram_lost; }
  void finished(uint64_t job, int error) override {
    std::lock_guard<std::mutex> g(m);
    finishes.push_back({job, error});
  }
  void complete_all() {
    std::lock_guard<std::mutex> g(m);
    done = sequence;
  }
  void complete_to(uint64_t s) {
    std::lock_guard<std::mutex> g(m);
    done = s;
  }
  int error_of(uint64_t job) {
    std::lock_guard<std::mutex> g(m);
    for (auto& f : finishes)
      if (f.first == job) return f.second;
    return 999;
  }
  size_t finished_count(uint64_t job) {
    std::lock_guard<std::mutex> g(m);
    size_t n = 0;
    for (auto& f : finishes) n += f.first == job;
    return n;
  }
  std::mutex m;
  std::vector<Emitted> emitted;
  std::vector<std::pair<uint64_t, int>> finishes;
  uint64_t sequence = 0, done = 0;
  uint32_t vram_lost = 0, forced = 0;
  bool room = true;
  int room_left = -1;
  int complete_on_read = 0;
};

struct Handler final : ISchedulerTimeout {
  TimeoutOutcome timed_out(AmdCoreScheduler& s, uint64_t job, const SchedContext* context) override {
    ++calls;
    last_job = job;
    last_context = context;
    if (action) action(s);
    return outcome;
  }
  std::function<void(AmdCoreScheduler&)> action;
  TimeoutOutcome outcome = TimeoutOutcome::kRecovered;
  int calls = 0;
  uint64_t last_job = 0;
  const SchedContext* last_context = nullptr;
};

AmdCoreScheduler::Config cfg(uint32_t hw = 2, uint64_t timeout_us = 2'000'000, SchedPolicy policy = SchedPolicy::kFifo) {
  AmdCoreScheduler::Config c;
  c.hw_submissions = hw;
  c.timeout_us = timeout_us;
  c.policy = policy;
  return c;
}

struct Rig {
  explicit Rig(AmdCoreScheduler::Config c = cfg(), bool with_handler = true)
      : sched(alloc, ring, with_handler ? &handler : nullptr, time, c) {}
  TestAllocator alloc;
  FakeRing ring;
  Handler handler;
  drivertest::FakeDriverTime time;
  AmdCoreScheduler sched;
  uint64_t push(AmdCoreScheduler::Entity* e, uint64_t job, std::vector<SchedDependency> deps = {}) {
    uint64_t fence = 0;
    const int r = sched.push(e, job, ArrayView<const SchedDependency>(deps.data(), deps.size()), &fence);
    CHECK(r == 0);
    return fence;
  }
};

void test_priorities_and_config() {
  CHECK(sched_priority_of_ctx(-2048).value() == SchedPriority::kNormal && sched_priority_of_ctx(0).value() == SchedPriority::kNormal);
  CHECK(sched_priority_of_ctx(-1023).value() == SchedPriority::kLow && sched_priority_of_ctx(-512).value() == SchedPriority::kLow);
  CHECK(sched_priority_of_ctx(512).value() == SchedPriority::kHigh && sched_priority_of_ctx(1023).value() == SchedPriority::kHigh);
  CHECK(!sched_priority_of_ctx(1).has_value() && !sched_priority_of_ctx(-1).has_value() && !sched_priority_of_ctx(1024).has_value());
  CHECK(sched_check_ctx_priority(0, false) == 0 && sched_check_ctx_priority(-1023, false) == 0 && sched_check_ctx_priority(-2048, false) == 0);
  CHECK(sched_check_ctx_priority(512, false) == kEacces && sched_check_ctx_priority(1023, false) == kEacces);
  CHECK(sched_check_ctx_priority(512, true) == 0 && sched_check_ctx_priority(7, true) == kEinval);

  JobTimeouts t;
  AmdCoreScheduler::Config c = AmdCoreScheduler::config_for(RingType::kGfx, t);
  CHECK(c.hw_submissions == 2 && c.timeout_us == 2'000'000 && c.hang_limit == 0 && c.policy == SchedPolicy::kFifo);
  t.compute_ms = 500;
  t.sdma_ms = -1;
  CHECK(AmdCoreScheduler::config_for(RingType::kCompute, t).timeout_us == 500'000);
  CHECK(AmdCoreScheduler::config_for(RingType::kSdma, t).timeout_us == 0);
  CHECK(AmdCoreScheduler::config_for(RingType::kKiq, t).hw_submissions == 256);
}

void test_basic_flow() {
  Rig r;
  SchedContext ctx(0, false);
  auto* e = r.sched.create_entity(SchedPriority::kNormal, &ctx);
  CHECK(e != nullptr && r.sched.entities() == 1);
  const uint64_t f1 = r.push(e, 101), f2 = r.push(e, 102), f3 = r.push(e, 103);
  CHECK(f1 == 1 && f2 == 2 && f3 == 3);
  // Two in flight (hw_submissions), the third queued.
  CHECK(r.ring.emitted.size() == 2 && r.sched.in_flight() == 2 && r.sched.queued() == 1);
  CHECK(r.ring.emitted[0].job == 101 && r.ring.emitted[1].job == 102 && !r.ring.emitted[0].cancelled);
  CHECK(r.sched.deadline_us().value() == r.time.now_us() + 2'000'000);
  r.ring.complete_to(1);
  r.sched.run();
  CHECK(r.sched.timeline(e).finished(1) && !r.sched.timeline(e).finished(2));
  CHECK(r.ring.emitted.size() == 3 && r.sched.queued() == 0 && r.sched.in_flight() == 2);
  CHECK(r.ring.error_of(101) == 0 && r.ring.finished_count(101) == 1);
  r.ring.complete_all();
  r.sched.run();
  CHECK(r.sched.in_flight() == 0 && !r.sched.deadline_us().has_value());
  CHECK(r.sched.timeline(e).wait(3, 0) == FenceStatus::Done && r.sched.error_of(e, 3) == 0);
  CHECK(r.ring.finishes.size() == 3 && r.ring.finishes[2].first == 103);
  r.sched.destroy_entity(e, 0);
  CHECK(r.sched.entities() == 0);
  // Bad arguments.
  uint64_t fence = 0;
  CHECK(r.sched.push(nullptr, 1, {}, &fence) == kEinval);
  auto* e2 = r.sched.create_entity(SchedPriority::kNormal, nullptr);
  SchedDependency bad{nullptr, 1, AmdFenceRef()};
  CHECK(r.sched.push(e2, 1, ArrayView<const SchedDependency>(&bad, 1), &fence) == kEinval);
}

void test_order_and_policies() {
  {
    // Kernel before high before normal before low; FIFO by push order inside a level.
    Rig r(cfg(1));
    r.ring.room = false;
    auto* low = r.sched.create_entity(SchedPriority::kLow, nullptr);
    auto* n1 = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    auto* n2 = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    auto* k = r.sched.create_entity(SchedPriority::kKernel, nullptr);
    auto* h = r.sched.create_entity(SchedPriority::kHigh, nullptr);
    r.push(low, 1);
    r.push(n2, 2);
    r.push(n1, 3);
    r.push(n2, 4);
    r.push(h, 5);
    r.push(k, 6);
    r.ring.room = true;
    std::vector<uint64_t> order;
    for (int i = 0; i < 6; ++i) {
      r.sched.run();
      order.push_back(r.ring.emitted.back().job);
      r.ring.complete_all();
    }
    r.sched.run();
    CHECK(order == std::vector<uint64_t>({6, 5, 2, 3, 4, 1}));
    CHECK(r.ring.finishes.size() == 6);
  }
  {
    // Round robin: the entities of a level in turn, whatever the push order.
    Rig r(cfg(1, 0, SchedPolicy::kRoundRobin));
    r.ring.room = false;
    auto* a = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    auto* b = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    auto* c = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    r.push(a, 11);
    r.push(a, 12);
    r.push(a, 13);
    r.push(b, 21);
    r.push(c, 31);
    r.push(c, 32);
    r.ring.room = true;
    std::vector<uint64_t> order;
    for (int i = 0; i < 6; ++i) {
      r.sched.run();
      order.push_back(r.ring.emitted.back().job);
      r.ring.complete_all();
    }
    CHECK(order == std::vector<uint64_t>({11, 21, 31, 12, 32, 13}));
    CHECK(!r.sched.deadline_us().has_value());   // no time-out configured
  }
  {
    // The SCHED override moves an entity to another run queue.
    Rig r(cfg(1));
    r.ring.room = false;
    auto* a = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    auto* b = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    r.push(a, 1);
    r.push(b, 2);
    r.sched.set_priority(b, SchedPriority::kHigh);
    r.ring.room = true;
    r.sched.run();
    CHECK(r.ring.emitted.size() == 1 && r.ring.emitted[0].job == 2);
  }
}

void test_dependencies_and_room() {
  Rig r(cfg(4));
  FenceTimeline other;
  const uint64_t dep = other.create();
  auto* a = r.sched.create_entity(SchedPriority::kNormal, nullptr);
  auto* b = r.sched.create_entity(SchedPriority::kNormal, nullptr);
  r.push(a, 1, {SchedDependency{&other, dep, AmdFenceRef()}});
  r.push(a, 2);    // behind job 1 on the same entity
  r.push(b, 3);    // independent
  CHECK(r.ring.emitted.size() == 1 && r.ring.emitted[0].job == 3);
  other.signal(dep, true);   // a failed dependency only orders
  r.sched.run();
  CHECK(r.ring.emitted.size() == 3 && r.ring.emitted[1].job == 1 && r.ring.emitted[2].job == 2 && !r.ring.emitted[1].cancelled);
  // A dependency on the job's own entity timeline (a previous job).
  const uint64_t f4 = r.push(b, 4, {SchedDependency{&r.sched.timeline(a), 2, AmdFenceRef()}});
  CHECK(r.ring.emitted.size() == 3);
  r.ring.complete_all();
  r.sched.run();
  CHECK(r.ring.emitted.size() == 4 && r.ring.emitted[3].job == 4);
  r.ring.complete_all();
  r.sched.run();
  CHECK(r.sched.timeline(b).finished(f4) && r.ring.error_of(1) == 0);

  // A ring without room keeps the job queued until run() finds room.
  r.ring.room_left = 0;
  r.push(a, 5);
  CHECK(r.ring.emitted.size() == 4 && r.sched.queued() == 1);
  r.sched.run();
  CHECK(r.sched.queued() == 1);
  r.ring.room_left = -1;
  r.sched.run();
  CHECK(r.sched.queued() == 0 && r.ring.emitted.back().job == 5);
}

// A dependency on another ring's fence: the fence's callback wakes the scheduler's owner (ISchedulerWake), whose run() emits the job;
// the callback goes with the job (finished, killed, or the dependency passed over).
struct CountingWake final : ISchedulerWake {
  void wake(AmdCoreScheduler& s) override {
    ++calls;
    last = &s;
  }
  std::atomic<int> calls{0};
  AmdCoreScheduler* last = nullptr;
};

void test_dependency_wake() {
  Rig r(cfg(4));
  CountingWake wake;
  r.sched.set_wake(&wake);
  AmdFenceRef other = AmdFenceRef::make(r.alloc);
  AmdFenceRef second = AmdFenceRef::make(r.alloc);
  auto* a = r.sched.create_entity(SchedPriority::kNormal, nullptr);
  r.push(a, 1, {SchedDependency{nullptr, 0, other}, SchedDependency{nullptr, 0, second}});
  CHECK(r.ring.emitted.empty() && wake.calls == 0);
  // The first unsignalled fence is watched; its signal wakes the owner once.
  other->signal(-5);
  CHECK(wake.calls == 1 && wake.last == &r.sched);
  r.sched.run();   // now watching the second
  CHECK(r.ring.emitted.empty());
  second->signal(0);
  CHECK(wake.calls == 2);
  r.sched.run();
  CHECK(r.ring.emitted.size() == 1 && r.ring.emitted[0].job == 1 && !r.ring.emitted[0].cancelled);
  // A job that leaves while still waiting takes its callback with it: a later signal wakes nobody.
  AmdFenceRef never = AmdFenceRef::make(r.alloc);
  auto* b = r.sched.create_entity(SchedPriority::kNormal, nullptr);
  r.push(b, 2, {SchedDependency{nullptr, 0, never}});
  r.sched.destroy_entity(b, 0);   // killed with ESRCH
  r.ring.complete_all();
  r.sched.run();
  CHECK(r.ring.error_of(2) == kEsrch);
  const int before = wake.calls;
  never->signal(0);
  CHECK(wake.calls == before);
  // Without a wake hook the job still runs at the next run().
  r.sched.set_wake(nullptr);
  AmdFenceRef late = AmdFenceRef::make(r.alloc);
  r.push(a, 3, {SchedDependency{nullptr, 0, late}});
  late->signal(0);
  CHECK(wake.calls == before);
  r.sched.run();
  CHECK(r.ring.emitted.back().job == 3);
  // A killed scheduler drops the callbacks of its queued jobs.
  r.sched.set_wake(&wake);
  AmdFenceRef dropped = AmdFenceRef::make(r.alloc);
  r.push(a, 4, {SchedDependency{nullptr, 0, dropped}});
  r.sched.kill(kEnodev);
  CHECK(r.ring.error_of(4) == kEnodev);
  dropped->signal(0);
  CHECK(wake.calls == before);
}

// Another thread signals the fence and the wake runs the scheduler from a third thread (the scheduler thread's shape).
void test_dependency_wake_threads() {
  struct ThreadWake final : ISchedulerWake {
    void wake(AmdCoreScheduler&) override {
      {
        std::lock_guard<std::mutex> g(m);
        pending = true;
      }
      cv.notify_all();
    }
    std::mutex m;
    std::condition_variable cv;
    bool pending = false;
  };
  for (int round = 0; round < 20; ++round) {
    Rig r(cfg(64));
    ThreadWake wake;
    r.sched.set_wake(&wake);
    std::vector<AmdFenceRef> deps;
    for (int i = 0; i < 16; ++i) deps.push_back(AmdFenceRef::make(r.alloc));
    std::vector<AmdCoreScheduler::Entity*> entities;
    for (int i = 0; i < 16; ++i) entities.push_back(r.sched.create_entity(SchedPriority::kNormal, nullptr));
    for (int i = 0; i < 16; ++i) r.push(entities[static_cast<size_t>(i)], static_cast<uint64_t>(i + 1), {SchedDependency{nullptr, 0, deps[static_cast<size_t>(i)]}});
    std::atomic<bool> stop{false};
    std::thread runner([&] {
      while (!stop) {
        std::unique_lock<std::mutex> g(wake.m);
        wake.cv.wait_for(g, std::chrono::milliseconds(50), [&] { return wake.pending; });
        wake.pending = false;
        g.unlock();
        r.sched.run();
      }
    });
    std::thread signaller([&] {
      for (int i = 15; i >= 0; --i) deps[static_cast<size_t>(i)]->signal(0);
    });
    signaller.join();
    for (int spin = 0; spin < 2000 && r.sched.queued() != 0; ++spin) std::this_thread::sleep_for(std::chrono::microseconds(500));
    stop = true;
    runner.join();
    CHECK(r.sched.queued() == 0 && r.ring.emitted.size() == 16);
  }
}

// A context freed while its jobs are in flight: the entity lets go of it in destroy_entity(), so the time-out and the recovery hooks
// never read it again; its guilt at that moment still cancels the jobs on a resubmit.
void test_context_freed_in_flight() {
  {
    Rig r(cfg(2, 1000));
    auto ctx = std::make_unique<SchedContext>(0, false);
    auto* e = r.sched.create_entity(SchedPriority::kNormal, ctx.get());
    r.push(e, 1);
    r.sched.destroy_entity(e, 0);   // job 1 stays in flight
    ctx.reset();                    // the context's owner frees it (ASan sees any later read)
    r.time.advance(1000);
    CHECK(r.sched.check_timeout() && r.handler.calls == 1 && r.handler.last_job == 1 && r.handler.last_context == nullptr);
    CHECK(!r.sched.mark_guilty());   // nobody to blame
    r.sched.stop();
    r.sched.restart(true);
    CHECK(r.ring.emitted.size() == 2 && !r.ring.emitted[1].cancelled);
    r.ring.complete_all();
    r.sched.run();
    CHECK(r.ring.error_of(1) == 0 && r.sched.entities() == 0);
  }
  {
    // Guilty before it was freed: the resubmission is cancelled.
    Rig r(cfg(2, 1000));
    auto ctx = std::make_unique<SchedContext>(0, false);
    auto* e = r.sched.create_entity(SchedPriority::kNormal, ctx.get());
    r.push(e, 1);
    r.sched.stop();
    CHECK(r.sched.mark_guilty() && ctx->guilty());
    r.sched.destroy_entity(e, 0);
    ctx.reset();
    r.sched.restart(true);
    CHECK(r.ring.emitted.size() == 2 && r.ring.emitted[1].cancelled);
    r.ring.complete_all();
    r.sched.run();
    CHECK(r.ring.error_of(1) == kEcanceled);
  }
  // entity_idle: nothing queued and nothing on the ring.
  Rig r(cfg(1));
  auto* e = r.sched.create_entity(SchedPriority::kNormal, nullptr);
  CHECK(r.sched.entity_idle(e));
  r.push(e, 1);
  r.push(e, 2);
  CHECK(!r.sched.entity_idle(e));
  r.ring.complete_all();
  r.sched.run();
  CHECK(!r.sched.entity_idle(e));   // job 2 went to the ring
  r.ring.complete_all();
  r.sched.run();
  CHECK(r.sched.entity_idle(e) && r.sched.entity_idle(nullptr));
}

void test_timeout_and_rearm() {
  Rig r(cfg(2, 1000));
  SchedContext ctx(0, false);
  auto* e = r.sched.create_entity(SchedPriority::kNormal, &ctx);
  r.push(e, 1);
  r.push(e, 2);
  const uint64_t t0 = r.time.now_us();
  CHECK(r.sched.deadline_us().value() == t0 + 1000);
  r.time.advance(999);
  CHECK(!r.sched.check_timeout() && r.handler.calls == 0);
  // Progress at 999 re-arms the time-out for the next job.
  r.ring.complete_to(1);
  r.sched.run();
  CHECK(r.sched.deadline_us().value() == t0 + 1999);
  r.time.advance(500);
  CHECK(!r.sched.check_timeout());
  // A job that finished without an interrupt is found by the time-out's own fence read: no handler.
  r.time.advance(600);
  r.ring.complete_to(2);
  CHECK(!r.sched.check_timeout() && r.handler.calls == 0 && r.sched.in_flight() == 0);
  // A real hang: the handler gets the oldest job in flight and its context; a handler that does nothing re-arms.
  r.push(e, 3);
  r.time.advance(1000);
  CHECK(r.sched.check_timeout() && r.handler.calls == 1 && r.handler.last_job == 3 && r.handler.last_context == &ctx);
  CHECK(r.sched.deadline_us().value() == r.time.now_us() + 1000);
  // While stopped there are no time-outs.
  r.sched.stop();
  r.time.advance(5000);
  CHECK(!r.sched.check_timeout() && r.handler.calls == 1 && !r.sched.deadline_us().has_value());
  // Nothing is emitted while stopped.
  r.push(e, 4);
  CHECK(r.ring.emitted.size() == 3 && r.sched.queued() == 1);
}

void test_guilty_and_resubmit() {
  {
    // Full reset: stop, blame, restart with resubmission. The guilty context's job and its later ones are cancelled, an innocent
    // context's jobs run again unchanged.
    Rig r(cfg(4, 1000));
    SchedContext bad(0, false), good(0, false);
    auto* eb = r.sched.create_entity(SchedPriority::kNormal, &bad);
    auto* eg = r.sched.create_entity(SchedPriority::kNormal, &good);
    r.push(eb, 1);
    r.push(eg, 2);
    r.push(eb, 3);
    r.handler.action = [](AmdCoreScheduler& s) {
      s.stop();
      CHECK(s.mark_guilty());
      s.restart(true);
    };
    r.time.advance(1000);
    CHECK(r.sched.check_timeout() && r.handler.last_job == 1);
    CHECK(bad.guilty() && bad.karma() == 1 && !good.guilty() && r.ring.forced == 1);
    CHECK(r.ring.emitted.size() == 6);
    CHECK(r.ring.emitted[3].job == 1 && r.ring.emitted[3].cancelled);
    CHECK(r.ring.emitted[4].job == 2 && !r.ring.emitted[4].cancelled);
    CHECK(r.ring.emitted[5].job == 3 && r.ring.emitted[5].cancelled);
    // Nothing finished by the forced completion: the resubmitted jobs finish with their new fences.
    CHECK(r.ring.finishes.empty() && r.sched.in_flight() == 3);
    // Later jobs of the guilty context are cancelled too.
    r.push(eb, 4);
    CHECK(r.ring.emitted.back().job == 4 && r.ring.emitted.back().cancelled);
    r.ring.complete_all();
    r.sched.run();
    CHECK(r.ring.error_of(1) == kEcanceled && r.ring.error_of(2) == 0 && r.ring.error_of(3) == kEcanceled && r.ring.error_of(4) == kEcanceled);
    CHECK(r.sched.timeline(eb).wait(1, 0) == FenceStatus::Failed && r.sched.timeline(eg).wait(1, 0) == FenceStatus::Done);
    CHECK(r.sched.error_of(eb, 1) == kEcanceled && r.sched.error_of(eg, 1) == 0);
  }
  {
    // A hang limit of 1: the first hang only raises the karma; the job is resubmitted as it was.
    AmdCoreScheduler::Config c = cfg(2, 1000);
    c.hang_limit = 1;
    Rig r(c);
    SchedContext ctx(0, false);
    auto* e = r.sched.create_entity(SchedPriority::kNormal, &ctx);
    r.push(e, 1);
    r.handler.action = [](AmdCoreScheduler& s) {
      s.stop();
      CHECK(s.mark_guilty());
      s.restart(true);
    };
    r.time.advance(1000);
    CHECK(r.sched.check_timeout() && ctx.karma() == 1 && !ctx.guilty() && !r.ring.emitted.back().cancelled);
    r.time.advance(1000);
    CHECK(r.sched.check_timeout() && ctx.karma() == 2 && ctx.guilty() && r.ring.emitted.back().cancelled);
  }
  {
    // Kernel contexts and context-less jobs are never blamed.
    Rig r(cfg(2, 1000));
    SchedContext kernel_ctx(0, true);
    auto* e = r.sched.create_entity(SchedPriority::kKernel, &kernel_ctx);
    r.push(e, 1);
    CHECK(!r.sched.mark_guilty() && kernel_ctx.karma() == 0);
    auto* e2 = r.sched.create_entity(SchedPriority::kKernel, nullptr);
    r.ring.complete_all();
    r.sched.run();
    r.push(e2, 2);
    CHECK(!r.sched.mark_guilty());
    r.ring.complete_all();
    r.sched.run();
    CHECK(!r.sched.mark_guilty());   // nothing in flight
  }
  {
    // VRAM lost: the jobs created before the loss are cancelled on resubmission, newer ones run.
    Rig r(cfg(4, 1000));
    auto* e = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    r.push(e, 1);
    r.ring.room = false;
    r.push(e, 2);   // queued, created before the loss
    r.ring.room = true;
    r.sched.stop();
    r.ring.vram_lost = 1;
    r.sched.restart(true);
    CHECK(r.ring.emitted.size() == 3 && r.ring.emitted[1].job == 1 && r.ring.emitted[1].cancelled);
    CHECK(r.ring.emitted[2].job == 2 && r.ring.emitted[2].cancelled);
    r.push(e, 3);
    CHECK(!r.ring.emitted.back().cancelled);
    r.ring.complete_all();
    r.sched.run();
    CHECK(r.ring.error_of(1) == kEcanceled && r.ring.error_of(2) == kEcanceled && r.ring.error_of(3) == 0);
  }
  {
    // Restart without resubmission: the jobs in flight finish cancelled, queued ones then run.
    Rig r(cfg(1, 1000));
    auto* e = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    r.push(e, 1);
    r.push(e, 2);
    r.sched.stop();
    r.sched.restart(false);
    CHECK(r.ring.error_of(1) == kEcanceled && r.ring.emitted.back().job == 2 && r.sched.in_flight() == 1);
    r.ring.complete_all();
    r.sched.run();
    CHECK(r.ring.error_of(2) == 0);
  }
}

void test_soft_recovery_and_queue_reset() {
  {
    // Soft recovery: the guilty job's fence signals after its waves were killed; it finishes with ENODATA, the next one normally.
    Rig r(cfg(2, 1000));
    auto* e = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    r.push(e, 1);
    r.push(e, 2);
    r.handler.action = [&r](AmdCoreScheduler& s) {
      s.set_guilty_error(kEnodata);
      r.ring.complete_to(1);
    };
    r.time.advance(1000);
    CHECK(r.sched.check_timeout());
    CHECK(r.ring.error_of(1) == kEnodata && r.sched.in_flight() == 1);
    r.ring.complete_all();
    r.sched.run();
    CHECK(r.ring.error_of(2) == 0 && r.sched.error_of(e, 1) == kEnodata);
  }
  {
    // Queue reset: the guilty job finishes with ETIME without running again; the others are re-emitted.
    Rig r(cfg(3, 1000));
    auto* e = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    r.push(e, 1);
    r.push(e, 2);
    r.handler.action = [](AmdCoreScheduler& s) {
      s.stop();
      s.set_guilty_error(kEtime);
      s.restart(true);
    };
    r.time.advance(1000);
    CHECK(r.sched.check_timeout());
    CHECK(r.ring.error_of(1) == kEtime && r.ring.emitted.size() == 3 && r.ring.emitted[2].job == 2);
    r.ring.complete_all();
    r.sched.run();
    CHECK(r.ring.error_of(2) == 0 && r.ring.finished_count(1) == 1);
  }
}

void test_kill_and_handlers() {
  {
    // No handler: a time-out kills the scheduler; every job fails with ENODEV, in order, and later pushes are refused.
    Rig r(cfg(1, 1000), false);
    auto* a = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    auto* b = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    r.push(a, 1);
    r.push(a, 2);
    r.push(b, 3);
    r.time.advance(1000);
    CHECK(r.sched.check_timeout() && r.sched.dead());
    CHECK(r.ring.error_of(1) == kEnodev && r.ring.error_of(2) == kEnodev && r.ring.error_of(3) == kEnodev && r.ring.finishes.size() == 3);
    CHECK(r.ring.finishes[0].first == 1 && r.ring.finishes[1].first == 2);
    CHECK(r.sched.timeline(a).wait(2, 0) == FenceStatus::Failed);
    uint64_t fence;
    CHECK(r.sched.push(a, 4, {}, &fence) == kEnodev && r.sched.create_entity(SchedPriority::kNormal, nullptr) == nullptr);
    r.sched.restart(true);   // a dead scheduler stays dead
    CHECK(r.sched.dead() && r.ring.forced == 0);
  }
  {
    // The handler reports the device lost.
    Rig r(cfg(1, 1000));
    auto* a = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    r.push(a, 1);
    r.handler.outcome = TimeoutOutcome::kDeviceLost;
    r.time.advance(1000);
    CHECK(r.sched.check_timeout() && r.sched.dead() && r.ring.error_of(1) == kEnodev);
  }
  {
    // The destructor finishes what is left.
    TestAllocator alloc;
    FakeRing ring;
    drivertest::FakeDriverTime time;
    {
      AmdCoreScheduler s(alloc, ring, nullptr, time, cfg(1));
      auto* e = s.create_entity(SchedPriority::kNormal, nullptr);
      uint64_t f;
      CHECK(s.push(e, 7, {}, &f) == 0 && s.push(e, 8, {}, &f) == 0);
    }
    CHECK(ring.error_of(7) == kEnodev && ring.error_of(8) == kEnodev);
  }
}

void test_destroy_entity() {
  {
    // Queued jobs that never reach the ring are killed with ESRCH, after the entity's jobs on the ring, in order.
    Rig r(cfg(1, 0));
    auto* a = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    auto* b = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    r.push(b, 1);   // on the ring
    r.push(a, 2);
    r.push(a, 3);
    r.sched.destroy_entity(a, 3000);
    CHECK(r.time.total_delay_us() == 3000);
    CHECK(r.ring.finishes.empty() && r.sched.entities() == 2);   // they wait for job 1 ahead of them on the ring
    r.ring.complete_all();
    r.sched.run();
    CHECK(r.ring.error_of(1) == 0 && r.ring.error_of(2) == kEsrch && r.ring.error_of(3) == kEsrch);
    CHECK(r.sched.entities() == 1 && r.sched.queued() == 0);
  }
  {
    // The flush: jobs that reach the ring during the wait run normally; the entity goes when they retire.
    Rig r(cfg(1, 0));
    auto* a = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    r.push(a, 1);
    r.push(a, 2);
    r.ring.complete_on_read = 3;   // job 1 finishes during the wait; job 2 then reaches the ring
    const uint64_t before = r.time.total_delay_us();
    r.sched.destroy_entity(a, 1'000'000);
    CHECK(r.ring.error_of(1) == 0 && r.ring.emitted.size() == 2 && r.time.total_delay_us() - before == 2000);
    r.ring.complete_all();
    r.sched.run();
    CHECK(r.ring.error_of(2) == 0 && r.sched.entities() == 0);
  }
}

void test_out_of_memory() {
  Rig r;
  r.alloc.fail_after = 0;
  CHECK(r.sched.create_entity(SchedPriority::kNormal, nullptr) == nullptr);
  r.alloc.fail_after = -1;
  auto* e = r.sched.create_entity(SchedPriority::kNormal, nullptr);
  CHECK(e != nullptr);
  // The job block, then the dependency list.
  r.alloc.fail_after = 0;
  uint64_t fence = 0;
  CHECK(r.sched.push(e, 1, {}, &fence) == kEnomem);
  FenceTimeline t;
  SchedDependency d{&t, 1, AmdFenceRef()};
  r.alloc.fail_after = 1;
  CHECK(r.sched.push(e, 1, ArrayView<const SchedDependency>(&d, 1), &fence) == kEnomem);
  r.alloc.fail_after = -1;
  CHECK(r.sched.queued() == 0 && r.ring.emitted.empty() && r.ring.finishes.empty());
  CHECK(r.sched.push(e, 1, {}, &fence) == 0 && fence == 1);   // a failed push used no fence number
}

void test_threads() {
  Rig r(cfg(2, 0));
  constexpr int kThreads = 4, kJobs = 400;
  AmdCoreScheduler::Entity* entities[kThreads];
  for (auto*& e : entities) e = r.sched.create_entity(SchedPriority::kNormal, nullptr);
  std::atomic<int> pushers{kThreads};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int j = 0; j < kJobs; ++j) {
        uint64_t fence;
        while (r.sched.push(entities[t], uint64_t(t) << 32 | j, {}, &fence) != 0) {}
      }
      --pushers;
    });
  }
  std::thread completer([&] {
    while (pushers.load() != 0 || r.sched.queued() != 0 || r.sched.in_flight() != 0) {
      r.ring.complete_all();
      r.sched.run();
    }
  });
  for (auto& t : threads) t.join();
  completer.join();
  CHECK(r.ring.finishes.size() == size_t(kThreads * kJobs));
  // Every job finished once, each entity's in its order, and every fence signalled.
  std::map<uint64_t, int> last;
  bool ordered = true;
  for (auto& f : r.ring.finishes) {
    const uint64_t t = f.first >> 32;
    const int j = static_cast<int>(f.first & 0xFFFFFFFF);
    auto it = last.find(t);
    if (it != last.end() && it->second + 1 != j) ordered = false;
    if (it == last.end() && j != 0) ordered = false;
    last[t] = j;
    if (f.second != 0) ordered = false;
  }
  CHECK(ordered);
  for (auto* e : entities) CHECK(r.sched.timeline(e).finished(kJobs));
}

// --- AmdCoreJobTimeout over the real recovery ladder ---------------------------------------------------------------------------------

struct NoBlock final : IAmdBlock {
  explicit NoBlock(BlockGroup g) : g(g) {}
  BlockGroup group() const override { return g; }
  bool sw_init() override { return true; }
  bool hw_init() override { return true; }
  bool late_init() override { return true; }
  void set_clock_gating(bool) override {}
  void set_power_gating(bool) override {}
  bool suspend() override { return true; }
  bool resume() override { return true; }
  void hw_fini() override {}
  void sw_fini() override {}
  BlockGroup g;
};

struct LadderPlatform final : IBringUpPlatform, IRecoveryPlatform {
  bool allocate_mc_scratch_page() override { return true; }
  bool after_gmc_hw_init() override { return true; }
  bool create_ib_pools() override { return true; }
  bool allocate_firmware_buffer() override { return true; }
  bool load_smu_firmware() override { return true; }
  bool finish_init() override { return true; }
  bool record_reset_magic() override { return true; }
  bool restore_partition_mode() override { return true; }
  void undo_gmc_steps() override {}
  bool soft_recovery_possible() override { return soft; }
  void kill_guilty_waves() override {
    if (soft_works) ring->complete_to(1);
  }
  bool guilty_fence_signaled() override { return soft_works; }
  bool reset_queue() override {
    if (!queue_works) return false;
    sched->stop();
    sched->set_guilty_error(kEtime);
    sched->restart(true);
    return true;
  }
  bool soft_reset_ip() override { return false; }
  void stop_schedulers() override { sched->stop(); }
  void mark_guilty_job() override {
    sched->set_guilty_error(0);
    (void)sched->mark_guilty();
  }
  bool skip_coredump() override { return true; }
  void dump_ip_state() override {}
  bool reset(ResetMethod) override { return reset_works; }
  bool post() override { return true; }
  ConstByteView gart_table() override { return ConstByteView(gart.data(), gart.size()); }
  void vram_lost() override { ++ring->vram_lost; }
  void restore_user_queues() override {}
  void resume_ras() override {}
  bool run_ib_tests() override { return true; }
  void restart_schedulers(bool resubmit) override { sched->restart(resubmit); }
  FakeRing* ring = nullptr;
  AmdCoreScheduler* sched = nullptr;
  std::vector<uint8_t> gart = std::vector<uint8_t>(64, 0x3C);
  bool soft = true, soft_works = false, queue_works = false, reset_works = true;
};

struct LadderRig {
  LadderRig()
      : list{&common, &gmc, &ih},
        bringup(ArrayView<IAmdBlock* const>(list, 3), platform, true, false),
        recovery(platform, bringup, magic, time),
        handler(recovery, ResetMethod::kMode2),
        sched(alloc, ring, &handler, time, cfg(2, 1000)) {
    platform.ring = &ring;
    platform.sched = &sched;
    CHECK(bringup.init().ok && magic.record(platform.gart_table()));
  }
  TestAllocator alloc;
  FakeRing ring;
  drivertest::FakeDriverTime time;
  NoBlock common{BlockGroup::kCommon}, gmc{BlockGroup::kGmc}, ih{BlockGroup::kIh};
  IAmdBlock* list[3];
  LadderPlatform platform;
  AmdCoreBringUp bringup;
  ResetMagic magic;
  AmdCoreRecovery recovery;
  AmdCoreJobTimeout handler;
  AmdCoreScheduler sched;
};

void test_job_timeout_ladder() {
  {
    LadderRig r;
    r.platform.soft_works = true;
    auto* e = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    uint64_t f;
    CHECK(r.sched.push(e, 1, {}, &f) == 0 && r.sched.push(e, 2, {}, &f) == 0);
    r.time.advance(1000);
    CHECK(r.sched.check_timeout() && r.handler.last_result().level == RecoveryLevel::kSoftRecovery && r.handler.last_job() == 1);
    CHECK(r.ring.error_of(1) == kEnodata && !r.sched.dead() && r.sched.in_flight() == 1);
  }
  {
    LadderRig r;
    r.platform.queue_works = true;
    auto* e = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    uint64_t f;
    CHECK(r.sched.push(e, 1, {}, &f) == 0 && r.sched.push(e, 2, {}, &f) == 0);
    r.time.advance(1000);
    CHECK(r.sched.check_timeout() && r.handler.last_result().level == RecoveryLevel::kQueueReset);
    CHECK(r.ring.error_of(1) == kEtime && r.ring.emitted.back().job == 2 && !r.sched.stopped());
  }
  {
    // Down to the full reset: the guilty context's job is cancelled, the innocent one runs again.
    LadderRig r;
    r.platform.soft = false;
    SchedContext bad(0, false), good(0, false);
    auto* eb = r.sched.create_entity(SchedPriority::kNormal, &bad);
    auto* eg = r.sched.create_entity(SchedPriority::kNormal, &good);
    uint64_t f;
    CHECK(r.sched.push(eb, 1, {}, &f) == 0 && r.sched.push(eg, 2, {}, &f) == 0);
    r.time.advance(1000);
    CHECK(r.sched.check_timeout() && r.handler.last_result().level == RecoveryLevel::kFullReset && r.handler.last_result().recovered);
    CHECK(bad.guilty() && !good.guilty() && r.ring.forced == 1 && r.ring.emitted.size() == 4);
    CHECK(r.ring.emitted[2].job == 1 && r.ring.emitted[2].cancelled && r.ring.emitted[3].job == 2 && !r.ring.emitted[3].cancelled);
    r.ring.complete_all();
    r.sched.run();
    CHECK(r.ring.error_of(1) == kEcanceled && r.ring.error_of(2) == 0);
  }
  {
    // The full reset fails: the scheduler is killed.
    LadderRig r;
    r.platform.soft = false;
    r.platform.reset_works = false;
    auto* e = r.sched.create_entity(SchedPriority::kNormal, nullptr);
    uint64_t f;
    CHECK(r.sched.push(e, 1, {}, &f) == 0);
    r.time.advance(1000);
    CHECK(r.sched.check_timeout() && !r.handler.last_result().recovered && r.sched.dead() && r.ring.error_of(1) == kEnodev);
  }
}

}  // namespace

int main() {
  test_priorities_and_config();
  test_basic_flow();
  test_order_and_policies();
  test_dependencies_and_room();
  test_dependency_wake();
  test_dependency_wake_threads();
  test_context_freed_in_flight();
  test_timeout_and_rearm();
  test_guilty_and_resubmit();
  test_soft_recovery_and_queue_reset();
  test_kill_and_handlers();
  test_destroy_entity();
  test_out_of_memory();
  test_threads();
  test_job_timeout_ladder();
  if (g_failed) {
    printf("AmdCoreSchedulerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreSchedulerTest: all passed\n");
  return 0;
}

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

// The scheduler of the direct execlist ports (IntelXeHpgScheduler, docs/Hardware/Intel/XeHPG.md 10.1 to 10.4, 15.4) on the board model
// with the command streamer of tests/FakeIntelXeHpgGpu.hpp: user batches in a PPGTT run and signal their fences, the ring holds the
// commands of 10.4, waits hold jobs back, priorities and timeslices order the contexts of one engine, a hung batch resets the engine and
// bans its context while an innocent one runs again, destroying a context stops it, allocation failure at every index gives everything
// back, and four threads submit at once with the worker thread making progress.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <map>
#include <thread>
#include <vector>
#include "FakeIntelXeHpgBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgGtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgScheduler.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::IntelMemDmaFence;
using xehpgtest::FakeXeHpgBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); fflush(stdout); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kDg2 = 0x56A0, kMtl = 0x7D55;
constexpr uint64_t kSmallBar = 256ull << 20;
using FenceRef = SharedPointer<IntelMemDmaFence>;

XeHpgDeviceOptions test_options() {
  XeHpgDeviceOptions o;
  o.msi_destination = 0;
  return o;
}

// An address space with a batch page and a data page per slot, mapped from VA 0x100000.
struct Space {
  explicit Space(FakeXeHpgBoard& b, const XeHpgIdentity& identity) : ppgtt(identity.mem(), b.arena) {
    CHECK(ppgtt.initialize(ppgtt_options(identity)) == hardware::intel_mem::MemStatus::Ok);
    CHECK(memory.allocate(b.arena, 64 * 4096, 4096));
    hardware::intel_mem::PpgttMapping m;
    CHECK(ppgtt.map(kVa, memory.bus(), 64 * 4096, m) == hardware::intel_mem::MemStatus::Ok);
  }
  static constexpr uint64_t kVa = 0x100000;
  uint32_t* page(uint32_t n) { return reinterpret_cast<uint32_t*>(memory.view().data() + n * 4096ull); }
  uint64_t va(uint32_t n) const { return kVa + n * 4096ull; }
  // Batch in page n: store `value` (qword) at the data page `data`, then end.
  uint64_t store_batch(uint32_t n, uint32_t data, uint64_t value) {
    uint32_t* w = page(n);
    const uint64_t target = va(data);
    w[0] = (0x20u << 23) | (1u << 21) | 3u;   // MI_STORE_DATA_IMM, PPGTT, qword (5 dwords)
    w[1] = static_cast<uint32_t>(target);
    w[2] = static_cast<uint32_t>(target >> 32);
    w[3] = static_cast<uint32_t>(value);
    w[4] = static_cast<uint32_t>(value >> 32);
    w[5] = 0x0A << 23;                        // MI_BATCH_BUFFER_END
    return va(n);
  }
  // A batch that jumps to itself (15.4: "a deliberately hanging batch").
  uint64_t hang_batch(uint32_t n) {
    uint32_t* w = page(n);
    w[0] = (0x31u << 23) | (1u << 8) | 1u;
    w[1] = static_cast<uint32_t>(va(n));
    w[2] = 0;
    return va(n);
  }
  uint64_t value(uint32_t data) {
    uint64_t v = 0;
    memcpy(&v, page(data), 8);
    return v;
  }
  hardware::intel_mem::IntelMemPpgtt ppgtt;
  hardware::driver::DmaBuffer memory;
};

struct Rig {
  explicit Rig(uint16_t id) : board(id, kSmallBar) {
    board.execute_commands();
    device.emplace(board.services(), board.info(), test_options());
    CHECK(device->start() == XeHpgStatus::Ok);
    scheduler.emplace(*device, board.arena, board.time);
    CHECK(scheduler->start() == XeHpgStatus::Ok);
  }
  ~Rig() {
    if (scheduler) scheduler->stop();
    if (device) device->stop();
  }
  XeHpgContextDesc desc(const Space& s, EngineClass c, GtKind gt = GtKind::Primary) const {
    XeHpgContextDesc d;
    d.gt = gt;
    d.engine_class = c;
    d.pml4 = s.ppgtt.root();
    d.scratch_va = Space::kVa + 63 * 4096;
    return d;
  }
  void settle() {
    for (int i = 0; i < 8; ++i) scheduler->process();
  }
  FakeXeHpgBoard board;
  Optional<IntelXeHpgDevice> device;
  Optional<XeHpgScheduler> scheduler;
};

uint32_t engine_base(EngineClass c, GtKind gt) {
  if (gt == GtKind::Media) return c == EngineClass::Video ? 0x1c0000u : 0x1c8000u;
  switch (c) {
    case EngineClass::Render: return 0x2000;
    case EngineClass::Copy: return 0x22000;
    case EngineClass::Compute: return 0x1a000;
    case EngineClass::Video: return 0x1c0000;
    default: return 0x1c8000;
  }
}

// One job on each engine class of DG2: it runs, its fence signals, and the ring holds 10.4's commands around the batch.
void test_jobs_on_every_engine() {
  Rig r(kDg2);
  Space s(r.board, r.device->identity());
  uint32_t slot = 0;
  std::map<uint32_t, size_t> before;
  for (EngineClass c : {EngineClass::Render, EngineClass::Copy, EngineClass::Compute, EngineClass::Video, EngineClass::VideoEnhance})
    before[engine_base(c, GtKind::Primary)] = r.board.gpu.stats(engine_base(c, GtKind::Primary)).batch_addresses.size();
  for (EngineClass c : {EngineClass::Render, EngineClass::Copy, EngineClass::Compute, EngineClass::Video, EngineClass::VideoEnhance}) {
    uint32_t id = 0;
    CHECK(r.scheduler->create_context(r.desc(s, c), &id) == XeHpgStatus::Ok && id != 0);
    XeHpgJobDesc job;
    job.batch = s.store_batch(slot, 32 + slot, 0x1111000000000000ull + slot);
    FenceRef fence;
    CHECK(r.scheduler->submit(id, job, &fence) == XeHpgStatus::Ok && fence);
    r.settle();
    CHECK(fence && fence->signaled() && !fence->failed());
    CHECK(s.value(32 + slot) == 0x1111000000000000ull + slot);
    CHECK(fence && fence->engine_class() == XeHpgScheduler::user_class(c));
    const uint32_t base = engine_base(c, GtKind::Primary);
    auto& st = r.board.gpu.stats(base);
    // (The default context's recording at bring-up ran on the same model: only what came after it counts.)
    CHECK(st.batch_addresses.size() == before[base] + 1 && st.batch_addresses.back() == job.batch);
    CHECK(st.user_interrupts == 1);   // 10.4 step 12
    XeHpgContextState state;
    CHECK(r.scheduler->context_state(id, &state) && state.jobs_in_flight == 0 && !state.banned);
    r.scheduler->destroy_context(id);
    CHECK(!r.scheduler->context_state(id, &state));
    ++slot;
  }
  CHECK(r.scheduler->idle());
  CHECK(r.board.gpu.faults().empty());
}

// Several jobs of one context, a second context, the sequence numbers, and a wait that holds a job back.
void test_order_and_waits() {
  Rig r(kDg2);
  Space s(r.board, r.device->identity());
  uint32_t a = 0, b = 0;
  const size_t first = r.board.gpu.stats(0x2000).batch_addresses.size();
  CHECK(r.scheduler->create_context(r.desc(s, EngineClass::Render), &a) == XeHpgStatus::Ok);
  CHECK(r.scheduler->create_context(r.desc(s, EngineClass::Render), &b) == XeHpgStatus::Ok);
  // A standalone fence the second job of `a` waits for.
  FenceRef gate = FenceRef::make(r.board.arena, r.board.arena, false);
  std::vector<FenceRef> fences;
  for (uint32_t i = 0; i < 3; ++i) {
    XeHpgJobDesc job;
    job.batch = s.store_batch(i, 40 + i, 100 + i);
    FenceRef waits[1] = {gate};
    if (i == 1) job.waits = ArrayView<const FenceRef>(waits);
    FenceRef f;
    CHECK(r.scheduler->submit(a, job, &f) == XeHpgStatus::Ok);
    fences.push_back(f);
  }
  XeHpgJobDesc other;
  other.batch = s.store_batch(10, 50, 777);
  FenceRef fb;
  CHECK(r.scheduler->submit(b, other, &fb) == XeHpgStatus::Ok);
  r.settle();
  // Job 0 ran; 1 waits for the gate and 2 must not overtake it; b ran meanwhile.
  CHECK(fences[0]->signaled() && !fences[1]->signaled() && !fences[2]->signaled());
  CHECK(s.value(40) == 100 && s.value(41) != 101 && s.value(42) != 102);
  CHECK(fb->signaled() && s.value(50) == 777);
  CHECK(!r.scheduler->idle());
  (void)gate->signal();
  r.settle();
  CHECK(fences[1]->signaled() && fences[2]->signaled() && !fences[2]->failed());
  CHECK(s.value(41) == 101 && s.value(42) == 102);
  CHECK(r.scheduler->idle());
  // The batches ran in submission order of `a`, with b's between.
  const std::vector<uint64_t> order(r.board.gpu.stats(0x2000).batch_addresses.begin() + first, r.board.gpu.stats(0x2000).batch_addresses.end());
  CHECK(order.size() == 4 && order[0] == s.va(0) && order[1] == s.va(10) && order[2] == s.va(1) && order[3] == s.va(2));
  // Many more jobs than one ring pass: the ring wraps.
  std::vector<FenceRef> many;
  for (uint32_t i = 0; i < 600; ++i) {
    XeHpgJobDesc job;
    job.batch = s.store_batch(20, 60, i);
    FenceRef f;
    CHECK(r.scheduler->submit(a, job, &f) == XeHpgStatus::Ok);
    many.push_back(f);
    if (i % 50 == 0) r.scheduler->process();
  }
  r.settle();
  bool all = true;
  for (auto& f : many) all &= f->signaled() && !f->failed();
  CHECK(all && s.value(60) == 599);
  CHECK(r.board.gpu.faults().empty());
}

// Priorities: with the engine held by a waiting job, the high-priority context's job goes first once everything is ready.
void test_priorities() {
  Rig r(kDg2);
  Space s(r.board, r.device->identity());
  uint32_t low = 0, normal = 0, high = 0;
  const size_t first = r.board.gpu.stats(0x1a000).batch_addresses.size();
  XeHpgContextDesc d = r.desc(s, EngineClass::Compute);
  d.priority = XeHpgPriority::Low;
  CHECK(r.scheduler->create_context(d, &low) == XeHpgStatus::Ok);
  d.priority = XeHpgPriority::Normal;
  CHECK(r.scheduler->create_context(d, &normal) == XeHpgStatus::Ok);
  d.priority = XeHpgPriority::High;
  CHECK(r.scheduler->create_context(d, &high) == XeHpgStatus::Ok);
  FenceRef gate = FenceRef::make(r.board.arena, r.board.arena, false);
  FenceRef waits[1] = {gate};
  FenceRef f[3];
  uint32_t ids[3] = {low, normal, high};
  for (uint32_t i = 0; i < 3; ++i) {
    XeHpgJobDesc job;
    job.batch = s.store_batch(i, 40 + i, 1);
    job.waits = ArrayView<const FenceRef>(waits);
    CHECK(r.scheduler->submit(ids[i], job, &f[i]) == XeHpgStatus::Ok);
  }
  r.settle();
  CHECK(!f[0]->signaled() && !f[1]->signaled() && !f[2]->signaled());
  (void)gate->signal();
  r.settle();
  CHECK(f[0]->signaled() && f[1]->signaled() && f[2]->signaled());
  const std::vector<uint64_t> order(r.board.gpu.stats(0x1a000).batch_addresses.begin() + first, r.board.gpu.stats(0x1a000).batch_addresses.end());
  CHECK(order.size() == 3 && order[0] == s.va(2) && order[1] == s.va(1) && order[2] == s.va(0));
  // set_priority moves a queued context.
  CHECK(r.scheduler->set_priority(low, XeHpgPriority::High) == XeHpgStatus::Ok);
  CHECK(r.scheduler->set_priority(low, static_cast<XeHpgPriority>(7)) == XeHpgStatus::BadArgument);
  CHECK(r.scheduler->set_priority(9999, XeHpgPriority::High) == XeHpgStatus::BadArgument);
}

// 15.4: a batch that jumps to itself; after the timeout the engine is reset, the context banned and its job failed; another context
// of the engine runs afterwards, and a timeslice lets a waiting context of the same priority in before the timeout.
void test_hang() {
  Rig r(kDg2);
  Space s(r.board, r.device->identity());
  uint32_t bad = 0, good = 0;
  CHECK(r.scheduler->create_context(r.desc(s, EngineClass::Render), &bad) == XeHpgStatus::Ok);
  CHECK(r.scheduler->create_context(r.desc(s, EngineClass::Render), &good) == XeHpgStatus::Ok);
  XeHpgJobDesc hang;
  hang.batch = s.hang_batch(0);
  FenceRef hf;
  CHECK(r.scheduler->submit(bad, hang, &hf) == XeHpgStatus::Ok);
  r.settle();
  CHECK(!hf->signaled());
  const size_t gdrst_before = r.board.primary_reset.gdrst_writes.size();
  // The good context waits behind it; its timeslice preempts the hung one (the model's hung engine never switches out by itself, so
  // the job of `good` only runs after the reset).
  XeHpgJobDesc ok;
  ok.batch = s.store_batch(1, 41, 0xabc);
  FenceRef gf;
  CHECK(r.scheduler->submit(good, ok, &gf) == XeHpgStatus::Ok);
  r.board.time.advance(kJobTimeoutUs + 1);
  r.settle();
  CHECK(r.scheduler->hangs() == 1);
  CHECK(r.board.primary_reset.gdrst_writes.size() > gdrst_before);
  CHECK(hf->signaled() && hf->failed());
  XeHpgContextState state;
  CHECK(r.scheduler->context_state(bad, &state) && state.banned && state.reset && state.jobs_in_flight == 0);
  FenceRef more;
  CHECK(r.scheduler->submit(bad, ok, &more) == XeHpgStatus::Busy);
  r.settle();
  CHECK(gf->signaled() && !gf->failed() && s.value(41) == 0xabc);
  CHECK(r.scheduler->context_state(good, &state) && !state.banned);
  // A hung context that is destroyed: the idle context replaces it, the memory goes back.
  uint32_t third = 0;
  CHECK(r.scheduler->create_context(r.desc(s, EngineClass::Copy), &third) == XeHpgStatus::Ok);
  FenceRef tf;
  CHECK(r.scheduler->submit(third, hang, &tf) == XeHpgStatus::Ok);
  r.settle();
  r.scheduler->destroy_context(third);
  r.settle();
  CHECK(tf->signaled() && tf->failed());
  CHECK(!r.scheduler->context_state(third, &state));
}

void test_bad_arguments() {
  Rig r(kDg2);
  Space s(r.board, r.device->identity());
  uint32_t id = 0;
  XeHpgContextDesc d = r.desc(s, EngineClass::Render);
  d.pml4 = 0;
  CHECK(r.scheduler->create_context(d, &id) == XeHpgStatus::BadArgument && id == 0);
  d = r.desc(s, EngineClass::Compute);
  d.instance = 3;   // one CCS exposed
  CHECK(r.scheduler->create_context(d, &id) == XeHpgStatus::BadArgument);
  d = r.desc(s, EngineClass::Other);
  CHECK(r.scheduler->create_context(d, &id) == XeHpgStatus::BadArgument);
  d = r.desc(s, EngineClass::Render, GtKind::Media);
  CHECK(r.scheduler->create_context(d, &id) == XeHpgStatus::BadArgument);
  CHECK(r.scheduler->create_context(r.desc(s, EngineClass::Render), &id) == XeHpgStatus::Ok);
  XeHpgJobDesc job;
  FenceRef f;
  job.batch = 0x1002;
  CHECK(r.scheduler->submit(id, job, &f) == XeHpgStatus::BadArgument);
  job.batch = 1ull << 48;
  CHECK(r.scheduler->submit(id, job, &f) == XeHpgStatus::BadArgument);
  job.batch = s.va(0);
  job.user_fence = true;
  job.user_fence_address = s.va(1) + 4;
  CHECK(r.scheduler->submit(id, job, &f) == XeHpgStatus::BadArgument);
  CHECK(r.scheduler->submit(id + 100, job, &f) == XeHpgStatus::BadArgument);
  // A user fence (10.4 step 10) after the batch.
  job.batch = s.store_batch(0, 40, 5);
  job.user_fence_address = s.va(41) + 8;
  job.user_fence_value = 0x55aa55aa12345678ull;
  CHECK(r.scheduler->submit(id, job, &f) == XeHpgStatus::Ok);
  r.settle();
  uint64_t uf = 0;
  memcpy(&uf, reinterpret_cast<uint8_t*>(s.page(41)) + 8, 8);
  CHECK(f->signaled() && uf == 0x55aa55aa12345678ull);
  // Before start() and after stop().
  r.scheduler->stop();
  CHECK(r.scheduler->create_context(r.desc(s, EngineClass::Render), &id) == XeHpgStatus::NotReady);
}

// The media GT of Meteor Lake: a video context runs on its VCS0.
void test_mtl_media() {
  Rig r(kMtl);
  Space s(r.board, r.device->identity());
  for (auto [c, gt] : {std::pair<EngineClass, GtKind>{EngineClass::Video, GtKind::Media}, {EngineClass::Render, GtKind::Primary},
                       {EngineClass::Copy, GtKind::Primary}}) {
    uint32_t id = 0;
    CHECK(r.scheduler->create_context(r.desc(s, c, gt), &id) == XeHpgStatus::Ok);
    XeHpgJobDesc job;
    job.batch = s.store_batch(0, 40, 0x77 + static_cast<uint32_t>(c));
    FenceRef f;
    CHECK(r.scheduler->submit(id, job, &f) == XeHpgStatus::Ok);
    r.settle();
    CHECK(f->signaled() && !f->failed() && s.value(40) == 0x77 + static_cast<uint32_t>(c));
  }
  CHECK(r.board.gpu.faults().empty());
}

// Allocation failure at every index of create_context: nothing is kept.
void test_allocation_failures() {
  Rig r(kDg2);
  Space s(r.board, r.device->identity());
  {
    // Once first: the containers' tables grow on first use and stay (not a leak).
    uint32_t id = 0;
    CHECK(r.scheduler->create_context(r.desc(s, EngineClass::Render), &id) == XeHpgStatus::Ok);
    r.scheduler->destroy_context(id);
  }
  bool succeeded = false;
  for (uint32_t n = 0; n < 64 && !succeeded; ++n) {
    const uint64_t heap = r.board.arena.live_heap_allocations(), dev = r.board.arena.live_device_allocations();
    r.board.arena.fail_after(n);
    uint32_t id = 0;
    const XeHpgStatus st = r.scheduler->create_context(r.desc(s, EngineClass::Render), &id);
    r.board.arena.clear_failures();
    if (st == XeHpgStatus::Ok) {
      succeeded = true;
      r.scheduler->destroy_context(id);
    } else {
      CHECK(st == XeHpgStatus::OutOfMemory && id == 0);
    }
    if (r.board.arena.live_heap_allocations() != heap || r.board.arena.live_device_allocations() != dev)
      printf("  (at %u: %s, heap %lu -> %lu, device %lu -> %lu)\n", n, xehpg_status_name(st), (unsigned long)heap,
             (unsigned long)r.board.arena.live_heap_allocations(), (unsigned long)dev, (unsigned long)r.board.arena.live_device_allocations());
    CHECK(r.board.arena.live_heap_allocations() == heap && r.board.arena.live_device_allocations() == dev);
  }
  CHECK(succeeded);
}

// Four threads submit to two contexts while the worker thread makes progress.
void test_threads() {
  Rig r(kDg2);
  Space s(r.board, r.device->identity());
  uint32_t ids[2] = {};
  CHECK(r.scheduler->create_context(r.desc(s, EngineClass::Render), &ids[0]) == XeHpgStatus::Ok);
  CHECK(r.scheduler->create_context(r.desc(s, EngineClass::Copy), &ids[1]) == XeHpgStatus::Ok);
  for (uint32_t t = 0; t < 4; ++t) (void)s.store_batch(t, 40 + t, t);
  CHECK(r.scheduler->start_worker());
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      std::vector<FenceRef> mine;
      for (int i = 0; i < 50; ++i) {
        XeHpgJobDesc job;
        job.batch = s.va(t);   // each thread's batch page holds the same store (set up before the threads start)
        FenceRef f;
        if (r.scheduler->submit(ids[t % 2], job, &f) != XeHpgStatus::Ok) ++failures;
        else mine.push_back(f);
      }
      for (auto& f : mine) {
        for (int spin = 0; spin < 20000 && !f->signaled(); ++spin) std::this_thread::sleep_for(std::chrono::microseconds(50));
        if (!f->signaled() || f->failed()) ++failures;
      }
    });
  }
  for (auto& t : threads) t.join();
  r.scheduler->stop_worker();
  CHECK(failures == 0);
  CHECK(r.scheduler->idle());
}

}  // namespace

int main() {
  test_jobs_on_every_engine();
  test_order_and_waits();
  test_priorities();
  test_hang();
  test_bad_arguments();
  test_mtl_media();
  test_allocation_failures();
  {
    // The threads' batches: a store each, prepared before they start.
    test_threads();
  }
  if (g_failed == 0) printf("IntelXeHpgSchedulerTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}

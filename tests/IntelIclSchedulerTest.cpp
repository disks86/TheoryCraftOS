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

// The unit's Gen11 scheduler (docs/Hardware/Intel/Gen11IceLake.md 10.4, 10.5, 10.8, 15.5) on the GT and engine models, with a small
// "hardware" in the test that runs what the engine model was loaded with: it writes each element's last sequence number into the
// context's status page (what the breadcrumb does) and reports idle-to-active, then completion. Covered: one context's requests
// merged into one element, two contexts in one load, in-order retirement, the queue limit and the refusals, ring space, waiting by
// polling with the virtual clock, the hang heartbeat with an engine reset and the guilty request failed while the rest is resubmitted
// with force restore, an engine reset that fails (the GT reset path and abandon_all()), threads queueing at once, and the 10.8
// scheduling: priority preemption, timeslicing between contexts of one priority (round robin, force restore on the way back), and
// the same without timeslicing.
#include <stdio.h>
#include <atomic>
#include <map>
#include <thread>
#include <vector>
#include "FakeIntelIclEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclScheduler.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using intel_mem::MemStatus;
using drivertest::FakeIntelIclEngines;

namespace {

constexpr uint32_t kBcs = 0x22000;

struct Ctx {
  explicit Ctx(const IclDevice& d) : words(2 * 1024, 0), context(d) {}
  std::vector<uint32_t> words;
  IntelIclContext context;
  uint32_t next_sequence = 1;
  uint32_t tail = 0;
};

struct Rig {
  explicit Rig(uint64_t timeslice_us = 0) : device(make()), gt(device.mem), engines(gt) {
    gt.fuses(0, 1, 0, 0, 0);
    IclFuses f;
    ok = read_fuses(gt.rig.uncore, &f) == MemStatus::Ok && decode_topology(device.platform(), f, &topology) == MemStatus::Ok;
    mcr = std::make_unique<intel_mem::IntelMemMcr>(gt.rig.uncore, steer_topology(topology, f));
    wa = std::make_unique<IntelIclWorkarounds>(gt.rig.uncore, *mcr, device, topology);
    page.assign(1024, 0);
    engines.add(kBcs, &page);
    IclEngineConfig c;
    c.engine = IclEngine::Bcs0;
    c.status_page = ArrayView<uint32_t>(page.data(), page.size());
    c.status_page_ggtt = 0x10000;
    c.clean_status_page = false;
    engine = std::make_unique<IntelIclEngine>(gt.rig.uncore, *wa, device, topology, c);
    reset = std::make_unique<IntelIclReset>(gt.rig.uncore, topology);
    ok = ok && engine->start(false) == MemStatus::Ok;
    IclSchedulerConfig sc;
    sc.request_timeout_us = 10'000;
    sc.poll_interval_us = 100;
    sc.timeslice_us = timeslice_us;
    scheduler = std::make_unique<IntelIclScheduler>(*engine, *reset, gt.rig.uncore, sc);
  }
  static IclDevice make() {
    IclDevice d;
    (void)identify(0x8086, 0x8A52, 7, &d);
    return d;
  }
  std::unique_ptr<Ctx> context(uint32_t index) {
    auto c = std::make_unique<Ctx>(device);
    IclContextSetup s;
    s.engine = IclEngine::Bcs0;
    s.image = ArrayView<uint32_t>(c->words.data(), c->words.size());
    s.image_ggtt = 0x100000 + 0x10000 * index;
    s.ring_ggtt = 0x400000 + 0x10000 * index;
    s.ring_size = 4096;
    s.pml4 = 0x8000;
    s.software_id = index + 1;
    if (c->context.create(s) != MemStatus::Ok) ok = false;
    by_ggtt[static_cast<uint32_t>(s.image_ggtt)] = c.get();
    return c;
  }
  // A request of `bytes` in the context's ring.
  MemStatus queue(Ctx& c, uint32_t bytes, uint64_t* fence) {
    const uint32_t tail = (c.tail + bytes) & 4095;
    const MemStatus st = scheduler->queue(c.context, tail, c.next_sequence, fence);
    if (st == MemStatus::Ok) {
      c.tail = tail;
      seq_at[{&c, tail}] = c.next_sequence;
      expected[&c] = c.next_sequence++;
    }
    return st;
  }
  // The hardware: runs every load it has not run yet, to the end.
  void run() {
    std::lock_guard<std::mutex> g(hw);
    while (handled < engines.loads(kBcs)) {
      const auto& all = engines.engine(kBcs).loads;
      const FakeIntelIclEngines::Load l = all[handled++];
      engines.promote_load(kBcs, l);
      for (uint64_t d : {l.element0, l.element1}) {
        if (d == 0) continue;
        Ctx* c = by_ggtt[static_cast<uint32_t>(d) & 0xFFFFF000u];
        // The breadcrumb of the last request before the element's RING_TAIL (register state dword 7) as the hardware samples it now.
        const uint32_t tail = __atomic_load_n(&c->words[1024 + 7], __ATOMIC_ACQUIRE);
        __atomic_store_n(&c->words[0x40], seq_at[{c, tail}], __ATOMIC_RELEASE);
        engines.complete(kBcs, d, d == l.element1 || l.element1 == 0);
      }
    }
  }

  IclDevice device;
  drivertest::FakeIntelIclGt gt;
  FakeIntelIclEngines engines;
  std::vector<uint32_t> page;
  IclTopology topology;
  std::unique_ptr<intel_mem::IntelMemMcr> mcr;
  std::unique_ptr<IntelIclWorkarounds> wa;
  std::unique_ptr<IntelIclEngine> engine;
  std::unique_ptr<IntelIclReset> reset;
  std::unique_ptr<IntelIclScheduler> scheduler;
  std::map<uint32_t, Ctx*> by_ggtt;
  std::map<Ctx*, uint32_t> expected;   // the sequence number the context's last queued request writes
  std::map<std::pair<Ctx*, uint32_t>, uint32_t> seq_at;   // the request ending at a tail
  std::mutex hw;
  size_t handled = 0;
  bool ok = true;
};

}  // namespace

static void test_one_context() {
  Rig r;
  CHECK(r.ok);
  auto a = r.context(0);
  uint64_t f1 = 0, f2 = 0, f3 = 0;
  CHECK(r.queue(*a, 0x40, &f1) == MemStatus::Ok && f1 == 1);
  CHECK(r.engines.loads(kBcs) == 1 && (r.engines.last_load(kBcs).element0 >> 37 & 0x7FF) == 1);
  // While the first is not acknowledged, more requests wait (10.4 last rule).
  CHECK(r.queue(*a, 0x40, &f2) == MemStatus::Ok && r.queue(*a, 0x40, &f3) == MemStatus::Ok);
  CHECK(r.engines.loads(kBcs) == 1);
  r.run();
  CHECK(r.scheduler->service() == MemStatus::Ok && a->context.timeline().finished(f1) && !a->context.timeline().finished(f2));
  CHECK(r.engines.loads(kBcs) == 2 && a->words[1024 + 7] == 0xC0);   // the other two in one element, with the newest tail
  r.run();
  CHECK(r.scheduler->service() == MemStatus::Ok);
  CHECK(a->context.timeline().finished(f3) && r.scheduler->outstanding() == 0);
  // A lite restore: the context is running when its next request arrives.
  uint64_t f4 = 0, f5 = 0;
  CHECK(r.queue(*a, 0x40, &f4) == MemStatus::Ok);
  r.engines.promote(kBcs);
  r.handled = r.engines.loads(kBcs);
  CHECK(r.scheduler->service() == MemStatus::Ok);
  CHECK(r.queue(*a, 0x40, &f5) == MemStatus::Ok && r.engines.loads(kBcs) == 4 && a->words[1024 + 7] == 0x140);
  CHECK((r.engines.last_load(kBcs).element0 & 4u) == 0 && r.engines.last_load(kBcs).element1 == 0);
  r.engines.report(kBcs, FakeIntelIclEngines::kPreempted | FakeIntelIclEngines::kLiteRestore,
                   static_cast<uint32_t>(r.engines.last_load(kBcs).element0 >> 32));
  __atomic_store_n(&a->words[0x40], 5u, __ATOMIC_RELEASE);
  r.engines.complete(kBcs, r.engines.last_load(kBcs).element0, true);
  r.handled = r.engines.loads(kBcs);
  CHECK(r.scheduler->service() == MemStatus::Ok && a->context.timeline().finished(f5) && r.scheduler->outstanding() == 0);
  CHECK(a->context.timeline().wait(f1, 0) == driver::FenceStatus::Done);
  CHECK(r.gt.regs().violations().empty());
}

static void test_two_contexts() {
  Rig r;
  auto a = r.context(0), b = r.context(1);
  uint64_t fa = 0, fb = 0;
  r.engines.engine(kBcs).loads.clear();
  CHECK(r.queue(*a, 0x80, &fa) == MemStatus::Ok);
  CHECK(r.queue(*b, 0x80, &fb) == MemStatus::Ok);   // waits: a's load is not acknowledged
  CHECK(r.engines.loads(kBcs) == 1);
  r.run();
  CHECK(r.scheduler->service() == MemStatus::Ok && a->context.timeline().finished(fa));
  CHECK(r.engines.loads(kBcs) == 2);   // b now
  r.run();
  CHECK(r.scheduler->service() == MemStatus::Ok && b->context.timeline().finished(fb));
  // Both queued while idle: one load with two elements.
  uint64_t g1 = 0, g2 = 0;
  CHECK(r.scheduler->outstanding() == 0);
  r.gt.regs().clear_log();
  {
    // Hold the hardware back: queue a, b with a's load pending is the case above; here the engine is idle and nothing pending, so the
    // first queue() submits a alone. Queue both under one pending window: b is merged when a is acknowledged and done.
    CHECK(r.queue(*a, 0x40, &g1) == MemStatus::Ok && r.queue(*b, 0x40, &g2) == MemStatus::Ok);
    r.run();
    CHECK(r.scheduler->service() == MemStatus::Ok);
    r.run();
    CHECK(r.scheduler->service() == MemStatus::Ok && b->context.timeline().finished(g2));
  }
  // a running alone, then b and a queued: a's new request goes out by lite restore at once, with b behind it in element 1 (no
  // timeslicing in this rig, so b may wait there).
  uint64_t h1 = 0, h2 = 0, h3 = 0;
  CHECK(r.queue(*a, 0x40, &h1) == MemStatus::Ok);
  r.engines.promote(kBcs);
  r.handled = r.engines.loads(kBcs);
  CHECK(r.scheduler->service() == MemStatus::Ok);
  const size_t before = r.engines.loads(kBcs);
  CHECK(r.queue(*b, 0x40, &h2) == MemStatus::Ok && r.engines.loads(kBcs) == before);   // b waits for a
  CHECK(r.queue(*a, 0x40, &h3) == MemStatus::Ok && r.engines.loads(kBcs) == before + 1);
  const auto pair = r.engines.last_load(kBcs);
  CHECK((pair.element0 >> 37 & 0x7FF) == 1 && (pair.element0 & 4u) == 0 && (pair.element1 >> 37 & 0x7FF) == 2);
  r.run();
  CHECK(r.scheduler->service() == MemStatus::Ok && a->context.timeline().finished(h1) && a->context.timeline().finished(h3));
  CHECK(b->context.timeline().finished(h2) && r.scheduler->outstanding() == 0);
}

static void test_refusals() {
  Rig r;
  auto a = r.context(0);
  uint64_t f = 0;
  CHECK(r.scheduler->queue(a->context, 0x40, 2, &f) == MemStatus::BadArgument);   // sequence must be 1
  CHECK(r.scheduler->queue(a->context, 0, 1, &f) == MemStatus::BadArgument);      // empty
  CHECK(r.scheduler->queue(a->context, 0x44, 1, &f) == MemStatus::BadArgument);   // unaligned
  CHECK(r.scheduler->queue(a->context, 4096, 1, &f) == MemStatus::BadArgument);
  Ctx other(r.device);
  std::vector<uint32_t> big(14 * 1024, 0);
  IntelIclContext render(r.device);
  IclContextSetup s;
  s.engine = IclEngine::Rcs0;
  s.image = ArrayView<uint32_t>(big.data(), big.size());
  s.image_ggtt = 0x900000;
  s.ring_ggtt = 0xA00000;
  s.ring_size = 4096;
  s.pml4 = 0x8000;
  s.software_id = 9;
  CHECK(render.create(s) == MemStatus::Ok);
  CHECK(r.scheduler->queue(render, 0x40, 1, &f) == MemStatus::BadArgument);   // another engine's context
  // Ring space: 4 KiB less 8 bytes in all.
  CHECK(r.scheduler->ring_free(a->context) == 4096 - 8);
  CHECK(r.queue(*a, 0x800, &f) == MemStatus::Ok && r.scheduler->ring_free(a->context) == 4096 - 8 - 0x800);
  CHECK(r.queue(*a, 0x800, &f) == MemStatus::BadArgument);   // would reach the outstanding request's head
  r.run();
  CHECK(r.scheduler->service() == MemStatus::Ok && r.scheduler->ring_free(a->context) == 4096 - 8);
  // The queue limit.
  Rig q;
  std::vector<std::unique_ptr<Ctx>> many;
  for (uint32_t i = 0; i < 8; ++i) many.push_back(q.context(i));
  uint32_t queued = 0;
  for (uint32_t i = 0; i < IntelIclScheduler::kQueue; ++i) queued += q.queue(*many[i % 8], 0x10, &f) == MemStatus::Ok;
  CHECK(queued == IntelIclScheduler::kQueue && q.queue(*many[0], 0x10, &f) == MemStatus::NoSpace);
}

static void test_wait_polling() {
  Rig r;
  auto a = r.context(0);
  uint64_t f = 0;
  CHECK(r.queue(*a, 0x40, &f) == MemStatus::Ok);
  r.gt.rig.time.at(500, [&] { r.run(); });   // the hardware finishes 500 us later
  CHECK(r.scheduler->wait(a->context, f, 100'000, ConstByteView()) == driver::FenceStatus::Done);
  uint64_t g = 0;
  CHECK(r.queue(*a, 0x40, &g) == MemStatus::Ok);
  CHECK(r.scheduler->wait(a->context, g, 300, ConstByteView()) == driver::FenceStatus::TimedOut);   // within the request timeout: not a hang
  r.run();
  CHECK(r.scheduler->wait(a->context, g, 1000, ConstByteView()) == driver::FenceStatus::Done);
}

static void test_hang_recovery() {
  Rig r;
  auto a = r.context(0), b = r.context(1);
  uint64_t f1 = 0, f2 = 0, f3 = 0;
  CHECK(r.queue(*a, 0x40, &f1) == MemStatus::Ok);
  r.engines.promote(kBcs);
  r.handled = r.engines.loads(kBcs);
  CHECK(r.scheduler->service() == MemStatus::Ok);
  CHECK(r.queue(*a, 0x40, &f2) == MemStatus::Ok);   // lite restore: a runs to 0x80
  r.engines.promote(kBcs);
  r.handled = r.engines.loads(kBcs);
  CHECK(r.queue(*b, 0x40, &f3) == MemStatus::Ok);
  CHECK(r.scheduler->service() == MemStatus::Ok);
  // ACTHD and INSTDONE stand still; a's first request never finishes.
  r.gt.regs().poke(kBcs + 0x74, 0x1234);
  IclHangResult result = IclHangResult::None;
  CHECK(r.scheduler->check_hang(ConstByteView(), &result) == MemStatus::Ok && result == IclHangResult::None);   // within its deadline
  // ACTHD moved: progress, even past the deadline.
  r.gt.rig.time.advance(20'000);
  r.gt.regs().poke(kBcs + 0x74, 0x1240);
  CHECK(r.scheduler->check_hang(ConstByteView(), &result) == MemStatus::Ok && result == IclHangResult::None);
  r.gt.rig.time.advance(1'000);
  r.engines.gdrst_written.clear();
  const size_t loads = r.engines.loads(kBcs);
  CHECK(r.scheduler->check_hang(ConstByteView(), &result) == MemStatus::Ok && result == IclHangResult::Recovered);
  CHECK(r.engines.gdrst_written.size() == 2 && r.engines.gdrst_written[0] == (1u << 2));
  CHECK(a->context.timeline().wait(f1, 0) == driver::FenceStatus::Failed && r.scheduler->recoveries() == 1);
  // a's ring restarts at the second request (0x40), and a goes out again with force restore, followed by b.
  CHECK(a->words[1024 + 5] == 0x40);
  CHECK(r.engines.loads(kBcs) == loads + 1);
  const auto again = r.engines.last_load(kBcs);
  CHECK((again.element0 & 4u) != 0 && (again.element0 >> 37 & 0x7FF) == 1 && (again.element1 >> 37 & 0x7FF) == 2);
  r.engines.reset_pointer(kBcs);
  r.handled = loads;
  r.run();
  CHECK(r.scheduler->service() == MemStatus::Ok);
  CHECK(a->context.timeline().wait(f2, 0) == driver::FenceStatus::Done && b->context.timeline().wait(f3, 0) == driver::FenceStatus::Done);
  CHECK(r.scheduler->outstanding() == 0);
}

static void test_gt_reset_path() {
  Rig r;
  auto a = r.context(0);
  uint64_t f1 = 0, f2 = 0;
  CHECK(r.queue(*a, 0x40, &f1) == MemStatus::Ok);
  r.engines.promote(kBcs);
  r.handled = r.engines.loads(kBcs);
  CHECK(r.scheduler->service() == MemStatus::Ok && r.queue(*a, 0x40, &f2) == MemStatus::Ok);
  r.engines.gdrst_stuck = 1u << 2;   // the engine reset does not complete
  r.gt.rig.time.advance(20'000);
  IclHangResult result = IclHangResult::None;
  CHECK(r.scheduler->check_hang(ConstByteView(), &result) == MemStatus::Ok && result == IclHangResult::Suspect);
  CHECK(r.scheduler->check_hang(ConstByteView(), &result) == MemStatus::Ok && result == IclHangResult::NeedsGtReset);
  CHECK(r.scheduler->wait(a->context, f1, 1000, ConstByteView()) == driver::FenceStatus::Failed);   // the caller must reset the GT
  r.scheduler->abandon_all();
  CHECK(a->context.timeline().wait(f1, 0) == driver::FenceStatus::Failed && a->context.timeline().wait(f2, 0) == driver::FenceStatus::Failed);
  CHECK(r.scheduler->outstanding() == 0);
}

// recover(): an engine error (14.3: the error interrupt) resets the engine at once, without waiting for the heartbeat; a reset that
// does not complete asks for the GT reset.
static void test_recover() {
  Rig r;
  auto a = r.context(0);
  uint64_t f1 = 0;
  CHECK(r.queue(*a, 0x40, &f1) == MemStatus::Ok);
  r.engines.promote(kBcs);
  r.handled = r.engines.loads(kBcs);
  IclHangResult result = IclHangResult::None;
  const size_t resets = r.engines.gdrst_written.size();
  CHECK(r.scheduler->recover(ConstByteView(), &result) == MemStatus::Ok && result == IclHangResult::Recovered);
  CHECK(r.engines.gdrst_written.size() > resets && (r.engines.gdrst_written.back() & (1u << 2)) != 0);   // the blitter's bit
  CHECK(a->context.timeline().wait(f1, 0) == driver::FenceStatus::Failed && r.scheduler->outstanding() == 0);
  // The engine reset does not complete.
  Rig g;
  auto b = g.context(0);
  uint64_t f2 = 0;
  CHECK(g.queue(*b, 0x40, &f2) == MemStatus::Ok);
  g.engines.promote(kBcs);
  g.handled = g.engines.loads(kBcs);
  g.engines.gdrst_stuck = 1u << 2;
  CHECK(g.scheduler->recover(ConstByteView(), &result) == MemStatus::Ok && result == IclHangResult::NeedsGtReset);
  g.scheduler->abandon_all();
  CHECK(b->context.timeline().wait(f2, 0) == driver::FenceStatus::Failed);
}

static void test_threads() {
  Rig r;
  constexpr uint32_t kThreads = 4, kEach = 40;
  std::vector<std::unique_ptr<Ctx>> contexts;
  for (uint32_t i = 0; i < kThreads; ++i) contexts.push_back(r.context(i));
  std::atomic<bool> stop{false};
  std::mutex queue_lock;   // Rig::queue's bookkeeping maps are the test's, not the unit's
  std::thread hardware([&] {
    while (!stop.load()) {
      r.run();
      (void)r.scheduler->service();
      std::this_thread::yield();
    }
  });
  std::vector<std::thread> users;
  std::atomic<uint32_t> done{0};
  for (uint32_t t = 0; t < kThreads; ++t) {
    users.emplace_back([&, t] {
      for (uint32_t i = 0; i < kEach; ++i) {
        uint64_t f = 0;
        for (;;) {
          MemStatus st;
          {
            std::lock_guard<std::mutex> g(queue_lock);
            std::lock_guard<std::mutex> h(r.hw);
            st = r.queue(*contexts[t], 0x20, &f);
          }
          if (st == MemStatus::Ok) break;
          std::this_thread::yield();   // the ring or the queue is full: wait for the hardware
        }
        if (contexts[t]->context.timeline().wait(f, 5'000'000) == driver::FenceStatus::Done) done.fetch_add(1);
      }
    });
  }
  for (auto& u : users) u.join();
  stop.store(true);
  hardware.join();
  CHECK(done.load() == kThreads * kEach && r.scheduler->outstanding() == 0);
}

static uint32_t id_of(uint64_t descriptor) { return static_cast<uint32_t>(descriptor >> 37) & 0x7FF; }

// 10.8: a context of a higher priority preempts the running one at once (busy-wait flag set, a load with it alone); the preempted one
// goes back to the hardware with force restore once the engine is free, and the two contexts' fences finish out of order.
static void test_priority_preemption() {
  Rig r(1'000);
  auto a = r.context(0), b = r.context(1);
  b->context.set_priority(5);
  uint64_t fa = 0, fb = 0;
  CHECK(r.queue(*a, 0x40, &fa) == MemStatus::Ok);
  r.engines.promote(kBcs);
  r.handled = r.engines.loads(kBcs);
  CHECK(r.scheduler->service() == MemStatus::Ok);
  const size_t loads = r.engines.loads(kBcs);
  CHECK(r.queue(*b, 0x40, &fb) == MemStatus::Ok);
  CHECK(r.engines.loads(kBcs) == loads + 1 && r.scheduler->priority_preemptions() == 1);
  const auto pre = r.engines.last_load(kBcs);
  CHECK(id_of(pre.element0) == 2 && pre.element1 == 0 && r.page[kPreemptDword] == 1);
  // The preemption is acknowledged; b runs and finishes before a.
  r.engines.preempted(kBcs);
  CHECK(r.scheduler->service() == MemStatus::Ok && r.page[kPreemptDword] == 0);
  __atomic_store_n(&b->words[0x40], 1u, __ATOMIC_RELEASE);
  r.engines.complete(kBcs, pre.element0, true);
  r.handled = r.engines.loads(kBcs);
  CHECK(r.scheduler->service() == MemStatus::Ok && b->context.timeline().finished(fb) && !a->context.timeline().finished(fa));
  // a again, its image reloaded (force restore) with the tail it had.
  CHECK(r.engines.loads(kBcs) == loads + 2);
  const auto back = r.engines.last_load(kBcs);
  CHECK(id_of(back.element0) == 1 && (back.element0 & 4u) != 0 && back.element1 == 0 && a->words[1024 + 7] == 0x40);
  r.run();
  CHECK(r.scheduler->service() == MemStatus::Ok && a->context.timeline().wait(fa, 0) == driver::FenceStatus::Done);
  CHECK(r.scheduler->outstanding() == 0 && r.scheduler->timeslices() == 0);
  // A context of a lower priority never preempts: it waits for the higher one to finish.
  uint64_t fa2 = 0, fb2 = 0;
  a->context.set_priority(-1);
  CHECK(r.queue(*b, 0x40, &fb2) == MemStatus::Ok && r.queue(*a, 0x40, &fa2) == MemStatus::Ok);
  r.engines.promote(kBcs);
  r.handled = r.engines.loads(kBcs);
  CHECK(r.scheduler->service() == MemStatus::Ok && r.scheduler->priority_preemptions() == 1);
  CHECK(id_of(r.engines.last_load(kBcs).element0) == 2 && r.engines.last_load(kBcs).element1 == 0);
  __atomic_store_n(&b->words[0x40], 2u, __ATOMIC_RELEASE);
  r.engines.complete(kBcs, r.engines.last_load(kBcs).element0, true);
  r.handled = r.engines.loads(kBcs);
  CHECK(r.scheduler->service() == MemStatus::Ok && b->context.timeline().finished(fb2) && !a->context.timeline().finished(fa2));
  CHECK(id_of(r.engines.last_load(kBcs).element0) == 1);
  r.run();
  CHECK(r.scheduler->service() == MemStatus::Ok && a->context.timeline().finished(fa2) && r.scheduler->outstanding() == 0);
  CHECK(r.gt.regs().violations().empty());
}

// Two contexts of one priority share the engine: an idle engine takes only the first (the second must stay where the slice can
// reach it); while it waits the slice is armed; when it runs out the running context is preempted for the other, round robin.
static void test_timeslice() {
  Rig r(1'000);
  auto a = r.context(0), b = r.context(1), c = r.context(2);
  uint64_t fa = 0, fb = 0, fc = 0;
  CHECK(r.queue(*a, 0x40, &fa) == MemStatus::Ok && r.queue(*b, 0x40, &fb) == MemStatus::Ok);
  CHECK(r.engines.loads(kBcs) == 1 && id_of(r.engines.last_load(kBcs).element0) == 1 && r.engines.last_load(kBcs).element1 == 0);
  r.engines.promote(kBcs);
  r.handled = r.engines.loads(kBcs);
  CHECK(r.scheduler->service() == MemStatus::Ok && r.engines.loads(kBcs) == 1);   // b waits: a has nothing new
  const uint64_t start = r.gt.rig.time.now_us();
  CHECK(r.scheduler->slice_deadline_us() == start + 1'000);
  r.gt.rig.time.advance(999);
  CHECK(r.scheduler->service() == MemStatus::Ok && r.scheduler->timeslices() == 0);
  r.gt.rig.time.advance(1);
  CHECK(r.queue(*c, 0x40, &fc) == MemStatus::Ok);   // a third one arrives as the slice runs out
  CHECK(r.scheduler->service() == MemStatus::Ok && r.scheduler->timeslices() == 1);
  auto load = r.engines.last_load(kBcs);
  CHECK(r.engines.loads(kBcs) == 2 && id_of(load.element0) == 2 && load.element1 == 0 && r.page[kPreemptDword] == 1);
  r.engines.preempted(kBcs);
  CHECK(r.scheduler->service() == MemStatus::Ok && r.page[kPreemptDword] == 0);
  // b runs; its slice: then c (it waited longest of those not run), then a (force restore).
  r.gt.rig.time.advance(1'000);
  CHECK(r.scheduler->service() == MemStatus::Ok && r.scheduler->timeslices() == 2);
  load = r.engines.last_load(kBcs);
  CHECK(id_of(load.element0) == 3 && load.element1 == 0);
  r.engines.preempted(kBcs);
  CHECK(r.scheduler->service() == MemStatus::Ok);
  r.gt.rig.time.advance(1'000);
  CHECK(r.scheduler->service() == MemStatus::Ok && r.scheduler->timeslices() == 3);
  load = r.engines.last_load(kBcs);
  CHECK(id_of(load.element0) == 1 && (load.element0 & 4u) != 0);
  r.engines.preempted(kBcs);
  CHECK(r.scheduler->service() == MemStatus::Ok);
  // a finishes in its slice; b (force restore) and c follow, each alone.
  __atomic_store_n(&a->words[0x40], 1u, __ATOMIC_RELEASE);
  r.engines.complete(kBcs, load.element0, true);
  r.handled = r.engines.loads(kBcs);
  CHECK(r.scheduler->service() == MemStatus::Ok && a->context.timeline().finished(fa) && !b->context.timeline().finished(fb));
  load = r.engines.last_load(kBcs);
  CHECK(id_of(load.element0) == 2 && (load.element0 & 4u) != 0 && load.element1 == 0);
  r.run();
  CHECK(r.scheduler->service() == MemStatus::Ok && b->context.timeline().finished(fb));
  r.run();
  CHECK(r.scheduler->service() == MemStatus::Ok && c->context.timeline().finished(fc) && r.scheduler->outstanding() == 0);
  CHECK(r.scheduler->slice_deadline_us() == 0 && r.scheduler->priority_preemptions() == 0);
  // One context alone never gets a slice.
  uint64_t f = 0;
  CHECK(r.queue(*a, 0x40, &f) == MemStatus::Ok);
  r.engines.promote(kBcs);
  r.handled = r.engines.loads(kBcs);
  r.gt.rig.time.advance(5'000);
  CHECK(r.scheduler->service() == MemStatus::Ok && r.scheduler->timeslices() == 3 && r.scheduler->slice_deadline_us() == 0);
  __atomic_store_n(&a->words[0x40], 2u, __ATOMIC_RELEASE);
  r.engines.complete(kBcs, r.engines.last_load(kBcs).element0, true);
  CHECK(r.scheduler->service() == MemStatus::Ok && a->context.timeline().finished(f));
  CHECK(r.gt.regs().violations().empty());
}

// Without timeslicing (0) contexts of one priority run to completion in turn, two to a load.
static void test_no_timeslice() {
  Rig r(0);
  auto a = r.context(0), b = r.context(1);
  uint64_t fa = 0, fb = 0;
  CHECK(r.queue(*a, 0x40, &fa) == MemStatus::Ok);
  r.engines.promote(kBcs);
  r.handled = r.engines.loads(kBcs);
  CHECK(r.scheduler->service() == MemStatus::Ok && r.queue(*b, 0x40, &fb) == MemStatus::Ok);
  r.gt.rig.time.advance(50'000 / 10);
  CHECK(r.scheduler->service() == MemStatus::Ok && r.scheduler->timeslices() == 0 && r.engines.loads(kBcs) == 1);
  __atomic_store_n(&a->words[0x40], 1u, __ATOMIC_RELEASE);
  r.engines.complete(kBcs, r.engines.last_load(kBcs).element0, true);
  CHECK(r.scheduler->service() == MemStatus::Ok && a->context.timeline().finished(fa) && r.engines.loads(kBcs) == 2);
  r.handled = 1;
  r.run();
  CHECK(r.scheduler->service() == MemStatus::Ok && b->context.timeline().finished(fb) && r.scheduler->outstanding() == 0);
}

int main() {
  test_one_context();
  test_two_contexts();
  test_refusals();
  test_wait_polling();
  test_hang_recovery();
  test_gt_reset_path();
  test_recover();
  test_threads();
  test_priority_preemption();
  test_timeslice();
  test_no_timeslice();
  if (g_failed) {
    printf("IntelIclSchedulerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclSchedulerTest: all passed\n");
  return 0;
}

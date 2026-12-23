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

// The per-engine scheduler of docs/Hardware/Intel/Gen8Broadwell.md 10.3, 10.4 and 10.9 on the GT register model: the ELSP write order and
// descriptors (tags, force restore on the first submission only), the RING_TAIL slot written before ELSP, "no submission while one is
// pending", no preemption (a running context only gets a lite restore with new work), the CSB events (idle to active, lite-restore
// preemption, element switch, active to idle) driving tag release and retirement by sequence number, wrap-safe fences, a full ring and a
// full request table (Busy, then progress after completion), refused requests leaving the ring alone, a well that never wakes. A threaded test has
// two submitting threads and a GPU thread that answers every ELSP pair with CSB events and timeline writes and runs the interrupt work.
#include <stdio.h>
#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeIntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8ContextImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Scheduler.hpp"

using namespace hardware::intel_gen8;
using namespace hardware::intel_mem;
using drivertest::IntelGen8Rig;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kElsp = 0x2230;
constexpr uint32_t kSeqnoDword = 0x40;
constexpr uint32_t kHwsp = 0x10000;

// One context of the test: its ring, its image and its timeline page.
struct TestContext {
  TestContext(IntelGen8Rig& rig, uint32_t index, uint32_t ring_bytes)
      : ring_memory(ring_bytes / 4, 0), timeline(1024, 0), image_writer(rig.info, rig.device) {
    const uint64_t image_ggtt = 0x100000 + uint64_t{index} * 0x40000;
    ring_ggtt = 0x800000 + uint64_t{index} * 0x200000;
    uint32_t bytes = 0;
    ok = IntelGen8ContextImage::image_bytes(rig.device, Gen8Engine::Rcs, &bytes) == MemStatus::Ok;
    image.assign(bytes / 4, 0);
    Gen8ContextParams p;
    p.engine = Gen8Engine::Rcs;
    p.image_ggtt = image_ggtt;
    p.ring_ggtt = ring_ggtt;
    p.ring_size = ring_bytes;
    p.pml4 = 0x5000000 + uint64_t{index} * 0x1000;
    ok = ok && image_writer.create(p, ArrayView<uint32_t>(image.data(), image.size())) == MemStatus::Ok;
    ok = ok && ring.init(ArrayView<uint32_t>(ring_memory.data(), ring_memory.size()), ring_ggtt, rig.device, false) == MemStatus::Ok;
    Gen8SchedContextConfig c;
    c.ring = &ring;
    c.image = &image_writer.logical();
    c.lrca = image_ggtt;
    c.timeline = ArrayView<uint32_t>(timeline.data(), timeline.size());
    c.seqno_dword = kSeqnoDword;
    c.seqno_ggtt = static_cast<uint32_t>(0x40000000 + index * 0x1000 + kSeqnoDword * 4);
    sched = std::make_unique<Gen8SchedContext>(c);
    lrca = image_ggtt;
  }
  // RING_TAIL's value in the image (the dword after the register address 0x2030 in the register state).
  uint32_t image_tail() const {
    ArrayView<uint32_t> s = image_writer.logical().register_state();
    for (uint32_t i = 0; i + 1 < s.size(); ++i)
      if (s[i] == 0x2030) return __atomic_load_n(&s[i + 1], __ATOMIC_ACQUIRE);
    return 0xFFFFFFFFu;
  }
  void complete(uint32_t seqno) { __atomic_store_n(&timeline[kSeqnoDword], seqno, __ATOMIC_RELEASE); }

  bool ok = false;
  uint64_t ring_ggtt = 0, lrca = 0;
  std::vector<uint32_t> ring_memory;
  std::vector<uint32_t> timeline;
  std::vector<uint32_t> image;
  IntelGen8ContextImage image_writer;
  IntelMemRing ring;
  std::unique_ptr<Gen8SchedContext> sched;
};

// The engine with its status page and the CSB writer of the GPU's side.
struct Engine {
  explicit Engine(IntelGen8Rig& r)
      : rig(r), page(1024, 0), execlists(rig.uncore, gen8_execlist_config(Gen8Engine::Rcs, ArrayView<uint32_t>(page.data(), page.size()), kHwsp)) {
    Gen8EngineEnable e;
    ok = gen8_enable_execlists(execlists, rig.uncore, Gen8Engine::Rcs, &e) == MemStatus::Ok;
  }
  // The hardware writes the next CSB entry and moves the write pointer (status-page copy, dword 0x1f as Linux reads it).
  void csb(uint32_t low, uint32_t high) {
    write = (write + 1) % 6;
    __atomic_store_n(&page[0x10 + 2 * write], low, __ATOMIC_RELAXED);
    __atomic_store_n(&page[0x11 + 2 * write], high, __ATOMIC_RELAXED);
    __atomic_store_n(&page[0x1f], write, __ATOMIC_RELEASE);
  }
  std::vector<uint64_t> elsp() const { return rig.gt.regs.writes_to(kElsp); }

  IntelGen8Rig& rig;
  std::vector<uint32_t> page;
  IntelMemExeclistEngine execlists;
  uint32_t write = 5;
  bool ok = false;
};

constexpr uint32_t kIdleToActive = 1u << 0, kPreempted = 1u << 1, kElementSwitch = 1u << 2, kActiveToIdle = 1u << 3, kComplete = 1u << 4;
constexpr uint32_t kLiteRestore = 1u << 15;
// Descriptor low dword bits: valid, force restore, mode 3 (4-level), coherent, privileged.
constexpr uint32_t kDescBase = 0x1u | (3u << 3) | (1u << 5) | (1u << 8);
constexpr uint32_t kForceRestore = 1u << 2;

void test_flow() {
  IntelGen8Rig rig(0x1616);
  Engine eng(rig);
  CHECK(eng.ok);
  TestContext a(rig, 0, 32 * 1024), b(rig, 1, 32 * 1024);
  CHECK(a.ok && b.ok);
  IntelGen8Scheduler s(eng.execlists, rig.info, rig.device, Gen8Engine::Rcs, kHwsp);

  // 1. A's first request goes out at once: element 1 empty, element 0 A with tag 0 (ID 0x20) and force restore (fresh image).
  Gen8Fence fa1, fa2, fb1;
  CHECK(s.submit(*a.sched, {0x100000, true}, &fa1) == MemStatus::Ok);
  CHECK(fa1.context == a.sched.get() && fa1.seqno == 1);
  std::vector<uint64_t> e = eng.elsp();
  CHECK(e.size() == 4 && e[0] == 0 && e[1] == 0 && e[2] == 0x20 && e[3] == (static_cast<uint32_t>(a.lrca) | kDescBase | kForceRestore));
  // The tail was written to the image before ELSP: the request's tail, 8 bytes (the two padding dwords) before the ring's.
  CHECK(a.image_tail() == a.ring.tail() - 8);
  CHECK(s.queued_requests() == 1 && s.unsubmitted_requests() == 0 && s.tags_in_use() == 1);

  // 2. B while A's pair is not acknowledged: queued, nothing written.
  CHECK(s.submit(*b.sched, {0x200000, true}, &fb1) == MemStatus::Ok);
  CHECK(eng.elsp().size() == 4 && s.unsubmitted_requests() == 1);

  // 3. Idle to active: A runs. A has no new work and Gen8 does not preempt: B waits.
  eng.csb(kIdleToActive, 0);
  CHECK(s.process_interrupt() == MemStatus::Ok);
  CHECK(eng.elsp().size() == 4 && s.unsubmitted_requests() == 1);

  // 4. New work for A: a lite restore of A (same ID, no force restore, a larger tail) with B in element 1 (tag 1, forced: fresh).
  const uint32_t tail_before = a.image_tail();
  CHECK(s.submit(*a.sched, {0x100100, true}, &fa2) == MemStatus::Ok && fa2.seqno == 2);
  e = eng.elsp();
  CHECK(e.size() == 8);
  CHECK(e[4] == 0x40 && e[5] == (static_cast<uint32_t>(b.lrca) | kDescBase | kForceRestore));
  CHECK(e[6] == 0x20 && e[7] == (static_cast<uint32_t>(a.lrca) | kDescBase));
  CHECK(a.image_tail() > tail_before && a.image_tail() == a.ring.tail() - 8);
  CHECK(s.unsubmitted_requests() == 0 && s.tags_in_use() == 2);
  CHECK(!IntelGen8Scheduler::fence_signalled(fa1));

  // 5. The pair is taken (preempted, lite restore), A completes both requests, element switch to B.
  a.complete(2);
  eng.csb(kPreempted | kLiteRestore, 0x20);
  eng.csb(kElementSwitch | kComplete, 0x20);
  CHECK(s.process_interrupt() == MemStatus::Ok);
  CHECK(IntelGen8Scheduler::fence_signalled(fa1) && IntelGen8Scheduler::fence_signalled(fa2) && !IntelGen8Scheduler::fence_signalled(fb1));
  CHECK(s.queued_requests() == 1 && s.tags_in_use() == 1);   // A's tag returned, B's held
  CHECK(a.ring.head() == a.ring.tail() - 8);                 // HEAD moved to A's last tail
  CHECK(eng.elsp().size() == 8);

  // 6. B completes, the engine goes idle: everything retired, every tag back.
  b.complete(1);
  eng.csb(kActiveToIdle | kComplete, 0x40);
  CHECK(s.process_interrupt() == MemStatus::Ok);
  CHECK(IntelGen8Scheduler::fence_signalled(fb1) && s.queued_requests() == 0 && s.tags_in_use() == 0);

  // 7. A again: a new tag (0 again, the lowest free); not forced (the image was not changed by the CPU since).
  Gen8Fence fa3;
  CHECK(s.submit(*a.sched, {0x100200, true}, &fa3) == MemStatus::Ok && fa3.seqno == 3);
  e = eng.elsp();
  CHECK(e.size() == 12 && e[10] == 0x20 && e[11] == (static_cast<uint32_t>(a.lrca) | kDescBase));
  // After the CPU changed the image, the next submission forces a restore.
  eng.csb(kIdleToActive, 0);
  a.complete(3);
  eng.csb(kActiveToIdle | kComplete, 0x20);
  CHECK(s.process_interrupt() == MemStatus::Ok && s.queued_requests() == 0 && s.tags_in_use() == 0);
  a.sched->mark_image_modified();
  CHECK(s.submit(*a.sched, {0x100300, true}, nullptr) == MemStatus::Ok);
  e = eng.elsp();
  CHECK(e.size() == 16 && e[15] == (static_cast<uint32_t>(a.lrca) | kDescBase | kForceRestore));
}

void test_fences_wrap() {
  IntelGen8Rig rig(0x1616);
  TestContext a(rig, 0, 4096);
  a.complete(0xfffffffeu);
  CHECK(IntelGen8Scheduler::fence_signalled({a.sched.get(), 0xfffffffeu}));
  CHECK(!IntelGen8Scheduler::fence_signalled({a.sched.get(), 0xffffffffu}));
  CHECK(!IntelGen8Scheduler::fence_signalled({a.sched.get(), 1}));
  a.complete(1);   // wrapped
  CHECK(IntelGen8Scheduler::fence_signalled({a.sched.get(), 0xffffffffu}) && IntelGen8Scheduler::fence_signalled({a.sched.get(), 0}));
  CHECK(!IntelGen8Scheduler::fence_signalled({a.sched.get(), 2}));
  CHECK(!IntelGen8Scheduler::fence_signalled({nullptr, 0}));
}

void test_full_ring_and_table() {
  IntelGen8Rig rig(0x1616);
  Engine eng(rig);
  TestContext a(rig, 0, 4096);
  IntelGen8Scheduler s(eng.execlists, rig.info, rig.device, Gen8Engine::Rcs, kHwsp);
  uint32_t accepted = 0;
  MemStatus st = MemStatus::Ok;
  while ((st = s.submit(*a.sched, {0x100000, true}, nullptr)) == MemStatus::Ok) ++accepted;
  CHECK(st == MemStatus::Busy);
  // A 4 KiB ring with the 64-byte gap holds fewer than 4096 / 4 dwords of requests.
  const uint32_t per = IntelGen8Requests::request_dwords(Gen8RequestParams{}) * 4;
  CHECK(accepted >= 1 && accepted * per <= 4096 - 64);
  CHECK(s.unsubmitted_requests() == accepted - 1);   // the first went out; the rest wait for its acknowledgement
  // Completing does not help unsent requests; the acknowledgement lets the rest go as a lite restore, then they retire.
  a.complete(accepted);
  CHECK(s.submit(*a.sched, {0x100000, true}, nullptr) == MemStatus::Busy);
  eng.csb(kIdleToActive, 0);
  CHECK(s.process_interrupt() == MemStatus::Ok);
  CHECK(s.unsubmitted_requests() == 0 && eng.elsp().size() == 8);
  eng.csb(kPreempted | kLiteRestore, 0x20);
  eng.csb(kActiveToIdle | kComplete, 0x20);
  CHECK(s.process_interrupt() == MemStatus::Ok && s.queued_requests() == 0);
  CHECK(s.submit(*a.sched, {0x100000, true}, nullptr) == MemStatus::Ok);

  // The request table: 128 entries.
  IntelGen8Rig rig2(0x1616);
  Engine eng2(rig2);
  TestContext big(rig2, 0, 2u << 20);
  IntelGen8Scheduler s2(eng2.execlists, rig2.info, rig2.device, Gen8Engine::Rcs, kHwsp);
  uint32_t n = 0;
  while (s2.submit(*big.sched, {0x100000, true}, nullptr) == MemStatus::Ok) ++n;
  CHECK(n == IntelGen8Scheduler::kMaxRequests && s2.queued_requests() == n);
}

void test_refusals() {
  IntelGen8Rig rig(0x1616);
  Engine eng(rig);
  TestContext a(rig, 0, 32 * 1024);
  IntelGen8Scheduler s(eng.execlists, rig.info, rig.device, Gen8Engine::Rcs, kHwsp);
  // A misaligned batch: refused by the request framing; the ring is left as it was.
  const uint32_t tail = a.ring.tail();
  CHECK(s.submit(*a.sched, {0x100002, true}, nullptr) == MemStatus::BadArgument);
  CHECK(a.ring.tail() == tail && !a.ring.reserving() && s.queued_requests() == 0 && eng.elsp().empty());
  // A context without a ring.
  Gen8SchedContextConfig c;
  Gen8SchedContext none(c);
  CHECK(s.submit(none, {0x100000, true}, nullptr) == MemStatus::BadArgument);
  // The render well never wakes: the request is queued but not sent, no tag stays taken; it goes out once the well answers.
  rig.time.advance(1'000'000);   // past the forcewake hold: the well goes to sleep
  rig.fw.release_idle();
  rig.gt.wells_answer = false;
  Gen8Fence f;
  const MemStatus dead = s.submit(*a.sched, {0x100000, true}, &f);
  CHECK(dead != MemStatus::Ok && dead != MemStatus::BadArgument);
  CHECK(s.queued_requests() == 1 && s.unsubmitted_requests() == 1 && s.tags_in_use() == 0);
  rig.gt.wells_answer = true;
  CHECK(s.kick() == MemStatus::Ok && s.unsubmitted_requests() == 0 && s.tags_in_use() == 1);
  const std::vector<uint64_t> e = eng.elsp();
  CHECK(!e.empty() && (e.back() & kForceRestore) != 0);   // still the first real submission of a fresh image
  // forget_all (an engine reset): requests dropped, tags back, the next submission forced.
  s.forget_all();
  CHECK(s.queued_requests() == 0 && s.tags_in_use() == 0 && !a.sched->on_hardware());
}

// ---------------------------------------------------------------- threads
// The GPU's side: every complete ELSP pair is answered in order. The timeline of each element is set to the sequence number of the
// request whose tail the image holds, then the CSB gets the promotion, the element switch and the idle event, and the interrupt work runs.
struct FakeGpu {
  explicit FakeGpu(Engine& e) : eng(e) {
    eng.rig.gt.regs.define(kElsp).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(m);
      partial.push_back(static_cast<uint32_t>(v));
      if (partial.size() == 4) {
        pairs.push_back({partial[3], partial[1]});   // element 0 low, element 1 low (LRCA in bits 31:12)
        partial.clear();
      }
    });
  }
  struct Pair {
    uint32_t e0, e1;
  };
  bool pop(Pair* p) {
    std::lock_guard<std::mutex> g(m);
    if (pairs.empty()) return false;
    *p = pairs.front();
    pairs.pop_front();
    return true;
  }
  Engine& eng;
  std::mutex m;
  std::vector<uint32_t> partial;
  std::deque<Pair> pairs;
};

struct ThreadContext {
  TestContext* ctx;
  std::mutex m;
  std::map<uint32_t, uint32_t> seqno_of_tail;   // filled by the submitter after each submit
};

void test_threads() {
  IntelGen8Rig rig(0x1616);
  Engine eng(rig);
  FakeGpu gpu(eng);
  TestContext a(rig, 0, 64 * 1024), b(rig, 1, 64 * 1024);
  IntelGen8Scheduler s(eng.execlists, rig.info, rig.device, Gen8Engine::Rcs, kHwsp);
  ThreadContext tc[2] = {{&a, {}, {}}, {&b, {}, {}}};
  constexpr uint32_t kPerThread = 150;
  std::atomic<uint32_t> finished{0};
  std::atomic<bool> stuck{false};

  auto submitter = [&](ThreadContext& t) {
    for (uint32_t i = 0; i < kPerThread; ++i) {
      Gen8Fence f;
      MemStatus st;
      uint32_t spins = 0;
      while ((st = s.submit(*t.ctx->sched, {0x100000 + i * 0x40, true}, &f)) == MemStatus::Busy) {
        std::this_thread::yield();
        if (++spins > 50'000'000) {
          stuck = true;
          return;
        }
      }
      if (st != MemStatus::Ok) {
        stuck = true;
        return;
      }
      std::lock_guard<std::mutex> g(t.m);
      t.seqno_of_tail[t.ctx->ring.tail() - 8] = f.seqno;   // not exact under a race with the other thread? no: one thread per ring
    }
    ++finished;
  };

  auto element = [&](uint32_t low) -> ThreadContext* {
    for (ThreadContext& t : tc)
      if ((low & 0xfffff000u) == static_cast<uint32_t>(t.ctx->lrca)) return &t;
    return nullptr;
  };
  auto finish = [&](ThreadContext* t) {
    const uint32_t tail = t->ctx->image_tail();
    for (uint32_t spins = 0; spins < 50'000'000; ++spins) {
      {
        std::lock_guard<std::mutex> g(t->m);
        auto it = t->seqno_of_tail.find(tail);
        if (it != t->seqno_of_tail.end()) {
          t->ctx->complete(it->second);
          return true;
        }
      }
      std::this_thread::yield();
    }
    return false;
  };

  std::thread gpu_thread([&] {
    uint32_t idle_spins = 0;
    while (!stuck) {
      FakeGpu::Pair p;
      if (!gpu.pop(&p)) {
        if (finished == 2 && s.queued_requests() == 0) return;
        if (++idle_spins > 50'000'000) {
          stuck = true;
          return;
        }
        // Requests may be left unsent only while a pair is pending; nothing pending here, so kick as the interrupt work would.
        if (s.kick() != MemStatus::Ok) stuck = true;
        std::this_thread::yield();
        continue;
      }
      idle_spins = 0;
      ThreadContext* e0 = element(p.e0);
      ThreadContext* e1 = p.e1 != 0 ? element(p.e1) : nullptr;
      if (e0 == nullptr || (p.e1 != 0 && e1 == nullptr) || !finish(e0) || (e1 != nullptr && !finish(e1))) {
        stuck = true;
        return;
      }
      eng.csb(kIdleToActive, 0);
      if (e1 != nullptr) eng.csb(kElementSwitch | kComplete, 0);
      eng.csb(kActiveToIdle | kComplete, 0);
      if (s.process_interrupt() != MemStatus::Ok) {
        stuck = true;
        return;
      }
    }
  });
  std::thread t0(submitter, std::ref(tc[0]));
  std::thread t1(submitter, std::ref(tc[1]));
  t0.join();
  t1.join();
  gpu_thread.join();
  CHECK(!stuck);
  CHECK(s.queued_requests() == 0 && s.tags_in_use() == 0);
  CHECK(a.sched->completed_seqno() == kPerThread && b.sched->completed_seqno() == kPerThread);
  CHECK(eng.execlists.unexpected_waits() == 0);
}

}  // namespace

int main() {
  test_flow();
  test_fences_wrap();
  test_full_ring_and_table();
  test_refusals();
  test_threads();
  if (g_failed) {
    printf("IntelGen8SchedulerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8SchedulerTest: all passed\n");
  return 0;
}

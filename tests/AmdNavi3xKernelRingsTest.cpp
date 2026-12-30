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

// Host test of the kernel ring schedulers (AmdNavi3xKernelRings, Navi3x.md 10.5 to 10.7, 14.4, 15.4): jobs on a gfx, a compute and an
// SDMA ring run by engine models, the job words (context switch on the first job only, the IBs, the fence with its interrupt), the
// fence timelines through the interrupt router, the refusals, a full set of fence slots, a hung engine named by hung() / guilty(),
// force_completion() failing the waiters, stop and restart, and four threads submitting and waiting on one ring.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdNavi3xCp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xKernelRings.hpp"
#include "RegisterModel.hpp"
#include "DmaArena.hpp"

using namespace hardware::amd_navi3x;
using drivertest::FakeAmdNavi3xCp;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace amd_core = hardware::amd_core;
using amd_core::pm4::type3_header;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBytes = 0x100000;
constexpr uint64_t kWbGpu = 0x0000800000100000ull, kIbGpu = 0x0000800000400000ull, kRingGpu = 0x0000800000200000ull;

amd_core::RingConfig ring_config(amd_core::RingType type, uint32_t doorbell) {
  amd_core::RingConfig c;
  c.type = type;
  c.wptr_64 = true;
  c.use_doorbell = true;
  c.doorbell_slot = doorbell;
  c.doorbell_64 = true;
  return c;
}

// An SDMA 6 kernel queue for these tests: NOP, INDIRECT (counted, not followed), FENCE into the write-back page, TRAP (counted).
class SdmaModel {
 public:
  SdmaModel(RegisterModel& doorbells, uint32_t slot, ArrayView<uint32_t> ring, std::vector<uint32_t>& wb) : ring_(ring), wb_(wb) {
    doorbells.define(uint64_t{slot} * 4).width(8).on_write([this](uint64_t value) { run(value >> 2); });
  }
  bool stalled = false;
  uint32_t indirects = 0, fences = 0, traps = 0, unknown = 0;
  uint64_t last_ib = 0;

 private:
  uint32_t at(uint64_t i) const { return ring_[i & (ring_.size() - 1)]; }
  void run(uint64_t wptr) {
    if (stalled) return;
    while (rptr_ < wptr) {
      const uint32_t header = at(rptr_);
      switch (header & 0xFF) {
        case 0: rptr_ += 1 + ((header >> 16) & 0x3FFF); break;
        case 4: ++indirects; last_ib = at(rptr_ + 1) | uint64_t{at(rptr_ + 2)} << 32; rptr_ += 6; break;
        case 5: {
          ++fences;
          const uint64_t address = at(rptr_ + 1) | uint64_t{at(rptr_ + 2)} << 32;
          if (address >= kWbGpu && (address - kWbGpu) / 4 < wb_.size()) __atomic_store_n(&wb_[(address - kWbGpu) / 4], at(rptr_ + 3), __ATOMIC_RELEASE);
          rptr_ += 4;
          break;
        }
        case 6: ++traps; rptr_ += 2; break;
        default: ++unknown; rptr_ = wptr; break;
      }
    }
  }
  ArrayView<uint32_t> ring_;
  std::vector<uint32_t>& wb_;
  uint64_t rptr_ = 0;
};

struct Rig {
  RegisterModel mmio{"gc", kBarBytes};
  RegisterModel doorbells{"doorbells", 0x2000};
  FakeDriverTime time;
  std::vector<uint32_t> wb_words = std::vector<uint32_t>(amd_core::AmdCoreWriteback::kWords, 0);
  std::vector<uint32_t> ib_words = std::vector<uint32_t>(1024, 0);
  std::vector<uint32_t> gfx_words = std::vector<uint32_t>(2048, 0), compute_words = std::vector<uint32_t>(2048, 0),
                        sdma_words = std::vector<uint32_t>(2048, 0);
  amd_core::AmdCoreMmio core{mmio, time};
  amd_core::AmdCoreWriteback wb{ArrayView<uint32_t>(wb_words.data(), wb_words.size()), kWbGpu};
  amd_core::AmdCoreRing gfx{ring_config(amd_core::RingType::kGfx, 0x10), ArrayView<uint32_t>(gfx_words.data(), gfx_words.size()), kRingGpu, wb,
                            core, &doorbells};
  amd_core::AmdCoreRing compute{ring_config(amd_core::RingType::kCompute, 0x20),
                                ArrayView<uint32_t>(compute_words.data(), compute_words.size()), kRingGpu + 0x10000, wb, core, &doorbells};
  amd_core::AmdCoreRing sdma{ring_config(amd_core::RingType::kSdma, 0x30), ArrayView<uint32_t>(sdma_words.data(), sdma_words.size()),
                             kRingGpu + 0x20000, wb, core, &doorbells};
  FakeAmdNavi3xCp gfx_cp{mmio, doorbells, 0x10, ArrayView<uint32_t>(gfx_words.data(), gfx_words.size()), wb_words, kWbGpu, ib_words, kIbGpu};
  FakeAmdNavi3xCp compute_cp{mmio, doorbells, 0x20, ArrayView<uint32_t>(compute_words.data(), compute_words.size()), wb_words, kWbGpu,
                             ib_words, kIbGpu};
  SdmaModel sdma_engine{doorbells, 0x30, ArrayView<uint32_t>(sdma_words.data(), sdma_words.size()), wb_words};
  AmdNavi3xGc gc{mmio, reg::GcHeader::Gc1100};
  Rig() {
    CHECK(gfx.init() == amd_core::RingError::kNone && compute.init() == amd_core::RingError::kNone && sdma.init() == amd_core::RingError::kNone);
    gfx.set_ready(true);
    compute.set_ready(true);
    sdma.set_ready(true);
    gfx_cp.set_rptr_slot(gfx.rptr_slot());
    compute_cp.set_rptr_slot(compute.rptr_slot());
  }
};

KernelQueueSlot slot(amd_core::MesQueueType type, uint8_t me, uint8_t pipe, uint8_t queue) {
  KernelQueueSlot s;
  s.type = type;
  s.me = me;
  s.pipe = pipe;
  s.queue = queue;
  return s;
}

// A NOP IB of 4 words at `offset` words into the IB memory.
JobIb nop_ib(Rig& rig, uint32_t offset) {
  rig.ib_words[offset] = type3_header(0x10, 2);
  return JobIb{kIbGpu + 4ull * offset, 4};
}

void test_add() {
  Rig rig;
  drivertest::DmaArena allocator(1u << 20);
  AmdNavi3xKernelRings rings(rig.gc, allocator, rig.time);
  CHECK(!rings.add_cp_ring(rig.sdma, slot(amd_core::MesQueueType::kGfx, 0, 0, 0)));       // not a CP ring
  CHECK(!rings.add_cp_ring(rig.gfx, slot(amd_core::MesQueueType::kGfx, 1, 0, 0)));        // a gfx ring is on ME 0
  CHECK(!rings.add_cp_ring(rig.compute, slot(amd_core::MesQueueType::kCompute, 0, 0, 0))); // a compute ring on ME 1 or 2
  CHECK(!rings.add_sdma_ring(rig.gfx, 0) && !rings.add_sdma_ring(rig.sdma, 2));
  rig.gfx.set_ready(false);
  CHECK(!rings.add_cp_ring(rig.gfx, slot(amd_core::MesQueueType::kGfx, 0, 0, 0)));        // not ready
  rig.gfx.set_ready(true);
  CHECK(rings.add_cp_ring(rig.gfx, slot(amd_core::MesQueueType::kGfx, 0, 0, 0)));
  CHECK(!rings.add_cp_ring(rig.gfx, slot(amd_core::MesQueueType::kGfx, 0, 1, 0)));        // the same ring twice
  CHECK(rings.add_cp_ring(rig.compute, slot(amd_core::MesQueueType::kCompute, 1, 0, 0)));
  CHECK(rings.add_sdma_ring(rig.sdma, 1));
  CHECK(rings.count() == 3 && rings.find(KernelRingKind::kCompute).value_or(9) == 1 && rings.find(KernelRingKind::kSdma).value_or(9) == 2);
  CHECK(!rings.find(KernelRingKind::kGfx, 1) && rings.info(1)->me == 1 && rings.info(2)->pipe == 1 && rings.info(3) == nullptr);
  CHECK(rings.info(0)->hw_submissions == amd_core::ring_defaults(amd_core::RingType::kGfx).hw_submissions);
  rings.clear();
  CHECK(rings.count() == 0 && rings.ring(0) == nullptr);
  // Out of memory while adding.
  drivertest::DmaArena tiny(1u << 20);
  tiny.fail_after(0);
  AmdNavi3xKernelRings none(rig.gc, tiny, rig.time);
  CHECK(!none.add_cp_ring(rig.gfx, slot(amd_core::MesQueueType::kGfx, 0, 0, 0)) && none.count() == 0);
  tiny.fail_after(1);
  CHECK(!none.add_cp_ring(rig.gfx, slot(amd_core::MesQueueType::kGfx, 0, 0, 0)) && none.count() == 0);
}

void test_jobs() {
  Rig rig;
  drivertest::DmaArena allocator(1u << 20);
  AmdNavi3xKernelRings rings(rig.gc, allocator, rig.time);
  CHECK(rings.add_cp_ring(rig.gfx, slot(amd_core::MesQueueType::kGfx, 0, 0, 0)));
  CHECK(rings.add_cp_ring(rig.compute, slot(amd_core::MesQueueType::kCompute, 1, 2, 1)));
  CHECK(rings.add_sdma_ring(rig.sdma, 0));
  const JobIb ibs[] = {nop_ib(rig, 0), nop_ib(rig, 8)};
  // Gfx: CONTEXT_CONTROL with the context switch on the first job, FRAME_CONTROL, both IBs, RELEASE_MEM with the interrupt.
  uint64_t seq = 0;
  CHECK(rings.submit(0, ArrayView<const JobIb>(ibs, 2), &seq) == RingSubmitStatus::kOk && seq == 1);
  CHECK(rings.wait(0, seq, 1000) == RingSubmitStatus::kOk);
  CHECK(rig.gfx_cp.ibs == 2 && rig.gfx_cp.fences == 1 && rig.gfx_cp.bad == 0);
  const auto contexts = rig.gfx_cp.packets_of(0x28);
  CHECK(contexts.size() == 1 && contexts[0].size() >= 3 && (contexts[0][1] & 0x8001u) != 0);
  const auto releases = rig.gfx_cp.packets_of(0x49);
  CHECK(releases.size() == 1 && releases[0][5] == 1 && (releases[0][2] >> 24 & 3) != 0);   // INT_SEL: an interrupt
  CHECK((releases[0][3] | uint64_t{releases[0][4]} << 32) == rig.gfx.slot_address(rig.gfx.fence_slot()));
  // The second job switches no context.
  CHECK(rings.run(0, ArrayView<const JobIb>(ibs, 1), 1000) == RingSubmitStatus::kOk && rings.fences(0)->last_signalled() == 2);
  const auto contexts2 = rig.gfx_cp.packets_of(0x28);
  CHECK(contexts2.size() == 2 && (contexts2[1][1] & 0x8001u) == 0);
  // Compute: no CONTEXT_CONTROL or FRAME_CONTROL, VALID in the IB control.
  CHECK(rings.run(1, ArrayView<const JobIb>(ibs, 1), 1000) == RingSubmitStatus::kOk);
  const auto ib_packets = rig.compute_cp.packets_of(0x3F);
  CHECK(rig.compute_cp.packets_of(0x28).empty() && rig.compute_cp.packets_of(0x90).empty() && ib_packets.size() == 1 &&
        (ib_packets[0][3] & (1u << 23)) != 0);
  // SDMA: INDIRECT, FENCE, TRAP; the IB must be 32-byte aligned.
  CHECK(rings.run(2, ArrayView<const JobIb>(ibs, 2), 1000) == RingSubmitStatus::kOk);
  CHECK(rig.sdma_engine.indirects == 2 && rig.sdma_engine.fences == 1 && rig.sdma_engine.traps == 1 && rig.sdma_engine.unknown == 0);
  const JobIb odd[] = {{kIbGpu + 16, 4}};
  CHECK(rings.submit(2, ArrayView<const JobIb>(odd, 1), &seq) == RingSubmitStatus::kBadJob);
  CHECK(rings.submit(0, ArrayView<const JobIb>(odd, 1), &seq) == RingSubmitStatus::kOk);   // (a CP ring takes 4-byte alignment)
  // Refusals.
  const JobIb five[] = {ibs[0], ibs[0], ibs[0], ibs[0], ibs[0]};
  CHECK(rings.submit(0, ArrayView<const JobIb>(five, 5), &seq) == RingSubmitStatus::kBadJob);
  CHECK(rings.submit(0, ArrayView<const JobIb>(), &seq) == RingSubmitStatus::kBadJob);
  const JobIb empty[] = {{kIbGpu, 0}}, huge[] = {{kIbGpu, 1u << 20}}, high[] = {{1ull << 48, 4}};
  CHECK(rings.submit(0, ArrayView<const JobIb>(empty, 1), &seq) == RingSubmitStatus::kBadJob);
  CHECK(rings.submit(0, ArrayView<const JobIb>(huge, 1), &seq) == RingSubmitStatus::kBadJob);
  CHECK(rings.submit(0, ArrayView<const JobIb>(high, 1), &seq) == RingSubmitStatus::kBadJob);
  CHECK(rings.submit(3, ArrayView<const JobIb>(ibs, 1), &seq) == RingSubmitStatus::kBadRing);
  CHECK(rings.wait(3, 1, 10) == RingSubmitStatus::kBadRing && rings.wait(0, 0, 10) == RingSubmitStatus::kBadJob &&
        rings.wait(0, 99, 10) == RingSubmitStatus::kBadJob);
  rig.gfx.set_ready(false);
  CHECK(rings.submit(0, ArrayView<const JobIb>(ibs, 1), &seq) == RingSubmitStatus::kBadRing);
  rig.gfx.set_ready(true);
}

void test_interrupts() {
  Rig rig;
  drivertest::DmaArena allocator(1u << 20);
  AmdNavi3xKernelRings rings(rig.gc, allocator, rig.time);
  CHECK(rings.add_cp_ring(rig.compute, slot(amd_core::MesQueueType::kCompute, 1, 2, 1)));
  CHECK(rings.add_sdma_ring(rig.sdma, 1));
  struct NullSink final : IAmdNavi3xIrqSink {
    uint32_t user = 0;
    void user_queue_fence(const amd_core::CpRingId&, uint32_t) override { ++user; }
    void user_sdma_fence(const SdmaRingId&, bool, uint32_t) override { ++user; }
    void mes_message(uint8_t, const amd_core::IvEntry&) override {}
    void queue_fault(QueueFault, const amd_core::CpRingId&, const amd_core::IvEntry&) override {}
    void vm_fault(FaultHub, const amd_core::VmFault&, const amd_core::IvEntry&) override {}
    void fatal_error(const amd_core::IvEntry&) override {}
    void self_interrupt(const amd_core::IvEntry&) override {}
  } sink;
  AmdNavi3xIrqRouter router(sink, false);
  CHECK(rings.bind_interrupts(router));
  amd_core::AmdCoreIrqTable table;
  CHECK(router.register_handlers(table));
  router.seal();
  table.seal();
  // The engine ran the job; the end-of-pipe interrupt of ME 1 pipe 2 queue 1 signals it without a wait.
  uint64_t seq = 0;
  const JobIb ibs[] = {nop_ib(rig, 0)};
  CHECK(rings.submit(0, ArrayView<const JobIb>(ibs, 1), &seq) == RingSubmitStatus::kOk && !rings.fences(0)->signalled(seq));
  amd_core::IvEntry eop;
  eop.client = 0x14;
  eop.source = 181;
  eop.ring_id = static_cast<uint8_t>(1 << 4 | 1 << 2 | 2);
  CHECK(table.dispatch(eop) && rings.fences(0)->signalled(seq) && router.kernel_fences() == 1 && sink.user == 0);
  // SDMA trap of instance 1 queue 0.
  CHECK(rings.submit(1, ArrayView<const JobIb>(ibs, 1), &seq) == RingSubmitStatus::kOk);
  amd_core::IvEntry trap;
  trap.client = 0x0A;
  trap.source = 49;
  trap.ring_id = 0x10;
  CHECK(table.dispatch(trap) && rings.fences(1)->signalled(seq) && router.kernel_fences() == 2);
  // A second binding into a sealed router is refused.
  CHECK(!rings.bind_interrupts(router));
}

void test_busy_and_hang() {
  Rig rig;
  drivertest::DmaArena allocator(1u << 20);
  AmdNavi3xKernelRings rings(rig.gc, allocator, rig.time, 50'000);
  CHECK(rings.add_cp_ring(rig.gfx, slot(amd_core::MesQueueType::kGfx, 0, 0, 0)));
  const JobIb ibs[] = {nop_ib(rig, 0)};
  rig.gfx_cp.stalled = true;
  // Every fence slot (2 x hw_submissions) or the ring itself fills up while the engine hangs.
  uint64_t seq = 0;
  RingSubmitStatus status = RingSubmitStatus::kOk;
  uint32_t submitted = 0;
  while ((status = rings.submit(0, ArrayView<const JobIb>(ibs, 1), &seq)) == RingSubmitStatus::kOk) ++submitted;
  CHECK((status == RingSubmitStatus::kBusy || status == RingSubmitStatus::kNoRoom) && submitted >= 1);
  CHECK(submitted <= rings.fences(0)->slots());
  // A wait times out; the ring is hung once the oldest job is older than the job time-out.
  CHECK(rings.wait(0, 1, 1000) == RingSubmitStatus::kTimeout);
  CHECK(!rings.hung(0) && !rings.find_hung());
  rig.time.advance(60'000);
  CHECK(rings.hung(0) && rings.find_hung().value_or(9) == 0 && rings.guilty(0).value_or(0) == 1);
  // A bounded wait for a slot gives up.
  CHECK(rings.submit(0, ArrayView<const JobIb>(ibs, 1), &seq, 100) == status);
  // Recovery: stopped, every job abandoned, the waiters see Failed.
  rings.stop(0);
  CHECK(rings.stopped(0) && rings.submit(0, ArrayView<const JobIb>(ibs, 1), &seq) == RingSubmitStatus::kStopped);
  rings.force_completion(0);
  CHECK(rings.abandoned() == submitted && rings.wait(0, 1, 10) == RingSubmitStatus::kFailed && !rings.guilty(0) && !rings.hung(0));
  // The engine is reset: the queue starts again from ring word 0 of the published write pointer.
  rig.gfx_cp.stalled = false;
  const uint64_t before = rig.gfx_cp.fences;
  rings.restart(0, true);
  CHECK(!rings.stopped(0));
  CHECK(rings.run(0, ArrayView<const JobIb>(ibs, 1), 1000) == RingSubmitStatus::kOk && rig.gfx_cp.fences > before);
  // The job after a restart switches context again.
  const auto contexts = rig.gfx_cp.packets_of(0x28);
  CHECK(!contexts.empty() && (contexts.back()[1] & 0x8001u) != 0);
  // Recovery calls on a ring that does not exist do nothing.
  rings.stop(5);
  rings.force_completion(5);
  rings.restart(5, true);
  CHECK(rings.stopped(5) && !rings.guilty(5) && !rings.hung(5));
  rings.stop_all();
  CHECK(rings.stopped(0));
  // clear() fails what is still in flight.
  rings.restart(0, false);
  rig.gfx_cp.stalled = true;
  CHECK(rings.submit(0, ArrayView<const JobIb>(ibs, 1), &seq) == RingSubmitStatus::kOk);
  amd_core::AmdCoreFences* fences = rings.fences(0);
  (void)fences;
  const uint64_t abandoned = rings.abandoned();
  rings.clear();
  CHECK(rings.abandoned() == abandoned + 1);
}

// 15.2 level 2 / 15.4 step 9: after the queue is programmed again (an empty ring), the guilty job is left out and fails, the later jobs run
// again with their own sequences; the IB test of 10.10 runs on a stopped ring outside the timeline.
void test_resubmit() {
  Rig rig;
  drivertest::DmaArena allocator(1u << 20);
  AmdNavi3xKernelRings rings(rig.gc, allocator, rig.time, 50'000);
  CHECK(rings.add_cp_ring(rig.gfx, slot(amd_core::MesQueueType::kGfx, 0, 0, 0)));
  CHECK(rings.add_sdma_ring(rig.sdma, 0));
  const JobIb first[] = {nop_ib(rig, 0)}, second[] = {nop_ib(rig, 8), nop_ib(rig, 16)}, third[] = {nop_ib(rig, 24)};
  rig.gfx_cp.stalled = true;
  uint64_t s1 = 0, s2 = 0, s3 = 0;
  CHECK(rings.submit(0, ArrayView<const JobIb>(first, 1), &s1) == RingSubmitStatus::kOk);
  CHECK(rings.submit(0, ArrayView<const JobIb>(second, 2), &s2) == RingSubmitStatus::kOk);
  CHECK(rings.submit(0, ArrayView<const JobIb>(third, 1), &s3) == RingSubmitStatus::kOk && s3 == 3);
  rig.time.advance(60'000);
  CHECK(rings.find_hung().value_or(9) == 0 && rings.guilty(0).value_or(0) == 1);
  // Refusals of mark_failed: no such ring, a sequence never emitted.
  CHECK(!rings.mark_failed(7, 1) && !rings.mark_failed(0, 0) && !rings.mark_failed(0, 4) && !rings.failed(7, 1));
  // The queue reset: the ring emptied (the same write-back slots), the engine back at word 0.
  rings.stop(0);
  const uint32_t fence_slot = rig.gfx.fence_slot();
  CHECK(rig.gfx.init() == amd_core::RingError::kNone && rig.gfx.fence_slot() == fence_slot);
  rig.gfx_cp.restart();
  rig.gfx_cp.stalled = false;
  const uint32_t ibs_before = rig.gfx_cp.ibs;
  CHECK(rings.resubmit(0, true) == 2);
  CHECK(rings.wait(0, s1, 1000) == RingSubmitStatus::kFailed && rings.failed(0, s1) && !rings.failed(0, s2));
  CHECK(rings.wait(0, s2, 1000) == RingSubmitStatus::kOk && rings.wait(0, s3, 1000) == RingSubmitStatus::kOk);
  CHECK(rig.gfx_cp.ibs == ibs_before + 3 && rig.gfx_cp.bad == 0 && !rings.hung(0) && !rings.guilty(0));
  // The first job written again switches context (a new queue).
  const auto contexts = rig.gfx_cp.packets_of(0x28);
  CHECK(!contexts.empty() && (contexts[contexts.size() - 2][1] & 0x8001u) != 0);
  // Still stopped until restart(); then new jobs continue the timeline.
  uint64_t seq = 0;
  CHECK(rings.submit(0, ArrayView<const JobIb>(first, 1), &seq) == RingSubmitStatus::kStopped);
  rings.restart(0, true);
  CHECK(rings.run(0, ArrayView<const JobIb>(first, 1), 1000) == RingSubmitStatus::kOk && rings.fences(0)->last_signalled() == 4);
  // Nothing unfinished: nothing to write again.
  CHECK(rings.resubmit(0, true) == 0 && rings.resubmit(9, true) == 0);
  // Without a guilty job (a ring that was not hung, reset with the whole chip) every unfinished job runs again.
  rig.gfx_cp.stalled = true;
  CHECK(rings.submit(0, ArrayView<const JobIb>(third, 1), &seq) == RingSubmitStatus::kOk && seq == 5);
  CHECK(rig.gfx.init() == amd_core::RingError::kNone);
  rig.gfx_cp.restart();
  rig.gfx_cp.stalled = false;
  CHECK(rings.resubmit(0, false) == 1 && rings.wait(0, 5, 1000) == RingSubmitStatus::kOk);
  // A soft recovery's guilty mark: the fence comes, the waiter still sees the failure.
  rig.gfx_cp.stalled = true;
  CHECK(rings.submit(0, ArrayView<const JobIb>(third, 1), &seq) == RingSubmitStatus::kOk && rings.mark_failed(0, seq));
  rig.gfx_cp.stalled = false;
  rig.gfx.publish();
  CHECK(rings.wait(0, seq, 1000) == RingSubmitStatus::kFailed);

  // The IB test on the stopped gfx ring: WRITE_DATA through an IB, a fence of its own; the timeline does not move.
  rings.stop(0);
  ArrayView<uint32_t> memory(rig.ib_words.data() + 256, AmdNavi3xKernelRings::kIbTestWords);
  const uint64_t memory_gpu = kIbGpu + 1024;
  const uint64_t emitted = rings.fences(0)->last_emitted();
  CHECK(rings.test_ib(0, memory, memory_gpu, 1000) == RingSubmitStatus::kOk && memory[8] == 0xDEADBEEF);
  CHECK(rings.fences(0)->last_emitted() == emitted && rings.fences(0)->last_signalled() == emitted && rig.gfx.ready());
  // Refused: memory too small or misaligned, no such ring.
  CHECK(rings.test_ib(0, memory.first(8), memory_gpu, 1000) == RingSubmitStatus::kBadJob);
  CHECK(rings.test_ib(0, memory, memory_gpu + 4, 1000) == RingSubmitStatus::kBadJob);
  CHECK(rings.test_ib(4, memory, memory_gpu, 1000) == RingSubmitStatus::kBadRing);
  // An engine that does not answer: the test times out and the ring is marked not ready (10.10).
  rig.gfx_cp.stalled = true;
  CHECK(rings.test_ib(0, memory, memory_gpu, 1000) == RingSubmitStatus::kTimeout && !rig.gfx.ready());
  CHECK(rings.test_ib(0, memory, memory_gpu, 1000) == RingSubmitStatus::kBadRing);
  rig.gfx.set_ready(true);
  // SDMA (its model writes the write-back page only, and does not follow the IB): the fence comes and the word keeps its preset.
  memory = ArrayView<uint32_t>(rig.wb_words.data() + 4096, AmdNavi3xKernelRings::kIbTestWords);
  CHECK(rings.test_ib(1, memory, kWbGpu + 4 * 4096, 1000) == RingSubmitStatus::kFailed && memory[8] == 0xCAFEDEAD && !rig.sdma.ready());
  CHECK(rig.sdma_engine.indirects >= 1 && rig.sdma_engine.unknown == 0);
}

// A CP for the threaded case: runs the ring in the committing thread (under the ring's lock) and writes the fence atomically, since the
// waiters read the slot from other threads.
class AtomicCp {
 public:
  AtomicCp(RegisterModel& doorbells, uint32_t slot, ArrayView<uint32_t> ring, std::vector<uint32_t>& wb) : ring_(ring), wb_(wb) {
    doorbells.define(uint64_t{slot} * 4).width(8).on_write([this](uint64_t value) { run(value); });
  }
  std::atomic<uint32_t> fences{0}, ibs{0};
  void set_rptr_slot(uint32_t slot) { rptr_slot_ = slot; }

 private:
  uint32_t at(uint64_t i) const { return ring_[i & (ring_.size() - 1)]; }
  void run(uint64_t wptr) {
    while (rptr_ < wptr) {
      const uint32_t header = at(rptr_);
      const uint32_t op = header >> 8 & 0xFF, count = header >> 16 & 0x3FFF;
      if (op == 0x10 && count == 0x3FFF) {
        ++rptr_;
        continue;
      }
      if (op == 0x3F) ++ibs;
      if (op == 0x49) {
        ++fences;
        const uint64_t address = at(rptr_ + 3) | uint64_t{at(rptr_ + 4)} << 32;
        __atomic_store_n(&wb_[(address - kWbGpu) / 4], at(rptr_ + 5), __ATOMIC_RELEASE);
      }
      rptr_ += count + 2;
    }
    // The read pointer (in dwords) where the ring reads the free space.
    __atomic_store_n(&wb_[rptr_slot_], static_cast<uint32_t>(rptr_), __ATOMIC_RELEASE);
    __atomic_store_n(&wb_[rptr_slot_ + 1], static_cast<uint32_t>(rptr_ >> 32), __ATOMIC_RELEASE);
  }
  ArrayView<uint32_t> ring_;
  std::vector<uint32_t>& wb_;
  uint64_t rptr_ = 0;
  uint32_t rptr_slot_ = 0;
};

void test_threads() {
  RegisterModel mmio{"gc", kBarBytes};
  RegisterModel doorbells{"doorbells", 0x2000};
  FakeDriverTime time;
  std::vector<uint32_t> wb_words(amd_core::AmdCoreWriteback::kWords, 0), ring_words(4096, 0);
  amd_core::AmdCoreMmio core{mmio, time};
  amd_core::AmdCoreWriteback wb{ArrayView<uint32_t>(wb_words.data(), wb_words.size()), kWbGpu};
  amd_core::AmdCoreRing ring{ring_config(amd_core::RingType::kCompute, 0x10), ArrayView<uint32_t>(ring_words.data(), ring_words.size()),
                             kRingGpu, wb, core, &doorbells};
  CHECK(ring.init() == amd_core::RingError::kNone);
  ring.set_ready(true);
  AtomicCp cp(doorbells, 0x10, ArrayView<uint32_t>(ring_words.data(), ring_words.size()), wb_words);
  cp.set_rptr_slot(ring.rptr_slot());
  AmdNavi3xGc gc{mmio, reg::GcHeader::Gc1100};
  drivertest::DmaArena allocator(1u << 20);
  AmdNavi3xKernelRings rings(gc, allocator, time);
  CHECK(rings.add_cp_ring(ring, slot(amd_core::MesQueueType::kCompute, 1, 0, 0)));
  constexpr uint32_t kThreads = 4, kJobs = 200;
  std::atomic<uint32_t> ok{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&] {
      const JobIb ibs[] = {{kIbGpu, 4}};
      for (uint32_t j = 0; j < kJobs; ++j) {
        uint64_t seq = 0;
        if (rings.submit(0, ArrayView<const JobIb>(ibs, 1), &seq, 1'000'000) != RingSubmitStatus::kOk) continue;
        if (rings.wait(0, seq, 1'000'000) == RingSubmitStatus::kOk) ++ok;
        if ((j & 15) == 0) rings.process();
      }
    });
  }
  for (std::thread& t : threads) t.join();
  if (ok != kThreads * kJobs) {
    std::printf("threads: ok %u fences %u ibs %u signalled %llu emitted %llu\n", ok.load(), cp.fences.load(), cp.ibs.load(),
                static_cast<unsigned long long>(rings.fences(0)->last_signalled()), static_cast<unsigned long long>(rings.fences(0)->last_emitted()));
  }
  CHECK(ok == kThreads * kJobs && cp.fences == kThreads * kJobs && cp.ibs == kThreads * kJobs);
  CHECK(rings.fences(0)->last_signalled() == kThreads * kJobs && !rings.guilty(0));
}

}  // namespace

int main() {
  test_add();
  test_jobs();
  test_interrupts();
  test_busy_and_hang();
  test_resubmit();
  test_threads();
  if (g_failed) {
    printf("AmdNavi3xKernelRingsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xKernelRingsTest: all passed\n");
  return 0;
}

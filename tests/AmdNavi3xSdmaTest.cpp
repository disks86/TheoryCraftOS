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

// Host test of SDMA 6 on GC 11 (Navi3x.md 10.7, 15.4) against a register model of the GC block and a fake SDMA engine that runs the
// committed ring: the start sequence with every register value and its order, instance 1's registers, restore after a reset, the refused
// configurations, stop and idle, the ring test (passing, hung engine, full ring), preemption, the queue reset, the engine soft reset and
// the SDMA MQD.
#include <stdio.h>
#include <vector>
#include "FakeAmdNavi3xSdma.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSdma.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
using drivertest::FakeAmdNavi3xSdmaEngine;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace gc = hardware::amd_navi3x::reg::gc;
namespace amd_core = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBytes = 0x100000;
uint64_t at(reg::Reg r) { return reg::gc_byte(r); }
uint64_t q0(reg::Reg r, uint32_t instance = 0, uint32_t queue = 0) { return at(sdma_queue_register(r, instance, queue)); }
uint64_t in(reg::Reg r, uint32_t instance) { return at(sdma_register(r, instance)); }

SdmaRingSetup setup() {
  SdmaRingSetup s;
  s.ring_gpu = 0x0000800012345600ull;
  s.ring_bytes = 256 * 1024;
  s.rptr_report_gpu = 0x0000800000001008ull;
  s.wptr_poll_gpu = 0x0000800000001010ull;
  s.doorbell_slot = 0x1E0;
  return s;
}

void test_registers() {
  // Instance 1 is + 0x600 outside the HYP_DEC window, + 0x20 inside it; queue q is + 0x58 x q.
  CHECK(sdma_queue_register(gc::Sdma0Queue0RbCntl::kRegister, 1, 0).index == 0x0080 + 0x600);
  CHECK(sdma_queue_register(gc::Sdma0Queue0RbCntl::kRegister, 0, 2).index == gc::Sdma0Queue2RbCntl::kRegister.index);
  CHECK(sdma_queue_register(gc::Sdma0Queue0RbCntl::kRegister, 1, 0) == gc::Sdma1Queue0RbCntl::kRegister);
  CHECK(sdma_register(gc::Sdma0F32Cntl::kRegister, 1).index == 0x589A + 0x20);
}

void test_start() {
  RegisterModel mmio("gc", kBarBytes);
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
  using F = gc::Sdma0F32Cntl;
  using R = gc::Sdma0Queue0RbCntl;
  mmio.poke(at(gc::Sdma0F32Cntl::kRegister), F::kHalt.mask() | F::kTh1Reset.mask() | F::kTh0Enable.mask());
  mmio.poke(at(gc::Sdma0Utcl1Page::kRegister), 0xFFFFFFFF);
  mmio.poke(at(gc::Sdma0Queue0RbCntl::kRegister), R::kRbVmid.place(3));
  SdmaRingSetup s = setup();
  CHECK(sdma_start(g, 0, s) == SdmaStatus::kOk);
  // 2, 3.
  CHECK(mmio.peek(at(gc::Sdma0F32Cntl::kRegister)) == F::kTh0Enable.mask());
  CHECK(gc::Sdma0Cntl::kCtxemptyIntEnable.take(mmio.peek(at(gc::Sdma0Cntl::kRegister))) == 1);
  CHECK(mmio.writes_to(at(gc::Sdma0SemWaitFailTimerCntl::kRegister)) == std::vector<uint64_t>{0});
  // 4 then 10: the size (log2 of 64 Ki dwords = 16) and PRIV first, then the whole control word with RB_ENABLE.
  const std::vector<uint64_t> rb = mmio.writes_to(q0(gc::Sdma0Queue0RbCntl::kRegister));
  CHECK(rb.size() == 2);
  CHECK(rb.size() == 2 && rb[0] == (R::kRbVmid.place(3) | R::kRbSize.place(16) | R::kRbPriv.place(1)));
  CHECK(rb.size() == 2 && rb[1] == (rb[0] | R::kRptrWritebackEnable.place(1) | R::kF32WptrPollEnable.place(1) | R::kRbEnable.place(1)));
  // 5 to 8.
  CHECK(mmio.peek(at(gc::Sdma0Queue0RbRptr::kRegister)) == 0 && mmio.peek(at(gc::Sdma0Queue0RbWptrHi::kRegister)) == 0);
  CHECK(mmio.peek(at(gc::Sdma0Queue0RbWptrPollAddrLo::kRegister)) == 0x00001010 &&
        mmio.peek(at(gc::Sdma0Queue0RbWptrPollAddrHi::kRegister)) == 0x8000);
  CHECK(mmio.peek(at(gc::Sdma0Queue0RbRptrAddrLo::kRegister)) == 0x00001008 && mmio.peek(at(gc::Sdma0Queue0RbRptrAddrHi::kRegister)) == 0x8000);
  CHECK(mmio.peek(at(gc::Sdma0Queue0RbBase::kRegister)) == 0x00123456 && mmio.peek(at(gc::Sdma0Queue0RbBaseHi::kRegister)) == 0x80);
  CHECK(mmio.writes_to(at(gc::Sdma0Queue0MinorPtrUpdate::kRegister)) == (std::vector<uint64_t>{1, 0}));
  CHECK(mmio.peek(at(gc::Sdma0Queue0Doorbell::kRegister)) == (1u << 28));
  CHECK(mmio.peek(at(gc::Sdma0Queue0DoorbellOffset::kRegister)) == (0x1E0u << 2));
  CHECK(mmio.wrote_in_order({{at(gc::Sdma0Queue0MinorPtrUpdate::kRegister), 1}, {at(gc::Sdma0Queue0RbWptr::kRegister), 0},
                             {at(gc::Sdma0Queue0RbWptrHi::kRegister), 0}, {at(gc::Sdma0Queue0Doorbell::kRegister), 1u << 28},
                             {at(gc::Sdma0Queue0DoorbellOffset::kRegister), 0x1E0u << 2},
                             {at(gc::Sdma0Queue0MinorPtrUpdate::kRegister), 0}}));
  // 9.
  CHECK(gc::Sdma0WatchdogCntl::kQueueHangCount.take(mmio.peek(at(gc::Sdma0WatchdogCntl::kRegister))) == 1);
  const uint32_t utcl1 = static_cast<uint32_t>(mmio.peek(at(gc::Sdma0Utcl1Cntl::kRegister)));
  CHECK(gc::Sdma0Utcl1Cntl::kRespMode.take(utcl1) == 3 && gc::Sdma0Utcl1Cntl::kRedoDelay.take(utcl1) == 9);
  CHECK(mmio.peek(at(gc::Sdma0Utcl1Page::kRegister)) == ((0x00FF0FFFu) | (1u << 24)));
  // 10.
  CHECK(mmio.peek(at(gc::Sdma0Queue0IbCntl::kRegister)) == 1);
  // The ring is the last thing enabled: RB_ENABLE after the un-halt with TH1_RESET cleared, IB_ENABLE after it.
  CHECK(mmio.wrote_in_order({{at(gc::Sdma0F32Cntl::kRegister), F::kTh0Enable.mask()}, {q0(gc::Sdma0Queue0RbCntl::kRegister), rb[1]},
                             {at(gc::Sdma0Queue0IbCntl::kRegister), 1}}));

  // Instance 1 after a reset: every pointer register = write pointer << 2; a long timeout scales the hang count.
  mmio.clear_log();
  s.restore = true;
  s.restore_wptr_dwords = 0x1'0000'0040ull;
  s.usec_timeout_us = 2'000'000;
  CHECK(sdma_start(g, 1, s) == SdmaStatus::kOk);
  CHECK(mmio.peek(q0(gc::Sdma0Queue0RbRptr::kRegister, 1)) == 0x100 && mmio.peek(q0(gc::Sdma0Queue0RbRptrHi::kRegister, 1)) == 4);
  CHECK(mmio.peek(q0(gc::Sdma0Queue0RbWptr::kRegister, 1)) == 0x100 && mmio.peek(q0(gc::Sdma0Queue0RbWptrHi::kRegister, 1)) == 4);
  CHECK(gc::Sdma0WatchdogCntl::kQueueHangCount.take(mmio.peek(in(gc::Sdma0WatchdogCntl::kRegister, 1))) == 20);
  CHECK(mmio.writes_to(at(gc::Sdma0Queue0RbCntl::kRegister)).empty());   // instance 0 untouched
  CHECK(mmio.peek(in(gc::Sdma0F32Cntl::kRegister, 1)) == 0);

  // Refusals write nothing.
  mmio.clear_log();
  SdmaRingSetup bad = setup();
  bad.ring_bytes = 3000;
  CHECK(sdma_start(g, 0, bad) == SdmaStatus::kBadConfig);
  bad = setup();
  bad.ring_gpu += 0x80;
  CHECK(sdma_start(g, 0, bad) == SdmaStatus::kBadConfig);
  bad = setup();
  bad.rptr_report_gpu += 2;
  CHECK(sdma_start(g, 0, bad) == SdmaStatus::kBadConfig);
  bad = setup();
  bad.doorbell_slot = 1u << 26;
  CHECK(sdma_start(g, 0, bad) == SdmaStatus::kBadConfig);
  CHECK(sdma_start(g, 2, setup()) == SdmaStatus::kBadConfig);
  bad = setup();
  bad.sriov = true;
  CHECK(sdma_start(g, 0, bad) == SdmaStatus::kNotApplicable);
  CHECK(mmio.write_count() == 0);
  // A BAR that does not reach the SDMA registers.
  RegisterModel small("small", 0x1000);
  AmdNavi3xGc tiny(small, reg::GcHeader::Gc1100);
  CHECK(sdma_start(tiny, 0, setup()) == SdmaStatus::kUnreachable && small.write_count() == 0);
}

void test_stop_idle_reset() {
  RegisterModel mmio("gc", kBarBytes);
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
  FakeDriverTime time;
  for (uint32_t i = 0; i < 2; ++i) {
    mmio.poke(q0(gc::Sdma0Queue0RbCntl::kRegister, i), 0x00801021);
    mmio.poke(q0(gc::Sdma0Queue0IbCntl::kRegister, i), 0x11);
  }
  CHECK(sdma_stop(g, 2) == SdmaStatus::kOk);
  for (uint32_t i = 0; i < 2; ++i) {
    CHECK(mmio.peek(q0(gc::Sdma0Queue0RbCntl::kRegister, i)) == 0x00801020 && mmio.peek(q0(gc::Sdma0Queue0IbCntl::kRegister, i)) == 0x10);
    CHECK(mmio.peek(in(gc::Sdma0F32Cntl::kRegister, i)) == 1);
  }
  CHECK(sdma_stop(g, 0) == SdmaStatus::kBadConfig && sdma_stop(g, 3) == SdmaStatus::kBadConfig);
  // Idle needs IDLE on every instance asked for.
  mmio.poke(at(gc::Sdma0StatusReg::kRegister), 1);
  CHECK(sdma_idle(g, 1) && !sdma_idle(g, 2));
  mmio.poke(in(gc::Sdma0StatusReg::kRegister, 1), 1);
  CHECK(sdma_idle(g, 2) && !sdma_idle(g, 0));
  mmio.set_dead(true);
  CHECK(!sdma_idle(g, 1));
  mmio.set_dead(false);

  // Queue reset: the request bit, then wait for it to clear.
  const uint64_t req = in(gc::Sdma0QueueResetReq::kRegister, 1);
  mmio.define(req).self_clearing(0xFF, 3);
  CHECK(sdma_queue_reset(g, 1, 5, time) == SdmaStatus::kOk && mmio.writes_to(req) == std::vector<uint64_t>{1u << 5});
  RegisterModel stuck("gc", kBarBytes);
  AmdNavi3xGc gs(stuck, reg::GcHeader::Gc1100);
  CHECK(sdma_queue_reset(gs, 0, 0, time, 50) == SdmaStatus::kTimeout);
  CHECK(sdma_queue_reset(g, 0, 8, time) == SdmaStatus::kBadConfig && sdma_queue_reset(g, 2, 0, time) == SdmaStatus::kBadConfig);

  // Engine soft reset of instance 1: freeze, halt + TH1 reset, preempt 0, then the GRBM pulse with its waits.
  mmio.clear_log();
  mmio.poke(q0(gc::Sdma0Queue0RbCntl::kRegister, 1), 0x1);
  const uint64_t t0 = time.now_us();
  CHECK(sdma_soft_reset(g, 1, time) == SdmaStatus::kOk);
  CHECK(time.now_us() - t0 == 300);
  using F = gc::Sdma0F32Cntl;
  const uint32_t bit = gc::GrbmSoftReset::kSoftResetSdma1.mask();
  CHECK(mmio.wrote_in_order({{q0(gc::Sdma0Queue0RbCntl::kRegister, 1), 0},
                             {in(gc::Sdma0Freeze::kRegister, 1), gc::Sdma0Freeze::kFreeze.mask()},
                             {in(gc::Sdma0F32Cntl::kRegister, 1), F::kHalt.mask() | F::kTh1Reset.mask()},
                             {q0(gc::Sdma0Queue0Preempt::kRegister, 1), 0},
                             {at(gc::GrbmSoftReset::kRegister), bit},
                             {at(gc::GrbmSoftReset::kRegister), 0}}));
  CHECK(mmio.read_count(at(gc::GrbmSoftReset::kRegister)) == 2);
  CHECK(sdma_soft_reset(g, 2, time) == SdmaStatus::kBadConfig);
}

struct RingRig {
  RegisterModel mmio{"gc", kBarBytes};
  RegisterModel doorbells{"doorbells", 0x2000};
  FakeDriverTime time;
  std::vector<uint32_t> wb_words = std::vector<uint32_t>(amd_core::AmdCoreWriteback::kWords, 0);
  static constexpr uint64_t kWbGpu = 0x0000800000100000ull;
  std::vector<uint32_t> ring_words = std::vector<uint32_t>(256, 0);
  amd_core::AmdCoreMmio core{mmio, time};
  amd_core::AmdCoreWriteback wb{ArrayView<uint32_t>(wb_words.data(), wb_words.size()), kWbGpu};
  amd_core::AmdCoreRing ring;
  FakeAmdNavi3xSdmaEngine engine;
  static amd_core::RingConfig config() {
    amd_core::RingConfig c;
    c.type = amd_core::RingType::kSdma;
    c.wptr_64 = true;
    c.use_doorbell = true;
    c.doorbell_slot = 0x1E0;
    c.doorbell_64 = true;
    return c;
  }
  RingRig()
      : ring(config(), ArrayView<uint32_t>(ring_words.data(), ring_words.size()), 0x0000800000200000ull, wb, core, &doorbells),
        engine(doorbells, 0x1E0, ArrayView<uint32_t>(ring_words.data(), ring_words.size()), wb_words, kWbGpu) {
    (void)ring.init();
    engine.set_rptr_slot(ring.rptr_slot());
  }
};

void test_ring_test() {
  RingRig rig;
  CHECK(rig.ring.ready());
  const uint32_t used = rig.wb.used();
  CHECK(sdma_ring_test(rig.ring, rig.time) == SdmaStatus::kOk && rig.ring.ready());
  CHECK(rig.engine.writes == 1 && rig.engine.unknown == 0 && rig.engine.nops == 1);   // padded to 16 words with one NOP
  CHECK(rig.ring.write_pointer() == 16 && rig.wb.used() == used);                    // the test slot was given back
  // The packet: WRITE linear to the test slot, one dword of 0xDEADBEEF.
  CHECK((rig.ring_words[0] & 0xFFFF) == 2 && rig.ring_words[3] == 0 && rig.ring_words[4] == 0xDEADBEEF);
  // A second test runs on from where the first ended.
  CHECK(sdma_ring_test(rig.ring, rig.time) == SdmaStatus::kOk && rig.engine.writes == 2);
  // A hung engine: the slot keeps the preset, the ring is marked not ready after the timeout.
  rig.engine.stalled = true;
  const uint64_t t0 = rig.time.now_us();
  CHECK(sdma_ring_test(rig.ring, rig.time, 1000) == SdmaStatus::kTimeout && !rig.ring.ready());
  CHECK(rig.time.now_us() - t0 >= 1000);
  // A ring that is not SDMA.
  amd_core::RingConfig c = RingRig::config();
  c.type = amd_core::RingType::kGfx;
  std::vector<uint32_t> words(256, 0);
  amd_core::AmdCoreRing gfx(c, ArrayView<uint32_t>(words.data(), words.size()), 0x0000800000300000ull, rig.wb, rig.core, &rig.doorbells);
  CHECK(sdma_ring_test(gfx, rig.time) == SdmaStatus::kBadConfig);
}

void test_preempt() {
  RingRig rig;
  AmdNavi3xGc g(rig.mmio, reg::GcHeader::Gc1100);
  CHECK(sdma_preempt(g, rig.ring, 0, 0x77, rig.time) == SdmaStatus::kOk);
  CHECK(rig.engine.fences == 1 && rig.wb.read(rig.ring.trail_slot()) == 0x77);
  CHECK(rig.mmio.writes_to(at(gc::Sdma0Queue0Preempt::kRegister)) == (std::vector<uint64_t>{1, 0}));
  // The fence never lands: timeout, PREEMPT written back to 0 anyway.
  rig.engine.stalled = true;
  rig.mmio.clear_log();
  CHECK(sdma_preempt(g, rig.ring, 0, 0x78, rig.time, 500) == SdmaStatus::kTimeout);
  CHECK(rig.mmio.writes_to(at(gc::Sdma0Queue0Preempt::kRegister)) == (std::vector<uint64_t>{1, 0}));
  CHECK(sdma_preempt(g, rig.ring, 2, 0x79, rig.time) == SdmaStatus::kBadConfig);
}

void test_mqd() {
  std::vector<uint32_t> mqd(128, 0xAAAAAAAA);
  SdmaQueueSpec s;
  s.ring_gpu = 0x0000123456789A00ull;
  s.ring_bytes = 4096;
  s.rptr_report_gpu = 0x0000100000000010ull;
  s.wptr_poll_gpu = 0x0000100000000018ull;
  s.doorbell_slot = 0x204;
  s.csa_gpu = 0x0000200000000020ull;
  s.fence_gpu = 0x0000300000000030ull;
  RegisterModel mmio("gc", kBarBytes);
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
  mmio.poke(at(gc::Sdma0Queue0IbCntl::kRegister), 0x00000101);
  s.ib_cntl = read_sdma_ib_cntl(g);
  CHECK(build_sdma_mqd(ArrayView<uint32_t>(mqd.data(), mqd.size()), s) == MqdError::None);
  namespace f = mqd::sdma;
  CHECK(mqd[f::kSdmaxRlcxRbCntl] == ((10u << 1) | (1u << 12) | (4u << 16) | (1u << 11)));
  CHECK(mqd[f::kSdmaxRlcxRbBase] == 0x3456789A && mqd[f::kSdmaxRlcxRbBaseHi] == 0x12);
  CHECK(mqd[f::kSdmaxRlcxRbRptrAddrLo] == 0x10 && mqd[f::kSdmaxRlcxRbRptrAddrHi] == 0x1000);
  CHECK(mqd[f::kSdmaxRlcxRbWptrPollAddrLo] == 0x18 && mqd[f::kSdmaxRlcxRbWptrPollAddrHi] == 0x1000);
  CHECK(mqd[f::kSdmaxRlcxIbCntl] == 0x101 && mqd[f::kSdmaxRlcxDoorbellOffset] == (0x204u << 2) && mqd[f::kSdmaxRlcxDoorbell] == (1u << 28));
  CHECK(mqd[f::kSdmaxRlcxRbAqlCntl] == 0x4000 && mqd[f::kSdmaxRlcxDummyReg] == 0xF);
  CHECK(mqd[f::kSdmaxRlcxCsaAddrLo] == 0x20 && mqd[f::kSdmaxRlcxCsaAddrHi] == 0x2000);
  CHECK(mqd[f::kSdmaxRlcxF32Dbg0] == 0x30 && mqd[f::kSdmaxRlcxF32Dbg1] == 0x3000);
  CHECK(mqd[f::kSdmaxRlcxSkipCntl] == 0 && mqd[f::kSdmaxRlcxContextStatus] == 0 && mqd[f::kSdmaxRlcxDoorbellLog] == 0);
  CHECK(mqd[f::kSdmaEngineId] == 0 && mqd[f::kSdmaQueueId] == 0 && mqd[f::kSdmaxRlcxRbWptr] == 0);   // the rest zeroed
  // Refusals leave the MQD as it was.
  std::vector<uint32_t> keep(128, 0x55555555);
  ArrayView<uint32_t> view(keep.data(), keep.size());
  SdmaQueueSpec b = s;
  b.ring_bytes = 4000;
  CHECK(build_sdma_mqd(view, b) == MqdError::BadRing);
  b = s;
  b.ring_gpu += 0x10;
  CHECK(build_sdma_mqd(view, b) == MqdError::BadAddress);
  b = s;
  b.csa_gpu += 2;
  CHECK(build_sdma_mqd(view, b) == MqdError::BadAddress);
  b = s;
  b.fence_gpu = 1ull << 48;
  CHECK(build_sdma_mqd(view, b) == MqdError::BadAddress);
  b = s;
  b.doorbell_slot = 1u << 26;
  CHECK(build_sdma_mqd(view, b) == MqdError::BadDoorbell);
  CHECK(build_sdma_mqd(view.first(127), s) == MqdError::TooSmall);
  bool untouched = true;
  for (const uint32_t w : keep) untouched &= w == 0x55555555;
  CHECK(untouched);
}

}  // namespace

int main() {
  test_registers();
  test_start();
  test_stop_idle_reset();
  test_ring_test();
  test_preempt();
  test_mqd();
  if (g_failed) {
    printf("AmdNavi3xSdmaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xSdmaTest: all passed\n");
  return 0;
}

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

// Host test of the SDMA 5.0 engines of Navi 1x (Navi1x.md 10.8, 5.2, 9.5) against the unit's register model and an independent model of
// the engine (tests/FakeAmdNavi1xSdma.hpp): the instance-1 offsets, the quantum encoding, the exact register writes of the bare-metal
// start of both instances (pre-steps for every instance, then steps 1-12 per instance, worked out by hand from the document) and of a
// virtual function, the ring test of step 14 passing on the model and failing on a dead engine, direct microcode loading and bad images,
// stop, the queue reset (freeze, the STATUS1 fallback, a freeze that never comes, the soft-reset pulse of each instance, the saved read
// pointer), preemption and its time-out, the IB test, the GFXHUB VMID 0 flush through the SDMA ring (every packet word, the hub's
// registers, through AmdNavi1xGmc::flush_tlb, a hub that never acknowledges), the HDP flush packet, argument refusals, and four threads
// flushing at once.
#include <stdio.h>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#include "FakeAmdNavi1xDevice.hpp"
#include "FakeAmdNavi1xSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSdma.hpp"

using namespace hardware::amd_navi1x;
namespace ac = hardware::amd_core;
using navi1xtest::FakeAmdNavi1xDevice;
using navi1xtest::FakeAmdNavi1xSdma;
namespace g = reg::gc;
using W = drivertest::RegisterModel::Write;
using Words = std::vector<uint32_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kWbGpu = 0x0000004580000000ull;
constexpr uint64_t kRingGpu[2] = {0x90000000ull, 0x90010000ull};
constexpr uint64_t kIbGpu = 0x90020000ull;
constexpr uint32_t kRingWords = 1024;            // 4 KiB: RB_SIZE = 10
constexpr uint32_t kSlots[2] = {0x200, 0x214};   // 4.1: SDMA doorbells 0x100 and 0x10A, times 2
constexpr uint32_t kStride = 0x1800;
constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

struct Rig {
  explicit Rig(bool vf = false)
      : wb_memory(ac::AmdCoreWriteback::kWords, 0),
        wb(ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWbGpu),
        doorbells("doorbells", 0x1000),
        ring_memory{std::vector<uint32_t>(kRingWords, 0), std::vector<uint32_t>(kRingWords, 0)},
        ib_memory(64, 0) {
    if (vf) {
      rlcg_regs.scratch0 = 0x100, rlcg_regs.scratch1 = 0x101, rlcg_regs.scratch2 = 0x102, rlcg_regs.scratch3 = 0x103;
      rlcg_regs.grbm_gfx_index = g::kGrbmGfxIndex / 4, rlcg_regs.grbm_gfx_cntl = g::kGrbmGfxCntl / 4, rlcg_regs.spare_int = 0x104;
      rlcg = std::make_unique<ac::AmdCoreRlcg>(d.mmio, rlcg_regs);
      vf_gc = std::make_unique<AmdNavi1xGc>(d.mmio, rlcg.get());
    }
    auto memory = [this](uint64_t address) -> uint32_t* {
      if ((address & 3) != 0) return nullptr;
      if (address >= kWbGpu && address < kWbGpu + 4ull * wb_memory.size()) return &wb_memory[(address - kWbGpu) / 4];
      for (int i = 0; i < 2; ++i)
        if (address >= kRingGpu[i] && address < kRingGpu[i] + 4ull * kRingWords) return &ring_memory[i][(address - kRingGpu[i]) / 4];
      if (address >= kIbGpu && address < kIbGpu + 4ull * ib_memory.size()) return &ib_memory[(address - kIbGpu) / 4];
      return nullptr;
    };
    for (int i = 0; i < 2; ++i) {
      ac::RingConfig c;
      c.type = ac::RingType::kSdma;
      c.wptr_64 = true;
      c.use_doorbell = true;
      c.doorbell_slot = kSlots[i];
      c.doorbell_64 = true;
      rings[i] = std::make_unique<ac::AmdCoreRing>(c, ArrayView<uint32_t>(ring_memory[i].data(), kRingWords), kRingGpu[i], wb, d.mmio,
                                                   &doorbells);
      ok = rings[i]->init() == ac::RingError::kNone && (i == 0 || ok);
      fences[i] = std::make_unique<ac::AmdCoreFences>(wb, rings[i]->fence_slot(), ac::ring_defaults(ac::RingType::kSdma).hw_submissions,
                                                      d.time);
      engines[i] = std::make_unique<FakeAmdNavi1xSdma>(i, d.bar, memory);
      const uint32_t slot = kSlots[i];
      FakeAmdNavi1xSdma* engine = engines[i].get();
      doorbells.define(4ull * slot).width(8).on_write([engine, slot](uint64_t v) { engine->doorbell(slot, v); });
      d.bar.poke(g::kSdma0F32Cntl + kStride * i, 1);            // halted out of reset
      d.bar.poke(g::kSdma0Utcl1Page + kStride * i, 0xFFFFFFFFu);
      d.bar.poke(g::kSdma0Utcl1Cntl + kStride * i, 0x1);
    }
    // The GFXHUB acknowledges every invalidation request at once (unless told to hang).
    for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
      d.bar.define(g::kGcvmInvalidateEng0Req + 4 * e).on_write([this, e](uint64_t v) {
        if (!hub_hangs) d.bar.poke_bits(g::kGcvmInvalidateEng0Ack + 4 * e, v & 0xFFFF);
      });
    }
  }
  AmdNavi1xGc& gc() { return vf_gc ? *vf_gc : d.gc; }
  bool attach(AmdNavi1xSdma& sdma) {
    return sdma.attach(0, *rings[0], *fences[0]) == SdmaStatus::kOk && sdma.attach(1, *rings[1], *fences[1]) == SdmaStatus::kOk;
  }

  FakeAmdNavi1xDevice d;
  ac::RlcgRegisters rlcg_regs;
  std::unique_ptr<ac::AmdCoreRlcg> rlcg;
  std::unique_ptr<AmdNavi1xGc> vf_gc;
  std::vector<uint32_t> wb_memory;
  ac::AmdCoreWriteback wb;
  drivertest::RegisterModel doorbells;
  std::vector<uint32_t> ring_memory[2];
  std::vector<uint32_t> ib_memory;
  std::unique_ptr<ac::AmdCoreRing> rings[2];
  std::unique_ptr<ac::AmdCoreFences> fences[2];
  std::unique_ptr<FakeAmdNavi1xSdma> engines[2];
  bool hub_hangs = false;
  bool ok = false;
};

// 10.8 "Start", bare metal, before the per-instance steps: un-halt (F32_CNTL 1 -> 0), AUTO_CTXSW_ENABLE, the three quanta (VALUE 32).
std::vector<W> pre_steps(uint32_t i, uint32_t cntl = 1u << 18) {
  const uint32_t o = kStride * i;
  return {{0x04A28u + o, 0}, {0x049F0u + o, cntl}, {0x04A30u + o, 32u << 8}, {0x04A34u + o, 32u << 8}, {0x04ABCu + o, 32u << 8}};
}
// Steps 1 to 12 of instance i as worked out from 10.8 with the registers starting at 0, except the reset values the rig pokes (UTCL1_CNTL
// 1, UTCL1_PAGE all ones) and CNTL holding AUTO_CTXSW_ENABLE from the pre-step. `rptr` is the saved read pointer.
std::vector<W> steps(const Rig& r, uint32_t i, uint64_t rptr = 0, uint64_t wptr = 0) {
  const uint32_t o = kStride * i;
  const ac::AmdCoreRing& ring = *r.rings[i];
  const uint64_t rptr_slot = ring.slot_address(ring.rptr_slot()), wptr_slot = ring.slot_address(ring.wptr_slot());
  return {
      {0x04A04u + o, 0},                                                           // 1
      {0x04B80u + o, 10u << 1},                                                    // 2: RB_SIZE = log2(4096 / 4)
      {0x04B8Cu + o, lo(rptr)}, {0x04B90u + o, hi(rptr)}, {0x04B94u + o, lo(rptr)}, {0x04B98u + o, hi(rptr)},   // 3
      {0x04C4Cu + o, lo(wptr_slot)}, {0x04C48u + o, hi(wptr_slot)}, {0x04B9Cu + o, 1u << 2},                    // 4: F32_POLL_ENABLE
      {0x04BA0u + o, hi(rptr_slot)}, {0x04BA4u + o, lo(rptr_slot)}, {0x04B80u + o, 10u << 1 | 1u << 12},        // 5
      {0x04B84u + o, lo(kRingGpu[i] >> 8)}, {0x04B88u + o, 0},                                                 // 6
      {0x04C54u + o, 1}, {0x04B94u + o, lo(wptr)}, {0x04B98u + o, hi(wptr)}, {0x04BC8u + o, 1u << 28},          // 7
      {0x04C2Cu + o, kSlots[i] << 2}, {0x03BC0u + 4 * i, kSlots[i] << 2 | 20u << 16}, {0x04C54u + o, 0},
      {0x049F0u + o, 1u << 18 | 1u << 1 | 1u << 5},                                // 8: UTC_L1_ENABLE, MIDCMD_PREEMPT_ENABLE
      {0x04A70u + o, 1u | 3u << 9 | 9u << 1},                                      // 9: RESP_MODE 3, REDO_DELAY 9
      {0x04AA0u + o, 0x00FFEFFFu},                                                 // 10: (all ones & 0x00FF0FFF) | 0xE000
      {0x04A28u + o, 0},                                                           // 11
      {0x04B80u + o, 10u << 1 | 1u << 12 | 1u},                                    // 12: RB_ENABLE
      {0x04BA8u + o, 1},                                                           //     IB_ENABLE
  };
}
std::vector<W> join(std::vector<W> a, const std::vector<W>& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

void test_offsets_and_quantum() {
  CHECK(sdma_register(1, g::kSdma0GfxRbCntl) == g::kSdma0GfxRbCntl + 0x1800);
  CHECK(sdma_register(1, g::kSdma0UcodeAddr) == g::kSdma0UcodeAddr + 0x80);   // the hypervisor block: + 0x20 dwords
  CHECK(sdma_register(1, g::kSdma0UcodeData) == g::kSdma0UcodeData + 0x80 && sdma_register(1, g::kSdma0VmCntl) == g::kSdma0VmCntl + 0x80);
  CHECK(sdma_register(0, g::kSdma0Freeze) == 0x04A2C);
  CHECK(sdma_quantum(32) == 0x2000);                        // VALUE 32, UNIT 0
  CHECK(sdma_quantum(0xFFFF) == 0xFFFF00u);
  CHECK(sdma_quantum(0x10000) == (0x8000u << 8 | 1));       // halved once
  CHECK(sdma_quantum(0x30000) == (0xC000u << 8 | 2));
  CHECK(sdma_quantum(0xFFFFFFFFu) == (0xFFFFu << 8 | 15));  // UNIT saturates
  CHECK(sdma_hdp_bit(0) == 1u << 10 && sdma_hdp_bit(1) == 1u << 11);
}

void test_start_bare_metal() {
  Rig r;
  CHECK(r.ok);
  AmdNavi1xSdma sdma(r.gc());
  CHECK(r.attach(sdma));
  CHECK(sdma.start() == SdmaStatus::kOk);
  CHECK(sdma.running(0) && sdma.running(1));
  const std::vector<W> expected = join(join(join(pre_steps(0), pre_steps(1)), steps(r, 0)), steps(r, 1));
  CHECK(r.d.bar.wrote_exactly(expected));
  // Step 14 on the model: a WRITE of 0xDEADBEEF, padded with NOPs to 16 dwords; the read pointer (bytes) came back.
  for (int i = 0; i < 2; ++i) {
    const FakeAmdNavi1xSdma& e = *r.engines[i];
    CHECK(e.doorbells == 1 && e.dropped_doorbells == 0 && e.bad_packets == 0 && e.bad_memory == 0);
    CHECK(e.of(FakeAmdNavi1xSdma::kWrite).size() == 1 && e.of(FakeAmdNavi1xSdma::kWrite)[0].words[4] == 0xDEADBEEFu);
    CHECK(e.rptr() == 64 && r.wb.read(r.rings[i]->rptr_slot()) == 64);
    CHECK(r.rings[i]->ready());
  }
  CHECK(r.doorbells.writes_to(4ull * kSlots[0]) == std::vector<uint64_t>({64}));   // the doorbell carries bytes
  CHECK(r.d.bar.violations().empty() && r.doorbells.violations().empty());
}

void test_start_virtual_function() {
  Rig r(true);
  CHECK(r.ok);
  AmdNavi1xSdma sdma(r.gc());
  CHECK(r.attach(sdma));
  CHECK(sdma.start() == SdmaStatus::kOk);
  // First: context switching off and halt; no quanta. Per instance: no step 1, no steps 8 to 11, then the un-halt and the context switch.
  const ac::AmdCoreRing& ring = *r.rings[0];
  const uint64_t rptr_slot = ring.slot_address(ring.rptr_slot()), wptr_slot = ring.slot_address(ring.wptr_slot());
  const std::vector<W> steps0 = {
      {0x04B80, 10u << 1}, {0x04B8C, 0}, {0x04B90, 0}, {0x04B94, 0}, {0x04B98, 0},
      {0x04C4C, lo(wptr_slot)}, {0x04C48, hi(wptr_slot)}, {0x04B9C, 1u << 2},
      {0x04BA0, hi(rptr_slot)}, {0x04BA4, lo(rptr_slot)}, {0x04B80, 10u << 1 | 1u << 12},
      {0x04B84, lo(kRingGpu[0] >> 8)}, {0x04B88, 0},
      {0x04C54, 1}, {0x04B94, 0}, {0x04B98, 0}, {0x04BC8, 1u << 28}, {0x04C2C, kSlots[0] << 2}, {0x03BC0, kSlots[0] << 2 | 20u << 16},
      {0x04C54, 0}, {0x04B80, 10u << 1 | 1u << 12 | 1u}, {0x04BA8, 1},
      {0x04A28, 0}, {0x049F0, 1u << 18},
  };
  std::vector<W> expected = {{0x049F0, 0}, {0x04A28, 1}, {0x049F0 + kStride, 0}, {0x04A28 + kStride, 1}};
  expected = join(expected, steps0);
  const std::vector<W> all = r.d.bar.writes();
  CHECK(all.size() >= expected.size());
  bool same = all.size() >= expected.size();
  for (size_t i = 0; same && i < expected.size(); ++i) same = all[i].offset == expected[i].offset && all[i].value == expected[i].value;
  CHECK(same);
  CHECK(r.d.bar.writes_to(g::kSdma0SemWaitFailTimerCntl).empty() && r.d.bar.writes_to(g::kSdma0Utcl1Page).empty());
  CHECK(r.d.bar.writes_to(g::kSdma0Phase0Quantum).empty() && r.d.bar.writes_to(g::kSdma0Utcl1Cntl + kStride).empty());
  CHECK(sdma.running(0) && sdma.running(1));
}

void test_ring_test_fails() {
  Rig r;
  CHECK(r.ok);
  r.engines[0]->hang = true;
  AmdNavi1xSdma sdma(r.gc());
  CHECK(r.attach(sdma));
  const uint64_t before = r.d.time.total_delay_us();
  CHECK(sdma.start() == SdmaStatus::kRingTestFailed);
  CHECK(r.d.time.total_delay_us() - before >= 100'000);   // 10.6: 100 ms in 1 us steps
  CHECK(!sdma.running(0) && !sdma.running(1) && !r.rings[0]->ready());
  // The failed instance is left with its ring disabled and halted; instance 1 was never started.
  CHECK((r.d.bar.peek(g::kSdma0GfxRbCntl) & 1) == 0 && (r.d.bar.peek(g::kSdma0GfxIbCntl) & 1) == 0);
  CHECK((r.d.bar.peek(g::kSdma0F32Cntl) & 1) == 1);
  CHECK(r.d.bar.writes_to(g::kSdma0GfxRbCntl + kStride).empty());
  // A submission on a stopped instance is refused.
  CHECK(sdma.preempt(0, 5) == SdmaStatus::kNotRunning);
  CHECK(sdma.flush_gart(0, 3, 0x1001, 10) == SdmaStatus::kNotRunning);
  CHECK(sdma.ib_test(0, ArrayView<uint32_t>(r.ib_memory.data(), r.ib_memory.size()), kIbGpu, 10) == SdmaStatus::kNotRunning);
  // Instance 1 was un-halted by the pre-steps; the failure halts it again with context switching off.
  CHECK((r.d.bar.peek(g::kSdma0F32Cntl + kStride) & 1) == 1);
  CHECK((r.d.bar.peek(g::kSdma0Cntl + kStride) & g::kSdma0Cntl_AutoCtxswEnable.mask()) == 0);
  CHECK((r.d.bar.peek(g::kSdma0Cntl) & g::kSdma0Cntl_AutoCtxswEnable.mask()) == 0);
}

// The second instance's ring test fails: the first, already running, is stopped too (nothing is left enabled).
void test_second_ring_test_fails() {
  Rig r;
  CHECK(r.ok);
  r.engines[1]->hang = true;
  AmdNavi1xSdma sdma(r.gc());
  CHECK(r.attach(sdma));
  CHECK(sdma.start() == SdmaStatus::kRingTestFailed);
  CHECK(!sdma.running(0) && !sdma.running(1) && !r.rings[0]->ready() && !r.rings[1]->ready());
  for (uint32_t i = 0; i < 2; ++i) {
    CHECK((r.d.bar.peek(g::kSdma0GfxRbCntl + i * kStride) & 1) == 0 && (r.d.bar.peek(g::kSdma0GfxIbCntl + i * kStride) & 1) == 0);
    CHECK((r.d.bar.peek(g::kSdma0F32Cntl + i * kStride) & 1) == 1);
    CHECK((r.d.bar.peek(g::kSdma0Cntl + i * kStride) & g::kSdma0Cntl_AutoCtxswEnable.mask()) == 0);
  }
  CHECK(sdma.preempt(0, 5) == SdmaStatus::kNotRunning);
}

void test_arguments() {
  Rig r;
  CHECK(r.ok);
  AmdNavi1xSdma sdma(r.gc());
  CHECK(sdma.start() == SdmaStatus::kBadArgument);   // nothing attached
  CHECK(sdma.attach(2, *r.rings[0], *r.fences[0]) == SdmaStatus::kBadArgument);
  AmdNavi1xSdma one(r.gc(), 1);
  CHECK(one.instances() == 1 && one.attach(1, *r.rings[1], *r.fences[1]) == SdmaStatus::kBadArgument);
  // A PM4 ring, a 32-bit write pointer and a 32-bit doorbell are not SDMA rings of 10.8.
  std::vector<uint32_t> memory(kRingWords, 0);
  ac::RingConfig c;
  c.type = ac::RingType::kCompute;
  c.wptr_64 = true;
  c.use_doorbell = true;
  c.doorbell_slot = kSlots[0];
  c.doorbell_64 = true;
  ac::AmdCoreRing pm4(c, ArrayView<uint32_t>(memory.data(), memory.size()), 0x91000000ull, r.wb, r.d.mmio, &r.doorbells);
  CHECK(pm4.init() == ac::RingError::kNone && sdma.attach(0, pm4, *r.fences[0]) == SdmaStatus::kBadArgument);
  c.type = ac::RingType::kSdma;
  c.wptr_64 = false;
  ac::AmdCoreRing narrow(c, ArrayView<uint32_t>(memory.data(), memory.size()), 0x91000000ull, r.wb, r.d.mmio, &r.doorbells);
  CHECK(narrow.init() == ac::RingError::kNone && sdma.attach(0, narrow, *r.fences[0]) == SdmaStatus::kBadArgument);
  c.wptr_64 = true;
  c.doorbell_64 = false;
  ac::AmdCoreRing door32(c, ArrayView<uint32_t>(memory.data(), memory.size()), 0x91000000ull, r.wb, r.d.mmio, &r.doorbells);
  CHECK(door32.init() == ac::RingError::kNone && sdma.attach(0, door32, *r.fences[0]) == SdmaStatus::kBadArgument);
  CHECK(sdma.reset_instance(0) == SdmaStatus::kBadArgument && sdma.preempt(1, 1) == SdmaStatus::kBadArgument);
  CHECK(sdma.flush_gart(0, 0, 0, 1) == SdmaStatus::kBadArgument);
  CHECK(r.d.bar.write_count() == 0);
  // An engine above 16 (17 is the kernel's MMIO engine) or a VMID above 15 refuses the VM-flush writer.
  std::vector<uint32_t> buffer(64, 0);
  ac::AmdCoreSdmaWriter w(ArrayView<uint32_t>(buffer.data(), buffer.size()), ac::SdmaVersion::k5);
  emit_sdma_vm_flush(w, 17, 0, 0);
  CHECK(!w.ok());
  ac::AmdCoreSdmaWriter w2(ArrayView<uint32_t>(buffer.data(), buffer.size()), ac::SdmaVersion::k5);
  emit_sdma_vm_flush(w2, 0, 16, 0);
  CHECK(!w2.ok());
  ac::AmdCoreSdmaWriter w3(ArrayView<uint32_t>(buffer.data(), buffer.size()), ac::SdmaVersion::k5);
  emit_sdma_hdp_flush(w3, 2);
  CHECK(!w3.ok());
}

void test_microcode() {
  Rig r;
  CHECK(r.ok);
  AmdNavi1xSdma sdma(r.gc());
  CHECK(r.attach(sdma));
  const uint8_t image[] = {0x11, 0x22, 0x33, 0x44, 0xAA, 0xBB, 0xCC, 0xDD};
  CHECK(sdma.load_microcode(1, {ConstByteView(image, sizeof(image)), 0x55}) == SdmaStatus::kOk);
  const uint32_t a = g::kSdma0UcodeAddr + 0x80, d = g::kSdma0UcodeData + 0x80;
  CHECK(r.d.bar.wrote_exactly({{g::kSdma0F32Cntl + kStride, 1}, {a, 0}, {d, 0x44332211u}, {d, 0xDDCCBBAAu}, {a, 0x55}}));
  // Not whole dwords, or empty: nothing written.
  r.d.bar.clear_log();
  CHECK(sdma.load_microcode(0, {ConstByteView(image, 6), 1}) == SdmaStatus::kBadImage);
  CHECK(sdma.load_microcode(0, {ConstByteView(), 1}) == SdmaStatus::kBadImage);
  const SdmaMicrocode bad[2] = {{ConstByteView(image, 8), 1}, {ConstByteView(image, 7), 1}};
  CHECK(sdma.start(bad) == SdmaStatus::kBadImage);
  CHECK(r.d.bar.write_count() == 0);
  // start() loads each image before the instance's pre-steps (the halt, the code, the version, then the un-halt).
  const SdmaMicrocode good[2] = {{ConstByteView(image, 8), 7}, {}};
  CHECK(sdma.start(good) == SdmaStatus::kOk);
  CHECK(r.d.bar.wrote_in_order({{g::kSdma0F32Cntl, 1}, {g::kSdma0UcodeAddr, 0}, {g::kSdma0UcodeData, 0x44332211u},
                                {g::kSdma0UcodeData, 0xDDCCBBAAu}, {g::kSdma0UcodeAddr, 7}, {g::kSdma0F32Cntl, 0}, {g::kSdma0Cntl, 1u << 18}}));
  CHECK(r.d.bar.writes_to(g::kSdma0UcodeData + 0x80).empty());   // instance 1 had no image: the PSP loaded it
}

void test_stop() {
  Rig r;
  CHECK(r.ok);
  AmdNavi1xSdma sdma(r.gc());
  CHECK(r.attach(sdma) && sdma.start() == SdmaStatus::kOk);
  r.d.bar.clear_log();
  sdma.stop();
  for (uint32_t i = 0; i < 2; ++i) {
    const uint32_t o = kStride * i;
    CHECK(r.d.bar.wrote_in_order({{g::kSdma0GfxRbCntl + o, 10u << 1 | 1u << 12}, {g::kSdma0GfxIbCntl + o, 0}, {g::kSdma0F32Cntl + o, 1},
                                  {g::kSdma0Cntl + o, 1u << 1 | 1u << 5}}));
    CHECK(!sdma.running(i) && !r.rings[i]->ready());
  }
}

void test_reset() {
  Rig r;
  CHECK(r.ok);
  AmdNavi1xSdma sdma(r.gc());
  CHECK(r.attach(sdma) && sdma.start() == SdmaStatus::kOk);
  const uint64_t wptr = r.rings[1]->write_pointer() * 4;
  // The engine stopped at byte 64; the reset restarts from there with the ring's write pointer.
  r.d.bar.clear_log();
  const uint64_t before = r.d.time.total_delay_us();
  CHECK(sdma.reset_instance(1) == SdmaStatus::kOk);
  CHECK(r.d.time.total_delay_us() - before >= 2 * kSdmaSoftResetUs);
  const uint32_t o = kStride;
  std::vector<W> expected = {
      {g::kSdma0GfxRbCntl + o, 10u << 1 | 1u << 12}, {g::kSdma0GfxIbCntl + o, 0},   // ring disabled
      {g::kSdma0Freeze + o, 1u << 4},                                                // FREEZE
      {g::kSdma0F32Cntl + o, 1},                                                     // HALT
      {g::kSdma0Cntl + o, 1u << 18 | 1u << 5},                                       // UTC_L1_ENABLE off
      {g::kGrbmSoftReset, 1u << 24}, {g::kGrbmSoftReset, 0},                         // SOFT_RESET_SDMA1 pulse
      {g::kSdma0Freeze + o, 1u << 5},                                                // FREEZE cleared (FROZEN read back as kept)
  };
  expected = join(join(expected, pre_steps(1, 1u << 18 | 1u << 5)), steps(r, 1, 64, wptr));
  std::vector<W> all = r.d.bar.writes();
  bool same = all.size() == expected.size();
  for (size_t i = 0; same && i < expected.size(); ++i) same = all[i].offset == expected[i].offset && all[i].value == expected[i].value;
  CHECK(same);
  CHECK(sdma.running(1) && r.engines[1]->of(FakeAmdNavi1xSdma::kWrite).size() == 2);   // the second ring test ran from byte 64

  // Instance 0 with FROZEN never set but STATUS1 idle: the fallback of 10.8.
  r.engines[0]->freeze_hangs = true;
  r.d.bar.poke(g::kSdma0Status1Reg, 0x3FF);
  r.d.bar.clear_log();
  CHECK(sdma.reset_instance(0) == SdmaStatus::kOk);
  CHECK(r.d.bar.wrote_in_order({{g::kGrbmSoftReset, 1u << 23}, {g::kGrbmSoftReset, 0}}));
  // Neither: 100 ms, FREEZE cleared again, the ring stays disabled and the instance stopped.
  r.d.bar.poke(g::kSdma0Status1Reg, 0x3FE);
  r.d.bar.clear_log();
  const uint64_t t0 = r.d.time.total_delay_us();
  CHECK(sdma.reset_instance(0) == SdmaStatus::kFreezeTimeout);
  CHECK(r.d.time.total_delay_us() - t0 >= kSdmaWaitUs);
  CHECK((r.d.bar.peek(g::kSdma0Freeze) & (1u << 4)) == 0 && r.d.bar.writes_to(g::kGrbmSoftReset).empty());
  CHECK(!sdma.running(0) && (r.d.bar.peek(g::kSdma0GfxRbCntl) & 1) == 0);
}

void test_preempt() {
  Rig r;
  CHECK(r.ok);
  AmdNavi1xSdma sdma(r.gc());
  CHECK(r.attach(sdma) && sdma.start() == SdmaStatus::kOk);
  r.d.bar.clear_log();
  CHECK(sdma.preempt(0, 0x1234) == SdmaStatus::kOk);
  CHECK(r.wb.read(r.rings[0]->trail_slot()) == 0x1234);
  const FakeAmdNavi1xSdma::Packet fence = r.engines[0]->of(FakeAmdNavi1xSdma::kFence).at(0);
  const uint64_t trail = r.rings[0]->slot_address(r.rings[0]->trail_slot());
  CHECK(fence.words == Words({5u | 3u << 16, lo(trail), hi(trail), 0x1234}));   // FENCE, MTYPE 3
  CHECK(r.d.bar.writes_to(g::kSdma0GfxPreempt) == std::vector<uint64_t>({1, 0}));
  // A dead engine: 100 ms, PREEMPT written back to 0.
  r.engines[1]->hang = true;
  const uint64_t t0 = r.d.time.total_delay_us();
  CHECK(sdma.preempt(1, 9) == SdmaStatus::kPreemptTimeout);
  CHECK(r.d.time.total_delay_us() - t0 >= kSdmaWaitUs);
  CHECK(r.d.bar.writes_to(g::kSdma0GfxPreempt + kStride) == std::vector<uint64_t>({1, 0}));
}

void test_ib_test() {
  Rig r;
  CHECK(r.ok);
  AmdNavi1xSdma sdma(r.gc());
  CHECK(r.attach(sdma) && sdma.start() == SdmaStatus::kOk);
  CHECK(sdma.ib_test(0, ArrayView<uint32_t>(r.ib_memory.data(), r.ib_memory.size()), kIbGpu, 1000) == SdmaStatus::kOk);
  const FakeAmdNavi1xSdma& e = *r.engines[0];
  CHECK(e.misaligned_ib == 0 && e.traps == 1 && e.bad_packets == 0);
  std::vector<FakeAmdNavi1xSdma::Packet> writes = e.of(FakeAmdNavi1xSdma::kWrite);
  CHECK(writes.size() == 2 && writes[1].from_ib && writes[1].words[4] == 0xDEADBEEFu);
  // The fence of a dead engine never lands.
  r.engines[1]->hang = true;
  CHECK(sdma.ib_test(1, ArrayView<uint32_t>(r.ib_memory.data(), r.ib_memory.size()), kIbGpu, 5) == SdmaStatus::kFenceTimeout);
  CHECK(!sdma.running(1));
}

void test_gart_flush() {
  Rig r;
  CHECK(r.ok);
  AmdNavi1xSdma sdma(r.gc());
  CHECK(r.attach(sdma) && sdma.start() == SdmaStatus::kOk);
  constexpr uint64_t kPde = 0x0000000123400001ull;   // GART root | VALID
  constexpr uint32_t kEngine = 5;
  CHECK(sdma.flush_gart(0, kEngine, kPde, 1000) == SdmaStatus::kOk);
  const FakeAmdNavi1xSdma& e = *r.engines[0];
  std::vector<FakeAmdNavi1xSdma::Packet> srbm = e.of(FakeAmdNavi1xSdma::kSrbmWrite);
  CHECK(srbm.size() == 3);
  // SRBM_WRITE: header op 14 with byte enable 0xF in bits 31:28; register dword index; value.
  CHECK(srbm[0].words == Words({0xF000000Eu, g::kGcvmContext0PageTableBaseAddrLo32 / 4, 0x23400001u}));
  CHECK(srbm[1].words == Words({0xF000000Eu, g::kGcvmContext0PageTableBaseAddrHi32 / 4, 0x1u}));
  CHECK(srbm[2].words == Words({0xF000000Eu, g::kGcvmInvalidateEng0Req / 4 + kEngine, 0x00F80001u}));
  // POLL_REGMEM on the ACK register: FUNC 3, register (no MEM_POLL), address index << 2, reference = mask = bit 0, interval 10, retry 0xFFF.
  const FakeAmdNavi1xSdma::Packet poll = e.of(FakeAmdNavi1xSdma::kPoll).at(0);
  CHECK(poll.words == Words({8u | 3u << 28, (g::kGcvmInvalidateEng0Ack / 4 + kEngine) << 2, 0, 1, 1, 10u | 0xFFFu << 16}));
  CHECK(r.d.bar.peek(g::kGcvmContext0PageTableBaseAddrLo32) == 0x23400001u);
  CHECK(r.wb.read(r.rings[0]->fence_slot()) == 1 && e.traps == 1);

  // Through the memory controller: a GFXHUB VMID 0 flush takes the SDMA route; nothing goes to engine 17 by MMIO.
  AmdNavi1xGmc gmc(r.gc());
  AmdNavi1xSdmaGartFlush route(sdma, 0, kEngine, kPde, 1000);
  gmc.set_gart_flush(&route);
  r.d.bar.clear_log();
  CHECK(gmc.flush_tlb(Hub::kGfx, 0) == GmcStatus::kOk);
  CHECK(r.d.bar.writes_to(g::kGcvmInvalidateEng0Req + 4 * kKernelEngine).empty());
  CHECK(r.d.bar.writes_to(g::kGcvmInvalidateEng0Req + 4 * kEngine) == std::vector<uint64_t>({0x00F80001u}));
  CHECK(r.wb.read(r.rings[0]->fence_slot()) == 2);
  // A hub that never acknowledges stalls the engine: the job's fence times out and the GMC reports the SDMA route failed.
  r.hub_hangs = true;
  r.d.bar.poke(g::kGcvmInvalidateEng0Ack + 4 * kEngine, 0);
  AmdNavi1xSdmaGartFlush slow(sdma, 0, kEngine, kPde, 3);
  gmc.set_gart_flush(&slow);
  CHECK(gmc.flush_tlb(Hub::kGfx, 0) == GmcStatus::kSdmaFailed);
  CHECK(r.engines[0]->stalled);
  // Once the instance stops, the route reports not ready and the GMC flushes directly.
  sdma.stop();
  CHECK(!slow.gart_flush_ready());
  r.hub_hangs = false;
  CHECK(gmc.flush_tlb(Hub::kGfx, 0) == GmcStatus::kOk);
  CHECK(r.d.bar.writes_to(g::kGcvmInvalidateEng0Req + 4 * kKernelEngine).size() == 1);
}

void test_hdp_flush_packet() {
  std::vector<uint32_t> buffer(16, 0);
  ac::AmdCoreSdmaWriter w(ArrayView<uint32_t>(buffer.data(), buffer.size()), ac::SdmaVersion::k5);
  emit_sdma_hdp_flush(w, 1);
  CHECK(w.ok() && w.written() == kSdmaHdpFlushWords);
  // HDP_FLUSH (26), FUNC 3; address low = DONE index << 2, high = REQ index << 2; reference = mask = SDMA1 (bit 11); interval 10, retry 0xFFF.
  CHECK(Words(buffer.begin(), buffer.begin() + 6) ==
        Words({8u | 1u << 26 | 3u << 28, reg::nbio::kBifBxPfGpuHdpFlushDone, reg::nbio::kBifBxPfGpuHdpFlushReq, 1u << 11, 1u << 11,
               10u | 0xFFFu << 16}));
  std::vector<uint32_t> flush(16, 0);
  ac::AmdCoreSdmaWriter v(ArrayView<uint32_t>(flush.data(), flush.size()), ac::SdmaVersion::k5);
  emit_sdma_vm_flush(v, 2, 7, 0x0000000500000001ull, 1);
  CHECK(v.ok() && v.written() == kSdmaVmFlushWords);
  CHECK(flush[1] == (g::kGcvmContext0PageTableBaseAddrLo32 + 8 * 7) / 4 && flush[4] == (g::kGcvmContext0PageTableBaseAddrHi32 + 8 * 7) / 4);
  CHECK(flush[5] == 5 && flush[8] == invalidate_request(7, 1) && flush[12] == 1u << 7 && flush[13] == 1u << 7);
}

void test_threads() {
  Rig r;
  CHECK(r.ok);
  AmdNavi1xSdma sdma(r.gc());
  CHECK(r.attach(sdma) && sdma.start() == SdmaStatus::kOk);
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&sdma, &failures, t] {
      for (int i = 0; i < 25; ++i) {
        const SdmaStatus s = (t & 1) ? sdma.preempt(1, static_cast<uint32_t>(t * 100 + i)) : sdma.flush_gart(0, 4, 0x1001, 1000);
        if (s != SdmaStatus::kOk) ++failures;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(failures.load() == 0);
  CHECK(r.wb.read(r.rings[0]->fence_slot()) == 50 && r.engines[0]->bad_packets == 0 && r.engines[1]->bad_packets == 0);
}

}  // namespace

int main() {
  test_offsets_and_quantum();
  test_start_bare_metal();
  test_start_virtual_function();
  test_ring_test_fails();
  test_second_ring_test_fails();
  test_arguments();
  test_microcode();
  test_stop();
  test_reset();
  test_preempt();
  test_ib_test();
  test_gart_flush();
  test_hdp_flush_packet();
  test_threads();
  if (g_failed != 0) {
    printf("AmdNavi1xSdmaTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xSdmaTest: all passed\n");
  return 0;
}

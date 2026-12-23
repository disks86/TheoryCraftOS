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

// Host test of the rest of Navi1x.md 10.7: the soft-reset plan for every busy bit the document names and for the bits it does not, the
// exact reset sequence (RLC stop, graphics and compute halt, the pulse with read-backs and 50 us waits), an idle core, a dead device, a
// virtual function whose guarded CP_ME_CNTL write is refused, the wait for idle (in time, never, dead), and the graphics preemption through
// the KIQ against the command-processor model (the UNMAP_QUEUES words, the fence, a preemption that never ends, a dead KIQ, a ring without
// a doorbell).
#include <stdio.h>
#include <memory>
#include <vector>
#include "FakeAmdNavi1xCp.hpp"
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDoorbells.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGfxReset.hpp"

using namespace hardware::amd_navi1x;
namespace ac = hardware::amd_core;
using navi1xtest::FakeAmdNavi1xCp;
using navi1xtest::FakeAmdNavi1xDevice;
namespace g = reg::gc;
using Words = std::vector<uint32_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kCpRst = 1u << 0, kRlcRst = 1u << 2, kGfxRst = 1u << 16;

void test_plan() {
  // Every busy bit 10.7 names plans CP | GFX.
  const uint32_t named[] = {25 /*PA*/, 24 /*SC*/, 23 /*BCI*/, 20 /*SX*/, 14 /*TA*/, 26 /*DB*/, 30 /*CB*/, 21 /*GE*/, 22 /*SPI*/, 29 /*CP*/,
                            28 /*CP coherency*/};
  for (uint32_t bit : named) CHECK(plan_gfx_soft_reset(1u << bit, 0) == (kCpRst | kGfxRst));
  // The others plan nothing (GUI_ACTIVE alone, GDS, GE without DMA, the clean flags).
  const uint32_t others[] = {31, 15, 16, 12, 13, 9, 5};
  for (uint32_t bit : others) CHECK(plan_gfx_soft_reset(1u << bit, 0) == 0);
  CHECK(plan_gfx_soft_reset(0, 1u << 24) == kRlcRst);   // GRBM_STATUS2.RLC_BUSY
  CHECK(plan_gfx_soft_reset(1u << 29, 1u << 24) == (kCpRst | kGfxRst | kRlcRst));
  CHECK(plan_gfx_soft_reset(0, ~(1u << 24)) == 0);
}

void test_soft_reset() {
  {
    FakeAmdNavi1xDevice d;
    uint32_t planned = 7;
    CHECK(soft_reset_gfx(d.gc, &planned) == GfxResetStatus::kIdle && planned == 0);
    CHECK(d.bar.write_count() == 0);
  }
  {
    FakeAmdNavi1xDevice d;
    d.bar.poke(g::kGrbmStatus, 1u << 29 | 1u << 31);   // CP busy
    d.bar.poke(g::kGrbmStatus2, 1u << 24);             // RLC busy
    d.bar.poke(g::kCpMeCntl, 0x00000001u);             // a bit outside the halts is kept
    uint32_t planned = 0;
    const uint64_t before = d.time.total_delay_us();
    CHECK(soft_reset_gfx(d.gc, &planned) == GfxResetStatus::kOk && planned == (kCpRst | kGfxRst | kRlcRst));
    const uint32_t halts = g::kCpMeCntl_MeHalt.mask() | g::kCpMeCntl_PfpHalt.mask() | g::kCpMeCntl_CeHalt.mask();
    const uint32_t mec = g::kCpMecCntl_MecMe1Halt.mask() | g::kCpMecCntl_MecMe2Halt.mask();
    CHECK(d.bar.wrote_exactly({{g::kRlcCntl, 0}, {g::kCpMeCntl, 1u | halts}, {g::kCpMecCntl, mec}, {g::kGrbmSoftReset, 0x10005u},
                               {g::kGrbmSoftReset, 0}}));
    CHECK(d.time.total_delay_us() - before >= 50 + 2 * kSoftResetSettleUs);   // the compute halt's 50 us and the two settles
    // Read back after each edge (posting reads).
    CHECK(d.bar.read_count(g::kGrbmSoftReset) >= 4);
  }
  {
    FakeAmdNavi1xDevice d;
    d.bar.set_dead(true);
    CHECK(soft_reset_gfx(d.gc) == GfxResetStatus::kDeviceLost);
    CHECK(d.bar.write_count() == 0);
  }
  {
    // A virtual function whose RLC refuses the guarded CP_ME_CNTL write: nothing is pulsed.
    FakeAmdNavi1xDevice d;
    ac::RlcgRegisters regs;
    regs.scratch0 = 0x100, regs.scratch1 = 0x101, regs.scratch2 = 0x102, regs.scratch3 = 0x103;
    regs.grbm_gfx_index = g::kGrbmGfxIndex / 4, regs.grbm_gfx_cntl = g::kGrbmGfxCntl / 4, regs.spare_int = 0x104;
    d.bar.define(0x101 * 4).on_write([&](uint64_t) { d.bar.poke(0x101 * 4, 0x04000000u); });
    ac::AmdCoreRlcg rlcg(d.mmio, regs);
    AmdNavi1xGc vf(d.mmio, &rlcg);
    d.bar.poke(g::kGrbmStatus, 1u << 25);
    CHECK(soft_reset_gfx(vf) == GfxResetStatus::kGuardedWriteFailed);
    CHECK(d.bar.writes_to(g::kGrbmSoftReset).empty());
  }
}

void test_wait_for_idle() {
  {
    FakeAmdNavi1xDevice d;
    d.bar.poke(g::kGrbmStatus, 1u << 31);
    d.time.at(500, [&d] { d.bar.poke(g::kGrbmStatus, 0); });
    CHECK(wait_for_gfx_idle(d.gc));
    CHECK(d.time.total_delay_us() >= 500 && d.time.total_delay_us() < 1000);
  }
  {
    FakeAmdNavi1xDevice d;
    d.bar.poke(g::kGrbmStatus, 1u << 31 | 1u << 29);
    CHECK(!wait_for_gfx_idle(d.gc));
    CHECK(d.time.total_delay_us() >= kIdleTimeoutUs);
  }
  {
    FakeAmdNavi1xDevice d;
    d.bar.set_dead(true);
    CHECK(!wait_for_gfx_idle(d.gc, 10));
  }
  {
    FakeAmdNavi1xDevice d;   // other busy bits without GUI_ACTIVE: idle
    d.bar.poke(g::kGrbmStatus, 1u << 29);
    CHECK(wait_for_gfx_idle(d.gc));
  }
}

constexpr uint64_t kWbGpu = 0x0000004580000000ull;
constexpr uint64_t kKiqGpu = 0x90000000ull, kGfxGpu = 0x90100000ull;
constexpr uint32_t kRingWords = 1024;
constexpr CpFirmware kFw{0x46, 27, 0x68, 27, 0x5B, 27};
constexpr uint32_t header(uint8_t opcode, uint32_t payload) { return 0xC0000000u | (payload - 1) << 16 | uint32_t{opcode} << 8; }
constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

struct Rig {
  Rig()
      : wb_memory(ac::AmdCoreWriteback::kWords, 0),
        wb(ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWbGpu),
        doorbells("doorbells", 0x1000),
        kiq_memory(kRingWords, 0),
        gfx_memory(kRingWords, 0),
        kiq_ring(config(ac::RingType::kKiq, doorbell::slot(doorbell::kKiq)), ArrayView<uint32_t>(kiq_memory.data(), kRingWords), kKiqGpu,
                 wb, d.mmio, &doorbells),
        gfx_ring(config(ac::RingType::kGfx, doorbell::slot(doorbell::kGfxRingFirst)), ArrayView<uint32_t>(gfx_memory.data(), kRingWords),
                 kGfxGpu, wb, d.mmio, &doorbells),
        cp(kiq_memory.data(), kRingWords, d.bar, [this](uint64_t address) -> uint32_t* {
          if (address < kWbGpu || address >= kWbGpu + 4ull * wb_memory.size() || (address & 3) != 0) return nullptr;
          return &wb_memory[(address - kWbGpu) / 4];
        }) {
    ok = kiq_ring.init() == ac::RingError::kNone && gfx_ring.init() == ac::RingError::kNone;
    fences = std::make_unique<ac::AmdCoreFences>(wb, kiq_ring.fence_slot(), ac::ring_defaults(ac::RingType::kKiq).hw_submissions, d.time);
    cp.set_read_pointer_slot(&wb_memory[kiq_ring.rptr_slot()]);
    doorbells.define(0).on_write([this](uint64_t value) { cp.doorbell(value); });
  }
  static ac::RingConfig config(ac::RingType type, uint32_t slot) {
    ac::RingConfig c;
    c.type = type;
    c.use_doorbell = true;
    c.doorbell_slot = slot;
    return c;
  }
  FakeAmdNavi1xDevice d;
  std::vector<uint32_t> wb_memory;
  ac::AmdCoreWriteback wb;
  drivertest::RegisterModel doorbells;
  std::vector<uint32_t> kiq_memory, gfx_memory;
  ac::AmdCoreRing kiq_ring, gfx_ring;
  std::unique_ptr<ac::AmdCoreFences> fences;
  FakeAmdNavi1xCp cp;
  bool ok = false;
};

void test_preempt() {
  {
    Rig r;
    CHECK(r.ok);
    AmdNavi1xKiq kiq(r.kiq_ring, *r.fences, r.d.time, kFw);
    CHECK(preempt_gfx_queue(kiq, r.gfx_ring, 0x77, r.d.time) == PreemptStatus::kOk);
    const uint64_t trail = r.gfx_ring.slot_address(r.gfx_ring.trail_slot());
    // UNMAP_QUEUES: ACTION 3, QUEUE_SEL 0, ENGINE_SEL 4 (graphics) << 26, NUM_QUEUES 1 << 29; doorbell slot 0x116 << 2; fence; sequence.
    CHECK(r.cp.of(FakeAmdNavi1xCp::kUnmapQueues).at(0).words ==
          Words({header(0xA3, 5), 3u | 4u << 26 | 1u << 29, 0x116u << 2, lo(trail), hi(trail), 0x77}));
    CHECK(r.wb.read(r.gfx_ring.trail_slot()) == 0x77);
  }
  {
    Rig r;
    CHECK(r.ok);
    r.cp.preempt_hangs = true;
    AmdNavi1xKiq kiq(r.kiq_ring, *r.fences, r.d.time, kFw);
    const uint64_t before = r.d.time.total_delay_us();
    CHECK(preempt_gfx_queue(kiq, r.gfx_ring, 5, r.d.time) == PreemptStatus::kTimeout);
    CHECK(r.d.time.total_delay_us() - before >= kPreemptTimeoutUs);
  }
  {
    Rig r;
    CHECK(r.ok);
    r.cp.hang = true;   // the KIQ itself does not run
    AmdNavi1xKiq kiq(r.kiq_ring, *r.fences, r.d.time, kFw);
    CHECK(preempt_gfx_queue(kiq, r.gfx_ring, 5, r.d.time) == PreemptStatus::kKiqFailed);
  }
  {
    Rig r;
    CHECK(r.ok);
    AmdNavi1xKiq kiq(r.kiq_ring, *r.fences, r.d.time, kFw);
    std::vector<uint32_t> memory(kRingWords, 0);
    ac::RingConfig c;
    c.type = ac::RingType::kGfx;
    c.wptr_reg = g::kCpRb0Wptr / 4;
    ac::AmdCoreRing legacy(c, ArrayView<uint32_t>(memory.data(), memory.size()), 0x90200000ull, r.wb, r.d.mmio, nullptr);
    CHECK(legacy.init() == ac::RingError::kNone);
    CHECK(preempt_gfx_queue(kiq, legacy, 5, r.d.time) == PreemptStatus::kBadArgument);
    CHECK(r.cp.packets.empty());
  }
}

}  // namespace

int main() {
  test_plan();
  test_soft_reset();
  test_wait_for_idle();
  test_preempt();
  if (g_failed != 0) {
    printf("AmdNavi1xGfxResetTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xGfxResetTest: all passed\n");
  return 0;
}

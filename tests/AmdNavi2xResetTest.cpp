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

// Register-model test of the graphics-core resets of GC 10.3 (docs/Hardware/AMD/Navi2x.md 10.2, Navi1x.md 10.7) and of the GPU clock
// counter (15.2): the soft-reset plan for every busy bit of 10.2 (RLC_BUSY at bit 26 of GRBM_STATUS2, also for GC 10.3.7, and bit 24
// never), the order of the reset (RLC stop, halts, pulse with read-backs and 50 us waits), the wait for idle, the compute and graphics
// queue resets with their selections and time-outs, and the clock-counter read with a carry between the two upper reads, on the
// discrete location and on a chip whose SMUIO base comes from discovery; dead-device paths.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xClock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfxReset.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi2x;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBytes = 0x80000;
// Byte offsets (KernelRegisters 1).
constexpr uint64_t kGrbmStatus = 0x08010, kGrbmStatus2 = 0x08008, kGrbmSoftReset = 0x08020, kGrbmGfxIndex = 0x30800;
constexpr uint64_t kGrbmGfxCntl = 0x08088, kRlcCntl = 0x3B000, kCpMeCntl = 0x086D8, kCpMecCntl = 0x086D4;
constexpr uint64_t kCpHqdActive = 0x0C82C, kCpHqdDequeue = 0x0C884, kSpiQueueReset = 0x0C76C, kCpVmidReset = 0x0C2CC;
constexpr uint64_t kCpGfxHqdActive = 0x0C380;

struct Rig {
  explicit Rig(Chip chip = Chip::kNavi21) : bar("bar", kBarBytes), mmio(bar, time), gfx(mmio, *chip_info(chip)) {}
  RegisterModel bar;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
  AmdNavi2xGfx gfx;
};

uint64_t index_of(const RegisterModel& m, uint64_t offset, uint64_t value) {
  const std::vector<RegisterModel::Write> all = m.writes();
  for (uint64_t i = 0; i < all.size(); ++i)
    if (all[i].offset == offset && all[i].value == value) return i;
  return ~uint64_t{0};
}

void test_offsets() {
  // The generated locations the reset uses are those of the companion.
  Rig rig;
  CHECK_EQ(uint64_t{rig.gfx.word(reg::gc::kGrbmStatus)} * 4, kGrbmStatus);
  CHECK_EQ(uint64_t{rig.gfx.word(reg::gc::kGrbmSoftReset)} * 4, kGrbmSoftReset);
  CHECK_EQ(uint64_t{rig.gfx.word(reg::gc::kCpVmidReset)} * 4, kCpVmidReset);
  CHECK_EQ(uint64_t{rig.gfx.word(reg::gc::kCpHqdDequeueRequest)} * 4, kCpHqdDequeue);
  CHECK_EQ(uint64_t{rig.gfx.word(reg::gc::kCpGfxHqdActive)} * 4, kCpGfxHqdActive);
  CHECK_EQ(uint64_t{rig.gfx.word(reg::gc::kGrbmGfxIndex)} * 4, kGrbmGfxIndex);
  CHECK_EQ(uint64_t{rig.gfx.word(reg::gc::kRlcCntl)} * 4, kRlcCntl);
}

void test_plan() {
  // 10.2: PA 25, SC 24, BCI 23, SX 20, TA 14, DB 26, CB 30, GDS 15, SPI 22, GE_BUSY_NO_DMA 16 -> CP | GFX.
  for (uint32_t bit : {25u, 24u, 23u, 20u, 14u, 26u, 30u, 15u, 22u, 16u}) {
    CHECK_EQ(soft_reset_plan(1u << bit, 0), kSoftResetCp | kSoftResetGfx);
  }
  // CP_BUSY 29, CP_COHERENCY_BUSY 28 -> CP only.
  CHECK_EQ(soft_reset_plan(1u << 29, 0), kSoftResetCp);
  CHECK_EQ(soft_reset_plan(1u << 28, 0), kSoftResetCp);
  // GUI_ACTIVE (31), GE_BUSY (21) and the clean bits alone plan nothing.
  CHECK_EQ(soft_reset_plan((1u << 31) | (1u << 21) | (1u << 12) | (1u << 13), 0), 0);
  // RLC_BUSY is bit 26 of GRBM_STATUS2; bit 24 (SDMA2_RQ_PENDING) is not.
  CHECK_EQ(soft_reset_plan(0, 1u << 26), kSoftResetRlc);
  CHECK_EQ(soft_reset_plan(0, 1u << 24), 0);
  CHECK_EQ(soft_reset_plan(1u << 30, 1u << 26), kSoftResetCp | kSoftResetGfx | kSoftResetRlc);
  CHECK_EQ(kSoftResetCp | kSoftResetGfx | kSoftResetRlc, 0x10005u);
  for (Chip chip : {Chip::kNavi21, Chip::kMendocino}) {
    Rig rig(chip);
    rig.bar.poke(kGrbmStatus, 1u << 25);
    rig.bar.poke(kGrbmStatus2, 1u << 26);
    uint32_t plan = 0;
    CHECK(plan_soft_reset(rig.gfx, &plan) == GfxStatus::kOk);
    CHECK_EQ(plan, 0x10005u);
  }
  Rig dead;
  dead.bar.set_dead(true);
  uint32_t plan = 7;
  CHECK(plan_soft_reset(dead.gfx, &plan) == GfxStatus::kDeviceLost);
  CHECK_EQ(plan, 7);
}

void test_soft_reset() {
  Rig rig;
  rig.bar.poke(kRlcCntl, 1);
  CHECK(soft_reset(rig.gfx, 0) == GfxStatus::kOk);
  CHECK(rig.bar.writes().empty());
  CHECK(soft_reset(rig.gfx, 1u << 23) == GfxStatus::kBadArgument);
  CHECK(rig.bar.writes().empty());
  const uint64_t delays = rig.time.total_delay_us();
  CHECK(soft_reset(rig.gfx, kSoftResetCp | kSoftResetGfx) == GfxStatus::kOk);
  const uint64_t rlc = index_of(rig.bar, kRlcCntl, 0);
  const uint64_t me = index_of(rig.bar, kCpMeCntl, 0x15000000);   // ME 28, PFP 26, CE 24
  const uint64_t mec = index_of(rig.bar, kCpMecCntl, 0x50000000);   // MEC_ME1_HALT 30, MEC_ME2_HALT 28
  const uint64_t set = index_of(rig.bar, kGrbmSoftReset, 0x10001);
  const uint64_t clear = index_of(rig.bar, kGrbmSoftReset, 0);
  CHECK(rlc < me && me < mec && mec < set && set < clear && clear != ~uint64_t{0});
  CHECK_EQ(rig.bar.writes_to(kGrbmSoftReset).size(), 2);
  CHECK(rig.bar.read_count(kGrbmSoftReset) >= 2);   // read back after the set and after the clear
  CHECK(rig.time.total_delay_us() - delays >= 100);
  Rig dead;
  dead.bar.set_dead(true);
  CHECK(soft_reset(dead.gfx, kSoftResetCp) == GfxStatus::kDeviceLost);
}

void test_idle_and_queues() {
  {
    Rig rig;
    rig.bar.define(kGrbmStatus).script({0x80000000u, 0x80000000u, 0});
    CHECK(wait_gfx_idle(rig.gfx) == GfxStatus::kOk);
    rig.bar.define(kGrbmStatus).reset_value(0x80000000u);
    CHECK(wait_gfx_idle(rig.gfx) == GfxStatus::kTimeout);
  }
  {
    // Compute: selection of ME 1 pipe 2 queue 5, dequeue 2, SPI reset, poll ACTIVE, deselect.
    Rig rig;
    rig.bar.define(kCpHqdActive).script({1, 1, 0});
    CHECK(reset_compute_queue(rig.gfx, 1, 2, 5) == GfxStatus::kOk);
    const std::vector<uint64_t> cntl = rig.bar.writes_to(kGrbmGfxCntl);
    CHECK(cntl.size() == 2 && cntl[0] == ((5u << 8) | (1u << 2) | 2u) && cntl[1] == 0);   // PIPEID [1:0], MEID [3:2], QUEUEID [10:8]
    CHECK_EQ(rig.bar.peek(kCpHqdDequeue), 2);
    CHECK_EQ(rig.bar.peek(kSpiQueueReset), 1);
    CHECK(index_of(rig.bar, kCpHqdDequeue, 2) < index_of(rig.bar, kSpiQueueReset, 1));
    CHECK(index_of(rig.bar, kSpiQueueReset, 1) < index_of(rig.bar, kGrbmGfxCntl, 0));
    CHECK(reset_compute_queue(rig.gfx, 0, 0, 0) == GfxStatus::kBadArgument);
    CHECK(reset_compute_queue(rig.gfx, 3, 0, 0) == GfxStatus::kBadArgument);
    CHECK(reset_compute_queue(rig.gfx, 1, 4, 0) == GfxStatus::kBadArgument);
    CHECK(reset_compute_queue(rig.gfx, 1, 0, 8) == GfxStatus::kBadArgument);
    rig.bar.define(kCpHqdActive).reset_value(1);
    CHECK(reset_compute_queue(rig.gfx, 2, 0, 0) == GfxStatus::kTimeout);
    CHECK_EQ(rig.bar.writes_to(kGrbmGfxCntl).back(), 0);   // deselected after a time-out too
  }
  {
    // Graphics: pipe 1 queue 0 of VMID 9: broadcast, CP_VMID_RESET = 1 << 9 | PIPE1_QUEUES (1 << 0) << 24, select, poll.
    Rig rig;
    rig.bar.define(kCpGfxHqdActive).script({1, 0});
    CHECK(reset_graphics_queue(rig.gfx, 1, 0, 9) == GfxStatus::kOk);
    CHECK_EQ(rig.bar.peek(kCpVmidReset), (1u << 9) | (1u << 24));
    CHECK(index_of(rig.bar, kGrbmGfxIndex, 0xE0000000u) < index_of(rig.bar, kCpVmidReset, (1u << 9) | (1u << 24)));
    const std::vector<uint64_t> cntl = rig.bar.writes_to(kGrbmGfxCntl);
    CHECK(cntl.size() == 2 && cntl[0] == 1u && cntl[1] == 0);
    CHECK(reset_graphics_queue(rig.gfx, 0, 3, 2) == GfxStatus::kOk);
    CHECK_EQ(rig.bar.peek(kCpVmidReset), (1u << 2) | (1u << 19));   // PIPE0_QUEUES [23:16]
    CHECK(reset_graphics_queue(rig.gfx, 2, 0, 0) == GfxStatus::kBadArgument);
    CHECK(reset_graphics_queue(rig.gfx, 0, 8, 0) == GfxStatus::kBadArgument);
    CHECK(reset_graphics_queue(rig.gfx, 0, 0, 16) == GfxStatus::kBadArgument);
    rig.bar.set_dead(true);
    CHECK(reset_graphics_queue(rig.gfx, 0, 0, 1) == GfxStatus::kDeviceLost);
  }
}

void test_clock() {
  // Navi 21: SMUIO segment 1 base 0x16A00, offsets 0x0102 / 0x0103 -> MMIO 0x5AC08 / 0x5AC0C.
  Rig rig;
  Navi2xIdentity id;
  id.info = chip_info(Chip::kNavi21);
  clock_counter_words(*id.info, 0x16A00, &id.clock_upper_word, &id.clock_lower_word);
  CHECK_EQ(uint64_t{id.clock_upper_word} * 4, 0x5AC08);
  CHECK_EQ(uint64_t{id.clock_lower_word} * 4, 0x5AC0C);
  rig.bar.poke(0x5AC08, 0x12);
  rig.bar.poke(0x5AC0C, 0x89ABCDEF);
  uint64_t ticks = 0;
  CHECK(read_gpu_clock(rig.mmio, id, &ticks));
  CHECK_EQ(ticks, 0x1289ABCDEFull);
  CHECK_EQ(rig.bar.read_count(0x5AC0C), 1);   // no carry: one lower read
  // A carry between the two upper reads: the lower half is read again and paired with the second upper value.
  rig.bar.define(0x5AC08).script({0x12, 0x13});
  rig.bar.define(0x5AC0C).script({0xFFFFFFF0u, 0x00000004u});
  CHECK(read_gpu_clock(rig.mmio, id, &ticks));
  CHECK_EQ(ticks, 0x1300000004ull);
  CHECK_EQ(gpu_clock_ns(100), 1000);
  CHECK_EQ(gpu_clock_ns(~uint64_t{0}), ~uint64_t{0});
  // GC 10.3.6: offsets 0x2D / 0x2E over the discovered base.
  Navi2xIdentity raphael;
  raphael.info = chip_info(Chip::kRaphael);
  clock_counter_words(*raphael.info, 0x16B00, &raphael.clock_upper_word, &raphael.clock_lower_word);
  CHECK_EQ(raphael.clock_upper_word, 0x16B00u + 0x2D);
  CHECK_EQ(raphael.clock_lower_word, 0x16B00u + 0x2E);
  rig.bar.poke(uint64_t{raphael.clock_upper_word} * 4, 1);
  rig.bar.poke(uint64_t{raphael.clock_lower_word} * 4, 2);
  CHECK(read_gpu_clock(rig.mmio, raphael, &ticks));
  CHECK_EQ(ticks, 0x100000002ull);
  // Van Gogh: 0x25 / 0x26 -> MMIO 0x5A894 / 0x5A898.
  Navi2xIdentity vangogh;
  vangogh.info = chip_info(Chip::kVanGogh);
  clock_counter_words(*vangogh.info, 0x16A00, &vangogh.clock_upper_word, &vangogh.clock_lower_word);
  CHECK_EQ(uint64_t{vangogh.clock_upper_word} * 4, 0x5A894);
  CHECK_EQ(uint64_t{vangogh.clock_lower_word} * 4, 0x5A898);
  // No words, or a dead device.
  Navi2xIdentity none;
  CHECK(!read_gpu_clock(rig.mmio, none, &ticks));
  rig.bar.set_dead(true);
  ticks = 5;
  CHECK(!read_gpu_clock(rig.mmio, id, &ticks));
  CHECK_EQ(ticks, 5);
}

}  // namespace

int main() {
  test_offsets();
  test_plan();
  test_soft_reset();
  test_idle_and_queues();
  test_clock();
  if (g_failed) {
    printf("AmdNavi2xResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xResetTest: all passed\n");
  return 0;
}

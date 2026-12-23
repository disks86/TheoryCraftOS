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

// Host test of the copy engines (docs/Hardware/AMD/SouthernSeaIslands.md 7.10, 7.11, 9.3, 9.4, 10.8, 10.9) against FakeAmdSiGpu, FakeAmdSiVram,
// DmaArena memory and the engine model of FakeAmdSiDma.hpp. Covered: the stop, soft reset, microcode load and ring set-up of both
// generations register by register, the ring and IB tests with their failures, the 8-word padding and the byte-offset pointers, a full
// ring and wrap-around, rings without write-back, page tables updated by the engine (generated, written and copied entries) and read back
// through the walker of FakeAmdSiVram, the TLB flush from the DMA ring, several submitting threads, and allocation failures.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdSiDma.hpp"
#include "FakeAmdSiFirmware.hpp"
#include "FakeAmdSiGpu.hpp"
#include "FakeAmdSiVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDma.hpp"

using namespace hardware::amd_si;
using amdsitest::FakeAmdSiDma;
using amdsitest::FakeAmdSiGpu;
using amdsitest::FakeAmdSiVram;
using amdsitest::Gen;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kVramMc = 0x0;
constexpr uint64_t kGartStart = 0x100000000ull;

struct Rig {
  Rig(Gen gen, Chip chip)
      : gpu(gen), access(gpu.bar, gen == Gen::Gfx6 ? Generation::Gfx6 : Generation::Gfx7, time), vm(access, chip), window(kVramMc, 4 << 20),
        vram(window, kVramMc, 1ull << 30), gart(vram, vm), model(gpu.bar, window, gen == Gen::Gfx7, 1ull << 30), firmware(heap), chip(chip) {
    if (!vram.reset(0x10000) || !gart.create(kGartStart, 64 << 20)) abort();
    gpu.bar.poke(0x153C, gart.table() >> 12);
    gpu.bar.poke(0x155C, kGartStart >> 12);
  }
  bool gfx7() const { return access.generation() == Generation::Gfx7; }
  // amdgpu files for a GFX7 chip; `sdma1` adds the second engine's own image.
  bool load_firmware(bool sdma1) {
    const std::string prefix = std::string("amdgpu/") + chip_info(chip).firmware + "_";
    using amdsitest::firmware_container;
    files.add(prefix + "pfp.bin", firmware_container({1, 0, 0}, 4, 0x11, 0x01000000));
    files.add(prefix + "me.bin", firmware_container({1, 0, 0}, 4, 0x12, 0x02000000));
    files.add(prefix + "ce.bin", firmware_container({1, 0, 0}, 4, 0x13, 0x03000000));
    files.add(prefix + "mec.bin", firmware_container({1, 0, 0}, 6, 0x14, 0x05000000));
    files.add(prefix + "rlc.bin", firmware_container({1, 0, 0, 0, 0}, 4, 0x16, 0x04000000));
    files.add(prefix + "sdma.bin", firmware_container({9, 1, 2, 3}, 8, 0x17, 0x07000000));
    if (sdma1) files.add(prefix + "sdma1.bin", firmware_container({9, 1, 2, 3}, 5, 0x18, 0x08000000));
    hardware::driver::MemoryFirmwareSource source = files.source();
    FirmwareSelection s;
    s.chip = chip;
    return firmware.load(source, s, true).error == FirmwareError::None;
  }
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access;
  AmdSiVm vm;
  FakeAmdSiVram window;
  AmdSiVram vram;
  AmdSiGart gart;
  FakeAmdSiDma model;
  amdsitest::TestAllocator heap;
  AmdSiFirmware firmware;
  amdsitest::FirmwareFiles files;
  Chip chip;
  drivertest::DmaArena arena;
};

uint64_t last(const FakeAmdSiGpu& gpu, uint32_t reg) {
  const std::vector<uint64_t> w = gpu.bar.writes_to(reg);
  return w.empty() ? 0xBAD0BAD0BADull : w.back();
}

uint32_t ring_word(const AmdSiDmaRing& ring, uint32_t index) {
  uint32_t w = 0;
  memcpy(&w, ring.memory().data() + 4ull * index, 4);
  return w;
}

// --- 7.10 bring-up --------------------------------------------------------------------------------------------------------------------

void test_start_gfx6() {
  Rig rig(Gen::Gfx6, Chip::Tahiti);
  AmdSiWriteback wb;
  CHECK(wb.create(rig.arena, rig.gart));
  AmdSiDmaRing r0(rig.access, 0), r1(rig.access, 1);
  CHECK(r0.create(rig.arena, rig.gart));
  CHECK(r1.create(rig.arena, rig.gart, 8192));
  rig.gpu.bar.poke(0xD02C, 1u << 28 | 1u);   // DMA_CNTL with CTXEMPTY_INT_ENABLE and TRAP_ENABLE set
  rig.gpu.bar.poke(0xD82C, 1u << 28);
  rig.gpu.bar.poke(0xD000, 0x101D);           // a running ring before the stop
  rig.gpu.bar.poke(0xE60, 1u << 8);           // another block's reset bit stays as it was
  AmdSiDmaRing* const rings[2] = {&r0, &r1};
  const DmaStartResult result = start_dma_engines(rig.access, rings, wb, rig.firmware);
  CHECK(result.ok);
  CHECK(!result.microcode_missing);
  for (const RingTestStatus s : result.ring_test) CHECK(s == RingTestStatus::Passed);
  // Step 1: ring enables cleared, then DMA (20) and DMA1 (6) reset once, read back, 50 us, cleared.
  CHECK(rig.gpu.bar.wrote_in_order({{0xD000, 0x101C}, {0xD800, 0}, {0xE60, 1u << 8 | 1u << 20 | 1u << 6}, {0xE60, 1u << 8}}));
  CHECK_EQ(rig.gpu.bar.writes_to(0xE60).size(), 2);
  CHECK_EQ(rig.model.resets, 1);
  // Steps 3 to 8, engine 0: 64 KiB = 2^14 words, write-back bit 12; engine 1: 8 KiB = 2^11 words.
  const uint32_t cntl0 = 14u << 1 | 1u << 12;
  CHECK(rig.gpu.bar.wrote_in_order({{0xD000, cntl0}, {0xD008, 0}, {0xD00C, 0}, {0xD01C, static_cast<uint32_t>(wb.dma_rptr_gpu(0) >> 32) & 0xFF},
                                    {0xD020, static_cast<uint32_t>(wb.dma_rptr_gpu(0))}, {0xD004, static_cast<uint32_t>(r0.gpu() >> 8)},
                                    {0xD024, 0x80000001u}, {0xD02C, 1u}, {0xD00C, 0}, {0xD000, cntl0 | 1u}}));
  const uint32_t cntl1 = 11u << 1 | 1u << 12;
  CHECK(rig.gpu.bar.wrote_in_order({{0xD800, cntl1}, {0xD808, 0}, {0xD80C, 0}, {0xD820, static_cast<uint32_t>(wb.dma_rptr_gpu(1))},
                                    {0xD804, static_cast<uint32_t>(r1.gpu() >> 8)}, {0xD824, 0x80000001u}, {0xD82C, 0}, {0xD800, cntl1 | 1u}}));
  CHECK_EQ(rig.gpu.bar.peek(0xD02C), 1u);   // CTXEMPTY cleared, the other bits kept
  // Step 8 order: the write pointer before the enable.
  CHECK(rig.gpu.bar.wrote_in_order({{0xD80C, 0}, {0xD800, cntl1 | 1u}}));
  // 7.11: the WRITE ran on each engine; the pointers are byte offsets of an 8-word padded submission.
  CHECK_EQ(wb.read32(AmdSiWriteback::kDmaTestOffset), 0xDEADBEEF);
  CHECK_EQ(wb.read32(AmdSiWriteback::kDmaTestOffset + AmdSiWriteback::kDmaStride), 0xDEADBEEF);
  CHECK_EQ(r0.write_pointer(), 8);
  CHECK_EQ(last(rig.gpu, 0xD00C), 32);
  CHECK_EQ(wb.read32(AmdSiWriteback::kDmaRptrOffset), 32);
  CHECK_EQ(r0.read_pointer(), 8);
  CHECK_EQ(ring_word(r0, 4), 0xF0000000u);   // WRITE of 4 words, then NOPs to 8
  CHECK_EQ(ring_word(r0, 7), 0xF0000000u);
  CHECK_EQ(rig.model.bad_packets, 0);
  CHECK_EQ(rig.model.faults, 0);
  CHECK_EQ(rig.model.nops, 8);
  // GFX6 has no SDMA registers and no microcode.
  CHECK(rig.gpu.bar.writes_to(0xD048).empty());
  CHECK(rig.gpu.bar.writes_to(0xD200).empty());
  CHECK(!load_sdma_microcode(rig.access, rig.firmware));
}

void test_start_gfx7(Chip chip, bool sdma1) {
  Rig rig(Gen::Gfx7, chip);
  CHECK(rig.load_firmware(sdma1));
  AmdSiWriteback wb;
  CHECK(wb.create(rig.arena, rig.gart));
  AmdSiDmaRing r0(rig.access, 0), r1(rig.access, 1);
  CHECK(r0.create(rig.arena, rig.gart));
  CHECK(r1.create(rig.arena, rig.gart, AmdSiDmaRing::kMaxBytes));
  rig.gpu.bar.poke(0xD010, 1u << 18 | 1u);   // SDMA0_CNTL with AUTO_CTXSW_ENABLE and TRAP_ENABLE
  rig.gpu.bar.poke(0xD810, 1u << 18);
  rig.gpu.bar.poke(0xD228, 1);
  AmdSiDmaRing* const rings[2] = {&r0, &r1};
  const DmaStartResult result = start_dma_engines(rig.access, rings, wb, rig.firmware);
  CHECK(result.ok);
  for (const RingTestStatus s : result.ring_test) CHECK(s == RingTestStatus::Passed);
  // Step 1: halt both, ring and IB enables cleared; step 2: SDMA (20) and SDMA1 (6) reset, cleared.
  CHECK(rig.gpu.bar.wrote_in_order({{0xD048, 1}, {0xD848, 1}, {0xD200, 0}, {0xD228, 0}, {0xDA00, 0}, {0xDA28, 0},
                                    {0xE60, 1u << 20 | 1u << 6}, {0xE60, 0}}));
  // Step 3: each engine's image, then 64; engine 1 takes sdma1 when present.
  std::vector<uint32_t> want0;
  for (uint32_t i = 0; i < 8; ++i) want0.push_back(0x07000000 + i);
  want0.push_back(64);
  std::vector<uint32_t> want1;
  if (sdma1) {
    for (uint32_t i = 0; i < 5; ++i) want1.push_back(0x08000000 + i);
    want1.push_back(64);
  } else {
    want1 = want0;
  }
  CHECK(rig.model.ucode(0) == want0);
  CHECK(rig.model.ucode(1) == want1);
  CHECK(rig.gpu.bar.wrote_in_order({{0xD000, 0}, {0xD004, 0x07000000}, {0xD004, 64}, {0xD800, 0}, {0xD804, want1[0]}, {0xD804, 64},
                                    {0xD048, 0}, {0xD848, 0}}));
  // Steps 5 and 6.
  const uint32_t cntl0 = 14u << 1 | 1u << 12;
  CHECK(rig.gpu.bar.wrote_in_order({{0xD010, 1}, {0xD020, 0}, {0xD024, 0}, {0xD200, cntl0}, {0xD20C, 0}, {0xD210, 0},
                                    {0xD220, static_cast<uint32_t>(wb.dma_rptr_gpu(0) >> 32)}, {0xD224, static_cast<uint32_t>(wb.dma_rptr_gpu(0))},
                                    {0xD204, static_cast<uint32_t>(r0.gpu() >> 8)}, {0xD208, static_cast<uint32_t>(r0.gpu() >> 40)},
                                    {0xD210, 0}, {0xD200, cntl0 | 1}, {0xD228, 1}}));
  const uint32_t cntl1 = 16u << 1 | 1u << 12;   // 256 KiB
  CHECK_EQ(last(rig.gpu, 0xDA00), cntl1 | 1);
  CHECK_EQ(last(rig.gpu, 0xD810), 0);
  CHECK_EQ(last(rig.gpu, 0xDA28), 1);
  CHECK_EQ(wb.read32(AmdSiWriteback::kDmaTestOffset), 0xDEADBEEF);
  CHECK_EQ(wb.read32(AmdSiWriteback::kDmaTestOffset + AmdSiWriteback::kDmaStride), 0xDEADBEEF);
  CHECK_EQ(ring_word(r1, 5), 0);   // WRITE of 5 words, NOPs (0) to 8
  CHECK_EQ(wb.read32(AmdSiWriteback::kDmaRptrOffset + AmdSiWriteback::kDmaStride), 32);
  CHECK_EQ(rig.model.bad_packets, 0);
  CHECK_EQ(rig.model.faults, 0);
  CHECK(dma_engine_idle(rig.access, 0) == false);   // STATUS_REG reads 0 in the model
  rig.gpu.bar.poke(0xD834, 1);
  CHECK(dma_engine_idle(rig.access, 1));
  CHECK(!dma_engine_idle(rig.access, 2));
}

void test_start_failures() {
  {
    // GFX7 without SDMA images: stopped and halted, nothing programmed.
    Rig rig(Gen::Gfx7, Chip::Bonaire);
    AmdSiWriteback wb;
    CHECK(wb.create(rig.arena, rig.gart));
    AmdSiDmaRing r0(rig.access, 0), r1(rig.access, 1);
    CHECK(r0.create(rig.arena, rig.gart) && r1.create(rig.arena, rig.gart));
    AmdSiDmaRing* const rings[2] = {&r0, &r1};
    const DmaStartResult result = start_dma_engines(rig.access, rings, wb, rig.firmware);
    CHECK(!result.ok);
    CHECK(result.microcode_missing);
    CHECK(rig.gpu.bar.writes_to(0xD000).empty());
    CHECK(rig.gpu.bar.writes_to(0xD204).empty());
    CHECK_EQ(rig.gpu.bar.peek(0xD048), 1);
    CHECK(!r0.enabled());
    const uint32_t nop[1] = {0};
    CHECK(!r0.submit(nop));
  }
  {
    // A missing ring, a ring for the wrong engine.
    Rig rig(Gen::Gfx6, Chip::Pitcairn);
    AmdSiWriteback wb;
    CHECK(wb.create(rig.arena, rig.gart));
    AmdSiDmaRing r0(rig.access, 0), r1(rig.access, 1);
    CHECK(r0.create(rig.arena, rig.gart));
    rig.gpu.bar.clear_log();
    AmdSiDmaRing* const missing[2] = {&r0, &r1};
    CHECK(!start_dma_engines(rig.access, missing, wb, rig.firmware).ok);
    AmdSiDmaRing* const swapped[2] = {&r0, &r0};
    CHECK(!start_dma_engines(rig.access, swapped, wb, rig.firmware).ok);
    CHECK(rig.gpu.bar.writes().empty());
  }
  {
    // An engine that does not run: both ring tests time out.
    Rig rig(Gen::Gfx6, Chip::CapeVerde);
    rig.model.stalled = true;
    AmdSiWriteback wb;
    CHECK(wb.create(rig.arena, rig.gart));
    AmdSiDmaRing r0(rig.access, 0), r1(rig.access, 1);
    CHECK(r0.create(rig.arena, rig.gart) && r1.create(rig.arena, rig.gart));
    AmdSiDmaRing* const rings[2] = {&r0, &r1};
    const DmaStartResult result = start_dma_engines(rig.access, rings, wb, rig.firmware);
    CHECK(!result.ok);
    for (const RingTestStatus s : result.ring_test) CHECK(s == RingTestStatus::Timeout);
  }
}

// --- 7.11 -------------------------------------------------------------------------------------------------------------------------------

void test_ring_test_failures() {
  Rig rig(Gen::Gfx7, Chip::Kaveri);
  CHECK(rig.load_firmware(false));
  AmdSiWriteback wb;
  CHECK(wb.create(rig.arena, rig.gart));
  AmdSiDmaRing ring(rig.access, 0);
  CHECK(dma_ring_test(rig.access, ring, wb) == RingTestStatus::SubmitFailed);   // not created
  CHECK(ring.create(rig.arena, rig.gart));
  CHECK(dma_ring_test(rig.access, ring, wb) == RingTestStatus::SubmitFailed);   // not programmed
  CHECK(load_sdma_microcode(rig.access, rig.firmware));
  ring.program(&wb);
  // Halted engine: the WRITE never runs.
  halt_sdma(rig.access, true);
  CHECK(dma_ring_test(rig.access, ring, wb) == RingTestStatus::Timeout);
  CHECK_EQ(wb.read32(AmdSiWriteback::kDmaTestOffset), 0xCAFEDEAD);
  halt_sdma(rig.access, false);   // the un-halt runs the queued WRITE
  CHECK_EQ(wb.read32(AmdSiWriteback::kDmaTestOffset), 0xDEADBEEF);
  rig.model.drop_writes = true;
  CHECK(dma_ring_test(rig.access, ring, wb) == RingTestStatus::Timeout);
  rig.model.drop_writes = false;
  CHECK(dma_ring_test(rig.access, ring, wb) == RingTestStatus::Passed);
  ring.disable();
  CHECK(!ring.enabled());
  CHECK_EQ(rig.gpu.bar.peek(0xD200) & 1, 0);
  CHECK_EQ(rig.gpu.bar.peek(0xD228) & 1, 0);
  CHECK(dma_ring_test(rig.access, ring, wb) == RingTestStatus::SubmitFailed);
  AmdSiWriteback none;
  CHECK(dma_ring_test(rig.access, ring, none) == RingTestStatus::SubmitFailed);
}

void test_ib(Gen gen, Chip chip) {
  Rig rig(gen, chip);
  if (gen == Gen::Gfx7) CHECK(rig.load_firmware(true));
  AmdSiWriteback wb;
  CHECK(wb.create(rig.arena, rig.gart));
  AmdSiDmaRing r0(rig.access, 0), r1(rig.access, 1);
  CHECK(r0.create(rig.arena, rig.gart) && r1.create(rig.arena, rig.gart));
  AmdSiDmaRing* const rings[2] = {&r0, &r1};
  CHECK(start_dma_engines(rig.access, rings, wb, rig.firmware).ok);
  const size_t before = rig.model.packets.size();
  CHECK(dma_ib_test(rig.access, r1, rig.arena, rig.gart, wb, 3, 0x55) == RingTestStatus::Passed);
  CHECK_EQ(wb.fence(3), 0x55);
  CHECK_EQ(rig.model.ibs, 1);
  CHECK_EQ(rig.model.misplaced_ibs, 0);
  CHECK_EQ(rig.model.unpadded_ibs, 0);
  CHECK_EQ(rig.model.traps[1], 1);
  CHECK_EQ(rig.model.traps[0], 0);
  CHECK_EQ(rig.model.last_ib_vmid, 0);
  // The order on the ring: INDIRECT_BUFFER, FENCE, TRAP, HDP flush.
  std::vector<uint32_t> ops;
  for (size_t i = before; i < rig.model.packets.size(); ++i) if (!rig.model.packets[i].from_ib) ops.push_back(rig.model.packets[i].opcode);
  if (gen == Gen::Gfx6) {
    CHECK(ops == (std::vector<uint32_t>{4, 6, 7, 9}));
    CHECK(!rig.model.srbm_writes.empty() && rig.model.srbm_writes.back().offset == 0x5480 && rig.model.srbm_writes.back().value == 1);
  } else {
    CHECK(ops == (std::vector<uint32_t>{4, 5, 6, 8}));
    CHECK(!rig.model.polls.empty() && rig.model.polls.back()[3] == 0x800u);   // SDMA 1's HDP bit
  }
  // Failures.
  rig.model.drop_fence = true;
  CHECK(dma_ib_test(rig.access, r0, rig.arena, rig.gart, wb, 4, 0x66) == RingTestStatus::Timeout);
  rig.model.drop_fence = false;
  rig.model.drop_writes = true;
  CHECK(dma_ib_test(rig.access, r0, rig.arena, rig.gart, wb, 4, 0x67) == RingTestStatus::WrongValue);
  rig.model.drop_writes = false;
  CHECK(dma_ib_test(rig.access, r0, rig.arena, rig.gart, wb, AmdSiWriteback::kFenceSlots, 1) == RingTestStatus::SubmitFailed);
  rig.arena.fail_after(0, true);
  CHECK(dma_ib_test(rig.access, r0, rig.arena, rig.gart, wb, 4, 0x68) == RingTestStatus::NoMemory);
  rig.arena.clear_failures();
  // The IB memory was unmapped each time: the GART has room for as many more as before.
  for (int i = 0; i < 20; ++i) CHECK(dma_ib_test(rig.access, r0, rig.arena, rig.gart, wb, 5, 0x100 + i) == RingTestStatus::Passed);
  CHECK_EQ(rig.model.faults, 0);
  CHECK_EQ(rig.model.bad_packets, 0);
}

// --- Rings ------------------------------------------------------------------------------------------------------------------------------

void test_wrap_and_full() {
  Rig rig(Gen::Gfx6, Chip::Oland);
  AmdSiWriteback wb;
  CHECK(wb.create(rig.arena, rig.gart));
  AmdSiDmaRing ring(rig.access, 1);
  CHECK(ring.create(rig.arena, rig.gart, AmdSiDmaRing::kMinBytes));   // 1024 words
  stop_dma_engines(rig.access);
  ring.program(&wb);
  CHECK_EQ(ring.free_words(), 1023);
  rig.model.stalled = true;
  // 5-word FENCE packets pad to 8: 127 fit (1016 words), the 128th does not.
  const uint32_t fence[5] = {0x60000000u, static_cast<uint32_t>(wb.fence_gpu(0)), 1, 7, 0xF0000000u};
  int accepted = 0;
  while (ring.submit(fence)) ++accepted;
  CHECK_EQ(accepted, 127);
  CHECK_EQ(ring.write_pointer(), 1016);
  CHECK_EQ(ring.free_words(), 7);
  CHECK_EQ(last(rig.gpu, 0xD80C), 1016u * 4);
  CHECK_EQ(ring_word(ring, 5), 0xF0000000u);
  rig.model.stalled = false;
  rig.model.run(1);
  CHECK_EQ(ring.free_words(), 1023);
  CHECK_EQ(wb.fence(0), 7);
  // The next submission wraps: 1016 + 8 = 1024 -> 0.
  CHECK(ring.submit(fence));
  CHECK_EQ(ring.write_pointer(), 0);
  CHECK(ring.submit(fence));
  CHECK_EQ(ring.write_pointer(), 8);
  CHECK_EQ(ring_word(ring, 1016), 0x60000000u);
  CHECK_EQ(ring_word(ring, 0), 0x60000000u);
  CHECK_EQ(rig.model.bad_packets, 0);
  // Empty and oversized submissions.
  CHECK(!ring.submit(ArrayView<const uint32_t>()));
  std::vector<uint32_t> huge(1024, 0xF0000000u);
  CHECK(!ring.submit(ArrayView<const uint32_t>(huge.data(), huge.size())));
}

void test_no_writeback() {
  Rig rig(Gen::Gfx7, Chip::Hawaii);
  CHECK(rig.load_firmware(false));
  CHECK(load_sdma_microcode(rig.access, rig.firmware));
  AmdSiWriteback wb;
  CHECK(wb.create(rig.arena, rig.gart));
  AmdSiDmaRing ring(rig.access, 0);
  CHECK(ring.create(rig.arena, rig.gart, 8192));
  ring.program(nullptr);
  CHECK_EQ(last(rig.gpu, 0xD200), 11u << 1 | 1u);   // no write-back bit
  CHECK_EQ(last(rig.gpu, 0xD224), 0);
  CHECK(dma_ring_test(rig.access, ring, wb) == RingTestStatus::Passed);
  CHECK_EQ(ring.read_pointer(), 8);   // from SDMA0_GFX_RB_RPTR, a byte offset
  CHECK_EQ(rig.gpu.bar.peek(0xD20C), 32);
  CHECK_EQ(ring.free_words(), 2047);
}

void test_threads() {
  Rig rig(Gen::Gfx7, Chip::Bonaire);
  CHECK(rig.load_firmware(true));
  CHECK(load_sdma_microcode(rig.access, rig.firmware));
  AmdSiWriteback wb;
  CHECK(wb.create(rig.arena, rig.gart));
  AmdSiDmaRing ring(rig.access, 0);
  CHECK(ring.create(rig.arena, rig.gart, 16384));
  ring.program(&wb);
  constexpr int kThreads = 4, kEach = 300;
  std::vector<std::thread> threads;
  std::atomic<int> submitted{0};
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kEach; ++i) {
        uint32_t words[8] = {};
        AmdSiDmaWriter w(Generation::Gfx7, words);
        const uint32_t value[1] = {static_cast<uint32_t>(t) << 16 | static_cast<uint32_t>(i)};
        w.write(wb.fence_gpu(static_cast<uint32_t>(t)), value);
        while (!ring.submit(w.written())) std::this_thread::yield();
        submitted.fetch_add(1);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(submitted.load(), kThreads * kEach);
  CHECK_EQ(rig.model.bad_packets, 0);
  std::vector<int> next(kThreads, 0);
  int seen = 0;
  for (const FakeAmdSiDma::Packet& p : rig.model.packets) {
    if (p.opcode != 2 || p.words.size() != 5) continue;
    const uint32_t t = p.words[4] >> 16;
    if (p.words[1] == static_cast<uint32_t>(wb.dma_test_gpu(0))) continue;
    CHECK(t < kThreads);
    if (t >= kThreads) continue;
    CHECK_EQ(p.words[4] & 0xFFFF, static_cast<uint32_t>(next[t]));   // each thread's packets in its order, none torn
    ++next[t];
    ++seen;
  }
  CHECK_EQ(seen, kThreads * kEach);
  for (int t = 0; t < kThreads; ++t) CHECK_EQ(wb.fence(static_cast<uint32_t>(t)), static_cast<uint32_t>(t) << 16 | (kEach - 1));
}

void test_create_failures() {
  Rig rig(Gen::Gfx6, Chip::Tahiti);
  AmdSiDmaRing ring(rig.access, 0), bad(rig.access, 2);
  CHECK(!bad.create(rig.arena, rig.gart));
  CHECK(!ring.create(rig.arena, rig.gart, 2048));
  CHECK(!ring.create(rig.arena, rig.gart, 3 * 4096));
  CHECK(!ring.create(rig.arena, rig.gart, 512u << 10));
  rig.arena.fail_after(0, true);
  CHECK(!ring.create(rig.arena, rig.gart));
  rig.arena.clear_failures();
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
  CHECK_EQ(ring.free_words(), 0);
  const uint32_t nop[1] = {0xF0000000u};
  CHECK(!ring.submit(nop));
  AmdSiGart small(rig.vram, rig.vm);
  CHECK(small.create(kGartStart + (64ull << 20), 4096));
  CHECK(!ring.create(rig.arena, small, 8192));
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
  CHECK(ring.create(rig.arena, rig.gart));
  ring.program(nullptr);
  CHECK(ring.enabled());
  ring.destroy();   // disables first
  CHECK_EQ(rig.gpu.bar.peek(0xD000) & 1, 0);
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
}

// --- 9.3 page tables through the engine, 9.4 TLB flush ----------------------------------------------------------------------------------

void test_page_tables(Gen gen, Chip chip) {
  Rig rig(gen, chip);
  if (gen == Gen::Gfx7) {
    CHECK(rig.load_firmware(false));
    CHECK(load_sdma_microcode(rig.access, rig.firmware));
  }
  const Generation g = rig.access.generation();
  AmdSiWriteback wb;
  CHECK(wb.create(rig.arena, rig.gart));
  AmdSiDmaRing ring(rig.access, 0);
  CHECK(ring.create(rig.arena, rig.gart));
  ring.program(&wb);
  VmSpaceLayout layout;
  CHECK(vm_space_layout(1, &layout));
  AmdSiAddressSpace space(rig.heap, rig.vram, layout);
  CHECK(space.create());
  // The CPU makes the table for 2 MiB at 0x200000 (pointing at video memory 0x300000), then the engine rewrites the entries to point at
  // system pages, page by page, as the generate packet does.
  CHECK(space.map(0x200000, 0x300000, 0x200000, kPteReadable | kPteWriteable) == TableResult::Done);
  uint64_t pde = 0;
  const uint64_t before = rig.window.walk(space.directory(), layout.block_size, 0x200000, &pde);
  CHECK_EQ(pte_address(before), 0x300000);
  const uint64_t table = pde & 0xFFFFFFF000ull;
  const uint64_t first_pte = table + ((0x200000 >> 12) & (layout.table_entries - 1)) * 8;
  const uint64_t flags = kPteValid | kPteSystem | kPteSnooped | kPteReadable;
  std::vector<uint32_t> buffer(256);
  AmdSiDmaWriter w(g, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  w.generate_ptes(first_pte, 16, 0x7000000000ull, flags);
  CHECK(w.ok());
  CHECK(ring.submit(w.written()));
  for (uint32_t i = 0; i < 16; ++i) {
    const uint64_t e = rig.window.walk(space.directory(), layout.block_size, 0x200000 + i * 4096ull);
    CHECK_EQ(e, (0x7000000000ull + i * 4096ull) | flags);
  }
  CHECK_EQ(pte_address(rig.window.walk(space.directory(), layout.block_size, 0x210000)), 0x310000);   // past the 16 entries: unchanged
  // Written entries (scattered pages) and an entry copied from another table entry.
  const uint64_t entries[3] = {make_pte(0x111000, kPteReadable | kPteValid, 0), make_pte(0x555000, kPteWriteable | kPteValid, 0),
                               make_pte(0x999000, kPteValid, 0)};
  w.reset();
  w.write_ptes(first_pte + 16 * 8, entries);
  w.copy_ptes(first_pte + 19 * 8, first_pte, 2);
  w.pad();
  CHECK(w.ok());
  CHECK_EQ(w.position() % 8, 0);
  CHECK(ring.submit(w.written()));
  CHECK_EQ(rig.window.walk(space.directory(), layout.block_size, 0x210000), entries[0]);
  CHECK_EQ(rig.window.walk(space.directory(), layout.block_size, 0x212000), entries[2]);
  CHECK_EQ(rig.window.walk(space.directory(), layout.block_size, 0x213000), (0x7000000000ull) | flags);
  CHECK_EQ(rig.window.walk(space.directory(), layout.block_size, 0x214000), (0x7000001000ull) | flags);
  uint64_t through_space = 0;
  CHECK(space.entry(0x211000, &through_space));
  CHECK_EQ(through_space, entries[1]);
  // 9.4 from the DMA ring: base register, HDP flush, invalidate (and on GFX7 the SH_MEM_* reset and the poll).
  w.reset();
  w.vm_flush(0, 4, space.directory());
  CHECK(ring.submit(w.written()));
  CHECK_EQ(rig.gpu.bar.peek(0x153C + 16), space.directory() >> 12);
  CHECK_EQ(rig.gpu.bar.peek(0x1478), 1u << 4);
  bool hdp = false;
  for (const FakeAmdSiDma::SrbmWrite& s : rig.model.srbm_writes) hdp |= s.offset == 0x5480;
  CHECK_EQ(hdp, gen == Gen::Gfx6);
  if (gen == Gen::Gfx7) {
    CHECK_EQ(rig.model.srbm_writes.size(), 8);
    CHECK_EQ(rig.model.srbm_writes[1].offset, 0xE44);
    CHECK_EQ(rig.model.srbm_writes[1].value, 4u << 4);
    CHECK_EQ(rig.model.srbm_writes[6].offset, 0xE44);
    CHECK_EQ(rig.model.srbm_writes[6].value, 0);
    CHECK_EQ(rig.gpu.bar.peek(0x8C2C), 1);   // SH_MEM_APE1_BASE
    CHECK_EQ(rig.model.polls.size(), 2);      // the HDP flush and the invalidate poll
  } else {
    CHECK_EQ(rig.model.srbm_writes.size(), 3);
  }
  CHECK_EQ(rig.model.faults, 0);
  CHECK_EQ(rig.model.bad_packets, 0);
  CHECK_EQ(rig.window.violations, 0);
  // Fills and copies in video memory through the engine.
  const Optional<uint64_t> block = rig.vram.allocate(0x2000, 0x1000);
  CHECK(block.has_value());
  if (block.has_value()) {
    w.reset();
    w.fill(block.value(), 0x12345678, 0x1000);
    w.copy(block.value() + 0x1000 + 1, block.value() + 4, 7);   // a byte-aligned copy
    CHECK(ring.submit(w.written()));
    uint32_t v = 0;
    CHECK(rig.vram.read32(block.value() + 0xFFC, &v));
    CHECK_EQ(v, 0x12345678);
    CHECK(rig.vram.read32(block.value() + 0x1000, &v));
    CHECK_EQ(v >> 8, 0x345678);
  }
}

}  // namespace

int main() {
  test_start_gfx6();
  test_start_gfx7(Chip::Bonaire, true);
  test_start_gfx7(Chip::Kaveri, false);
  test_start_failures();
  test_ring_test_failures();
  test_ib(Gen::Gfx6, Chip::Tahiti);
  test_ib(Gen::Gfx7, Chip::Hawaii);
  test_wrap_and_full();
  test_no_writeback();
  test_threads();
  test_create_failures();
  test_page_tables(Gen::Gfx6, Chip::Pitcairn);
  test_page_tables(Gen::Gfx7, Chip::Bonaire);
  if (g_failed != 0) {
    printf("AmdSiDmaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiDmaTest: all passed\n");
  return 0;
}

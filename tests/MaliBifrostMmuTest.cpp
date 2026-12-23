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

// The MMU of Mali Bifrost (MaliBifrostMmu) against docs/Hardware/Arm/MaliBifrost.md section 9 and tests/FakeMaliBifrostGpu.hpp: the Mali LPAE and
// AArch64 4K entry encodings through the shared page-table builder, TRANSTAB / MEMATTR / TRANSCFG values, the lock-region rule, and the command
// sequences (lock and flush, enable, disable) as exact register writes, with an MMU that never goes idle.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeMaliBifrostGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostMmu.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

void test_lpae_entries() {
  const MaliLpaeFormat f;
  // Leaf: bits 1:0 = 1 at every level, attribute index 1 for cached, R bit 6, W bit 7, outer shareable, XN unless executable.
  CHECK(f.leaf_entry(0x12345000, map_flag::kDefault, 3) == (0x12345000ull | 1 | 1u << 2 | 1u << 6 | 1u << 7 | 2u << 8 | 3ull << 53));
  CHECK(f.leaf_entry(0x12345000, map_flag::kRead | map_flag::kExecute, 3) == (0x12345000ull | 1 | 1u << 6 | 2u << 8));
  CHECK(f.leaf_entry(0x40000000, map_flag::kDefault, 2) == (0x40000000ull | 1 | 1u << 2 | 1u << 6 | 1u << 7 | 2u << 8 | 3ull << 53));
  // The address field is bits 47:12 only.
  CHECK((f.leaf_entry(0xFFFFFFFFFFFFFFFFull, 0, 3) & 0x0000FFFFFFFFF000ull) == 0x0000FFFFFFFFF000ull);
  CHECK((f.leaf_entry(0xFFFF000000000FFFull, 0, 3) & ~(3ull << 53)) == (1 | 2u << 8));
  CHECK(f.table_entry(0x8000'1000, 0) == 0x80001003ull);
  CHECK(f.present(1, 3) && f.present(3, 1) && !f.present(0, 0));
  CHECK(f.is_block(1, 2) && !f.is_block(3, 2) && !f.is_block(1, 3));
  CHECK(f.table_address(0xFFF0'0000'8000'1003ull, 0) == 0x80001000ull);
  const auto shape = MaliLpaeFormat::shape();
  CHECK(shape.levels == 4 && shape.page_shift == 12 && shape.entry_bytes == 8 && shape.address_bits() == 48);
}

void test_aarch64_entries() {
  const MaliAarch64Format f;
  const uint64_t page = f.leaf_entry(0x12345000, map_flag::kDefault, 3);
  CHECK((page & 3) == 3 && (page & 0x0000FFFFFFFFF000ull) == 0x12345000ull);
  CHECK((page >> 2 & 7) == 1 && (page & (1u << 10)) && (page & (1u << 6)) && !(page & (1u << 7)) && ((page >> 8) & 3) == 2);
  CHECK((page & (3ull << 53)) == 3ull << 53);
  const uint64_t ro_exec = f.leaf_entry(0x1000, map_flag::kRead | map_flag::kExecute, 3);
  CHECK((ro_exec & (1u << 7)) && !(ro_exec & (3ull << 53)) && (ro_exec >> 2 & 7) == 0);
  const uint64_t block = f.leaf_entry(0x200000, map_flag::kDefault, 2);
  CHECK((block & 3) == 1 && f.is_block(block, 2) && !f.is_block(page, 2));
  CHECK(f.table_entry(0x5000, 1) == 0x5003);
  CHECK(f.present(1, 2) && !f.present(2, 2));
}

void test_builder_lpae() {
  DmaArena arena;
  const MaliLpaeFormat format;
  driver::PageTableBuilder tables(arena, format);
  CHECK(tables.initialize(MaliLpaeFormat::shape()));
  CHECK(tables.map(0x1000000, 0x80000000, 3 * kPageBytes, map_flag::kDefault) == driver::PageTableBuilder::Result::Done);
  CHECK(tables.map(0x40000000, 0x90000000, kBlockBytes, map_flag::kDefault, 2) == driver::PageTableBuilder::Result::Done);
  uint64_t entry = 0;
  uint32_t level = 0;
  CHECK(tables.entry_for(0x1001000, &entry, &level) && level == 3 && (entry & 0x0000FFFFFFFFF000ull) == 0x80001000ull && (entry & 3) == 1);
  CHECK(tables.entry_for(0x40000000, &entry, &level) && level == 2 && (entry & 3) == 1);
  CHECK(tables.translate(0x40123456).value_or(0) == 0x90123456ull);
  CHECK(tables.translate(0x1002FFF).value_or(0) == 0x80002FFFull);
  CHECK(!tables.translate(0x1003000).has_value());
  CHECK(tables.map(0x1001000, 0x80000000, kPageBytes, map_flag::kDefault) == driver::PageTableBuilder::Result::AlreadyMapped);
  CHECK(tables.unmap(0x1000000, 3 * kPageBytes));
  CHECK(!tables.translate(0x1001000).has_value());
  // Out of memory for a table: nothing half-built is reported as done.
  driver::PageTableBuilder small(arena, format);
  CHECK(small.initialize(MaliLpaeFormat::shape()));
  arena.fail_after(1, true);
  CHECK(small.map(0x7000000000ull, 0x1000, kPageBytes, map_flag::kDefault) == driver::PageTableBuilder::Result::OutOfMemory);
  arena.clear_failures();
  CHECK(!small.translate(0x7000000000ull).has_value());
  tables.shutdown();
  small.shutdown();
  CHECK(arena.live_device_allocations() == 0);
}

void test_setups() {
  const AsSetup lpae = lpae_setup(0x8765'4000, false);
  CHECK(lpae.transtab == (0x87654000ull | 0x4 | 0x3) && lpae.memattr == 0x888D88 && lpae.transcfg == 0);
  CHECK(lpae_setup(0x8765'4000, true).transtab == (0x87654000ull | 0x10 | 0x4 | 0x3));
  const AsSetup a64 = aarch64_setup(0x8765'4000, 48, false);
  CHECK(a64.transtab == 0x87654000ull);
  CHECK(a64.transcfg == (6ull | 7ull << 6 | 2ull << 24 | 1ull << 30));
  CHECK(aarch64_setup(0x1000, 39, true).transcfg == (6ull | 16ull << 6 | 2ull << 24 | 1ull << 30 | 2ull << 28));
  CHECK(aarch64_setup(0x1000, 0, false).transcfg == a64.transcfg);   // a nonsense VA width: 48
  // MAIR 0x44 (non-cacheable) -> 0x4C; 0xFF (write-back RW-allocate) -> 0x8F, 0x9F when coherent.
  CHECK(memattr_from_mair_byte(0x44, false) == 0x4C && memattr_from_mair_byte(0xFF, false) == 0x8F && memattr_from_mair_byte(0xFF, true) == 0x9F);
  CHECK(memattr_from_mair_byte(0x00, false) == 0x4C);   // device memory: non-cacheable
  CHECK(memattr_from_mair_byte(0xEE, false) == 0x8E);   // write-back, read-allocate only
  CHECK(a64.memattr == 0x4C4C4C4C4C4C8F4Cull);
}

void test_lock_region() {
  // One page: the minimum, 32 KiB (w = 14).
  CHECK(lock_region(0x1000, 0x1000) == (0x0 | 14));
  CHECK(lock_region(0x10000, 1) == (0x10000 | 14));
  CHECK(lock_region(0x10000, 0) == (0x10000 | 14));
  // 0x7000..0x8FFF straddles a 32 KiB boundary: fls(0x7000 ^ 0x8FFF) = 16, w = 15.
  CHECK(lock_region(0x7000, 0x2000) == (0x0 | 15));
  // 2 MiB aligned: fls(0x200000 ^ 0x3FFFFF) = 21, w = 20.
  CHECK(lock_region(0x200000, 0x200000) == (0x200000 | 20));
  // The whole space: capped at 2^48.
  CHECK(lock_region(0, uint64_t{1} << 48) == 47);
  CHECK(lock_region(0xFFFF'0000'0000ull, ~uint64_t{0}) == (0x8000'0000'0000ull | 47));   // the end clamps, bits [46:0] of the start cleared
  // The region always contains the range.
  for (uint64_t start : {uint64_t{0x123000}, uint64_t{0x7FFF000}, uint64_t{0x1'2345'6000}}) {
    for (uint64_t bytes : {uint64_t{0x1000}, uint64_t{0x5000}, uint64_t{0x123000}}) {
      const uint64_t v = lock_region(start, bytes);
      const uint32_t w = v & 0x3F;
      const uint64_t base = v & ~uint64_t{0x3F};
      CHECK(w >= 14 && base <= start && start + bytes <= base + (uint64_t{2} << w));
      CHECK((base & ((uint64_t{1} << w) - 1)) == 0);
    }
  }
}

void test_flush_sequence() {
  FakeDriverTime time;
  FakeMaliBifrostGpu gpu(time);
  MaliBifrostMmuHw mmu(gpu.regs, time);
  CHECK(mmu.flush_range(2, 0x200000, 0x200000, reg::kAsCommandFlushPt) == MmuStatus::Ok);
  const uint32_t base = reg::as(2, 0);
  CHECK(gpu.regs.wrote_exactly({{base + reg::kAsLockaddrLo, 0x200000 | 20}, {base + reg::kAsLockaddrHi, 0}, {base + reg::kAsCommand, reg::kAsCommandLock},
                                {base + reg::kAsCommand, reg::kAsCommandFlushPt}}));
  CHECK(gpu.as_state[2].flushed_regions == std::vector<uint64_t>{0x200000 | 20});
  CHECK(!gpu.as_state[2].locked);
  // Every command waited for AS_ACTIVE to clear first, and the sequence ends idle.
  CHECK(gpu.regs.read_count(reg::as(2, reg::kAsStatus)) >= 3);
  CHECK(mmu.unlock_range(2, 0x1000, 0x1000) == MmuStatus::Ok);
  CHECK(gpu.as_state[2].commands.back() == reg::kAsCommandUnlock);
  CHECK(gpu.regs.violations().empty());
}

void test_enable_disable() {
  FakeDriverTime time;
  FakeMaliBifrostGpu gpu(time);
  MaliBifrostMmuHw mmu(gpu.regs, time);
  const AsSetup setup = aarch64_setup(0x1'2345'6000ull, 48, true);
  CHECK(mmu.enable(1, setup) == MmuStatus::Ok);
  const uint32_t b = reg::as(1, 0);
  CHECK(gpu.regs.wrote_exactly({{b + reg::kAsLockaddrLo, 47}, {b + reg::kAsLockaddrHi, 0}, {b + reg::kAsCommand, reg::kAsCommandLock},
                                {b + reg::kAsCommand, reg::kAsCommandFlushMem},
                                {b + reg::kAsTranstabLo, 0x23456000}, {b + reg::kAsTranstabHi, 1},
                                {b + reg::kAsMemattrLo, static_cast<uint32_t>(setup.memattr)}, {b + reg::kAsMemattrHi, static_cast<uint32_t>(setup.memattr >> 32)},
                                {b + reg::kAsTranscfgLo, static_cast<uint32_t>(setup.transcfg)}, {b + reg::kAsTranscfgHi, 0},
                                {b + reg::kAsCommand, reg::kAsCommandUpdate}}));
  CHECK(gpu.as_state[1].transtab == setup.transtab && gpu.as_state[1].memattr == setup.memattr && gpu.as_state[1].transcfg == setup.transcfg);
  gpu.regs.clear_log();
  CHECK(mmu.disable(1) == MmuStatus::Ok);
  CHECK(gpu.regs.wrote_exactly({{b + reg::kAsLockaddrLo, 47}, {b + reg::kAsLockaddrHi, 0}, {b + reg::kAsCommand, reg::kAsCommandLock},
                                {b + reg::kAsCommand, reg::kAsCommandFlushMem}, {b + reg::kAsTranstabLo, 0}, {b + reg::kAsTranstabHi, 0},
                                {b + reg::kAsMemattrLo, 0}, {b + reg::kAsMemattrHi, 0}, {b + reg::kAsTranscfgLo, 1}, {b + reg::kAsTranscfgHi, 0},
                                {b + reg::kAsCommand, reg::kAsCommandUpdate}}));
  CHECK(gpu.as_state[1].transtab == 0 && gpu.as_state[1].transcfg == 1);
}

void test_mmu_hang() {
  FakeDriverTime time;
  FakeMaliBifrostGpu gpu(time);
  gpu.as_stuck = true;
  MaliBifrostMmuHw mmu(gpu.regs, time);
  const uint64_t before = time.total_delay_us();
  CHECK(mmu.flush_range(0, 0, kPageBytes, reg::kAsCommandFlushPt) == MmuStatus::Timeout);
  // One 100 ms wait, and nothing written after it.
  CHECK(time.total_delay_us() - before >= 100'000 && time.total_delay_us() - before < 101'000);
  CHECK(gpu.regs.writes().empty());
  CHECK(mmu.enable(0, lpae_setup(0x1000, false)) == MmuStatus::Timeout);
  CHECK(gpu.regs.writes().empty());
  CHECK(mmu.disable(0) == MmuStatus::Timeout);
  // Busy for a while, then idle: the sequence goes through.
  gpu.as_stuck = false;
  gpu.as_busy_reads = 5;
  CHECK(mmu.enable(3, lpae_setup(0x1000, false)) == MmuStatus::Ok);
  CHECK(gpu.as_state[3].transtab == (0x1000 | 7));
}

void test_fault_registers() {
  FakeDriverTime time;
  FakeMaliBifrostGpu gpu(time);
  MaliBifrostMmuHw mmu(gpu.regs, time);
  gpu.set_as_fault(4, 0x000302C1 | 1u << 10, 0x7F00'1234'5678ull);
  const auto fault = mmu.read_fault(4);
  CHECK(fault.status == (0x000302C1u | 1u << 10) && fault.address == 0x7F0012345678ull);
  CHECK(fault.exception() == 0xC1 && fault.access() == 2 && fault.source() == 3 && fault.decoder() && fault.translation());
  gpu.set_as_fault(4, 0xC8, 0);
  CHECK(!mmu.read_fault(4).translation());   // permission fault
}

}  // namespace

int main() {
  test_lpae_entries();
  test_aarch64_entries();
  test_builder_lpae();
  test_setups();
  test_lock_region();
  test_flush_sequence();
  test_enable_disable();
  test_mmu_hang();
  test_fault_registers();
  if (g_failed) {
    printf("MaliBifrostMmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliBifrostMmuTest: all passed\n");
  return 0;
}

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

// The memory management of GCSeries.md section 9: the bad page, the MMUv1 table and its linear-window bypass, the MMUv2 MTLB/STLB entry
// format read back from the tables in memory, softpin and the kernel range, the PTA, the MMUv1 restore writes, the MMUv2 bootstrap
// restore (non-secure and secure) executed by the FE model, and the flush blocks. Values are worked out by hand from the document.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeVivGcFe.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kIdleBoth = (1u << 16) | (1u << 17);

uint32_t entry_at(uint64_t table, uint32_t index) { return reinterpret_cast<const uint32_t*>(driver::dma_pointer(table))[index]; }

struct Core {
  EventLog log;
  FakeDriverTime time{&log};
  RegisterModel hi{"hi", 0x4000, &log};
  VivGcIdentity id;
  Core(uint32_t model, uint32_t revision, bool mmuv2, bool secure = false, bool pipe2d = false) {
    id.model = model;
    id.revision = revision;
    id.set(kFeatures_Pipe3d);
    if (pipe2d) id.set(kFeatures_Pipe2d);
    if (mmuv2) id.set(kMinor1_MmuVersion);
    if (secure) id.set(kMinor7_BitSecurity), id.set(kMinor10_SecurityAhb);
    derive_decisions(id);
    hi.define(reg::kHiClockControl).read_only(kIdleBoth).reset_value(kIdleBoth);
    hi.define(reg::kHiIdleState).read_only().reset_value(0x7FFFFFFF);
  }
};

// The FE model reading physical memory (the MMU is off during the bootstrap).
FakeVivGcFe physical_fe() {
  FakeVivGcFe fe;
  fe.memory = [](uint32_t address, uint32_t) -> const uint32_t* { return reinterpret_cast<const uint32_t*>(driver::dma_pointer(address)); };
  return fe;
}

void test_bad_page() {
  DmaArena arena;
  VivGcBadPage page;
  CHECK(page.initialize(arena));
  CHECK(page.physical() < (uint64_t{1} << 32) && (page.physical() & 0xFFF) == 0);
  bool all = true;
  for (uint32_t word : page.view().cast<uint32_t>()) all = all && word == kBadPagePattern;
  CHECK(all && page.view().size() == 4096);
  page.shutdown();
  arena.fail_after(0);
  CHECK(!page.initialize(arena));
  CHECK(arena.live_device_allocations() == 0);
}

void test_mmuv1() {
  DmaArena arena;
  VivGcBadPage bad;
  CHECK(bad.initialize(arena));
  VivGcAddressSpace space(arena, MmuVersion::V1);
  uint32_t gpu = 0;
  CHECK(space.map(0x1000, 0x1000, true, false, &gpu) == MapStatus::NotReady);
  const uint32_t memory_base = 0x10000000;
  CHECK(space.initialize(bad.physical(), memory_base));
  // The table: 2 MiB, every entry the bad page.
  const uint64_t table = space.root();
  CHECK(table < (uint64_t{1} << 32) && arena.device_range_ok(table, 2u << 20));
  CHECK(entry_at(table, 0) == bad.physical() && entry_at(table, 524287) == bad.physical());

  // A segment inside the window: GPU address = physical - memory_base, no entry.
  CHECK(space.map(0x20000000, 0x3000, true, false, &gpu) == MapStatus::Done);
  CHECK(gpu == 0x10000000);
  CHECK(space.translate(0x10001234).has_value() && *space.translate(0x10001234) == 0x20001234);
  // At the window's end: (dma - base) < 0x80000000 - length is false for the last bytes, so it goes through the table.
  CHECK(space.map(memory_base + 0x7FFFF000ull, 0x1000, true, false, &gpu) == MapStatus::Done);
  CHECK(gpu == 0x80000000u);
  CHECK(entry_at(table, 0) == static_cast<uint32_t>(memory_base + 0x7FFFF000ull));
  // Below memory_base: through the table as well.
  uint32_t low = 0;
  CHECK(space.map(0x0F000000, 0x2000, true, false, &low) == MapStatus::Done);
  CHECK(low == 0x80001000u && entry_at(table, 1) == 0x0F000000u && entry_at(table, 2) == 0x0F001000u);
  // ETNA_BO_FORCE_MMU.
  uint32_t forced = 0;
  CHECK(space.map(0x20000000, 0x1000, false, true, &forced) == MapStatus::Done);
  CHECK(forced == 0x80003000u && *space.translate(0x80003010u) == 0x20000010u);
  // MMUv1 entries hold 32 bits; misaligned and empty ranges are refused; softpin and the kernel range are MMUv2 things.
  CHECK(space.map(0x100000000ull, 0x1000, true, true, &gpu) == MapStatus::BadRange);
  CHECK(space.map(0x20000010, 0x1000, true, true, &gpu) == MapStatus::BadRange);
  CHECK(space.map(0x20000000, 0, true, true, &gpu) == MapStatus::BadRange);
  CHECK(space.map_at(0x80400000u, 0x20000000, 0x1000, true) == MapStatus::BadRange);
  CHECK(space.map_kernel_at(0x00100000u, 0x20000000, 0x1000, false) == MapStatus::BadRange);
  // Unmap: the entries go back to the bad page and the generation moves (a flush is due).
  const uint64_t generation = space.generation();
  CHECK(space.unmap(low, 0x2000));
  CHECK(entry_at(table, 1) == bad.physical() && entry_at(table, 2) == bad.physical());
  CHECK(space.generation() == generation + 1);
  CHECK(!space.translate(0x80001000u).has_value());
  CHECK(!space.unmap(low, 0x2000));                 // twice
  CHECK(!space.unmap(forced, 0x2000));              // wrong size
  CHECK(space.unmap(0x10000000, 0x3000));           // a linear-window address owns nothing
  CHECK(space.generation() == generation + 1);
  // The freed range is handed out again.
  uint32_t again = 0;
  CHECK(space.map(0x0F000000, 0x1000, true, true, &again) == MapStatus::Done && again == 0x80001000u);
  space.shutdown();
  bad.shutdown();
  CHECK(arena.live_device_allocations() == 0);
}

void test_mmuv2_tables() {
  DmaArena arena;
  VivGcBadPage bad;
  CHECK(bad.initialize(arena));
  VivGcAddressSpace space(arena, MmuVersion::V2);
  CHECK(space.initialize(bad.physical(), 0));
  const uint64_t mtlb = space.root();
  CHECK(mtlb < (uint64_t{1} << 32) && (mtlb & 0xFFF) == 0);
  for (uint32_t i : {0u, 1u, 512u, 1023u}) CHECK(entry_at(mtlb, i) == mmuv2::kException);   // empty: EXCEPTION

  // A kernel-chosen user mapping: from 4 MiB, MTLB entry = STLB | PRESENT, STLB entry = page | WRITEABLE | PRESENT.
  uint32_t gpu = 0;
  CHECK(space.map(0x30000000, 0x2000, true, false, &gpu) == MapStatus::Done);
  CHECK(gpu == VivGcAddressSpace::kSoftpinStart);
  const uint32_t mtlb_entry = entry_at(mtlb, gpu >> 22);
  CHECK((mtlb_entry & 0xFFF) == mmuv2::kPresent);
  const uint64_t stlb = mtlb_entry & 0xFFFFF000u;
  CHECK(arena.device_range_ok(stlb, 4096));
  CHECK(entry_at(stlb, 0) == (0x30000000u | 0x5u) && entry_at(stlb, 1) == (0x30001000u | 0x5u));
  CHECK(entry_at(stlb, 2) == mmuv2::kException);
  // Read-only, and a physical address above 4 GiB: bits 39:32 in 11:4.
  uint32_t ro = 0;
  CHECK(space.map(0xAB12345000ull, 0x1000, false, false, &ro) == MapStatus::Done);
  CHECK(ro == VivGcAddressSpace::kSoftpinStart + 0x2000);
  CHECK(entry_at(stlb, 2) == (0x12345000u | (0xABu << 4) | 0x1u));
  CHECK(*space.translate(ro + 0x10) == 0xAB12345010ull);
  CHECK(space.map(uint64_t{1} << 40, 0x1000, true, false, &ro) == MapStatus::BadRange);
  CHECK(mmuv2::entry_address(mmuv2::entry(0xFF89ABC000ull, 0)) == 0xFF89ABC000ull);

  // Softpin is refused in a context that has kernel-chosen user addresses, and the reverse.
  CHECK(space.map_at(0x10000000, 0x40000000, 0x1000, true) == MapStatus::ModeConflict);
  CHECK(space.user_mappings() == 2);
  CHECK(space.unmap(gpu, 0x2000) && space.unmap(ro, 0x1000));
  CHECK(space.user_mappings() == 0);
  CHECK(entry_at(stlb, 0) == mmuv2::kException);
  // Now softpin: at or above 4 MiB, page aligned, below 4 GiB - 4 KiB.
  CHECK(space.map_at(0x10000000, 0x40000000, 0x3000, true) == MapStatus::Done);
  CHECK(space.map_at(0x10002000, 0x50000000, 0x1000, true) == MapStatus::AlreadyMapped);   // overlaps
  CHECK(*space.translate(0x10002004) == 0x40002004ull);                                    // unchanged
  CHECK(space.map_at(0x003FF000, 0x40000000, 0x1000, true) == MapStatus::BadRange);        // below 4 MiB
  CHECK(space.map_at(0xFFFFF000u, 0x40000000, 0x1000, true) == MapStatus::BadRange);       // the last page is not usable
  CHECK(space.map_at(0xFFFFE000u, 0x40000000, 0x1000, true) == MapStatus::Done);
  CHECK(space.map(0x40000000, 0x1000, true, false, &gpu) == MapStatus::ModeConflict);
  // The kernel range: the command area, read-only, below 4 MiB.
  CHECK(space.map_kernel_at(VivGcAddressSpace::kCommandAreaAddress, 0x20000000, 512 * 1024, false) == MapStatus::Done);
  CHECK(space.map_kernel_at(VivGcAddressSpace::kCommandAreaAddress + 0x1000, 0x20000000, 0x1000, false) == MapStatus::AlreadyMapped);
  CHECK(space.map_kernel_at(0, 0x20000000, 0x1000, false) == MapStatus::BadRange);                    // page 0 is never used
  CHECK(space.map_kernel_at(0x003FF000, 0x20000000, 0x2000, false) == MapStatus::BadRange);           // crosses 4 MiB
  const uint32_t kernel_entry = entry_at(entry_at(mtlb, 0) & 0xFFFFF000u, VivGcAddressSpace::kCommandAreaAddress >> 12);
  CHECK(kernel_entry == (0x20000000u | mmuv2::kPresent));                                            // no WRITEABLE
  const uint64_t generation = space.generation();
  CHECK(space.unmap(VivGcAddressSpace::kCommandAreaAddress, 512 * 1024));
  CHECK(space.generation() == generation + 1);
  CHECK(space.map_kernel_at(VivGcAddressSpace::kCommandAreaAddress, 0x20000000, 512 * 1024, false) == MapStatus::Done);
  CHECK(!space.unmap(0x00080000, 0x1000));          // nothing there
  space.shutdown();
  bad.shutdown();
  CHECK(arena.live_device_allocations() == 0);
}

void test_page_lists() {
  DmaArena arena;
  VivGcBadPage bad;
  CHECK(bad.initialize(arena));
  // MMUv1: always through the table, even for pages inside the linear window; runs of consecutive pages and single pages alike.
  {
    VivGcAddressSpace space(arena, MmuVersion::V1);
    uint32_t gpu = 0;
    const uint64_t pages[] = {0x20003000, 0x20004000, 0x0F000000, 0x20000000};
    CHECK(space.map_list(ArrayView<const uint64_t>(pages), true, &gpu) == MapStatus::NotReady);
    CHECK(space.initialize(bad.physical(), 0x10000000));
    const uint64_t table = space.root();
    CHECK(space.map_list(ArrayView<const uint64_t>(pages), true, &gpu) == MapStatus::Done);
    CHECK(gpu == 0x80000000u && space.user_mappings() == 1);
    for (uint32_t i = 0; i < 4; ++i) CHECK(entry_at(table, i) == static_cast<uint32_t>(pages[i]));
    CHECK(entry_at(table, 4) == bad.physical());
    CHECK(*space.translate(0x80002010u) == 0x0F000010ull);
    // Refused: empty, a page not aligned, a page above 4 GiB (MMUv1 entries hold 32 bits), softpin.
    CHECK(space.map_list(ArrayView<const uint64_t>(), true, &gpu) == MapStatus::BadRange);
    const uint64_t unaligned[] = {0x20000000, 0x20001010};
    CHECK(space.map_list(ArrayView<const uint64_t>(unaligned), true, &gpu) == MapStatus::BadRange);
    const uint64_t high[] = {0x20000000, 0x100000000ull};
    CHECK(space.map_list(ArrayView<const uint64_t>(high), true, &gpu) == MapStatus::BadRange);
    CHECK(space.map_list_at(0x10000000, ArrayView<const uint64_t>(pages), true) == MapStatus::BadRange);
    CHECK(space.user_mappings() == 1 && entry_at(table, 4) == bad.physical());
    // unmap() takes the whole list out at once.
    CHECK(space.unmap(gpu, 4 * 0x1000));
    for (uint32_t i = 0; i < 4; ++i) CHECK(entry_at(table, i) == bad.physical());
    space.shutdown();
  }
  // MMUv2: WRITEABLE only when asked; softpin at a chosen address; an overlap is refused with nothing left mapped.
  {
    VivGcAddressSpace space(arena, MmuVersion::V2);
    CHECK(space.initialize(bad.physical(), 0));
    const uint64_t mtlb = space.root();
    const uint64_t pages[] = {0x30005000, 0x30001000, 0x30002000};
    uint32_t gpu = 0;
    CHECK(space.map_list(ArrayView<const uint64_t>(pages), false, &gpu) == MapStatus::Done);
    CHECK(gpu == VivGcAddressSpace::kSoftpinStart);
    const uint64_t stlb = entry_at(mtlb, gpu >> 22) & 0xFFFFF000u;
    CHECK(entry_at(stlb, 0) == (0x30005000u | mmuv2::kPresent) && entry_at(stlb, 1) == (0x30001000u | mmuv2::kPresent));
    CHECK(entry_at(stlb, 2) == (0x30002000u | mmuv2::kPresent) && entry_at(stlb, 3) == mmuv2::kException);
    CHECK(space.map_list_at(0x10000000, ArrayView<const uint64_t>(pages), true) == MapStatus::ModeConflict);
    CHECK(space.unmap(gpu, 3 * 0x1000) && space.user_mappings() == 0);
    // Softpin: writeable; a list that runs into another buffer maps nothing.
    CHECK(space.map_at(0x10002000, 0x40000000, 0x1000, true) == MapStatus::Done);
    CHECK(space.map_list_at(0x10000000, ArrayView<const uint64_t>(pages), true) == MapStatus::AlreadyMapped);
    CHECK(!space.translate(0x10000000).has_value() && !space.translate(0x10001000).has_value());
    CHECK(*space.translate(0x10002000) == 0x40000000ull);
    CHECK(space.map_list_at(0x10003000, ArrayView<const uint64_t>(pages), true) == MapStatus::Done);
    const uint64_t soft_stlb = entry_at(mtlb, 0x10003000u >> 22) & 0xFFFFF000u;
    CHECK(entry_at(soft_stlb, (0x10003000u >> 12) & 1023) == (0x30005000u | 0x5u));
    CHECK(space.map_list_at(0x003FF000, ArrayView<const uint64_t>(pages), true) == MapStatus::BadRange);   // below 4 MiB
    CHECK(space.map_list_at(0xFFFFE000u, ArrayView<const uint64_t>(pages), true) == MapStatus::BadRange);  // past the top
    CHECK(space.map_list(ArrayView<const uint64_t>(pages), true, &gpu) == MapStatus::ModeConflict);
    CHECK(space.user_mappings() == 2);
    space.shutdown();
  }
  // Every allocation failing in turn: nothing mapped, nothing left over.
  for (uint32_t n = 0;; ++n) {
    VivGcAddressSpace space(arena, MmuVersion::V2);
    CHECK(space.initialize(bad.physical(), 0));
    const uint64_t pages[] = {0x30000000, 0x30001000};
    arena.fail_after(n);
    // Across an MTLB boundary, so that two STLBs are needed.
    const MapStatus status = space.map_list_at(0x007FF000, ArrayView<const uint64_t>(pages), true);
    arena.clear_failures();
    if (status == MapStatus::Done) {
      CHECK(*space.translate(0x00800000) == 0x30001000ull);
      space.shutdown();
      break;
    }
    CHECK(status == MapStatus::OutOfMemory);
    CHECK(!space.translate(0x007FF000).has_value() && space.user_mappings() == 0);
    space.shutdown();
    CHECK(n < 8);
    if (n >= 8) break;
  }
  bad.shutdown();
  CHECK(arena.live_device_allocations() == 0);
}

void test_allocation_failures() {
  // Every allocation of initialize() + two mappings in different STLBs fails in turn; nothing is left behind.
  for (uint32_t n = 0;; ++n) {
    DmaArena arena;
    const uint64_t heap_before = arena.live_heap_allocations();
    bool done = false;
    {
      VivGcAddressSpace space(arena, MmuVersion::V2);
      arena.fail_after(n);
      if (space.initialize(0x1000, 0)) {
        uint32_t a = 0, b = 0;
        const MapStatus first = space.map(0x30000000, 0x1000, true, false, &a);
        const MapStatus second = first == MapStatus::Done ? space.map(0x31000000, 0x400000, true, false, &b) : first;
        if (first == MapStatus::Done && second == MapStatus::Done) {
          done = true;
          CHECK(*space.translate(b) == 0x31000000ull);
        } else {
          CHECK((first == MapStatus::Done ? second : first) == MapStatus::OutOfMemory);
          if (first == MapStatus::Done) CHECK(*space.translate(a) == 0x30000000ull && space.user_mappings() == 1);
        }
      } else {
        CHECK(!space.ready());
      }
    }
    arena.clear_failures();
    CHECK(arena.live_device_allocations() == 0);
    CHECK(arena.live_heap_allocations() == heap_before);
    if (done || n > 16) {
      CHECK(done);
      break;
    }
  }
}

void test_pta() {
  DmaArena arena;
  VivGcPta pta;
  CHECK(!pta.set(0, 0x1000));
  CHECK(pta.initialize(arena));
  CHECK(pta.physical() < (uint64_t{1} << 32) && arena.device_range_ok(pta.physical(), 4096));
  CHECK(*pta.allocate_index() == 0 && *pta.allocate_index() == 1);
  CHECK(pta.set(1, 0x12345000ull));
  CHECK(pta.entry(1) == 0x12345000ull);                                  // MODE4_K is 0
  CHECK(pta.set(2, 0xCD89ABC000ull));
  CHECK(pta.entry(2) == (0x89ABC000ull | (0xCDull << 32)));
  CHECK(!pta.set(3, 0x12345800ull));                                     // not 4 KiB aligned
  CHECK(!pta.set(3, uint64_t{1} << 40));
  CHECK(!pta.set(512, 0x1000));
  pta.release_index(1);
  CHECK(pta.entry(1) == 0);
  CHECK(*pta.allocate_index() == 1);
  for (uint32_t i = 2; i < 512; ++i) CHECK(pta.allocate_index().has_value());
  CHECK(!pta.allocate_index().has_value());
}

void test_restore_v1() {
  Core core(0x2000, 0x5108, false);
  VivGcHardware hw(core.hi, core.id, core.time);
  VivGcMmu mmu(hw);
  CHECK(mmu.restore_v1(0x10000000, 0x00ABC000) == VivGcMmu::Status::Done);
  CHECK(core.hi.wrote_exactly({
      {reg::kMcMemoryBaseAddrRa, 0x10000000}, {reg::kMcMemoryBaseAddrFe, 0x10000000}, {reg::kMcMemoryBaseAddrTx, 0x10000000},
      {reg::kMcMemoryBaseAddrPez, 0x10000000}, {reg::kMcMemoryBaseAddrPe, 0x10000000},
      {reg::kMcMmuFePageTable, 0x00ABC000}, {reg::kMcMmuTxPageTable, 0x00ABC000}, {reg::kMcMmuPePageTable, 0x00ABC000},
      {reg::kMcMmuPezPageTable, 0x00ABC000}, {reg::kMcMmuRaPageTable, 0x00ABC000},
  }));
  const uint64_t before = core.hi.write_count();
  CHECK(mmu.restore_v1(0, uint64_t{1} << 32) == VivGcMmu::Status::BadAddress);
  CHECK(core.hi.write_count() == before);
}

void test_restore_v2_nonsecure() {
  DmaArena arena;
  driver::DmaBuffer ring;
  CHECK(ring.allocate(arena, 4096, 4096, driver::DmaZone::Below4G));
  const uint64_t mtlb = 0x00A00000, bad = 0x00B00000;
  {
    // 3D and 2D: one block per pipe, 3D first.
    Core core(0x7000, 0x6214, true, false, true);
    VivGcHardware hw(core.hi, core.id, core.time);
    VivGcMmu mmu(hw);
    CHECK(mmu.restore_v2(ring.view().cast<uint32_t>(), ring.bus(), mtlb, bad) == VivGcMmu::Status::Done);
    // Per pipe: three LOAD_STATEs, SEM and STALL = 5 units; END 1 unit: PREFETCH 11.
    CHECK(core.hi.wrote_exactly({
        {reg::kFeCommandAddress, static_cast<uint32_t>(ring.bus())},
        {reg::kFeCommandControl, (1u << 16) | 11u},
        {reg::kMmuv2Control, 1},
    }));
    FakeVivGcFe fe = physical_fe();
    CHECK(fe.start(static_cast<uint32_t>(ring.bus()), 11) == FakeVivGcFe::Stop::End);
    CHECK(fe.violations.empty());
    const std::vector<std::pair<uint32_t, uint32_t>> wanted = {
        {reg::kGlPipeSelect, 0}, {reg::kMmuv2Configuration, 0x00A00000}, {reg::kMmuv2SafeAddress, 0x00B00000}, {reg::kGlSemaphoreToken, 0x701},
        {reg::kGlPipeSelect, 1}, {reg::kMmuv2Configuration, 0x00A00000}, {reg::kMmuv2SafeAddress, 0x00B00000}, {reg::kGlSemaphoreToken, 0x701},
    };
    CHECK(fe.writes == wanted);
  }
  {
    // Already enabled: nothing written, nothing started.
    Core core(0x7000, 0x6214, true);
    core.hi.define(reg::kMmuv2Control).reset_value(1);
    VivGcHardware hw(core.hi, core.id, core.time);
    VivGcMmu mmu(hw);
    CHECK(mmu.restore_v2(ring.view().cast<uint32_t>(), ring.bus(), mtlb, bad) == VivGcMmu::Status::AlreadyEnabled);
    CHECK(core.hi.write_count() == 0);
  }
  {
    // The bootstrap never finishes: 100 ms, then Timeout, and the MMU is not enabled.
    Core core(0x7000, 0x6214, true);
    core.hi.define(reg::kHiIdleState).read_only().reset_value(0x7FFFFFFE);
    VivGcHardware hw(core.hi, core.id, core.time);
    VivGcMmu mmu(hw);
    CHECK(mmu.restore_v2(ring.view().cast<uint32_t>(), ring.bus(), mtlb, bad) == VivGcMmu::Status::Timeout);
    CHECK(core.time.total_delay_us() >= VivGcMmu::kIdleTimeoutUs);
    CHECK(core.hi.writes_to(reg::kMmuv2Control).empty());
    CHECK(core.hi.writes_to(reg::kFeCommandControl).size() == 1);
  }
  {
    // Too small a view; addresses above 4 GiB.
    Core core(0x7000, 0x6214, true);
    VivGcHardware hw(core.hi, core.id, core.time);
    VivGcMmu mmu(hw);
    CHECK(mmu.restore_v2(ring.view().cast<uint32_t>().first(6), ring.bus(), mtlb, bad) == VivGcMmu::Status::NoRoom);
    CHECK(mmu.restore_v2(ring.view().cast<uint32_t>(), ring.bus(), uint64_t{1} << 32, bad) == VivGcMmu::Status::BadAddress);
    CHECK(core.hi.writes_to(reg::kFeCommandControl).empty());
  }
}

void test_restore_v2_secure() {
  DmaArena arena;
  driver::DmaBuffer ring;
  CHECK(ring.allocate(arena, 4096, 4096, driver::DmaZone::Below4G));
  VivGcPta pta;
  CHECK(pta.initialize(arena));
  const uint64_t mtlb = 0x00A00000, bad = 0x0300C00000ull;   // a safe page above 4 GiB: its bits 39:32 go into SAFE_ADDRESS_CONFIG
  Core core(0x7000, 0x6214, true, true);
  CHECK(core.id.security == SecurityMode::KernelSecure);
  VivGcHardware hw(core.hi, core.id, core.time);
  VivGcMmu mmu(hw);
  CHECK(mmu.restore_v2_secure(pta, 5, mtlb, ring.view().cast<uint32_t>(), ring.bus(), bad) == VivGcMmu::Status::Done);
  CHECK(pta.entry(5) == 0x00A00000ull);
  CHECK(core.hi.wrote_exactly({
      {reg::kMmuv2PtaAddressLow, static_cast<uint32_t>(pta.physical())},
      {reg::kMmuv2PtaAddressHigh, 0},
      {reg::kMmuv2PtaControl, 1},
      {reg::kMmuv2NonsecSafeAddrLow, 0x00C00000},
      {reg::kMmuv2SecSafeAddrLow, 0x00C00000},
      {reg::kMmuv2SafeAddressConfig, 0x03u | (0x03u << 16)},
      {reg::kFeCommandAddress, static_cast<uint32_t>(ring.bus())},
      {reg::kFeCommandControl, (1u << 16) | 2u},
      {reg::kMmuv2SecCommandControl, (1u << 16) | 2u},
      {reg::kMmuv2SecControl, 1},
  }));
  FakeVivGcFe fe = physical_fe();
  CHECK(fe.start(static_cast<uint32_t>(ring.bus()), 2) == FakeVivGcFe::Stop::End);
  CHECK(fe.writes.size() == 1 && fe.writes[0].first == reg::kMmuv2PtaConfig && fe.writes[0].second == 5);
  CHECK(fe.violations.empty());
  // Already enabled.
  Core again(0x7000, 0x6214, true, true);
  again.hi.define(reg::kMmuv2SecControl).reset_value(1);
  VivGcHardware hw2(again.hi, again.id, again.time);
  VivGcMmu mmu2(hw2);
  CHECK(mmu2.restore_v2_secure(pta, 5, mtlb, ring.view().cast<uint32_t>(), ring.bus(), bad) == VivGcMmu::Status::AlreadyEnabled);
  CHECK(again.hi.write_count() == 0);
  // A refused MTLB leaves every register untouched.
  Core refused(0x7000, 0x6214, true, true);
  VivGcHardware hw3(refused.hi, refused.id, refused.time);
  VivGcMmu mmu3(hw3);
  CHECK(mmu3.restore_v2_secure(pta, 6, 0x00A00800, ring.view().cast<uint32_t>(), ring.bus(), bad) == VivGcMmu::Status::BadAddress);
  CHECK(mmu3.restore_v2_secure(pta, 512, mtlb, ring.view().cast<uint32_t>(), ring.bus(), bad) == VivGcMmu::Status::BadAddress);
  CHECK(refused.hi.write_count() == 0);
}

void test_flush_blocks() {
  uint32_t words[16] = {};
  {
    VivGcCommandWriter writer{ArrayView<uint32_t>(words)};
    VivGcMmu::emit_v1_flush(writer);
    CHECK(writer.ok() && writer.position() == 2 * VivGcMmu::kV1FlushUnits);
    CHECK(words[0] == ((1u << 27) | (1u << 16) | (reg::kGlFlushMmu >> 2)) && words[1] == 0x1F);
  }
  {
    // Non-secure: CONFIGURATION = MODE_MASK | FLUSH | MTLB; SEM + STALL FE->PE.
    VivGcCommandWriter writer{ArrayView<uint32_t>(words)};
    VivGcMmu::emit_v2_flush(writer, SecurityMode::None, true, 7, 0x00A00000);
    CHECK(writer.ok() && writer.position() == 2 * VivGcMmu::kV2FlushUnits);
    CHECK(words[0] == ((1u << 27) | (1u << 16) | (reg::kMmuv2Configuration >> 2)) && words[1] == (0x00A00000u | 0x8u | 0x10u));
    CHECK(words[3] == 0x701 && words[4] == (9u << 27) && words[5] == 0x701);
  }
  {
    // Kernel-secure context switch: the PTA load first, then CONFIGURATION without an address.
    VivGcCommandWriter writer{ArrayView<uint32_t>(words)};
    VivGcMmu::emit_v2_flush(writer, SecurityMode::KernelSecure, true, 7, 0x00A00000);
    CHECK(writer.position() == 2 * (VivGcMmu::kV2FlushUnits + VivGcMmu::kPtaLoadUnits));
    CHECK(words[0] == ((1u << 27) | (1u << 16) | (reg::kMmuv2PtaConfig >> 2)) && words[1] == 7);
    CHECK(words[3] == 0x18u);
    // No switch: no PTA load.
    VivGcCommandWriter plain{ArrayView<uint32_t>(words)};
    VivGcMmu::emit_v2_flush(plain, SecurityMode::KernelSecure, false, 7, 0x00A00000);
    CHECK(plain.position() == 2 * VivGcMmu::kV2FlushUnits && words[1] == 0x18u);
  }
}

}  // namespace

int main() {
  test_bad_page();
  test_mmuv1();
  test_mmuv2_tables();
  test_page_lists();
  test_allocation_failures();
  test_pta();
  test_restore_v1();
  test_restore_v2_nonsecure();
  test_restore_v2_secure();
  test_flush_blocks();
  if (g_failed) {
    printf("VivGcMmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcMmuTest: all passed\n");
  return 0;
}

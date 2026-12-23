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

// The V3D MMU of docs/Hardware/Broadcom/VideoCoreVIandVII.md sections 7.3, 9 and 14.3: entries, the address space (page 0, placement, big and
// super pages, the physical limit, allocation failure at every index), the bring-up and flush sequences with their timeouts, and fault decoding.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeVc6V3dHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dMmu.hpp"

using namespace hardware::vc6_v3d;
using drivertest::FakeVc6V3dHardware;
using H = drivertest::FakeVc6V3dHardware;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_format() {
  Vc6V3dPageFormat format;
  // Section 9.2: valid 28, writeable 29, big 30, super 31, frame 23:0.
  CHECK(format.leaf_entry(0x12345000, kMapWriteable, 0) == ((1u << 28) | (1u << 29) | 0x12345));
  CHECK(format.leaf_entry(0xF'FFFF'F000ull, 0, 0) == ((1u << 28) | 0xFFFFFF));
  CHECK(format.leaf_entry(0x1000, kMapBigPage | kMapSuperPage, 0) == ((1u << 28) | (1u << 30) | (1u << 31) | 1));
  CHECK(format.leaf_entry(0x1000, 0x0F000000, 0) == ((1u << 28) | 1));   // bits 27:24 stay zero whatever the caller passes
  CHECK(format.present(1u << 28, 0) && !format.present(0x00FFFFFF, 0) && !format.is_block(0xFFFFFFFF, 0));
  CHECK(format.leaf_address((1u << 28) | (1u << 29) | 0xABCDE, 0) == 0xABCDE000ull);
  const hardware::driver::PageTableShape shape = Vc6V3dPageFormat::shape();
  CHECK(shape.valid() && shape.levels == 1 && shape.table_bytes(0) == 4 * 1024 * 1024 && shape.address_bits() == 32);
}

void test_address_space() {
  drivertest::DmaArena arena;
  {
    Vc6V3dAddressSpace space(arena);
    uint32_t gpu = 0;
    CHECK(space.map(0x100000, 0x1000, true, &gpu) == Vc6V3dAddressSpace::MapError::NotReady);
    CHECK(space.initialize());
    CHECK(space.ready() && (space.table_bus() & 0xFFF) == 0 && (space.scratch_bus() & 0xFFF) == 0 && arena.live_device_allocations() == 2);
    CHECK(arena.device_range_ok(space.table_bus(), kTableBytes) && arena.device_range_ok(space.scratch_bus(), kPageBytes));
    // The first mapping lands on page 1, never page 0; sizes round up to pages; the entries are right.
    CHECK(space.map(0x200000, 100, true, &gpu) == Vc6V3dAddressSpace::MapError::None && gpu == 0x1000);
    CHECK(space.entry(0x1000) == ((1u << 28) | (1u << 29) | 0x200) && space.entry(0x0) == 0 && space.entry(0x2000) == 0);
    uint32_t ro = 0;
    CHECK(space.map(0x300000, 0x3000, false, &ro) == Vc6V3dAddressSpace::MapError::None && ro == 0x2000);
    CHECK(space.entry(0x2000) == ((1u << 28) | 0x300) && space.entry(0x4000) == ((1u << 28) | 0x302));
    CHECK(space.translate(0x3004).has_value() && space.translate(0x3004).value() == 0x301004);
    CHECK(space.mapping_count() == 2);
    // Unmapping clears the entries and gives the addresses back; only the start of a mapping unmaps.
    CHECK(!space.unmap(0x3000) && !space.unmap(0x7000));
    CHECK(space.unmap(0x2000) && space.entry(0x2000) == 0 && space.entry(0x4000) == 0 && space.mapping_count() == 1);
    CHECK(space.map(0x300000, 0x2000, false, &ro) == Vc6V3dAddressSpace::MapError::None && ro == 0x2000);
    // Bad arguments.
    CHECK(space.map(0x300800, 0x1000, true, &gpu) == Vc6V3dAddressSpace::MapError::BadRange);
    CHECK(space.map(0x300000, 0, true, &gpu) == Vc6V3dAddressSpace::MapError::BadRange);
    // The physical limit (section 4: 36 bits; less when MMU_DEBUG_INFO says so).
    CHECK(space.map(0xF'FFFF'F000ull, 0x1000, true, &gpu) == Vc6V3dAddressSpace::MapError::None);
    CHECK(space.map(0xF'FFFF'F000ull, 0x2000, true, &gpu) == Vc6V3dAddressSpace::MapError::BeyondPhysicalLimit);
    CHECK(space.map(0x10'0000'0000ull, 0x1000, true, &gpu) == Vc6V3dAddressSpace::MapError::BeyondPhysicalLimit);
    space.set_physical_bits(35);
    CHECK(space.physical_bits() == 35 && space.map(0x8'0000'0000ull, 0x1000, true, &gpu) == Vc6V3dAddressSpace::MapError::BeyondPhysicalLimit);
    space.set_physical_bits(40);
    CHECK(space.physical_bits() == 36);
    // The whole space runs out as an ordinary outcome.
    CHECK(space.map(0, 0xFFFFF000ull, true, &gpu) == Vc6V3dAddressSpace::MapError::OutOfAddresses);
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

void test_large_pages() {
  drivertest::DmaArena arena;
  Vc6V3dAddressSpace space(arena);
  CHECK(space.initialize());
  space.set_large_pages(true);
  uint32_t small = 0, big = 0, super = 0;
  CHECK(space.map(0x10000000, 0x1000, true, &small) == Vc6V3dAddressSpace::MapError::None && small == 0x1000);
  // 64 KiB: placed 64 KiB aligned, 16 entries with the big bit and their own frame each.
  CHECK(space.map(0x10010000, 0x10000, true, &big) == Vc6V3dAddressSpace::MapError::None && big == 0x10000);
  for (uint32_t i = 0; i < 16; ++i) CHECK(space.entry(big + i * 0x1000) == ((1u << 28) | (1u << 29) | (1u << 30) | (0x10010 + i)));
  // 1 MiB + 64 KiB + 4 KiB at an aligned physical address: 256 super entries, 16 big ones, then a plain page.
  const uint64_t phys = 0x20000000;
  CHECK(space.map(phys, 0x100000 + 0x10000 + 0x1000, false, &super) == Vc6V3dAddressSpace::MapError::None && super == 0x100000);
  CHECK(space.entry(super) == ((1u << 28) | (1u << 31) | 0x20000) && space.entry(super + 0xFF000) == ((1u << 28) | (1u << 31) | 0x200FF));
  CHECK(space.entry(super + 0x100000) == ((1u << 28) | (1u << 30) | 0x20100) && space.entry(super + 0x10F000) == ((1u << 28) | (1u << 30) | 0x2010F));
  CHECK(space.entry(super + 0x110000) == ((1u << 28) | 0x20110));
  // Physical memory that is not aligned: plain pages, even at an aligned GPU address.
  uint32_t odd = 0;
  CHECK(space.map(0x30001000, 0x100000, true, &odd) == Vc6V3dAddressSpace::MapError::None && (odd & 0xFFFFF) == 0);
  for (uint32_t i = 0; i < 256; i += 17) CHECK(space.entry(odd + i * 0x1000) == ((1u << 28) | (1u << 29) | (0x30001 + i)));
  CHECK(space.unmap(super) && space.entry(super) == 0 && space.entry(super + 0x110000) == 0);
  // Without large pages nothing gets the size bits.
  space.set_large_pages(false);
  uint32_t plain = 0;
  CHECK(space.map(0x40000000, 0x100000, true, &plain) == Vc6V3dAddressSpace::MapError::None);
  CHECK(space.entry(plain) == ((1u << 28) | (1u << 29) | 0x40000));
}

void test_allocation_failures() {
  // initialize() at every allocation index: no device memory kept, and nothing at all once the object is gone.
  for (uint32_t n = 0;; ++n) {
    drivertest::DmaArena arena;
    bool ok = false;
    {
      Vc6V3dAddressSpace space(arena);
      arena.fail_after(n);
      ok = space.initialize();
      arena.clear_failures();
      CHECK(ok == space.ready());
      if (!ok) CHECK(arena.live_device_allocations() == 0);
      // A map that needs no table allocation still works after a failed attempt was retried.
      if (!ok) CHECK(space.initialize());
      uint32_t gpu = 0;
      CHECK(space.map(0x100000, 0x1000, true, &gpu) == Vc6V3dAddressSpace::MapError::None && gpu == 0x1000);
    }
    CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
    if (ok) break;
    CHECK(n < 16);
    if (n >= 16) break;
  }
}

void test_sequences() {
  for (const uint32_t version : {42u, 71u}) {
    FakeVc6V3dHardware hw(version);
    drivertest::FakeDriverTime time;
    Vc6V3dMmu mmu(hw.hub, time, version);
    const MmuWidths widths = mmu.read_widths();
    CHECK(widths.va_bits == 32 && widths.pa_bits == 35 && widths.version == 1);
    hw.hub.clear_log();
    CHECK(mmu.enable(0x12345000, 0xABCDE000) == MmuStatus::Ok);
    // Section 7.3 then 9.3, exactly.
    const uint32_t ctl = 1u | (1u << 16) | (1u << 19) | (1u << 18) | (1u << 11) | (1u << 10) | (1u << 26) | (1u << 25);
    CHECK(hw.hub.wrote_exactly({{H::kMmuPtPaBase, 0x12345},
                                {H::kMmuCtl, ctl},
                                {H::kMmuIllegalAddr, 0xABCDE | (1u << 31)},
                                {H::kMmucControl, 1},
                                {H::kMmucControl, 3},
                                {H::kMmuCtl, ctl | (1u << 2)}}));
    CHECK(hw.tlb_clears == 1 && hw.mmu_cache_flushes == 1 && (hw.mmu_ctl() & (1u << 7)) == 0);
    CHECK(hw.hub.violations().empty());
  }
  // Each poll running out: 100 ms, then the status.
  {
    FakeVc6V3dHardware hw(42);
    drivertest::FakeDriverTime time;
    Vc6V3dMmu mmu(hw.hub, time, 42);
    hw.mmu_cache_stuck = true;
    const uint64_t start = time.now_us();
    CHECK(mmu.flush() == MmuStatus::CacheFlushTimeout && time.now_us() - start >= kMmuTimeoutUs && time.now_us() - start < kMmuTimeoutUs + 1000);
    CHECK(hw.tlb_clears == 0);   // the TLB clear is not started after a failed cache flush
    hw.mmu_cache_stuck = false;
    hw.tlb_stuck = true;
    const uint64_t before = time.now_us();
    CHECK(mmu.flush() == MmuStatus::TlbClearTimeout && time.now_us() - before >= kMmuTimeoutUs);
    hw.hub.set_dead(true);
    CHECK(mmu.flush() == MmuStatus::Dead);
  }
  for (int s = 0; s <= static_cast<int>(MmuStatus::Dead); ++s) CHECK(strcmp(mmu_status_name(static_cast<MmuStatus>(s)), "?") != 0);
}

void test_faults() {
  // 4.2: a PTB fault (ID 0x20) with the invalid-PTE status latched.
  {
    FakeVc6V3dHardware hw(42);
    drivertest::FakeDriverTime time;
    Vc6V3dMmu mmu(hw.hub, time, 42);
    hw.latch_mmu_fault(1u << 20, 0x120, 0x00ABC000, 1u << 4);
    const MmuFault f = mmu.take_fault(1u << 4, 32);
    CHECK(f.client == hardware::vc6_v3d::reg::AxiClient::Ptb && f.axi_id == 0x120 && f.address == 0x00ABC000 && f.page_invalid && !f.write_violation);
    CHECK((f.control & (1u << 20)) != 0 && (hw.mmu_ctl() & (1u << 20)) == 0);   // written back with its own value: cleared
    CHECK(hw.hub.writes_to(H::kMmuCtl).back() == f.control);
  }
  // 7.1: the address is shifted by va_width - 32; the 7.1 table.
  {
    FakeVc6V3dHardware hw(71);
    drivertest::FakeDriverTime time;
    Vc6V3dMmu mmu(hw.hub, time, 71);
    hw.latch_mmu_fault(1u << 12, 0x3a, 0x1000, 1u << 5);
    const MmuFault f = mmu.take_fault(1u << 5, 34);
    CHECK(f.client == hardware::vc6_v3d::reg::AxiClient::Csd && f.address == 0x4000 && f.write_violation);
  }
  using hardware::vc6_v3d::reg::AxiClient;
  CHECK(axi_client(0x00, 42) == AxiClient::L2t && axi_client(0x1f, 42) == AxiClient::L2t && axi_client(0x87, 41) == AxiClient::Cle);
  CHECK(axi_client(0x40, 42) == AxiClient::Pse && axi_client(0x7f, 42) == AxiClient::Tlb && axi_client(0xa0, 42) == AxiClient::Tfu);
  CHECK(axi_client(0xdf, 42) == AxiClient::Mmu && axi_client(0xe0, 42) == AxiClient::Gmp && axi_client(0xa1, 42) == AxiClient::Unknown);
  CHECK(axi_client(0x2f, 71) == AxiClient::L2t && axi_client(0x37, 71) == AxiClient::Cle && axi_client(0x38, 71) == AxiClient::Ptb);
  CHECK(axi_client(0x39, 71) == AxiClient::Pse && axi_client(0x5f, 71) == AxiClient::Tlb && axi_client(0x7d, 71) == AxiClient::Tfu);
  CHECK(axi_client(0x6f, 71) == AxiClient::Mmu && axi_client(0xff, 71) == AxiClient::Gmp && axi_client(0x7b, 71) == AxiClient::Unknown);
  CHECK(axi_client(0x20, 33) == AxiClient::Unknown);
  CHECK(strcmp(axi_client_name(AxiClient::Tfu), "TFU") == 0 && strcmp(axi_client_name(AxiClient::Unknown), "unknown") == 0);
  // disable()
  FakeVc6V3dHardware hw(42);
  drivertest::FakeDriverTime time;
  Vc6V3dMmu mmu(hw.hub, time, 42);
  mmu.disable();
  CHECK(hw.hub.wrote_exactly({{H::kMmuCtl, 0}, {H::kMmucControl, 0}}));
}

}  // namespace

int main() {
  test_format();
  test_address_space();
  test_large_pages();
  test_allocation_failures();
  test_sequences();
  test_faults();
  if (g_failed) {
    printf("Vc6V3dMmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dMmuTest: all passed\n");
  return 0;
}

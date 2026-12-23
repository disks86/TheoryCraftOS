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

// Host test of the amdgpu core's page tables (AmdgpuCore.md 9.3 to 9.5): the builder shape of each generation's geometry, the entries a
// GC 11 VM writes at every level (walked by hand from the root PDE), the upper half and the hole, large pages, translate-further on Raven
// (3 levels, 18-bit root) and on GC 9.4.2, GC 12 large pages, out-of-memory and bad-argument paths, and the GART table.
#include <stdio.h>
#include "DmaArena.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVm.hpp"

using namespace hardware::amd_core;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

IpVersion gc(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

struct Setup {
  AddressingProfile profile;
  PageTableGeometry geometry;
};

Setup setup(GmcGeneration generation, IpVersion version, uint8_t revision = 0) {
  Setup s;
  CHECK(addressing_profile(generation, version, &s.profile));
  CHECK(page_table_geometry(generation, version, revision, &s.geometry));
  return s;
}

// Reads the 8-byte entry `index` of the table at bus address `table` (the arena's device memory is identity-mapped).
uint64_t load(uint64_t table, uint64_t index) {
  const uint8_t* bytes = hardware::driver::dma_pointer(table + index * 8);
  uint64_t value = 0;
  for (uint32_t i = 0; i < 8; ++i) value |= uint64_t{bytes[i]} << (8 * i);
  return value;
}

constexpr uint64_t kRw = pte::kValid | pte::kReadable | pte::kWriteable;

void test_shapes() {
  hardware::driver::PageTableShape shape;
  const Setup g11 = setup(GmcGeneration::kGc11, gc(11, 0, 0));
  AmdCorePageFormat f11(GmcGeneration::kGc11, g11.profile, g11.geometry, false, false);
  CHECK(f11.shape(&shape) && shape.levels == 4 && shape.index_bits[0] == 9 && shape.index_bits[3] == 9 && shape.address_bits() == 48);
  CHECK(f11.pt_level(0) == PtLevel::kPdb2 && f11.pt_level(3) == PtLevel::kPtb);
  const Setup raven = setup(GmcGeneration::kGc9, gc(9, 1, 0), 2);
  AmdCorePageFormat fr(GmcGeneration::kGc9, raven.profile, raven.geometry, false, false);
  CHECK(fr.shape(&shape) && shape.levels == 3 && shape.index_bits[0] == 18 && shape.address_bits() == 48);
  const Setup g121 = setup(GmcGeneration::kGc12_1, gc(12, 1, 0));
  AmdCorePageFormat f121(GmcGeneration::kGc12_1, g121.profile, g121.geometry, true, true);
  CHECK(f121.shape(&shape) && shape.levels == 5 && shape.address_bits() == 57);
  // A geometry with no levels, or an unknown generation, cannot be walked.
  AmdCorePageFormat none(GmcGeneration::kGc11, g11.profile, PageTableGeometry{}, false, false);
  CHECK(!none.shape(&shape));
  AmdCorePageFormat unknown(GmcGeneration::kUnknown, g11.profile, g11.geometry, false, false);
  CHECK(!unknown.shape(&shape));
  DmaArena arena;
  AmdCoreVm vm(arena, none);
  CHECK(vm.initialize() == VmError::kBadShape && !vm.ready() && vm.root_pde() == 0);
  CHECK(vm.map(0x10000, 0x100000, 4096, kRw) == VmError::kNotReady);
}

void test_gc11_walk() {
  DmaArena arena;
  const Setup s = setup(GmcGeneration::kGc11, gc(11, 0, 0));
  AmdCorePageFormat format(GmcGeneration::kGc11, s.profile, s.geometry, false, false);
  AmdCoreVm vm(arena, format);
  CHECK(vm.initialize() == VmError::kNone && vm.ready());
  const uint64_t root = vm.builder().root();
  CHECK(vm.root_pde() == (root | pte::kValid));

  // VA 0x0000_7F12_3456_7000: PDB2 index 0xFE, PDB1 0x48, PDB0 0x1A2, PTB 0x167.
  const uint64_t va = 0x00007F1234567000ull;
  CHECK(vm.map(va, 0x40000000ull, 4096, kRw | pte::kSystem) == VmError::kNone);
  const uint64_t pdb2 = load(root, 0xFE);
  CHECK((pdb2 & 0xFFF) == pte::kValid && (pdb2 >> 59) == 0);
  const uint64_t pdb1 = load(pdb2 & ~0xFFFull, 0x48);
  CHECK((pdb1 & 0xFFF) == pte::kValid);
  const uint64_t pdb0 = load(pdb1 & ~0xFFFull, 0x1A2);
  CHECK((pdb0 & 0xFFF) == pte::kValid && (pdb0 & pte::kPdePte) == 0);
  CHECK(load(pdb0 & ~0xFFFull, 0x167) == (0x40000000ull | kRw | pte::kSystem));
  CHECK(vm.translate(va + 0x123).has_value() && vm.translate(va + 0x123).value() == 0x40000123ull);
  uint64_t entry = 0;
  uint32_t level = 0;
  CHECK(vm.entry_for(va, &entry, &level) && level == 3 && entry == (0x40000000ull | kRw | pte::kSystem));
  CHECK(vm.map(va, 0x50000000ull, 4096, kRw) == VmError::kAlreadyMapped);
  CHECK(vm.unmap(va, 4096) && !vm.translate(va).has_value());

  // The upper half folds onto the top of the table: 0xFFFF_8000_0000_0000 is index 0x100 of the root.
  CHECK(vm.map(0xFFFF800000000000ull, 0x60000000ull, 8192, kRw) == VmError::kNone);
  CHECK(load(root, 0x100) != 0);
  CHECK(vm.translate(0xFFFF800000001000ull).value() == 0x60001000ull);
  // The hole, a range running into it, misalignment, a physical address beyond 47:12, flags in the address bits.
  CHECK(vm.map(0x0000800000000000ull, 0x1000, 4096, kRw) == VmError::kBadAddress);
  CHECK(vm.map(0x00007FFFFFFFF000ull, 0x1000, 8192, kRw) == VmError::kBadAddress);
  CHECK(vm.map(0x10800, 0x1000, 4096, kRw) == VmError::kBadAddress);
  CHECK(vm.map(0x10000, 0x1000, 0, kRw) == VmError::kBadAddress);
  CHECK(vm.map(0x10000, 0x1000000000000ull, 4096, kRw) == VmError::kBadAddress);
  CHECK(vm.map(0x10000, 0xFFFFFFFFFFFFF000ull, 8192, kRw) == VmError::kBadAddress);
  CHECK(vm.map(0x10000, 0x1000, 4096, kRw | 0x2000) == VmError::kBadFlags);
  CHECK(!vm.unmap(0x0000800000000000ull, 4096));

  // A 2 MiB large page in PDB0: PDE_PTE set.
  CHECK(vm.map(0x200000000ull, 0x80000000ull, 2ull << 20, kRw, true) == VmError::kNone);
  CHECK(vm.entry_for(0x200000000ull, &entry, &level) && level == 2 && entry == (0x80000000ull | kRw | pte::kPdePte));
  CHECK(vm.translate(0x200012345ull).value() == 0x80012345ull);
  CHECK(vm.map(0x200400000ull, 0x80100000ull, 2ull << 20, kRw, true) == VmError::kBadAddress);   // physical not 2 MiB aligned

  // Out of memory while building the path: nothing stays mapped.
  arena.fail_after(1, true);
  CHECK(vm.map(0x0000400000000000ull, 0x1000, 4096, kRw) == VmError::kOutOfMemory);
  CHECK(!vm.translate(0x0000400000000000ull).has_value());
  arena.fail_after(UINT32_MAX);
}

void test_translate_further() {
  DmaArena arena;
  // Raven rev 2: 3 levels, PDB1 root with 2^18 entries; PDB1 entries pointing at a PDB0 get BFS 9, PDB0 entries pointing at a PTB the TF bit.
  const Setup s = setup(GmcGeneration::kGc9, gc(9, 1, 0), 2);
  AmdCorePageFormat format(GmcGeneration::kGc9, s.profile, s.geometry, false, false);
  AmdCoreVm vm(arena, format);
  CHECK(vm.initialize() == VmError::kNone);
  const uint64_t root = vm.builder().root();
  CHECK(vm.root_pde() == (root | pte::kValid));
  const uint64_t va = 0x0000123456789000ull;   // root index va >> 30, PDB0 (va >> 21) & 511, PTB (va >> 12) & 511
  CHECK(vm.map(va, 0x7000000ull, 4096, kRw) == VmError::kNone);
  const uint64_t pdb1 = load(root, va >> 30);
  CHECK((pdb1 >> 59) == 9 && (pdb1 & pte::kValid) != 0);
  const uint64_t pdb0 = load(pdb1 & pte::kPdeAddressMask & ~0xFFFull, (va >> 21) & 511);
  CHECK((pdb0 & pte::kTranslateFurther) != 0 && (pdb0 & pte::kPdePte) == 0);
  CHECK(vm.translate(va).value() == 0x7000000ull);
  // A large page under TF: PDE_PTE clear; told apart from the PTB pointer by the missing TF bit.
  CHECK(vm.map(0x40000000ull, 0x10000000ull, 2ull << 20, kRw, true) == VmError::kNone);
  uint64_t entry = 0;
  uint32_t level = 0;
  CHECK(vm.entry_for(0x40000000ull, &entry, &level) && level == 1 && entry == (0x10000000ull | kRw));
  CHECK(vm.translate(0x40001000ull).value() == 0x10001000ull);
  // Not VALID: bit 12 of the address marks it (9.5); the address read back is still the 2 MiB page.
  CHECK(vm.map(0x40200000ull, 0x10200000ull, 2ull << 20, pte::kReadable, true) == VmError::kNone);
  CHECK(vm.entry_for(0x40200000ull, &entry, &level) && entry == (0x10201000ull | pte::kReadable));
  CHECK(format.leaf_address(entry, 1) == 0x10200000ull);
}

void test_gc12_and_legacy() {
  DmaArena arena;
  const Setup s = setup(GmcGeneration::kGc12_0, gc(12, 0, 0));
  AmdCorePageFormat format(GmcGeneration::kGc12_0, s.profile, s.geometry, true, true);
  AmdCoreVm vm(arena, format);
  CHECK(vm.initialize() == VmError::kNone);
  CHECK(vm.root_pde() == (vm.builder().root() | pte::kValid | pte::kSystem | pte::kSnooped));
  CHECK(vm.map(0x400000ull, 0x20000000ull, 2ull << 20, kRw, true) == VmError::kNone);
  uint64_t entry = 0;
  uint32_t level = 0;
  CHECK(vm.entry_for(0x400000ull, &entry, &level) && level == 2 && entry == (0x20000000ull | kRw | pte::kIsPteGc12));
  CHECK(vm.map(0x1000ull, 0x30000000ull, 4096, kRw | pte::kIsPteGc12) == VmError::kNone);
  CHECK(vm.entry_for(0x1000ull, &entry, &level) && level == 3);
  CHECK(format.is_block(pte::kIsPteGc12 | 0x200000, 2) && !format.is_block(pte::kValid | 0x200000, 2) && !format.is_block(pte::kIsPteGc12, 3));
  // GMC 8: no large pages (no PDE_PTE bit before GC 9).
  AddressingProfile legacy_profile;
  CHECK(addressing_profile(GmcGeneration::kGmc8, gc(8, 0, 0), &legacy_profile));
  PageTableGeometry legacy;
  CHECK(page_table_geometry(GmcGeneration::kGmc8, gc(8, 0, 0), 0, &legacy, 9, 64ull << 30));
  AmdCorePageFormat lf(GmcGeneration::kGmc8, legacy_profile, legacy, false, false);
  CHECK(!lf.leaf_allowed(legacy.levels - 2u) && lf.leaf_allowed(legacy.levels - 1u));
  hardware::driver::PageTableShape shape;
  CHECK(lf.shape(&shape) && shape.levels == 2);
  AmdCoreVm lvm(arena, lf);
  CHECK(lvm.initialize() == VmError::kNone);
  CHECK(lvm.map(0x200000ull, 0x200000ull, 2ull << 20, kRw, true) == VmError::kBadFlags);
  CHECK(lvm.map(0x200000ull, 0x200000ull, 4096, kRw) == VmError::kNone);
}

void test_gart() {
  AddressingProfile profile;
  CHECK(addressing_profile(GmcGeneration::kGc11, gc(11, 0, 0), &profile));
  uint8_t storage[512 * 8] = {};   // a 2 MiB GART
  AmdCoreGart gart(profile, ByteView(storage, sizeof(storage)), 0x8000F00000ull, 0x7FFF00000000ull);
  CHECK(gart.pages() == 512 && gart.base_pde() == 0x8000F00001ull && gart.address_of(3) == 0x7FFF00003000ull);
  const uint64_t pages[] = {0x123456000ull, 0x2000ull, 0x7FFFFFFFF000ull};
  uint64_t flags = 0;
  CHECK(kernel_pte_flags(GmcGeneration::kGc11, true, true, false, &flags));
  CHECK(gart.bind(10, ArrayView<const uint64_t>(pages), flags));
  CHECK(gart.entry(10) == (0x123456000ull | flags) && gart.entry(12) == (0x7FFFFFFFF000ull | flags) && gart.entry(13) == 0);
  CHECK(storage[80] == static_cast<uint8_t>(flags) && storage[81] == static_cast<uint8_t>(0x60 | (flags >> 8)));   // little-endian
  // Failures write nothing: past the end, an address beyond 47:12, flags in the address bits.
  CHECK(!gart.bind(510, ArrayView<const uint64_t>(pages), flags) && gart.entry(510) == 0);
  const uint64_t too_high[] = {0x1000ull, 0x1000000000000ull};
  CHECK(!gart.bind(20, ArrayView<const uint64_t>(too_high), flags) && gart.entry(20) == 0);
  CHECK(!gart.bind(20, ArrayView<const uint64_t>(pages), flags | 0x1000) && gart.entry(20) == 0);
  CHECK(!gart.bind(513, ArrayView<const uint64_t>(), flags));
  CHECK(gart.unbind(10, 2) && gart.entry(10) == 0 && gart.entry(11) == 0 && gart.entry(12) != 0);
  CHECK(!gart.unbind(500, 13) && gart.entry(511) == 0);
  CHECK(gart.entry(512) == 0);
  CHECK(gart.reset_magic().size() == 64 && gart.reset_magic().data() == storage);
  uint8_t small[32] = {};
  AmdCoreGart tiny(profile, ByteView(small, sizeof(small)), 0, 0);
  CHECK(tiny.reset_magic().size() == 0 && tiny.pages() == 4);
}

}  // namespace

int main() {
  test_shapes();
  test_gc11_walk();
  test_translate_further();
  test_gc12_and_legacy();
  test_gart();
  if (g_failed) {
    printf("AmdCoreVmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreVmTest: all passed\n");
  return 0;
}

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

// The PowerVR Rogue firmware heap and its objects (PowerVrRogue/PvrRogueFirmwareMemory) and the generated firmware-interface layouts (PvrRogueFwif.hpp):
// the sizes the document gives, objects in the general part and at fixed places, the firmware addresses of section 6 recomputed here, the page-table
// entries a firmware object gets (walked independently: PM/META protect always, SLC bypass when uncached), the MIPS page table, the MMUCACHE flags
// after each change, release, field access, and memory running out at every allocation.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFirmwareMemory.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t read32(uint64_t address) {
  uint32_t v;
  memcpy(&v, reinterpret_cast<const void*>(address), 4);
  return v;
}
uint64_t read64(uint64_t address) {
  uint64_t v;
  memcpy(&v, reinterpret_cast<const void*>(address), 8);
  return v;
}
// Section 9 walker; returns the leaf entry (0 if a level is missing).
uint64_t leaf(uint64_t catalogue, uint64_t va) {
  const uint32_t pce = read32(catalogue + ((va >> 30) & 0x3FF) * 4);
  if ((pce & 1) == 0) return 0;
  const uint64_t pde = read64((uint64_t(pce >> 4) << 12) + ((va >> 21) & 0x1FF) * 8);
  if ((pde & 1) == 0) return 0;
  return read64((pde & 0xFF'FFFF'F000ull) + ((va >> 12) & 0x1FF) * 8);
}

void test_layouts() {
  // Sizes and offsets section 8 states in prose, against the generated tables.
  CHECK(fwif::RogueFwifKccbCmd::kSize == 88 && fwif::RogueFwifFwccbCmd::kSize == 88);
  CHECK(fwif::RogueFwifKccbCmd::cmd_data.offset == 8);
  CHECK(fwif::RogueFwifCcbCtl::kSize == 144);
  CHECK(fwif::RogueFwifCcbCtl::write_offset.offset == 0 && fwif::RogueFwifCcbCtl::read_offset.offset == 0x80 &&
        fwif::RogueFwifCcbCtl::wrap_mask.offset == 0x84 && fwif::RogueFwifCcbCtl::cmd_size.offset == 0x88);
  CHECK(fwif::RogueFwifCcbCmdHeader::kSize == 40);
  CHECK(fwif::RogueFwifFwrendercontext::kSize == 680);
  CHECK(fwif::RogueFwifSysinit::firmware_started.offset == 0x160 && fwif::RogueFwifSysinit::firmware_started.bytes == 1);
  CHECK(fwif::RogueFwifOsdata::kccb_cmds_executed.offset == 0x238);
  CHECK(fwif::RogueFwifSysdata::pow_state.offset == 0x8 && fwif::RogueFwifSysdata::hwr_state_flags.offset == 0xDF8);
  CHECK(fwif::RogueFwifHwrtdata::kAlign == 64);
  CHECK(fwif::kStructureCount == 113);
  // Nested members are at their own offsets within the outer struct.
  CHECK(fwif::RogueFwifKccbCmd::cmd_data_mmu_cache_data.offset == 8 && fwif::RogueFwifMmucachedata::kSize == 12);
}

void test_meta_heap() {
  drivertest::DmaArena arena;
  PvrRogueFirmwareHeap heap(arena);
  CHECK(heap.initialize(FirmwareProcessor::None, 40) == FwMemoryError::BadRange);
  CHECK(heap.initialize(FirmwareProcessor::Meta, 31) == FwMemoryError::BadRange);
  PvrRogueFwObject early;
  CHECK(heap.allocate(64, false, early) == FwMemoryError::NotReady);
  CHECK(heap.initialize(FirmwareProcessor::Meta, 40) == FwMemoryError::None);
  CHECK(heap.layout().size == (32ull << 20) && heap.layout().config_area == (32ull << 20) - 192 * 1024);
  CHECK(heap.catalogue_physical() != 0 && (heap.catalogue_physical() & 0xFFF) == 0);

  PvrRogueFwObject code;
  CHECK(heap.allocate_at(0, 100 * 1024, true, code) == FwMemoryError::None);
  CHECK(code.offset() == 0 && code.size() == 100 * 1024 && code.cached());
  CHECK(code.gpu_address() == 0xE1C0000000ull);
  CHECK(code.fw_address() == 0x10000000u);                   // META cached: off + 0x10000000
  CHECK(heap.take_flush_flags() == (kMmuCachePt | kMmuCacheTlb | kMmuCacheInterrupt | kMmuCachePd | kMmuCachePc));
  CHECK(heap.take_flush_flags() == 0);

  PvrRogueFwObject object;
  CHECK(heap.allocate(5000, false, object) == FwMemoryError::None);
  CHECK(object.offset() >= 100 * 1024 && (object.offset() & 0xFFF) == 0);   // after the fixed code object
  CHECK(object.fw_address() == ((uint32_t(object.offset()) + 0x10000000u) | 0x80000000u | 0x60000000u));
  CHECK(heap.take_flush_flags() == (kMmuCachePt | kMmuCacheTlb | kMmuCacheInterrupt));   // same PD and PC: only the table changed
  // Its pages: valid, the object's memory, PM/META protect, SLC bypass (uncached); the code object without SLC bypass.
  for (uint64_t page = 0; page < 2; ++page) {
    const uint64_t pte = leaf(heap.catalogue_physical(), object.gpu_address() + page * 4096);
    CHECK((pte & 1) && (pte & 0xFF'FFFF'F000ull) == object.physical() + page * 4096);
    CHECK((pte & (1ull << 62)) && (pte & (1ull << 3)));
    CHECK((pte & ((1ull << 1) | (1ull << 2) | (1ull << 4) | (1ull << 5))) == 0);   // read-only, coherent, PM source, pending stay 0
  }
  const uint64_t code_pte = leaf(heap.catalogue_physical(), code.gpu_address());
  CHECK((code_pte & (1ull << 62)) && (code_pte & (1ull << 3)) == 0);

  // Field access.
  object.write32(4, 0x11223344);
  object.write64(8, 0x0102030405060708ull);
  object.write8(16, 0x5A);
  CHECK(object.read32(4) == 0x11223344 && object.read64(8) == 0x0102030405060708ull && object.read8(16) == 0x5A);
  object.write(fwif::Member{20, 2}, 0xBEEF);
  CHECK(object.read(fwif::Member{20, 2}) == 0xBEEF && object.read8(22) == 0);
  const uint8_t bytes[4] = {1, 2, 3, 4};
  CHECK(object.copy_in(4996, ConstByteView(bytes, 4)));
  CHECK(!object.copy_in(4997, ConstByteView(bytes, 4)));      // one past the object's 5000 bytes (the page behind is not the object)
  uint8_t back[4] = {};
  CHECK(object.copy_out(4996, ByteView(back, 4)) && memcmp(back, bytes, 4) == 0);
  CHECK(!object.copy_out(5000, ByteView(back, 1)));
  object.zero();
  CHECK(object.read32(4) == 0 && object.read32(4996) == 0);

  // Config-area placements: fixed offsets; an overlap and a range straddling the general part are refused.
  const uint64_t config = heap.layout().config_area;
  PvrRogueFwObject connection, osinit, again, straddle, in_code;
  CHECK(heap.allocate_at(config, 16, false, connection) == FwMemoryError::None);
  CHECK(heap.allocate_at(config + 64 * 1024, 104, false, osinit) == FwMemoryError::None);
  CHECK(osinit.fw_address() == ((uint32_t(config + 64 * 1024) + 0x10000000u) | 0xE0000000u));
  CHECK(heap.allocate_at(config, 16, false, again) == FwMemoryError::BadRange);
  CHECK(heap.allocate_at(config - 4096, 8192, false, straddle) == FwMemoryError::BadRange);
  CHECK(heap.allocate_at(4096, 4096, false, in_code) == FwMemoryError::BadRange);   // inside the code object
  CHECK(heap.allocate_at(config + 1, 16, false, again) == FwMemoryError::BadRange);   // misaligned
  CHECK(heap.allocate_at(heap.layout().size, 16, false, again) == FwMemoryError::BadRange);
  CHECK(heap.allocate_at(heap.layout().size - 4096, 8192, false, again) == FwMemoryError::BadRange);
  CHECK(heap.allocate(0, false, again) == FwMemoryError::BadRange);
  connection.release();
  CHECK(heap.allocate_at(config, 16, false, again) == FwMemoryError::None);          // the slot is free again

  // Release unmaps; the code object's fixed space is reused at the same place, never by a general allocation.
  const uint64_t gpu = object.gpu_address();
  object.release();
  CHECK(!object.valid() && (leaf(heap.catalogue_physical(), gpu) & 1) == 0);
  CHECK(heap.take_flush_flags() != 0);
  code.release();
  PvrRogueFwObject general;
  CHECK(heap.allocate(4096, false, general) == FwMemoryError::None && general.offset() >= 100 * 1024);
  CHECK(heap.allocate_at(0, 64 * 1024, true, code) == FwMemoryError::None);
  CHECK(heap.allocate_at(0, 64 * 1024, true, in_code) == FwMemoryError::BadRange);

  // Moving an object keeps one owner.
  PvrRogueFwObject moved(static_cast<PvrRogueFwObject&&>(general));
  CHECK(!general.valid() && moved.valid() && heap.object_count() == 4);
  general = static_cast<PvrRogueFwObject&&>(moved);
  CHECK(general.valid() && !moved.valid());

  general.release();
  code.release();
  osinit.release();
  again.release();
  CHECK(heap.object_count() == 0);
  heap.shutdown();
  CHECK(arena.live_device_allocations() == 0);
}

void test_riscv_heap() {
  drivertest::DmaArena arena;
  PvrRogueFirmwareHeap heap(arena);
  CHECK(heap.initialize(FirmwareProcessor::RiscV, 32) == FwMemoryError::None);
  PvrRogueFwObject uncached, cached;
  CHECK(heap.allocate(64, false, uncached) == FwMemoryError::None);
  CHECK(heap.allocate(64, true, cached) == FwMemoryError::None);
  CHECK(uncached.fw_address() == (uint32_t(uncached.offset()) | (13u << 28)));
  CHECK(cached.fw_address() == (uint32_t(cached.offset()) | (6u << 28)));
  CHECK(uncached.physical() < (1ull << 32));                  // a 32-bit bus keeps everything below 4 GiB
  const uint64_t pte = leaf(heap.catalogue_physical(), cached.gpu_address());
  CHECK((pte & (1ull << 62)) && (pte & (1ull << 3)) == 0);
  uncached.release();
  cached.release();
  heap.shutdown();
  CHECK(arena.live_device_allocations() == 0);
}

void test_mips_heap() {
  drivertest::DmaArena arena;
  PvrRogueFirmwareHeap heap(arena);
  CHECK(heap.initialize(FirmwareProcessor::Mips, 36) == FwMemoryError::None);
  CHECK(heap.layout().size == (16ull << 20) && heap.catalogue_physical() == 0 && heap.mips_page_table().page_count() == 4);
  PvrRogueFwObject object, cached;
  CHECK(heap.allocate(8192, false, object) == FwMemoryError::None);
  CHECK(object.fw_address() == (uint32_t(object.offset()) | 0xC0000000u));
  // The MIPS entries: PFN, policy 2 (uncached), dirty | valid | global; a cached object on a bus wider than 32 bits gets write-through 1.
  const uint32_t entry = heap.mips_page_table().entry(object.fw_address());
  CHECK(entry == ((uint32_t((object.physical() >> 12) << 6) & 0x3FFFFFC0u) | (2u << 3) | 0x7));
  CHECK(heap.mips_page_table().entry(object.fw_address() + 4096) == ((uint32_t(((object.physical() + 4096) >> 12) << 6) & 0x3FFFFFC0u) | (2u << 3) | 0x7));
  CHECK(heap.take_flush_flags() == (kMmuCachePt | kMmuCachePd | kMmuCachePc | kMmuCacheTlb | kMmuCacheInterrupt));
  CHECK(heap.take_flush_flags() == 0);
  CHECK(heap.allocate(4096, true, cached) == FwMemoryError::None);
  CHECK(((heap.mips_page_table().entry(cached.fw_address()) >> 3) & 7) == 1);
  object.release();
  CHECK(heap.mips_page_table().entry(0xC0000000u | uint32_t(cached.offset() - 8192)) == 0);   // the released object's first page
  CHECK(heap.take_flush_flags() != 0);   // unmap asks for the full flush too

  // The general part is 15 MiB (16 MiB less the reserved 1 MiB): a second 8 MiB object does not fit.
  PvrRogueFwObject big, bigger;
  CHECK(heap.allocate(8ull << 20, false, big) == FwMemoryError::None);
  CHECK(heap.allocate(8ull << 20, false, bigger) == FwMemoryError::OutOfSpace);
  big.release();
  cached.release();
  heap.shutdown();
  CHECK(arena.live_device_allocations() == 0);
}

void test_out_of_memory() {
  // Initialize (catalogue), a general object (memory, PD, PT) and a config-area object (memory, same tables), failing at every device allocation.
  for (uint32_t n = 0;; ++n) {
    drivertest::DmaArena arena;
    PvrRogueFirmwareHeap heap(arena);
    arena.fail_after(n, true);
    bool done = false;
    const FwMemoryError init = heap.initialize(FirmwareProcessor::RiscV, 40);
    if (init == FwMemoryError::None) {
      PvrRogueFwObject a, b;
      const FwMemoryError ea = heap.allocate(4096, false, a);
      const FwMemoryError eb = ea == FwMemoryError::None ? heap.allocate_at(heap.layout().config_area, 4096, false, b) : ea;
      if (eb == FwMemoryError::None) done = true;
      else {
        CHECK(eb == FwMemoryError::OutOfMemory);
        // What failed left nothing behind: the general part is whole again once `a` is gone, and nothing stays mapped.
        CHECK(!b.valid());
      }
      a.release();
      b.release();
      CHECK(heap.general_free_bytes() == heap.layout().general_end);
    } else {
      CHECK(init == FwMemoryError::OutOfMemory);
    }
    heap.shutdown();
    CHECK(arena.live_device_allocations() == 0);
    if (done) {
      CHECK(n >= 4);   // catalogue, object, PD, PT at least
      break;
    }
    if (n > 32) {
      CHECK(false);
      break;
    }
  }
  // A fixed placement that fails keeps its general-part reservation for the next try at the same place.
  drivertest::DmaArena arena;
  PvrRogueFirmwareHeap heap(arena);
  CHECK(heap.initialize(FirmwareProcessor::Meta, 40) == FwMemoryError::None);
  PvrRogueFwObject code;
  arena.fail_after(0, true);
  CHECK(heap.allocate_at(0, 8192, true, code) == FwMemoryError::OutOfMemory);
  arena.clear_failures();
  CHECK(heap.allocate_at(0, 8192, true, code) == FwMemoryError::None);
  code.release();
  heap.shutdown();
  CHECK(arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_layouts();
  test_meta_heap();
  test_riscv_heap();
  test_mips_heap();
  test_out_of_memory();
  if (g_failed) {
    printf("PvrRogueFirmwareMemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("PvrRogueFirmwareMemoryTest: all passed\n");
  return 0;
}

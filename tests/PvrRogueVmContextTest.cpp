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

// PowerVR Rogue user memory (PowerVrRogue/PvrRogueVmContext): buffer objects and their flags, the firmware memory context of a VM context, VM_MAP's
// checks (flags, alignment, the BO's bounds, one heap, RGNHDR only with BRN63142, overlaps), the page-table entries walked independently with the
// flags of section 9, the MMUCACHE flags each change sends, VM_UNMAP of exactly one mapping, the BO kept alive by its mapping until the flush, a failed
// flush (device lost), memory running out at every allocation, and destroy.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVmContext.hpp"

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
// Section 9 walker; the leaf entry (0 if a level is missing).
uint64_t leaf(uint64_t catalogue, uint64_t va) {
  const uint32_t pce = read32(catalogue + ((va >> 30) & 0x3FF) * 4);
  if ((pce & 1) == 0) return 0;
  const uint64_t pde = read64((uint64_t(pce >> 4) << 12) + ((va >> 21) & 0x1FF) * 8);
  if ((pde & 1) == 0) return 0;
  return read64((pde & 0xFF'FFFF'F000ull) + ((va >> 12) & 0x1FF) * 8);
}

struct FakeFlusher final : IMmuFlusher {
  uint32_t calls = 0;
  uint32_t last = 0;
  uint32_t all = 0;
  bool fail = false;
  // The use count of a buffer seen at the moment of the flush (to show the mapping still holds it).
  const SharedPointer<PvrRogueBuffer>* watch = nullptr;
  uint32_t watched_count = 0;
  FwStatus flush_mmu(uint32_t flags) override {
    ++calls;
    last = flags;
    all |= flags;
    if (watch) watched_count = watch->use_count();
    return fail ? FwStatus::TimedOut : FwStatus::Ok;
  }
};

constexpr uint64_t kGeneral = 0x80'0000'0000ull;
constexpr uint64_t kRgnhdr = 0xDB'F000'0000ull;
constexpr uint64_t kVisTest = 0xF2'0000'0000ull;

SharedPointer<PvrRogueBuffer> make_buffer(drivertest::DmaArena& arena, uint64_t bytes, uint64_t flags) {
  SharedPointer<PvrRogueBuffer> bo = SharedPointer<PvrRogueBuffer>::make(arena, arena);
  if (bo && bo->create(bytes, flags, true) != GpuStatus::Ok) bo.reset();
  return bo;
}

void test_buffer() {
  drivertest::DmaArena arena;
  PvrRogueBuffer a(arena);
  CHECK(a.create(0, 0, true) == GpuStatus::Invalid);
  CHECK(a.create(4096, 8, true) == GpuStatus::Invalid);                                        // unknown flag
  CHECK(a.create(4096, kBoPmFwProtect | kBoAllowCpuUserspaceAccess, true) == GpuStatus::Invalid);
  CHECK(a.create(5000, kBoBypassDeviceCache | kBoPmFwProtect, true) == GpuStatus::Ok);
  CHECK(a.size() == 8192 && a.pte_flags() == (kPteSlcBypass | kPtePmMetaProtect) && !a.user_mappable());
  CHECK(a.create(4096, 0, true) == GpuStatus::Invalid);                                        // created once
  PvrRogueBuffer b(arena);
  CHECK(b.create(200 * 1024, kBoAllowCpuUserspaceAccess, true) == GpuStatus::Ok);
  CHECK(b.size() == 200 * 1024 && b.pte_flags() == 0 && b.user_mappable());
  uint64_t physical = 0, run = 0;
  CHECK(b.segment(0, &physical, &run) && run == 64 * 1024);
  CHECK(b.segment(3 * 64 * 1024 + 4096, &physical, &run) && run == 8 * 1024 - 4096);
  CHECK(!b.segment(200 * 1024, &physical, &run));
  CHECK(b.write32(64 * 1024 + 8, 0xA5A5A5A5u));
  uint32_t value = 0;
  CHECK(b.read32(64 * 1024 + 8, &value) && value == 0xA5A5A5A5u);
  CHECK(!b.write32(2, 1) && !b.write32(200 * 1024, 1) && !b.read32(200 * 1024 - 2, &value));
  CHECK(b.piece(64 * 1024 - 4, 8).empty());   // across two pieces
  // Memory running out at each chunk.
  for (uint32_t n = 0; n < 4; ++n) {
    PvrRogueBuffer c(arena);
    arena.fail_after(n, true);
    CHECK(c.create(200 * 1024, 0, true) == GpuStatus::NoMemory);
    arena.clear_failures();
    CHECK(c.size() == 0);
  }
}

void test_vm_context() {
  drivertest::DmaArena arena;
  PvrRogueFirmwareHeap heap(arena);
  CHECK(heap.initialize(FirmwareProcessor::RiscV, 40) == FwMemoryError::None);
  PvrRogueDeviceInfo info;
  FakeFlusher flusher;
  {
    PvrRogueVmContext vm(arena);
    CHECK(vm.create(heap) == GpuStatus::Ok);
    CHECK(vm.create(heap) == GpuStatus::Invalid);
    // The firmware memory context (section 9).
    CHECK(vm.memory_context().read(fwif::RogueFwifFwmemcontext::pc_dev_paddr) == vm.catalogue_physical());
    CHECK(vm.memory_context().read(fwif::RogueFwifFwmemcontext::page_cat_base_reg_set) == 0xFFFFFFFFu);
    CHECK(vm.memory_context_fw_address() != 0 && heap.object_count() == 1);
    // The memory context is a firmware object: PM/META protected, uncached, in the kernel VM context.
    const uint64_t fw_leaf = leaf(heap.catalogue_physical(), vm.memory_context().gpu_address());
    CHECK((fw_leaf & kPtePmMetaProtect) && (fw_leaf & kPteSlcBypass) && (fw_leaf & 1));

    SharedPointer<PvrRogueBuffer> bo = make_buffer(arena, 200 * 1024, kBoBypassDeviceCache);
    SharedPointer<PvrRogueBuffer> protect = make_buffer(arena, 16 * 1024, kBoPmFwProtect);
    CHECK(bo && protect);
    // VM_MAP checks.
    CHECK(vm.map(bo, 0, kGeneral, 8192, 1, info, flusher) == GpuStatus::Invalid);             // flags
    CHECK(vm.map(bo, 0, kGeneral + 1, 8192, 0, info, flusher) == GpuStatus::Invalid);         // device address
    CHECK(vm.map(bo, 100, kGeneral, 8192, 0, info, flusher) == GpuStatus::Invalid);           // offset
    CHECK(vm.map(bo, 0, kGeneral, 8000, 0, info, flusher) == GpuStatus::Invalid);             // size
    CHECK(vm.map(bo, 0, kGeneral, 0, 0, info, flusher) == GpuStatus::Invalid);
    CHECK(vm.map(bo, 200 * 1024, kGeneral, 4096, 0, info, flusher) == GpuStatus::Invalid);    // offset at the end
    CHECK(vm.map(bo, 4096, kGeneral, 200 * 1024, 0, info, flusher) == GpuStatus::Invalid);    // past the end
    CHECK(vm.map(bo, 0xFFFF'FFFF'FFFF'F000ull, kGeneral, 8192, 0, info, flusher) == GpuStatus::Invalid);   // wraps
    CHECK(vm.map(bo, 0, 0x10'0000'0000ull, 4096, 0, info, flusher) == GpuStatus::Invalid);    // no heap
    CHECK(vm.map(bo, 0, kGeneral + (uint64_t{128} << 30) - 4096, 8192, 0, info, flusher) == GpuStatus::Invalid);   // across the heap's end
    CHECK(vm.map(bo, 0, 0xE1'C000'0000ull, 4096, 0, info, flusher) == GpuStatus::Invalid);    // the firmware heap is not a user heap
    CHECK(vm.map(bo, 0, kRgnhdr, 4096, 0, info, flusher) == GpuStatus::Invalid);              // RGNHDR without BRN63142
    CHECK(vm.map(SharedPointer<PvrRogueBuffer>(), 0, kGeneral, 4096, 0, info, flusher) == GpuStatus::Invalid);
    CHECK(flusher.calls == 0 && vm.mapping_count() == 0);

    // A mapping across the BO's pieces: every page at its physical address with SLC bypass, no PM/META protect, valid.
    const uint64_t at = kGeneral + 0x40'0000;   // a new PC entry's worth: PC, PD and PT change
    CHECK(vm.map(bo, 4096, at, 192 * 1024, 0, info, flusher) == GpuStatus::Ok);
    CHECK(flusher.calls == 1 && flusher.last == (kMmuCachePt | kMmuCachePd | kMmuCachePc | kMmuCacheTlb | kMmuCacheInterrupt));
    bool pages_ok = true;
    for (uint64_t page = 0; page < 192 * 1024; page += 4096) {
      uint64_t physical = 0, run = 0;
      if (!bo->segment(4096 + page, &physical, &run)) pages_ok = false;
      const uint64_t e = leaf(vm.catalogue_physical(), at + page);
      if (e != ((physical & 0xFF'FFFF'F000ull) | kPteSlcBypass | 1)) pages_ok = false;
      if (vm.entry(at + page) != e) pages_ok = false;
    }
    CHECK(pages_ok);
    CHECK(leaf(vm.catalogue_physical(), at + 192 * 1024) == 0 && leaf(vm.catalogue_physical(), at - 4096) == 0);
    CHECK(bo.use_count() == 2);
    // A second mapping in the same page table changes only PT entries.
    CHECK(vm.map(protect, 0, at + 0x10'0000, 16 * 1024, 0, info, flusher) == GpuStatus::Ok);
    CHECK(flusher.last == (kMmuCachePt | kMmuCacheTlb | kMmuCacheInterrupt));
    CHECK((leaf(vm.catalogue_physical(), at + 0x10'0000) & kPtePmMetaProtect) && !(leaf(vm.catalogue_physical(), at + 0x10'0000) & kPteSlcBypass));
    // Overlaps.
    CHECK(vm.map(protect, 0, at + 0x10'0000 - 4096, 8192, 0, info, flusher) == GpuStatus::Exists);
    CHECK(vm.map(protect, 0, at, 4096, 0, info, flusher) == GpuStatus::Exists);
    // The same BO twice at different places is fine; another heap.
    CHECK(vm.map(bo, 0, kVisTest, 8192, 0, info, flusher) == GpuStatus::Ok);
    CHECK(vm.mapping_count() == 3 && bo.use_count() == 3);

    // find(): the BO and the offset inside it.
    SharedPointer<PvrRogueBuffer> found;
    uint64_t offset = 0;
    CHECK(vm.find(at + 8192, 64, &found, &offset) && found.get() == bo.get() && offset == 4096 + 8192);
    CHECK(!vm.find(at + 192 * 1024 - 4, 8, &found, &offset));
    CHECK(!vm.find(kGeneral, 4, &found, &offset));
    found.reset();

    // VM_UNMAP needs exactly one mapping.
    CHECK(vm.unmap(at, 4096, flusher) == GpuStatus::NotFound);
    CHECK(vm.unmap(at + 4096, 192 * 1024 - 4096, flusher) == GpuStatus::NotFound);
    CHECK(vm.unmap(kGeneral, 4096, flusher) == GpuStatus::NotFound);
    const uint32_t calls = flusher.calls;
    flusher.watch = &bo;
    CHECK(vm.unmap(kVisTest, 8192, flusher) == GpuStatus::Ok);
    CHECK(flusher.calls == calls + 1 && flusher.watched_count == 3);   // still referenced at the flush
    CHECK(bo.use_count() == 2 && leaf(vm.catalogue_physical(), kVisTest) == 0);
    flusher.watch = nullptr;
    CHECK(vm.unmap(kVisTest, 8192, flusher) == GpuStatus::NotFound);

    // A failed flush: the device is lost; the mapping is undone and not recorded.
    flusher.fail = true;
    CHECK(vm.map(bo, 0, kVisTest, 4096, 0, info, flusher) == GpuStatus::Lost);
    CHECK(leaf(vm.catalogue_physical(), kVisTest) == 0 && vm.mapping_count() == 2 && bo.use_count() == 2);
    CHECK(vm.unmap(at + 0x10'0000, 16 * 1024, flusher) == GpuStatus::Lost);   // taken out anyway
    CHECK(vm.mapping_count() == 1 && protect.use_count() == 1);
    flusher.fail = false;

    // Memory running out for the page tables of a new region: nothing is left mapped.
    const uint64_t far = kGeneral + (uint64_t{3} << 30);
    for (uint32_t n = 0; n < 2; ++n) {
      arena.fail_after(n, true);
      CHECK(vm.map(bo, 0, far, 8192, 0, info, flusher) == GpuStatus::NoMemory);
      arena.clear_failures();
      CHECK(leaf(vm.catalogue_physical(), far) == 0 && vm.mapping_count() == 1);
    }
    // The record table running out.
    arena.fail_after(0, false);
    CHECK(vm.map(bo, 0, far, 8192, 0, info, flusher) == GpuStatus::NoMemory);
    arena.clear_failures();

    // RGNHDR with BRN63142.
    PvrRogueDeviceInfo brn;
    brn.set(Quirk::Brn63142);
    CHECK(vm.map(bo, 0, kRgnhdr, 4096, 0, brn, flusher) == GpuStatus::Ok);

    // Destroy: every mapping out with one flush, the BO references dropped, the memory context released.
    const uint32_t before = flusher.calls;
    vm.destroy(flusher);
    CHECK(flusher.calls == before + 1 && (flusher.last & kMmuCachePt));
    CHECK(bo.use_count() == 1 && !vm.ready() && heap.object_count() == 0);
    CHECK(vm.map(bo, 0, kGeneral, 4096, 0, info, flusher) == GpuStatus::Invalid);
    vm.destroy(flusher);   // twice is harmless
  }
  // Creation failures: the catalogue, then the memory context.
  for (uint32_t n = 0; n < 2; ++n) {
    PvrRogueVmContext vm(arena);
    arena.fail_after(n, true);
    CHECK(vm.create(heap) == GpuStatus::NoMemory);
    arena.clear_failures();
    CHECK(!vm.ready() && heap.object_count() == 0);
  }
  PvrRogueFirmwareHeap unready(arena);
  PvrRogueVmContext vm(arena);
  CHECK(vm.create(unready) == GpuStatus::Invalid);
  heap.shutdown();
}

void test_status() {
  CHECK(gpu_status_errno(GpuStatus::Ok) == 0 && gpu_status_errno(GpuStatus::Invalid) == 22 && gpu_status_errno(GpuStatus::NotFound) == 2);
  CHECK(strcmp(gpu_status_name(GpuStatus::Busy), "busy") == 0);
}

}  // namespace

int main() {
  test_buffer();
  test_vm_context();
  test_status();
  if (g_failed) {
    printf("PvrRogueVmContextTest: %d failed\n", g_failed);
    return 1;
  }
  printf("PvrRogueVmContextTest: all passed\n");
  return 0;
}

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

// Host test of the Tegra integrated GPU's instance memory and MMU set-up (docs/Hardware/Nvidia/Tegra.md 4.4, 7.7 step 4, 9.4): contiguous objects below
// the DMA mask without an IOMMU; with one, pages mapped one by one at an IOVA and the GPU address carrying bit `iommu_bit` (34 on GK20A and GM20B, 36
// on GP10B); the CPU mappings of scattered pages recycled least recently used past 1 MiB (a lowered limit here); the L2 flush before and the clean and
// L2 invalidate after CPU access; every failure path giving back what it took; the address spaces of the three chips built in this memory as
// non-coherent system memory; the instance block PDB; fb_init's registers (literal offsets from MemoryAndFifo.md 5.2: 0x100c10 flush page >> 8,
// 0x100c80 big-page bits, 0x100cc8 / 0x100ccc debug buffers, GP10B's 0x1fac80 copy).
//
// Run: tests/run_host_tests.sh NvTegraGpuMemoryTest
#include <stdint.h>
#include <stdio.h>
#include "DmaArena.hpp"
#include "FakeNvTegraGpuMemory.hpp"
#include "FakeNvTegraGpuUnits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;
namespace E = uapi_err;
namespace mf = hardware::nv_memfifo;
using Chip = NvTegraGpuChip;
using Access = NvTegraGpuAccess;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t read32(ByteView view, uint64_t offset) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < 4; ++i) value |= uint32_t{view[offset + i]} << (8 * i);
  return value;
}

uint8_t bits_of(Chip chip) { return chip == Chip::Gp10b ? 36 : 34; }

void test_initialize() {
  DmaArena arena;
  {
    NvTegraGpuMemory memory(arena);
    NvTegraGpuMemory::Config config;
    config.chip = Chip::Gv11b;
    CHECK(!memory.initialize(config));
    config.chip = Chip::Ga10b;
    CHECK(!memory.initialize(config));
    NvTegraGpuObject* object = nullptr;
    CHECK(memory.allocate(4096, 4096, &object) == E::kEperm);
    FakeNvTegraGpuUnits bar0(nullptr, true, false);
    CHECK(memory.fb_init(bar0) == E::kEperm);
    FakeNvTegraIommu odd(34, 6000);
    config.chip = Chip::Gk20a;
    config.iommu = &odd;
    CHECK(!memory.initialize(config));
    FakeNvTegraIommu small(34, 2048);
    config.iommu = &small;
    CHECK(!memory.initialize(config));
    config.iommu = nullptr;
    CHECK(memory.initialize(config));
    CHECK(!memory.initialize(config));   // only once
    CHECK(memory.iommu_bit() == 34 && !memory.iommu());
    CHECK(memory.memfifo().tegra && memory.memfifo().chipset == 0xea);
  }
  CHECK(arena.live_device_allocations() == 0);
}

// 9.4 without an IOMMU: contiguous DMA memory, GPU address = bus address.
void test_contiguous(Chip chip) {
  DmaArena arena;
  FakeNvTegraL2 l2;
  {
    NvTegraGpuMemory memory(arena);
    NvTegraGpuMemory::Config config;
    config.chip = chip;
    config.l2 = &l2;
    CHECK(memory.initialize(config));
    CHECK(memory.iommu_bit() == bits_of(chip));
    NvTegraGpuObject* object = nullptr;
    CHECK(memory.allocate(0, 4096, &object) == E::kEinval);
    CHECK(memory.allocate(4096, 3, &object) == E::kEinval);
    CHECK(memory.allocate(4096, kGpuImemMaxAlign * 2, &object) == E::kEinval);
    CHECK(memory.allocate(4096, 4096, nullptr) == E::kEinval);
    CHECK(memory.allocate(100, 16, &object) == 0);
    CHECK(object->bytes == 4096 && (object->gpu_address & 0xfff) == 0);
    CHECK(object->gpu_address == driver::dma_bus_address(object->view.data()));
    CHECK(arena.device_range_ok(object->gpu_address, object->bytes));
    CHECK(object->gpu_address < (uint64_t{1} << bits_of(chip)));
    NvTegraGpuObject* big = nullptr;
    CHECK(memory.allocate(0x3000, 0x10000, &big) == 0);
    CHECK((big->gpu_address & 0xffff) == 0 && big->bytes >= 0x3000);

    ByteView view;
    CHECK(memory.acquire(object, Access::Write, &view) == 0);
    CHECK(view.size() == 4096 && view[0] == 0 && view[4095] == 0);   // zeroed
    CHECK(l2.order == "f");
    view[8] = 0x5a;
    CHECK(memory.free(object) == E::kEbusy);
    CHECK(memory.release(object, Access::Write) == 0);
    CHECK(l2.order == "fi");   // flushed before, invalidated after a write
    CHECK(memory.release(object, Access::Write) == E::kEinval);   // not acquired
    CHECK(memory.acquire(object, Access::Read, &view) == 0 && view[8] == 0x5a);
    CHECK(memory.release(object, Access::Read) == 0);
    CHECK(l2.order == "fif");   // a read invalidates nothing
    // Nested acquire.
    CHECK(memory.acquire(object, Access::Read, &view) == 0 && memory.acquire(object, Access::ReadWrite, &view) == 0);
    CHECK(memory.release(object, Access::ReadWrite) == 0 && memory.free(object) == E::kEbusy);
    CHECK(memory.release(object, Access::Read) == 0);

    // The L2's errors come back; a failed flush acquires nothing.
    l2.fail_flush = true;
    CHECK(memory.acquire(object, Access::Read, &view) == -110);
    CHECK(memory.release(object, Access::Read) == E::kEinval);
    l2.fail_flush = false;
    l2.fail_invalidate = true;
    CHECK(memory.acquire(object, Access::Write, &view) == 0);
    CHECK(memory.release(object, Access::Write) == -110);
    CHECK(memory.free(object) == 0);   // released all the same
    l2.fail_invalidate = false;

    // Not objects of this memory.
    NvTegraGpuObject stranger(arena);
    CHECK(memory.free(&stranger) == E::kEinval && memory.free(object) == E::kEinval);   // `object` is gone
    CHECK(memory.acquire(&stranger, Access::Read, &view) == E::kEinval);
    CHECK(memory.release(&stranger, Access::Read) == E::kEinval);

    // Out of memory.
    arena.fail_after(0, true);
    CHECK(memory.allocate(4096, 4096, &object) == E::kEnomem);
    arena.clear_failures();
    CHECK(memory.object_count() == 1);
    CHECK(memory.free(big) == 0 && memory.object_count() == 0);
  }
  CHECK(arena.live_device_allocations() == 0);
}

// 9.4 with an IOMMU and no CPU mapper: one block, mapped page by page; the GPU address carries the IOMMU bit.
void test_iommu_contiguous(Chip chip) {
  DmaArena arena;
  const uint8_t bits = bits_of(chip);
  FakeNvTegraIommu iommu(bits, 4096);
  {
    NvTegraGpuMemory memory(arena);
    NvTegraGpuMemory::Config config;
    config.chip = chip;
    config.iommu = &iommu;
    CHECK(memory.initialize(config) && memory.iommu());
    NvTegraGpuObject* object = nullptr;
    CHECK(memory.allocate(0x2800, 0x4000, &object) == 0);
    CHECK(object->bytes == 0x3000 && object->iommu_pages == 3 && iommu.maps == 3);
    CHECK((object->gpu_address >> bits) == 1);
    CHECK((object->gpu_address & 0x3fff) == 0);   // the IOVA keeps the alignment
    for (uint64_t i = 0; i < 3; ++i) {
      CHECK(iommu.translate(object->gpu_address + i * 4096 + 12) == object->contiguous.bus() + i * 4096 + 12);
    }
    ByteView view;
    CHECK(memory.acquire(object, Access::Write, &view) == 0 && view.size() >= 0x3000);
    view[0x2fff] = 7;
    CHECK(memory.release(object, Access::Write) == 0);
    CHECK(*driver::dma_pointer(iommu.translate(object->gpu_address + 0x2fff)) == 7);
    const uint64_t first = object->gpu_address;
    CHECK(memory.free(object) == 0 && iommu.mapped_pages() == 0);
    CHECK(memory.allocate(0x3000, 0x4000, &object) == 0 && object->gpu_address == first);   // the IOVA came back
    CHECK(memory.free(object) == 0);

    // A map that fails half-way: what was mapped is unmapped, the memory and IOVA given back.
    iommu.fail_after = 2;
    CHECK(memory.allocate(0x4000, 4096, &object) == E::kEnomem);
    CHECK(iommu.mapped_pages() == 0 && memory.object_count() == 0 && arena.live_device_allocations() == 0);
    iommu.fail_after = -1;
    CHECK(memory.allocate(0x1000, 4096, &object) == 0 && object->gpu_address == first);
    // Larger than the IOVA space.
    NvTegraGpuObject* huge = nullptr;
    CHECK(memory.allocate((uint64_t{1} << bits) + 1, 4096, &huge) == E::kEnomem);
    CHECK(memory.free(object) == 0);
  }
  CHECK(iommu.violations.empty());
  CHECK(arena.live_device_allocations() == 0);
}

// With a CPU mapper: scattered pages, mappings recycled least recently used.
void test_mapper(Chip chip) {
  DmaArena arena;
  const uint8_t bits = bits_of(chip);
  FakeNvTegraIommu iommu(bits, 4096);
  FakeNvTegraCpuMapper cpu;
  FakeNvTegraL2 l2;
  {
    NvTegraGpuMemory memory(arena);
    NvTegraGpuMemory::Config config;
    config.chip = chip;
    config.iommu = &iommu;
    config.cpu = &cpu;
    config.l2 = &l2;
    config.mapped_limit = 4 * 4096;
    CHECK(memory.initialize(config));
    NvTegraGpuObject* objects[8] = {};
    for (uint32_t i = 0; i < 8; ++i) {
      CHECK(memory.allocate(4096, 4096, &objects[i]) == 0);
      CHECK(objects[i]->view.empty() && objects[i]->pages.count() == 1);
    }
    NvTegraGpuObject* two = nullptr;
    CHECK(memory.allocate(0x2000, 4096, &two) == 0 && two->pages.count() == 2 && two->addresses.count() == 2);
    CHECK(two->pages[0].bus() == two->addresses[0] && two->pages[1].bus() == two->addresses[1]);   // each page is its own block
    CHECK(iommu.translate(two->gpu_address + 4096) == two->addresses[1]);
    CHECK(cpu.maps == 0);

    for (uint32_t i = 0; i < 8; ++i) {
      ByteView view;
      CHECK(memory.acquire(objects[i], Access::Write, &view) == 0);
      view[0] = static_cast<uint8_t>(0x10 + i);
      CHECK(memory.release(objects[i], Access::Write) == 0);
      CHECK(memory.mapped_bytes() <= config.mapped_limit);
    }
    // Four stay mapped: the last four released. The first four were recycled, oldest first, and their bytes reached the pages.
    CHECK(memory.recycled() == 4 && cpu.live() == 4);
    for (uint32_t i = 0; i < 4; ++i) {
      CHECK(objects[i]->view.empty());
      CHECK(*driver::dma_pointer(objects[i]->addresses[0]) == 0x10 + i);
    }
    for (uint32_t i = 4; i < 8; ++i) CHECK(!objects[i]->view.empty());

    // An object held is never recycled.
    ByteView held;
    CHECK(memory.acquire(objects[4], Access::Read, &held) == 0 && held[0] == 0x14);
    ByteView view;
    CHECK(memory.acquire(objects[0], Access::Read, &view) == 0 && view[0] == 0x10);   // mapped again with the bytes it had
    CHECK(memory.release(objects[0], Access::Read) == 0);
    CHECK(!objects[4]->view.empty() && memory.mapped_bytes() <= config.mapped_limit);
    // Re-use moves an object to the back: objects[5] is now the least recently used unheld one.
    CHECK(objects[5]->view.empty());
    CHECK(memory.free(objects[4]) == E::kEbusy);
    CHECK(memory.release(objects[4], Access::Read) == 0);

    // A two-page object: one mapping of both pages, written back to both.
    CHECK(memory.acquire(two, Access::Write, &view) == 0 && view.size() == 0x2000);
    view[0x0fff] = 0xdd;
    view[0x1000] = 0xee;
    CHECK(memory.release(two, Access::Write) == 0);

    for (NvTegraGpuObject* object : objects) CHECK(memory.free(object) == 0);
    ByteView again;
    CHECK(memory.acquire(two, Access::Read, &again) == 0 && again[0x0fff] == 0xdd && again[0x1000] == 0xee);
    CHECK(memory.release(two, Access::Read) == 0);
    CHECK(memory.free(two) == 0);
    CHECK(memory.object_count() == 0 && memory.mapped_bytes() == 0 && cpu.live() == 0 && iommu.mapped_pages() == 0);

    // A page allocation that fails part-way gives back the pages it had.
    arena.fail_after(2, true);
    CHECK(memory.allocate(0x4000, 4096, &two) == E::kEnomem);
    arena.clear_failures();
    CHECK(arena.live_device_allocations() == 0 && iommu.mapped_pages() == 0);
  }
  CHECK(iommu.violations.empty() && cpu.violations.empty());
  CHECK(arena.live_device_allocations() == 0);
}

// The address spaces of 9.4 in this memory: GK104 tables (GK20A), GM200 (GM20B), GP100 five levels (GP10B); then the instance block.
void test_address_space(Chip chip, bool with_iommu, bool with_mapper) {
  DmaArena arena(256ull << 20);
  const uint8_t bits = bits_of(chip);
  FakeNvTegraIommu iommu(bits, 4096);
  FakeNvTegraCpuMapper cpu;
  FakeNvTegraL2 l2;
  {
    NvTegraGpuMemory memory(arena);
    NvTegraGpuMemory::Config config;
    config.chip = chip;
    config.iommu = with_iommu ? &iommu : nullptr;
    config.cpu = with_mapper ? &cpu : nullptr;
    config.l2 = &l2;
    CHECK(memory.initialize(config));
    const mf::NvMemFifoSpaceConfig sc = memory.space_config(0x100000, uint64_t{1} << 32);
    CHECK(sc.big_page_bytes == (chip == Chip::Gk20a ? 128u * 1024 : chip == Chip::Gm20b ? 64u * 1024 : 0u));
    {
      mf::NvMemFifoAddressSpace space(arena, memory);
      CHECK(space.initialize(memory.memfifo(), sc));
      const uint32_t expected_levels = chip == Chip::Gp10b ? 5 : 2;
      CHECK(space.levels().count == expected_levels);
      if (chip == Chip::Gk20a) CHECK(space.big_page_bytes() == 128u * 1024);
      const Optional<mf::NvMemFifoPdb> pdb = space.pdb();
      CHECK(pdb.has_value() && pdb->aperture == mf::NvMemFifoAperture::SystemNonCoherent);
      CHECK(((pdb->address >> bits) & 1) == (with_iommu ? 1u : 0u));
      CHECK(pdb->big_page_64k == (chip != Chip::Gk20a));

      NvTegraGpuObject* buffer = nullptr;
      CHECK(memory.allocate(0x20000, 0x20000, &buffer) == 0);
      const uint64_t tables_before = memory.object_count();
      l2.invalidates = 0;
      mf::NvMemFifoMapRequest request;
      request.va = 0x200000;
      request.bytes = 0x2000;
      request.aperture = mf::NvMemFifoAperture::SystemNonCoherent;
      request.physical = buffer->gpu_address;
      request.page_shift = 12;
      CHECK(space.map(request) == mf::NvMemFifoMapResult::Done);
      CHECK(memory.object_count() > tables_before);   // the walker's tables came from this memory
      CHECK(l2.invalidates >= 1);                      // tables_written: cleaned and the L2 told
      const Optional<mf::NvMemFifoTranslation> t = space.translate(0x201010);
      CHECK(t.has_value() && t->physical == buffer->gpu_address + 0x1010);
      CHECK(t.has_value() && t->pte.aperture == mf::NvMemFifoAperture::SystemNonCoherent);
      if (with_iommu) {
        const uint64_t physical = iommu.translate(t->physical);
        CHECK(physical != ~uint64_t{0} && arena.device_range_ok(physical, 1));
      }
      // The raw PTE decodes as non-coherent system memory (MemoryAndFifo encodes it as 3 on GK20A, 0 on GM20B and GP10B: its 9.5.2).
      const Optional<uint64_t> pte = space.entry(0x201000, 12);
      CHECK(pte.has_value() && mf::nvmf_decode_pte(memory.memfifo(), *pte).valid);
      CHECK(pte.has_value() && mf::nvmf_decode_pte(memory.memfifo(), *pte).aperture == mf::NvMemFifoAperture::SystemNonCoherent);

      // A big page in GK20A's 128 KiB / GM20B's 64 KiB size.
      if (chip != Chip::Gp10b) {
        mf::NvMemFifoMapRequest big = request;
        big.va = 0x400000;
        big.bytes = sc.big_page_bytes;
        big.page_shift = chip == Chip::Gk20a ? 17 : 16;
        CHECK(space.map(big) == mf::NvMemFifoMapResult::Done);
        CHECK(space.translate(0x400000 + 0x1234).has_value());
      }

      NvTegraGpuObject* block = nullptr;
      CHECK(memory.allocate(4096, 4096, &block) == 0);
      CHECK(memory.bind_instance(block, space) == 0);
      ByteView view;
      CHECK(memory.acquire(block, Access::Read, &view) == 0);
      const Optional<uint32_t> word = mf::nvmf_pdb_word(memory.memfifo(), *pdb);
      CHECK(word.has_value() && read32(view, mf::kNvmfInstPdbLo) == *word);
      CHECK(read32(view, mf::kNvmfInstPdbHi) == static_cast<uint32_t>(pdb->address >> 32));
      CHECK(read32(view, mf::kNvmfInstLimitLo) == static_cast<uint32_t>(pdb->limit));
      CHECK(memory.release(block, Access::Read) == 0);
      NvTegraGpuObject* tiny = nullptr;
      CHECK(memory.allocate(256, 256, &tiny) == 0);
      CHECK(tiny->bytes >= 4096);   // objects are at least a page, so any one can be a block
      CHECK(memory.free(tiny) == 0);
      // Page tables are the space's: free() refuses them, a stale table handle is ignored.
      mf::NvMemFifoTable stale;
      stale.handle = 0x1234;
      memory.free_table(stale);
      CHECK(space.unmap(0x200000, 0x2000) == mf::NvMemFifoMapResult::Done);
      CHECK(!space.translate(0x201010).has_value());
      CHECK(memory.free(block) == 0 && memory.free(buffer) == 0);
      space.shutdown();
    }
    CHECK(memory.object_count() == 0 && memory.leaked() == 0);
    // A space that is not ready is refused.
    mf::NvMemFifoAddressSpace idle(arena, memory);
    NvTegraGpuObject* block = nullptr;
    CHECK(memory.allocate(4096, 4096, &block) == 0);
    CHECK(memory.bind_instance(block, idle) == E::kEinval);
    CHECK(memory.free(block) == 0);
  }
  CHECK(iommu.violations.empty() && cpu.violations.empty());
  CHECK(arena.live_device_allocations() == 0);
}

// The mapper out of address space: every unused mapping is given back and the map tried once more; with every mapping held, -ENOMEM.
void test_mapper_exhausted() {
  DmaArena arena;
  FakeNvTegraIommu iommu(34, 4096);
  FakeNvTegraCpuMapper cpu;
  NvTegraGpuMemory memory(arena);
  NvTegraGpuMemory::Config config;
  config.chip = Chip::Gk20a;
  config.iommu = &iommu;
  config.cpu = &cpu;
  CHECK(memory.initialize(config));
  cpu.capacity = 2;
  NvTegraGpuObject* objects[3] = {};
  for (NvTegraGpuObject*& object : objects) CHECK(memory.allocate(0x2000, 4096, &object) == 0);
  ByteView view;
  for (uint32_t i = 0; i < 2; ++i) {
    CHECK(memory.acquire(objects[i], Access::Write, &view) == 0);
    view[0x1001] = static_cast<uint8_t>(0xa0 + i);
    CHECK(memory.release(objects[i], Access::Write) == 0);
  }
  CHECK(cpu.live() == 2 && memory.recycled() == 0);
  CHECK(memory.acquire(objects[2], Access::Write, &view) == 0);
  CHECK(cpu.live() == 1 && memory.recycled() == 2);
  CHECK(*driver::dma_pointer(objects[1]->addresses[1] + 1) == 0xa1);   // written back by the recycling
  cpu.capacity = 1;
  ByteView other;
  CHECK(memory.acquire(objects[0], Access::Read, &other) == E::kEnomem);
  CHECK(objects[0]->users == 0 && objects[0]->view.empty());
  CHECK(memory.release(objects[2], Access::Write) == 0);
  CHECK(memory.acquire(objects[0], Access::Read, &other) == 0 && other[0x1001] == 0xa0);
  CHECK(memory.release(objects[0], Access::Read) == 0);
  for (NvTegraGpuObject* object : objects) CHECK(memory.free(object) == 0);
  CHECK(cpu.live() == 0 && cpu.violations.empty() && iommu.violations.empty());
}

void test_table_memory_failures() {
  DmaArena arena;
  FakeNvTegraIommu iommu(34, 4096);
  FakeNvTegraCpuMapper cpu;
  NvTegraGpuMemory memory(arena);
  NvTegraGpuMemory::Config config;
  config.chip = Chip::Gm20b;
  config.iommu = &iommu;
  config.cpu = &cpu;
  CHECK(memory.initialize(config));
  mf::NvMemFifoTable table;
  CHECK(!memory.allocate_table(4096, 4096, nullptr));
  cpu.capacity = 0;   // the table cannot be mapped: nothing is kept
  CHECK(!memory.allocate_table(4096, 4096, &table));
  CHECK(memory.object_count() == 0 && iommu.mapped_pages() == 0);
  cpu.capacity = 1u << 30;
  CHECK(memory.allocate_table(0x2000, 4096, &table));
  CHECK(table.aperture == mf::NvMemFifoAperture::SystemNonCoherent && table.view.size() == 0x2000 && ((table.address >> 34) & 1) == 1);
  CHECK(memory.mapped_bytes() == 0x2000);
  // A table is pinned: never recycled (the limit is 1 MiB; a table counts against it but is never chosen).
  NvTegraGpuObject* other = nullptr;
  CHECK(memory.allocate(4096, 4096, &other) == 0);
  ByteView view;
  CHECK(memory.acquire(other, Access::Write, &view) == 0 && memory.release(other, Access::Write) == 0);
  CHECK(cpu.live() >= 1);
  memory.tables_written();
  memory.free_table(table);
  CHECK(memory.object_count() == 1 && memory.free(other) == 0);
  memory.shutdown();
  CHECK(cpu.live() == 0 && iommu.mapped_pages() == 0 && arena.live_device_allocations() == 0);
}

// fb_init: GK20A big-page select; GM20B, GP10B the GM200 sequence.
void test_fb_init(Chip chip, bool with_iommu) {
  DmaArena arena;
  const uint8_t bits = bits_of(chip);
  FakeNvTegraIommu iommu(bits, 4096);
  FakeNvTegraGpuUnits bar0(nullptr, chip == Chip::Gk20a, chip == Chip::Gp10b);
  {
    NvTegraGpuMemory memory(arena);
    NvTegraGpuMemory::Config config;
    config.chip = chip;
    config.iommu = with_iommu ? &iommu : nullptr;
    CHECK(memory.initialize(config));
    bar0.set(0x100c80, 0x1801 | 0x40);   // the bits the sequence chooses, and one it must keep
    CHECK(memory.fb_init(bar0) == 0);
    if (chip == Chip::Gk20a) {
      CHECK(bar0.get(0x100c80) == (0x1800 | 0x40));   // bit 0 clear: 128 KiB big pages; bits 12:11 untouched before GM200
      CHECK(bar0.get(0x100c10) == 0 && memory.flush_page() == nullptr);
      CHECK(memory.object_count() == 0);
    } else {
      const NvTegraGpuObject* flush = memory.flush_page();
      CHECK(flush != nullptr && memory.object_count() == 3);
      CHECK(bar0.get(0x100c10) == static_cast<uint32_t>(flush->gpu_address >> 8));
      CHECK(((flush->gpu_address >> bits) & 1) == (with_iommu ? 1u : 0u));
      CHECK((bar0.get(0x100c80) & 0x1801) == 0x1800 && (bar0.get(0x100c80) & 0x40));   // big pages per instance
      const uint32_t write_word = bar0.get(0x100cc8), read_word = bar0.get(0x100ccc);
      CHECK((write_word & 3) == 3 && (read_word & 3) == 3);   // non-coherent system memory
      CHECK(write_word != read_word && (write_word >> 4) != 0);
      if (with_iommu) CHECK(((uint64_t{write_word >> 4} << 12) >> bits) == 1);
      CHECK(((bar0.get(0x100cc4) >> 17) & 3) == 0);   // 4 KiB buffers
      if (chip == Chip::Gp10b) CHECK(bar0.get(0x1fac80) == bar0.get(0x100c80) && bar0.get(0x1facc8) == write_word);
      NvTegraGpuObject* mutable_flush = const_cast<NvTegraGpuObject*>(flush);
      CHECK(memory.free(mutable_flush) == E::kEinval);   // the FB keeps reading it
      CHECK(memory.fb_init(bar0) == E::kEbusy);
    }
    memory.shutdown();
    CHECK(memory.leaked() == 0);
  }
  CHECK(arena.live_device_allocations() == 0 && iommu.mapped_pages() == 0);

  // Every allocation of the sequence failing in turn: nothing kept, nothing written.
  if (chip != Chip::Gk20a) {
    for (uint32_t n = 0; n < 3; ++n) {
      DmaArena failing;
      FakeNvTegraGpuUnits regs(nullptr, false, chip == Chip::Gp10b);
      NvTegraGpuMemory memory(failing);
      NvTegraGpuMemory::Config config;
      config.chip = chip;
      CHECK(memory.initialize(config));
      failing.fail_after(n, true);
      CHECK(memory.fb_init(regs) == E::kEnomem);
      failing.clear_failures();
      CHECK(memory.object_count() == 0 && failing.live_device_allocations() == 0 && regs.get(0x100c10) == 0);
      CHECK(memory.fb_init(regs) == 0);
    }
  }
}

void test_shutdown_counts_leaks() {
  DmaArena arena;
  FakeNvTegraIommu iommu(36, 4096);
  FakeNvTegraCpuMapper cpu;
  NvTegraGpuMemory memory(arena);
  NvTegraGpuMemory::Config config;
  config.chip = Chip::Gp10b;
  config.iommu = &iommu;
  config.cpu = &cpu;
  CHECK(memory.initialize(config));
  NvTegraGpuObject* a = nullptr;
  NvTegraGpuObject* b = nullptr;
  CHECK(memory.allocate(4096, 4096, &a) == 0 && memory.allocate(0x3000, 4096, &b) == 0);
  ByteView view;
  CHECK(memory.acquire(b, Access::Write, &view) == 0);
  memory.shutdown();
  CHECK(memory.leaked() == 2 && !memory.ready());
  CHECK(cpu.live() == 0 && iommu.mapped_pages() == 0 && arena.live_device_allocations() == 0);
  CHECK(memory.allocate(4096, 4096, &a) == E::kEperm);
  CHECK(memory.initialize(config));   // usable again
  CHECK(memory.allocate(4096, 4096, &a) == 0 && memory.free(a) == 0);
}

}  // namespace

int main() {
  test_initialize();
  test_contiguous(Chip::Gk20a);
  test_contiguous(Chip::Gm20b);
  test_contiguous(Chip::Gp10b);
  test_iommu_contiguous(Chip::Gk20a);
  test_iommu_contiguous(Chip::Gp10b);
  test_mapper(Chip::Gm20b);
  test_mapper(Chip::Gp10b);
  for (Chip chip : {Chip::Gk20a, Chip::Gm20b, Chip::Gp10b}) {
    test_address_space(chip, false, false);
    test_address_space(chip, true, false);
    test_address_space(chip, true, true);
  }
  test_mapper_exhausted();
  test_table_memory_failures();
  for (Chip chip : {Chip::Gk20a, Chip::Gm20b, Chip::Gp10b}) {
    test_fb_init(chip, false);
    test_fb_init(chip, true);
  }
  test_shutdown_counts_leaks();
  if (g_failed) {
    printf("NvTegraGpuMemoryTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvTegraGpuMemoryTest: all passed\n");
  return 0;
}

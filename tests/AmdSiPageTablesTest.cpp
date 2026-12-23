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

// Host test of the video-memory window and the page tables (docs/Hardware/AMD/SouthernSeaIslands.md sections 4, 7.5, 9.1 to 9.3) against
// FakeAmdSiVram: the allocator (zeroed blocks, bounds, reservations), the context-0 GART table (system-page entries, already-mapped and range
// checks, the context-0 flush after every change, the GART address allocator), the two-level per-process tables read back through the
// model's own walker (directory entries, fragments, table boundaries, unmapping that would cut a fragment, memory running out at every
// table allocation with nothing changed, everything given back), and VMID allocation from several threads.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <set>
#include <thread>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeAmdSiVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPageTables.hpp"

using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::FakeAmdSiVram;
using amdsitest::Gen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kVramMc = 0xF400000000ull;

void test_vram() {
  FakeAmdSiVram window(kVramMc, 1 << 20);
  AmdSiVram vram(window, kVramMc, 4ull << 30);   // 4 GiB of video memory, 1 MiB visible
  CHECK_EQ(vram.visible_bytes(), 1 << 20);
  CHECK(!vram.reset(1 << 20));                   // nothing left
  CHECK(vram.reset(0x10000));                    // the first 64 KiB are the firmware's
  CHECK_EQ(vram.free_bytes(), (1 << 20) - 0x10000);
  const Optional<uint64_t> a = vram.allocate(0x2000, 0x1000);
  CHECK(a.has_value());
  CHECK(a.value() >= kVramMc + 0x10000);
  uint32_t word = 1;
  CHECK(vram.read32(a.value() + 0x1FFC, &word));
  CHECK_EQ(word, 0);                             // zeroed (the model starts with 0xA5 everywhere)
  CHECK(!vram.allocate(0, 0x1000).has_value());
  CHECK(!vram.allocate(6, 0x1000).has_value());
  CHECK(!vram.allocate(1 << 20, 0x1000).has_value());
  CHECK(vram.write64(a.value() + 8, 0x1122334455667788ull));
  uint64_t value = 0;
  CHECK(vram.read64(a.value() + 8, &value));
  CHECK_EQ(value, 0x1122334455667788ull);
  CHECK_EQ(window.peek64(a.value() + 8), 0x1122334455667788ull);
  // Bounds and alignment: nothing touched.
  const uint64_t writes = window.writes;
  CHECK(!vram.write64(a.value() + 4, 0));
  CHECK(!vram.write32(a.value() + 2, 0));
  CHECK(!vram.write32(kVramMc - 4, 0));
  CHECK(!vram.write64(kVramMc + (1 << 20), 0));
  CHECK(!vram.write64(kVramMc + (1 << 20) - 4, 0));
  CHECK(!vram.fill32(kVramMc + (1 << 20) - 4, 8, 0));
  CHECK(!vram.read32(~uint64_t{0} - 3, &word));
  CHECK_EQ(window.writes, writes);
  CHECK(!vram.visible(kVramMc + 16, ~uint64_t{0}));
  CHECK(!vram.reserve(a.value(), 0x1000));       // taken
  CHECK(vram.reserve(kVramMc + 0x80000, 0x1000));
  CHECK(vram.release(a.value()));
  CHECK(!vram.release(a.value()));
  CHECK_EQ(window.violations, 0);
}

struct Rig {
  explicit Rig(uint64_t window_bytes = 16 << 20) : gpu(Gen::Gfx6), access(gpu.bar, Generation::Gfx6, time), vm(access, Chip::Tahiti),
                                                    window(kVramMc, window_bytes), vram(window, kVramMc, 2ull << 30) {
    if (!vram.reset(0)) abort();
  }
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access;
  AmdSiVm vm;
  FakeAmdSiVram window;
  AmdSiVram vram;
};

void test_gart() {
  Rig rig;
  AmdSiGart gart(rig.vram, rig.vm);
  const uint64_t gart_start = 0xF500000000ull;
  CHECK(!gart.ready());
  CHECK(gart.map(gart_start, 0x1000, 0x1000, false) == TableResult::NotReady);
  CHECK(!gart.create(gart_start + 0x10, 1ull << 30));
  CHECK(!gart.create(gart_start, 0));
  CHECK(!gart.create(0xFFFFF00000ull, 1ull << 30));
  CHECK(gart.create(gart_start, 256ull << 20));   // 65536 entries: a 512 KiB table
  CHECK(gart.ready());
  CHECK(!gart.create(gart_start, 256ull << 20));   // once
  const uint64_t table = gart.table();
  CHECK_EQ(table & 0xFFF, 0);
  CHECK_EQ(rig.window.peek64(table + 8 * 65535), 0);   // every entry starts unmapped
  // System pages: address | VALID | SYSTEM | READABLE | WRITEABLE (+ SNOOPED); then a context-0 flush.
  const uint64_t flushes = rig.gpu.bar.writes_to(0x1478).size();
  CHECK(gart.map(gart_start + 0x3000, 0x12345000, 0x2000, true) == TableResult::Done);
  CHECK_EQ(rig.window.peek64(table + 3 * 8), 0x12345000ull | 0x67);
  CHECK_EQ(rig.window.peek64(table + 4 * 8), 0x12346000ull | 0x67);
  CHECK_EQ(rig.window.peek64(table + 5 * 8), 0);
  CHECK_EQ(rig.gpu.bar.writes_to(0x1478).size(), flushes + 1);
  CHECK_EQ(rig.gpu.bar.writes_to(0x1478).back(), 1);
  CHECK(gart.map(gart_start + 0x5000, 0xFFFFFFF000ull, 0x1000, false) == TableResult::Done);
  CHECK_EQ(rig.window.peek64(table + 5 * 8), 0xFFFFFFF000ull | 0x63);
  // Refusals change nothing.
  const uint64_t writes = rig.window.writes;
  CHECK(gart.map(gart_start + 0x4000, 0x1000, 0x1000, false) == TableResult::AlreadyMapped);
  CHECK(gart.map(gart_start + 0x6000, 0xFFFFFFF000ull, 0x2000, false) == TableResult::BadRange);   // ends beyond 40 bits
  CHECK(gart.map(gart_start + 0x6000, 0x1000, 0x800, false) == TableResult::BadRange);
  CHECK(gart.map(gart_start - 0x1000, 0x1000, 0x1000, false) == TableResult::BadRange);
  CHECK(gart.map(gart_start + (256ull << 20) - 0x1000, 0x1000, 0x2000, false) == TableResult::BadRange);
  CHECK_EQ(rig.window.writes, writes);
  uint64_t entry = 0;
  CHECK(gart.entry(gart_start + 0x3FFF, &entry));
  CHECK_EQ(entry, 0x12345000ull | 0x67);
  CHECK(!gart.entry(gart_start + (256ull << 20), &entry));
  CHECK(gart.unmap(gart_start + 0x3000, 0x3000) == TableResult::Done);
  CHECK_EQ(rig.window.peek64(table + 3 * 8), 0);
  CHECK_EQ(rig.window.peek64(table + 5 * 8), 0);
  // The address allocator: buffers rounded to pages, distinct, mapped, given back.
  const Optional<uint64_t> a = gart.map_buffer(0x40000000, 0x1800, false);
  const Optional<uint64_t> b = gart.map_buffer(0x50000000, 0x1000, true);
  CHECK(a.has_value() && b.has_value());
  CHECK(a.value() != b.value());
  CHECK(gart.entry(a.value() + 0x1000, &entry));
  CHECK_EQ(entry, 0x40001000ull | 0x63);
  CHECK(!gart.map_buffer(0x1ull << 40, 0x1000, false).has_value());   // the map fails: the range is given back
  CHECK(gart.unmap_buffer(a.value()));
  CHECK(!gart.unmap_buffer(a.value()));
  CHECK(!gart.unmap_buffer(b.value() + 0x1000));
  CHECK(gart.entry(a.value(), &entry));
  CHECK_EQ(entry, 0);
  const uint64_t free_before = rig.vram.free_bytes();
  gart.destroy();
  CHECK(!gart.ready());
  CHECK_EQ(rig.vram.free_bytes(), free_before + 512 * 1024);
  CHECK(!gart.map_buffer(0x1000, 0x1000, false).has_value());
  CHECK_EQ(rig.window.violations, 0);
}

void test_address_space() {
  Rig rig;
  VmSpaceLayout layout;
  CHECK(vm_space_layout(1, &layout));   // block 9: 512-entry tables of 2 MiB each, 512 directory entries
  const uint64_t free_start = rig.vram.free_bytes();
  amdsitest::TestAllocator heap;
  {
    AmdSiAddressSpace space(heap, rig.vram, layout);
    uint64_t entry = 0;
    CHECK(space.map(0, 0x1000, 0x1000, kPteReadable) == TableResult::NotReady);
    CHECK(!space.entry(0, &entry));
    CHECK(space.create());
    CHECK(!space.create());
    CHECK_EQ(space.size_bytes(), 1ull << 30);
    const uint64_t dir = space.directory();
    CHECK_EQ(dir & 0xFFF, 0);
    CHECK_EQ(rig.window.peek64(dir + 8 * 511), 0);
    CHECK_EQ(space.table_count(), 0);
    // 256 KiB of video memory at VA 0x1F0000 (crossing the 2 MiB table edge at 0x200000), physically 64 KiB aligned.
    const uint64_t pa = kVramMc + 0x400000;
    CHECK(space.map(0x1F0000, pa, 0x40000, kPteReadable | kPteWriteable) == TableResult::Done);
    CHECK_EQ(space.table_count(), 2);
    uint64_t pde = 0;
    const uint64_t first = rig.window.walk(dir, 9, 0x1F0000, &pde);
    CHECK_EQ(pde & 0xFFF, 1);                         // the directory entry: table address | VALID
    CHECK_EQ(first, pa | 0x61 | (4u << 7));           // 64 KiB fragments (the 7.5 limit)
    CHECK_EQ(rig.window.walk(dir, 9, 0x1FF000), (pa + 0xF000) | 0x61 | (4u << 7));
    CHECK_EQ(rig.window.walk(dir, 9, 0x22F000), (pa + 0x3F000) | 0x61 | (4u << 7));
    CHECK_EQ(rig.window.walk(dir, 9, 0x230000), 0);
    CHECK(space.entry(0x200000, &entry));
    CHECK_EQ(entry, (pa + 0x10000) | 0x61 | (4u << 7));
    // A run that only allows smaller fragments, as system memory.
    CHECK(space.map(0x401000, 0x80003000, 0x7000, kPteSystem | kPteSnooped | kPteReadable | kPteExecutable) == TableResult::Done);
    CHECK_EQ(rig.window.walk(dir, 9, 0x401000), 0x80003000ull | 0x27);                 // 4 KiB (odd page)
    CHECK_EQ(rig.window.walk(dir, 9, 0x402000), 0x80004000ull | 0x27 | (1u << 7));     // 8 KiB block
    CHECK_EQ(rig.window.walk(dir, 9, 0x404000), 0x80006000ull | 0x27 | (1u << 7));     // pa 0x80006000 is 8 KiB aligned only
    CHECK_EQ(rig.window.walk(dir, 9, 0x406000), 0x80008000ull | 0x27 | (1u << 7));
    CHECK_EQ(rig.window.walk(dir, 9, 0x407000), 0x80009000ull | 0x27 | (1u << 7));
    // Refusals.
    const uint64_t writes = rig.window.writes;
    CHECK(space.map(0x22F000, 0x1000, 0x2000, kPteReadable) == TableResult::AlreadyMapped);
    CHECK(space.map(0x3FFFF000, 0x1000, 0x2000, kPteReadable) == TableResult::BadRange);   // past the 1 GiB space
    CHECK(space.map(0x800, 0x1000, 0x1000, kPteReadable) == TableResult::BadRange);
    CHECK(space.map(0x1000, 0xFFFFFFF000ull, 0x2000, kPteReadable) == TableResult::BadRange);
    CHECK(space.map(0x1000, 0x1000, 0, kPteReadable) == TableResult::BadRange);
    CHECK(space.unmap(0x200000, 0x8000) == TableResult::BadRange);    // cuts a 64 KiB fragment block at the end
    CHECK(space.unmap(0x1F8000, 0x8000) == TableResult::BadRange);    // and at the start
    CHECK_EQ(rig.window.writes, writes);
    // Unmapping whole blocks, and pages that were never mapped.
    CHECK(space.unmap(0x200000, 0x10000) == TableResult::Done);
    CHECK_EQ(rig.window.walk(dir, 9, 0x200000), 0);
    CHECK_EQ(rig.window.walk(dir, 9, 0x1FF000), (pa + 0xF000) | 0x61 | (4u << 7));
    CHECK_EQ(rig.window.walk(dir, 9, 0x210000), (pa + 0x20000) | 0x61 | (4u << 7));
    CHECK(space.unmap(0x10000000, 0x100000) == TableResult::Done);
    CHECK(space.map(0x200000, pa + 0x10000, 0x10000, kPteReadable) == TableResult::Done);   // mapped again
    CHECK_EQ(space.table_count(), 3);
  }
  // The destructor gave everything back.
  CHECK_EQ(rig.vram.free_bytes(), free_start);
  CHECK_EQ(rig.window.violations, 0);
}

void test_address_space_out_of_memory() {
  VmSpaceLayout layout;
  CHECK(vm_space_layout(8, &layout));   // 32 KiB tables, a 4 KiB directory
  // Video memory for the directory and N tables: a map that needs three new tables fails for N < 3 and changes nothing.
  for (uint32_t tables = 0; tables <= 3; ++tables) {
    Rig rig(0x1000 + tables * 0x8000);
    amdsitest::TestAllocator heap;
    AmdSiAddressSpace space(heap, rig.vram, layout);
    CHECK(space.create());
    const uint64_t free_before = rig.vram.free_bytes();
    const uint64_t dir_writes = rig.window.writes;
    const TableResult result = space.map(0xFFF000, kVramMc, 0x2001000, kPteReadable);   // 32 MiB + 4 KiB from 16 MiB - 4 KiB: three tables
    if (tables < 3) {
      CHECK(result == TableResult::OutOfMemory);
      CHECK_EQ(space.table_count(), 0);
      CHECK_EQ(rig.vram.free_bytes(), free_before);
      CHECK_EQ(rig.window.peek64(space.directory()), 0);
      CHECK(rig.window.writes - dir_writes == uint64_t{tables} * 0x8000 / 4);   // only the zeroing of the tables it made and gave back
    } else {
      CHECK(result == TableResult::Done);
      CHECK_EQ(space.table_count(), 3);
    }
  }
  // The heap: the directory bookkeeping, then the list of fresh tables.
  for (int64_t fail = 0; fail < 4; ++fail) {
    Rig rig;
    amdsitest::TestAllocator heap;
    heap.fail_at = fail;
    AmdSiAddressSpace space(heap, rig.vram, layout);
    const uint64_t free_before = rig.vram.free_bytes();
    if (!space.create()) {
      CHECK_EQ(rig.vram.free_bytes(), free_before);
      continue;
    }
    const TableResult result = space.map(0, kVramMc, 0x1000, kPteReadable);
    CHECK(result == TableResult::Done || result == TableResult::OutOfMemory);
    if (result == TableResult::OutOfMemory) CHECK_EQ(space.table_count(), 0);
    space.destroy();
    CHECK_EQ(rig.vram.free_bytes(), free_before);
  }
}

void test_vmids() {
  AmdSiVmids vmids;
  CHECK(vmids.taken(0));
  CHECK(!vmids.release(0));
  CHECK(!vmids.release(16));
  CHECK(!vmids.release(3));
  std::vector<std::thread> threads;
  std::mutex mutex;
  std::multiset<uint32_t> got;
  std::atomic<int> empty{0};
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&]() {
      for (int i = 0; i < 2; ++i) {
        for (const VmidUse use : {VmidUse::Graphics, VmidUse::Compute}) {
          const Optional<uint32_t> v = vmids.acquire(use);
          if (!v.has_value()) {
            ++empty;
            continue;
          }
          std::lock_guard<std::mutex> g(mutex);
          got.insert(v.value());
        }
      }
    });
  }
  for (auto& t : threads) t.join();
  CHECK_EQ(got.size(), 15);   // 7 graphics + 8 compute, each once
  CHECK_EQ(empty.load(), 32 - 15);
  for (uint32_t v = 1; v < 16; ++v) CHECK_EQ(got.count(v), 1);
  CHECK(!vmids.acquire(VmidUse::Graphics).has_value());
  CHECK(vmids.release(5));
  CHECK_EQ(vmids.acquire(VmidUse::Graphics).value(), 5);
  CHECK(vmids.release(12));
  CHECK(!vmids.acquire(VmidUse::Graphics).has_value());
  CHECK_EQ(vmids.acquire(VmidUse::Compute).value(), 12);
}

}  // namespace

int main() {
  test_vram();
  test_gart();
  test_address_space();
  test_address_space_out_of_memory();
  test_vmids();
  if (g_failed) {
    printf("AmdSiPageTablesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiPageTablesTest: all passed\n");
  return 0;
}

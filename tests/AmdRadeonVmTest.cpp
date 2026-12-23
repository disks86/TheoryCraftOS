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

// Radeon per-process address spaces (RadeonKmsCore/AmdRadeonVm) against docs/Hardware/AMD/RadeonKmsCore.md 9.3: table geometry, entry
// flags, the primitive choice, the fragment split on 64 KiB and 256 KiB chips, lazily allocated tables with their clear and directory
// writes, unmapping, every range error, allocation failure at every index with nothing left behind, and the 16 VM IDs (reuse, free,
// stealing by age and ring, flush decisions, reset) with several threads.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <set>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonVm.hpp"

using namespace hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

// VRAM buffers for tables: consecutive addresses from 0x40000000 at the requested alignment; can be made to fail.
class FakeTables final : public IAmdRadeonVmTables {
 public:
  uint64_t next = 0x40000000;
  int fail_at = -1;   // the allocation with this number fails
  int allocations = 0;
  std::set<uint64_t> live;
  std::vector<std::pair<uint64_t, uint64_t>> requests;   // bytes, alignment
  bool allocate_table(uint64_t bytes, uint64_t alignment, uint64_t* address) override {
    const int number = allocations++;
    if (number == fail_at) return false;
    requests.push_back({bytes, alignment});
    next = (next + alignment - 1) & ~(alignment - 1);
    *address = next;
    next += bytes;
    live.insert(*address);
    return true;
  }
  void free_table(uint64_t address) override {
    if (live.erase(address) != 1) printf("FAILED: free of an unknown table 0x%llx\n", (unsigned long long)address), ++g_failed;
  }
};

class FakeGart final : public IAmdRadeonVmGart {
 public:
  uint64_t gart_table_address() override { return 0x80000000; }
  uint64_t gart_entry(uint64_t gtt_offset) override { return (0x100000000ull + (gtt_offset & ~0xfffull)) | 0x67; }
};

const AmdRadeonChip kTahiti(Family::Tahiti, flag::kPcie, 0x6798), kCayman(Family::Cayman, flag::kPcie, 0x6718),
    kAruba(Family::Aruba, flag::kIgp, 0x9900), kBonaire(Family::Bonaire, flag::kPcie, 0x6649);

VmGeometry geometry(uint32_t gib, uint32_t block) {
  VmGeometry g;
  g.size_gib = gib;
  g.block_size = block;
  g.max_pfn = uint64_t{gib} << 18;
  return g;
}

void table_geometry() {
  const VmTableGeometry a = vm_table_geometry(geometry(8, 9));
  CHECK(a.max_pfn == 2097152 && a.directory_entries == 4096 && a.directory_bytes == 32768 && a.table_entries == 512 && a.table_bytes == 4096 &&
        a.alignment == 4096);
  const VmTableGeometry b = vm_table_geometry(geometry(1, 12));
  CHECK(b.directory_entries == 64 && b.directory_bytes == 4096 && b.table_bytes == 32768 && b.alignment == 32768);
  const VmTableGeometry c = vm_table_geometry(geometry(1024, 13));
  CHECK(c.directory_entries == 32768 && c.directory_bytes == 262144 && c.table_bytes == 65536 && c.alignment == 32768);
  CHECK(vm_directory_entry(0x40001000) == 0x40001001 && vm_directory_entry(0x40001fff) == 0x40001001);
  CHECK(vm::kReservedBytes == 8u << 20 && vm::kIbPoolAddress == 1u << 20 && vm::kContexts == 16);
}

void flags_and_choice() {
  VmPlacement vram{VmDomain::Vram, 0, false, false}, gtt{VmDomain::Gtt, 0, false, false}, wc{VmDomain::Gtt, 0, true, false},
      uc{VmDomain::Gtt, 0, false, true}, cpu{VmDomain::Cpu, 0, false, false};
  const uint32_t rw = vm::kPageReadable | vm::kPageWritable;
  CHECK(vm_entry_flags(rw, false, vram) == (pte::kValid | pte::kReadable | pte::kWritable));
  CHECK(vm_entry_flags(rw, false, gtt) == (pte::kValid | pte::kSystem | pte::kSnooped | pte::kReadable | pte::kWritable));
  CHECK(vm_entry_flags(rw, false, wc) == (pte::kValid | pte::kSystem | pte::kReadable | pte::kWritable));
  CHECK(vm_entry_flags(rw, false, uc) == (pte::kValid | pte::kSystem | pte::kReadable | pte::kWritable));
  CHECK(vm_entry_flags(rw, false, cpu) == (pte::kReadable | pte::kWritable));
  CHECK(vm_entry_flags(rw, true, gtt) == (pte::kValid | pte::kSystem | pte::kSnooped | pte::kReadable));
  // What user space passes for valid, system and snooped is ignored: the placement decides.
  CHECK(vm_entry_flags(vm::kPageValid | vm::kPageSystem | vm::kPageSnooped, false, vram) == pte::kValid);

  const uint64_t gart_like = pte::kValid | pte::kSystem | pte::kReadable | pte::kWritable;
  CHECK(vm_choose_update(gart_like, 1) == VmUpdateKind::CopyFromGart && vm_choose_update(gart_like | pte::kSnooped, 100) == VmUpdateKind::CopyFromGart);
  CHECK(vm_choose_update(pte::kValid | pte::kSystem | pte::kReadable, 100) == VmUpdateKind::Write);
  CHECK(vm_choose_update(pte::kValid | pte::kReadable, 2) == VmUpdateKind::Write && vm_choose_update(pte::kValid | pte::kReadable, 3) == VmUpdateKind::Set);
  CHECK(vm_choose_update(0, 3) == VmUpdateKind::Set && vm_choose_update(0, 1) == VmUpdateKind::Write);

  drivertest::DmaArena arena;
  FakeGart gart;
  AmdRadeonVmUpdate update(arena);
  CHECK(update.set_pages(0x1000, 0x5000, 2, 4096, pte::kValid | pte::kSystem | pte::kReadable, &gart));
  CHECK(update.set_pages(0x2000, 0x7000, 2, 4096, gart_like, &gart));
  CHECK(update.set_pages(0x3000, 0xa0000, 2, 4096, pte::kValid | pte::kReadable, &gart));
  CHECK(update.set_pages(0x4000, 0xa0000, 2, 4096, pte::kReadable, nullptr));
  CHECK(update.set_pages(0x5000, 0xa0000, 4, 4096, pte::kValid, nullptr));
  CHECK(!update.set_pages(0x6000, 0, 4, 4096, pte::kSystem, nullptr));   // system pages need the GART
  CHECK(update.set_pages(0x6000, 0, 0, 4096, pte::kValid, nullptr) && update.ops().size() == 5);   // nothing to do
  const auto ops = update.ops();
  const auto values = update.values();
  CHECK(ops[0].kind == VmUpdateKind::Write && ops[0].count == 2 && ops[0].pe == 0x1000 &&
        values[ops[0].first_value] == (0x100005000ull | pte::kValid | pte::kSystem | pte::kReadable) &&
        values[ops[0].first_value + 1] == (0x100006000ull | pte::kValid | pte::kSystem | pte::kReadable));
  CHECK(ops[1].kind == VmUpdateKind::CopyFromGart && ops[1].address == 0x80000000 + 7 * 8 && ops[1].count == 2);
  CHECK(ops[2].kind == VmUpdateKind::Write && values[ops[2].first_value] == (0xa0000 | pte::kValid | pte::kReadable) &&
        values[ops[2].first_value + 1] == (0xa1000 | pte::kValid | pte::kReadable));
  CHECK(ops[3].kind == VmUpdateKind::Write && values[ops[3].first_value] == pte::kReadable);   // not valid: no address
  CHECK(ops[4].kind == VmUpdateKind::Set && ops[4].address == 0xa0000 && ops[4].increment == 4096 && ops[4].flags == pte::kValid && ops[4].count == 4);
  CHECK(update.entries() == 12 && values.size() == 6);
}

void fragments() {
  drivertest::DmaArena arena;
  AmdRadeonVmUpdate update(arena);
  const uint64_t flags = pte::kValid | pte::kReadable;
  const uint64_t frag64 = uint64_t{pte::kFragment64K} << pte::kFragmentShift, frag256 = uint64_t{pte::kFragment256K} << pte::kFragmentShift;
  // Entries 3 to 40 of a table at 0x10000: head 3..15, middle 16..31 (one 64 KiB fragment), tail 32..39.
  CHECK(update.fragment_pages(kTahiti, 0x10000 + 3 * 8, 0x10000 + 40 * 8, 0x200000, flags, nullptr));
  auto ops = update.ops();
  CHECK(ops.size() == 3);
  CHECK(ops[0].pe == 0x10018 && ops[0].count == 13 && ops[0].address == 0x200000 && ops[0].flags == flags);
  CHECK(ops[1].pe == 0x10080 && ops[1].count == 16 && ops[1].address == 0x200000 + 13 * 4096 && ops[1].flags == (flags | frag64));
  CHECK(ops[2].pe == 0x10100 && ops[2].count == 8 && ops[2].address == 0x200000 + 29 * 4096 && ops[2].flags == flags);
  // Cayman and Aruba: 256 KiB fragments (64 entries).
  for (const AmdRadeonChip& chip : {kCayman, kAruba}) {
    update.clear();
    CHECK(update.fragment_pages(chip, 0x10000, 0x10000 + 200 * 8, 0, flags, nullptr));
    ops = update.ops();
    CHECK(ops.size() == 2 && ops[0].count == 192 && ops[0].flags == (flags | frag256) && ops[1].count == 8 && ops[1].flags == flags &&
          ops[1].address == 192 * 4096);
  }
  // Aligned both ends: only the middle.
  update.clear();
  CHECK(update.fragment_pages(kBonaire, 0x10000, 0x10000 + 32 * 8, 0, flags, nullptr) && update.ops().size() == 1 &&
        update.ops()[0].flags == (flags | frag64));
  // Too short for a fragment, system pages, or invalid entries: plain 4 KiB entries.
  update.clear();
  CHECK(update.fragment_pages(kTahiti, 0x10008, 0x10008 + 20 * 8, 0, flags, nullptr) && update.ops().size() == 1 && update.ops()[0].flags == flags);
  update.clear();
  FakeGart gart;
  CHECK(update.fragment_pages(kTahiti, 0x10000, 0x10000 + 64 * 8, 0, flags | pte::kSystem, &gart) && update.ops().size() == 1 &&
        update.ops()[0].kind == VmUpdateKind::Write);
  update.clear();
  CHECK(update.fragment_pages(kTahiti, 0x10000, 0x10000 + 64 * 8, 0, 0, nullptr) && update.ops().size() == 1 && update.ops()[0].flags == 0);
}

void mapping() {
  drivertest::DmaArena arena;
  FakeTables tables;
  FakeGart gart;
  AmdRadeonVm vm(arena, kTahiti, tables);
  AmdRadeonVmUpdate update(arena);
  CHECK(vm.map(8u << 20, 4096, VmPlacement{VmDomain::Vram, 0, false, false}, 6, false, nullptr, update) == VmStatus::NotReady);
  CHECK(vm.init(geometry(8, 9), 0x1000000000ull) == VmStatus::Ok && vm.ready());
  CHECK(tables.requests.size() == 1 && tables.requests[0].first == 32768 && tables.requests[0].second == 4096);
  const uint64_t directory = vm.directory_address();
  CHECK(vm.init(geometry(8, 9), 0) == VmStatus::NotReady);

  // 2 MiB of VRAM at 8 MiB: table 4 is made, cleared and entered in the directory; the entries form 64 KiB fragments.
  const VmPlacement vram{VmDomain::Vram, 0x300000, false, false};
  CHECK(vm.map(8u << 20, 2u << 20, vram, vm::kPageReadable | vm::kPageWritable, false, &gart, update) == VmStatus::Ok);
  const uint64_t table4 = vm.table_address(4);
  CHECK(table4 != 0 && vm.table_count() == 1 && vm.generation() == 1 && vm.table_address(3) == 0 && vm.table_address(5) == 0);
  auto ops = update.ops();
  CHECK(ops.size() == 3);
  CHECK(ops[0].kind == VmUpdateKind::Set && ops[0].pe == table4 && ops[0].count == 512 && ops[0].flags == 0 && ops[0].address == 0);
  CHECK(ops[1].kind == VmUpdateKind::Write && ops[1].pe == directory + 4 * 8 && ops[1].count == 1 &&
        update.values()[ops[1].first_value] == (table4 | pte::kValid));
  CHECK(ops[2].kind == VmUpdateKind::Set && ops[2].pe == table4 && ops[2].count == 512 && ops[2].address == 0x1000300000ull &&
        ops[2].flags == (pte::kValid | pte::kReadable | pte::kWritable | (uint64_t{pte::kFragment64K} << pte::kFragmentShift)));

  // Three new tables in a row: one set-pages for their directory entries.
  CHECK(vm.map(20u << 20, 6u << 20, vram, vm::kPageReadable, false, &gart, update) == VmStatus::Ok && vm.table_count() == 4);
  ops = update.ops();
  CHECK(ops.size() == 3 + 1 + 1);   // three clears, the directory, one run of entries (the tables are adjacent)
  CHECK(ops[3].kind == VmUpdateKind::Set && ops[3].pe == directory + 10 * 8 && ops[3].count == 3 && ops[3].address == vm.table_address(10) &&
        ops[3].increment == 4096 && ops[3].flags == pte::kValid);
  CHECK(ops[4].count == 3 * 512);

  // Inside an existing table: no allocation. GTT with every flag: copied from the GART table.
  const size_t before = tables.requests.size();
  CHECK(vm.map((8u << 20) + 0x10000, 0x3000, VmPlacement{VmDomain::Gtt, 0x5000, false, false}, vm::kPageReadable | vm::kPageWritable, false, &gart,
               update) == VmStatus::Ok);
  CHECK(tables.requests.size() == before && update.ops().size() == 1 && update.ops()[0].kind == VmUpdateKind::CopyFromGart &&
        update.ops()[0].address == 0x80000000 + 5 * 8 && update.ops()[0].pe == table4 + 16 * 8 && update.ops()[0].count == 3);
  // GTT read-only user pointer: explicit entries through the GART.
  CHECK(vm.map((8u << 20) + 0x10000, 0x2000, VmPlacement{VmDomain::Gtt, 0x9000, true, false}, vm::kPageReadable | vm::kPageWritable, true, &gart,
               update) == VmStatus::Ok);
  CHECK(update.ops().size() == 1 && update.ops()[0].kind == VmUpdateKind::Write &&
        update.values()[0] == (0x100009000ull | pte::kValid | pte::kSystem | pte::kReadable));
  CHECK(vm.map(8u << 20, 0x1000, VmPlacement{VmDomain::Gtt, 0, false, false}, 2, false, nullptr, update) == VmStatus::NotReady);   // no GART view

  // Unmapping writes invalid entries; parts without a table are skipped.
  CHECK(vm.unmap((8u << 20) + 0x10000, 0x3000, update) == VmStatus::Ok && update.ops().size() == 1 && update.ops()[0].kind == VmUpdateKind::Set &&
        update.ops()[0].flags == 0 && update.ops()[0].pe == table4 + 16 * 8);
  CHECK(vm.unmap(0x40000000, 0x200000, update) == VmStatus::Ok && update.ops().empty());
  CHECK(vm.unmap((10u << 20) - 0x1000, 0x2000, update) == VmStatus::Ok && update.ops().size() == 1 && update.ops()[0].pe == table4 + 511 * 8 &&
        update.ops()[0].count == 1 && update.ops()[0].kind == VmUpdateKind::Write);   // table 5 does not exist

  // Range errors.
  CHECK(vm.map(0x1001, 0x1000, vram, 2, false, &gart, update) == VmStatus::BadRange);
  CHECK(vm.map(0x1000, 0x1001, vram, 2, false, &gart, update) == VmStatus::BadRange);
  CHECK(vm.map(0x1000, 0, vram, 2, false, &gart, update) == VmStatus::BadRange);
  CHECK(vm.map(8ull << 30, 0x1000, vram, 2, false, &gart, update) == VmStatus::BadRange);
  CHECK(vm.map((8ull << 30) - 0x1000, 0x2000, vram, 2, false, &gart, update) == VmStatus::BadRange);
  CHECK(vm.map(0x1000, ~0ull & ~0xfffull, vram, 2, false, &gart, update) == VmStatus::BadRange);
  CHECK(vm.map(0x1000, 0x1000, VmPlacement{VmDomain::Vram, 0x123, false, false}, 2, false, &gart, update) == VmStatus::BadRange);
  CHECK(vm.unmap(0x1000, 0x800, update) == VmStatus::BadRange);

  vm.set_directory_address(0x50000000);
  CHECK(vm.directory_address() == 0x50000000);
  vm.set_directory_address(directory);
  vm.shutdown();
  CHECK(tables.live.empty() && !vm.ready() && vm.table_count() == 0);
}

void allocation_failures() {
  // A table allocation that fails at each position: nothing is left allocated or entered.
  for (int fail = 1; fail <= 3; ++fail) {
    drivertest::DmaArena arena;
    FakeTables tables;
    FakeGart gart;
    AmdRadeonVm vm(arena, kTahiti, tables);
    AmdRadeonVmUpdate update(arena);
    CHECK(vm.init(geometry(8, 9), 0) == VmStatus::Ok);
    tables.fail_at = fail;
    CHECK(vm.map(8u << 20, 6u << 20, VmPlacement{VmDomain::Vram, 0, false, false}, 2, false, &gart, update) == VmStatus::OutOfMemory);
    CHECK(tables.live.size() == 1 && vm.table_count() == 0 && update.ops().empty() && vm.generation() == 0);
    for (uint64_t pde = 0; pde < 16; ++pde) CHECK(vm.table_address(pde) == 0);
  }
  {
    drivertest::DmaArena arena;
    FakeTables tables;
    tables.fail_at = 0;
    AmdRadeonVm vm(arena, kTahiti, tables);
    CHECK(vm.init(geometry(8, 9), 0) == VmStatus::OutOfMemory && !vm.ready());
  }
  // The operation list running out of memory at every allocation index (with an existing table and new ones).
  for (uint32_t n = 0;; ++n) {
    drivertest::DmaArena arena;
    FakeTables tables;
    FakeGart gart;
    AmdRadeonVm vm(arena, kTahiti, tables);
    AmdRadeonVmUpdate update(arena);
    CHECK(vm.init(geometry(8, 9), 0) == VmStatus::Ok);
    CHECK(vm.map(8u << 20, 0x1000, VmPlacement{VmDomain::Vram, 0, false, false}, 2, false, &gart, update) == VmStatus::Ok);
    const uint64_t heap = arena.live_heap_allocations();
    const uint64_t generation = vm.generation();
    update.clear();
    arena.fail_after(n);
    const VmStatus status = vm.map((9u << 20) + 0x1000, 5u << 20, VmPlacement{VmDomain::Gtt, 0x3000, false, false}, 6, true, &gart, update);
    arena.clear_failures();
    if (status == VmStatus::Ok) {
      CHECK(vm.table_count() == 4 && n > 0);
      break;
    }
    CHECK(status == VmStatus::OutOfMemory && vm.table_count() == 1 && tables.live.size() == 2 && update.ops().empty() && vm.generation() == generation);
    CHECK(arena.live_heap_allocations() <= heap + 2);   // the update's two lists may keep their (empty) storage
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
}

void vm_ids() {
  AmdRadeonVmIds ids;
  VmClient clients[20];
  uint64_t seq = 0;
  // Fifteen clients take the fifteen free IDs 1 to 15.
  for (uint32_t i = 0; i < 15; ++i) {
    const AmdRadeonVmIds::Grab grab = ids.grab(clients[i], RingIndex::Gfx);
    CHECK(grab.id == i + 1 && !grab.wait.valid() && grab.changed);
    ids.used(clients[i], RingIndex::Gfx, RingFence{++seq, RingIndex::Gfx});
  }
  // A client that is still the last user keeps its ID without waiting.
  AmdRadeonVmIds::Grab grab = ids.grab(clients[3], RingIndex::Gfx);
  CHECK(grab.id == 4 && !grab.changed && !grab.wait.valid());
  ids.used(clients[3], RingIndex::Gfx, RingFence{++seq, RingIndex::Gfx});   // ID 4 now has the newest fence (16)
  // A new client steals the oldest: ID 1 (fence 1), and must wait for it.
  grab = ids.grab(clients[15], RingIndex::Gfx);
  CHECK(grab.id == 1 && grab.changed && grab.wait.seq == 1 && grab.wait.ring == RingIndex::Gfx);
  ids.used(clients[15], RingIndex::Gfx, RingFence{++seq, RingIndex::Gfx});
  // The old owner of ID 1 lost it: it gets the next oldest (ID 2).
  grab = ids.grab(clients[0], RingIndex::Gfx);
  CHECK(grab.id == 2 && grab.wait.seq == 2);
  ids.used(clients[0], RingIndex::Gfx, RingFence{++seq, RingIndex::Gfx});
  // On another ring, an ID last used on that ring is preferred even if a Gfx fence has a smaller number.
  VmClient dma_client;
  ids.used(clients[4], RingIndex::Gfx, RingFence{3, RingIndex::Gfx});   // (unchanged: ID 5 keeps fence 5)
  grab = ids.grab(clients[5], RingIndex::Dma0);   // client 5 has ID 6 on Gfx, none on DMA
  CHECK(grab.id == 3 && grab.wait.ring == RingIndex::Gfx);   // no ID was used on DMA: the oldest on the other rings (ID 3, fence 3)
  ids.used(clients[5], RingIndex::Dma0, RingFence{1000, RingIndex::Dma0});
  grab = ids.grab(dma_client, RingIndex::Dma0);
  CHECK(grab.id == 3 && grab.wait.ring == RingIndex::Dma0 && grab.wait.seq == 1000);   // same ring first, despite the larger number
  CHECK(ids.active(3).seq == 1000 && !ids.active(16).valid());

  // Flush decisions: a new ID, a moved directory and changed tables need the packet; nothing new does not.
  VmClient flusher;
  (void)ids.grab(flusher, RingIndex::Cp1);
  CHECK(ids.needs_flush(flusher, RingIndex::Cp1, 0x1000, 1));
  CHECK(!ids.needs_flush(flusher, RingIndex::Cp1, 0x1000, 1));
  CHECK(ids.needs_flush(flusher, RingIndex::Cp1, 0x2000, 1));
  CHECK(ids.needs_flush(flusher, RingIndex::Cp1, 0x2000, 2));
  CHECK(!ids.needs_flush(flusher, RingIndex::Cp1, 0x2000, 2));
  ids.used(flusher, RingIndex::Cp1, RingFence{7, RingIndex::Cp1});
  grab = ids.grab(flusher, RingIndex::Cp1);
  CHECK(!grab.changed && !ids.needs_flush(flusher, RingIndex::Cp1, 0x2000, 2));
  // Another client takes that ID: the next grab changes it and the flush is due again.
  VmClient thief;
  for (int i = 0; i < 16; ++i) {
    grab = ids.grab(thief, RingIndex::Cp1);
    if (grab.id == flusher.rings[static_cast<uint32_t>(RingIndex::Cp1)].id) break;
    ids.used(thief, RingIndex::Cp1, RingFence{100u + uint64_t(i), RingIndex::Cp1});
  }
  ids.used(thief, RingIndex::Cp1, RingFence{500, RingIndex::Cp1});
  grab = ids.grab(flusher, RingIndex::Cp1);
  CHECK(grab.changed && ids.needs_flush(flusher, RingIndex::Cp1, 0x2000, 2));
  ids.forget(thief);
  CHECK(thief.rings[static_cast<uint32_t>(RingIndex::Cp1)].id == 0);
  ids.reset();
  for (uint32_t id = 0; id < vm::kContexts; ++id) CHECK(!ids.active(id).valid());
  VmClient fresh;
  CHECK(ids.grab(fresh, RingIndex::Gfx).id == 1);

  // Threads: eight clients on two rings grab and use IDs at once; every ID handed out is in 1..15 and each fence is recorded.
  AmdRadeonVmIds shared;
  VmClient many[8];
  std::atomic<uint64_t> numbers{0};
  std::atomic<int> bad{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&, t]() {
      const RingIndex ring = t % 2 ? RingIndex::Gfx : RingIndex::Dma0;
      for (int i = 0; i < 2000; ++i) {
        const AmdRadeonVmIds::Grab g = shared.grab(many[t], ring);
        if (g.id == 0 || g.id >= vm::kContexts) bad.fetch_add(1);
        (void)shared.needs_flush(many[t], ring, 0x1000, uint64_t(i / 7));
        shared.used(many[t], ring, RingFence{numbers.fetch_add(1) + 1, ring});
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(bad.load() == 0);
  for (uint32_t id = 1; id < 9; ++id) CHECK(shared.active(id).valid());
}

}  // namespace

int main() {
  table_geometry();
  flags_and_choice();
  fragments();
  mapping();
  allocation_failures();
  vm_ids();
  if (g_failed != 0) {
    printf("AmdRadeonVmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonVmTest: all passed\n");
  return 0;
}

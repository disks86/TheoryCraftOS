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
// Kernel copies and clears (Xe2Xe3.md 9.8, 10.7): the migration VM is read back by the walker model of
// tests/FakeIntelXe2PageWalker.hpp, and the update batch is executed by a small command-streamer model below (MI_STORE_DATA_IMM
// through the VM, as the copy engine runs it), so the window entries are checked where the GPU would find them. The copy batch is
// compared dword by dword with the layouts of 10.7, worked out here. Also the reserved tables of IntelXe2PageTable.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelXe2PageWalker.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Migrate.hpp"

using namespace hardware::intel_xe2;
using drivertest::DmaArena;
using drivertest::Xe2Walk;
using drivertest::xe2_walk;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kKiB = 1024, kMiB = 1024 * kKiB, kGiB = 1024 * kMiB;
constexpr uint32_t kMocs = 2;

Xe2MigrateConfig discrete_config() {
  Xe2MigrateConfig c;
  c.graphics_version = 2001;
  c.discrete = true;
  c.local_memory_bytes = 3 * kGiB + 6 * kMiB;
  c.flat_ccs = true;
  c.uncached_pat_index = 3;
  c.write_back_pat_index = 0;
  c.local_pat_index = 3;
  c.system_pat_index = 1;
  c.mocs = kMocs;
  return c;
}

// The command-streamer model: runs an update batch. Only MI_STORE_DATA_IMM (opcode 0x20, PPGTT, qwords) and MI_BATCH_BUFFER_END may
// appear; each store is translated through the VM and written to the "physical" memory the walker finds (host memory in DmaArena).
struct BatchRun {
  bool ok = true;
  uint32_t stores = 0;
  uint32_t largest = 0;   // qwords in the largest store
};
BatchRun run_update(const DmaArena& arena, uint64_t root, const std::vector<uint32_t>& batch) {
  BatchRun r;
  size_t i = 0;
  while (i < batch.size()) {
    const uint32_t dw0 = batch[i];
    if (dw0 == 0x05000000) return r;   // MI_BATCH_BUFFER_END
    if ((dw0 >> 23) != 0x20 || (dw0 & (1u << 22)) != 0 || (dw0 & (1u << 21)) == 0) {
      r.ok = false;
      return r;
    }
    const uint32_t total = (dw0 & 0x3FF) + 2;
    if (total < 5 || (total - 3) % 2 != 0 || i + total > batch.size()) {
      r.ok = false;
      return r;
    }
    const uint64_t address = batch[i + 1] | (uint64_t{batch[i + 2]} << 32);
    const uint32_t qwords = (total - 3) / 2;
    r.largest = qwords > r.largest ? qwords : r.largest;
    for (uint32_t q = 0; q < qwords; ++q) {
      const Xe2Walk w = xe2_walk(arena, root, address + 8ull * q);
      if (w.kind != Xe2Walk::Page || !arena.device_range_ok(w.physical, 8)) {
        r.ok = false;
        return r;
      }
      const uint64_t value = batch[i + 3 + 2 * q] | (uint64_t{batch[i + 4 + 2 * q]} << 32);
      memcpy(reinterpret_cast<void*>(w.physical), &value, 8);
    }
    ++r.stores;
    i += total;
  }
  r.ok = false;   // no MI_BATCH_BUFFER_END
  return r;
}

struct Batches {
  std::vector<uint32_t> update = std::vector<uint32_t>(16384);
  std::vector<uint32_t> copy = std::vector<uint32_t>(256);
  Xe2CommandWriter u{ArrayView<uint32_t>(update.data(), update.size())};
  Xe2CommandWriter c{ArrayView<uint32_t>(copy.data(), copy.size())};
  std::vector<uint32_t> update_written() const { return std::vector<uint32_t>(update.begin(), update.begin() + u.size()); }
  std::vector<uint32_t> copy_written() const { return std::vector<uint32_t>(copy.begin(), copy.begin() + c.size()); }
};

std::vector<uint64_t> fake_pages(uint64_t first, uint32_t count) {
  std::vector<uint64_t> pages(count);
  for (uint32_t i = 0; i < count; ++i) pages[i] = first + uint64_t{i} * 0x3000;   // scattered, 4 KiB aligned
  return pages;
}

uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

void test_rules() {
  CHECK(migrate_chunk_bytes(20 * kMiB, false) == 8 * kMiB && migrate_chunk_bytes(20 * kMiB, true) == 4 * kMiB);
  CHECK(migrate_chunk_bytes(12345, false) == 12345 && migrate_chunk_bytes(12345, true) == 12345);
  CHECK(migrate_copy_command(2000) == MigrateCopyCommand::MemCopy && migrate_copy_command(3511) == MigrateCopyCommand::MemCopy);
  CHECK(migrate_copy_command(1274) == MigrateCopyCommand::FastCopyBlt);
  // 9.8: MEM_SET whenever the IP's engine list has one of bcs1 to bcs8, "which covers every platform here".
  for (const Xe2GraphicsIp& ip : graphics_ips()) CHECK(migrate_clear_command(graphics_ip_engines(ip.version)) == MigrateClearCommand::MemSet);
  CHECK(migrate_clear_command(engine_bit(EngineId::Bcs0) | engine_bit(EngineId::Rcs0)) == MigrateClearCommand::FastColorBlt);
  CHECK(migrate_clear_command(engine_bit(EngineId::Bcs3)) == MigrateClearCommand::MemSet);
  // The windows: 48 tables shared out, consecutive entries.
  CHECK(migrate_window(MigrateWindow::Source).tables + migrate_window(MigrateWindow::Destination).tables +
            migrate_window(MigrateWindow::Ccs).tables == kMigrateReservedTables);
  CHECK(migrate_window_base(MigrateWindow::Source) == kMigrateWindowBase);
  CHECK(migrate_window_base(MigrateWindow::Destination) == kMigrateWindowBase + 40 * kMiB);
  CHECK(migrate_window_entry(MigrateWindow::Destination, 513) == kMigrateTableMapBase + 20 * 4096 + 513 * 8);
  CHECK(migrate_status_name(MigrateStatus::NoSpace)[0] != 0 && migrate_status_name(static_cast<MigrateStatus>(99))[0] == 'u');
}

void test_reserved_tables() {
  DmaArena arena;
  IntelXe2PageTable pt(arena);
  Xe2PtOptions o;
  o.table_pat_index = 3;
  CHECK(pt.initialize(o) == PtStatus::Ok);
  uint64_t tables[4] = {};
  CHECK(pt.reserve_tables(0x40100000, 2, ArrayView<uint64_t>(tables)) == PtStatus::BadAlignment);
  CHECK(pt.reserve_tables(0x40000000, 0, ArrayView<uint64_t>(tables)) == PtStatus::BadRange);
  CHECK(pt.reserve_tables(0x40000000, 4, ArrayView<uint64_t>(tables, 3)) == PtStatus::BadRange);
  CHECK(pt.reserve_tables((1ull << 48) - 2 * kMiB, 2, ArrayView<uint64_t>(tables)) == PtStatus::BadRange);
  Xe2PteFlags f;
  CHECK(pt.map(0x40000000 + 5 * kMiB, 0x100000, 4096, f) == PtStatus::Ok);
  CHECK(pt.reserve_tables(0x40000000, 4, ArrayView<uint64_t>(tables)) == PtStatus::AlreadyMapped);
  CHECK(pt.unmap(0x40000000 + 5 * kMiB, 4096) == PtStatus::Ok);
  const uint64_t before = pt.table_count();
  CHECK(pt.reserve_tables(0x40000000, 4, ArrayView<uint64_t>(tables)) == PtStatus::Ok);
  CHECK(pt.table_count() == before + 3 + 4);   // levels 3, 2 and 1 (freed again by the unmap above), and the four
  // Each reserved table is the level-0 table the walker reaches, filled with null entries.
  for (uint32_t t = 0; t < 4; ++t) {
    const uint64_t va = 0x40000000 + t * 2 * kMiB + 0x7000;
    Xe2Walk w = xe2_walk(arena, pt.root(), va);
    CHECK(w.kind == Xe2Walk::Null && w.level == 0);
    const uint64_t marker = pte_leaf(0x5550000 + t * 0x1000, 0, f);
    memcpy(reinterpret_cast<void*>(tables[t] + 7 * 8), &marker, 8);
    w = xe2_walk(arena, pt.root(), va);
    CHECK(w.kind == Xe2Walk::Page && w.physical == 0x5550000 + t * 0x1000);
    CHECK(!pt.lookup(va).mapped && !pt.translate(va).has_value());   // written by someone else
  }
  // map refuses the range, unmap leaves it, a second reservation is refused.
  CHECK(pt.map(0x40000000 + 3 * kMiB, 0x100000, 4096, f) == PtStatus::AlreadyMapped);
  CHECK(pt.map_null(0x40000000, 8 * kMiB) == PtStatus::AlreadyMapped);
  CHECK(pt.unmap(0x40000000, 8 * kMiB) == PtStatus::Ok);
  CHECK(xe2_walk(arena, pt.root(), 0x40000000 + 0x7000).kind == Xe2Walk::Page);
  CHECK(pt.reserve_tables(0x40000000 + 6 * kMiB, 2, ArrayView<uint64_t>(tables)) == PtStatus::AlreadyMapped);
  // Neighbours are still free.
  CHECK(pt.map(0x40000000 + 8 * kMiB, 0x100000, 4096, f) == PtStatus::Ok);
  CHECK(arena.live_device_allocations() == pt.table_count());
  pt.shutdown();
  CHECK(arena.live_device_allocations() == 0);

  // Memory running out at every allocation: nothing is left behind.
  for (uint32_t n = 0;; ++n) {
    IntelXe2PageTable p(arena);
    CHECK(p.initialize(o) == PtStatus::Ok);
    const uint64_t count = p.table_count();
    arena.fail_after(n);
    // Across a 512 GiB boundary: one level-3 table, two level-2 and two level-1 tables, four level-0 tables.
    const PtStatus s = p.reserve_tables(512 * kGiB - 4 * kMiB, 4, ArrayView<uint64_t>(tables));
    arena.clear_failures();
    if (s == PtStatus::Ok) {
      CHECK(n >= 8 && p.table_count() == count + 1 + 2 + 2 + 4);
      break;
    }
    CHECK(s == PtStatus::OutOfMemory && p.table_count() == count && arena.live_device_allocations() == count);
    CHECK(p.map(512 * kGiB - 4 * kMiB, 0x100000, 8 * kMiB, f) == PtStatus::Ok);   // the range is free again
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

void test_vm() {
  DmaArena arena;
  IntelXe2Migrate m(arena);
  CHECK(m.initialize(discrete_config()) == PtStatus::Ok && m.ready());
  const uint64_t root = m.vm_root();
  // Identity map at 256 GiB: 1 GiB entries for the first 3 GiB, 2 MiB entries after, local memory bit and the uncompressed PAT.
  Xe2Walk w = xe2_walk(arena, root, kMigrateIdentityBase + 0x12345678);
  CHECK(w.kind == Xe2Walk::Page && w.level == 2 && w.physical == 0x12345678 && (w.entry & pte::kDevice) != 0);
  CHECK(pte_pat_index(w.entry, 2) == 3);
  w = xe2_walk(arena, root, kMigrateIdentityBase + 3 * kGiB + 5 * kMiB + 3);
  CHECK(w.kind == Xe2Walk::Page && w.level == 1 && w.physical == 3 * kGiB + 5 * kMiB + 3);
  CHECK(xe2_walk(arena, root, kMigrateIdentityBase + 3 * kGiB + 6 * kMiB).kind == Xe2Walk::Null);
  // The reserved tables are mapped at kMigrateTableMapBase, uncached; the window is null until a job writes it.
  for (uint32_t i = 0; i < kMigrateReservedTables; ++i) {
    w = xe2_walk(arena, root, kMigrateTableMapBase + i * 4096ull + 8);
    CHECK(w.kind == Xe2Walk::Page && w.physical == m.reserved_table(i) + 8 && pte_pat_index(w.entry, 0) == 3);
    w = xe2_walk(arena, root, kMigrateWindowBase + i * 2 * kMiB);
    CHECK(w.kind == Xe2Walk::Null && w.level == 0);
  }
  CHECK(m.reserved_table(48) == 0);
  // The zeroed CCS source: read-only, zero.
  for (uint64_t off = 0; off < kMigrateZeroBytes; off += 4096) {
    w = xe2_walk(arena, root, kMigrateZeroBase + off);
    CHECK(w.kind == Xe2Walk::Page && (w.entry & pte::kWritable) == 0 && arena.device_range_ok(w.physical, 4096));
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(w.physical);
    bool zero = true;
    for (uint32_t b = 0; b < 4096; ++b) zero = zero && bytes[b] == 0;
    CHECK(zero);
  }
  // Integrated: no identity map, no zero page without flat CCS.
  Xe2MigrateConfig igpu = discrete_config();
  igpu.discrete = false;
  igpu.local_memory_bytes = 0;
  igpu.flat_ccs = false;
  CHECK(m.initialize(igpu) == PtStatus::Ok);
  CHECK(xe2_walk(arena, m.vm_root(), kMigrateIdentityBase).kind == Xe2Walk::Null);
  CHECK(xe2_walk(arena, m.vm_root(), kMigrateZeroBase).kind == Xe2Walk::Null);
  // Bad configurations.
  Xe2MigrateConfig bad = discrete_config();
  bad.graphics_version = 1274;
  CHECK(m.initialize(bad) == PtStatus::BadRange && !m.ready());
  bad = discrete_config();
  bad.local_memory_bytes += 100;
  CHECK(m.initialize(bad) == PtStatus::BadRange);
  bad = discrete_config();
  bad.discrete = false;
  CHECK(m.initialize(bad) == PtStatus::BadRange);
  bad = discrete_config();
  bad.mocs = 16;
  CHECK(m.initialize(bad) == PtStatus::BadRange);
  bad = discrete_config();
  bad.local_memory_bytes = 256 * 1024 * kGiB;   // beyond the 48-bit space above 256 GiB
  CHECK(m.initialize(bad) == PtStatus::BadRange && arena.live_device_allocations() == 0);
  m.shutdown();
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
  // Memory running out at every allocation of initialize().
  for (uint32_t n = 0;; ++n) {
    arena.fail_after(n);
    const PtStatus s = m.initialize(discrete_config());
    arena.clear_failures();
    if (s == PtStatus::Ok) {
      CHECK(n > 50);
      break;
    }
    CHECK(s == PtStatus::OutOfMemory && !m.ready() && arena.live_device_allocations() == 0);
  }
  m.shutdown();
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

void test_copy() {
  DmaArena arena;
  IntelXe2Migrate m(arena);
  CHECK(m.initialize(discrete_config()) == PtStatus::Ok);
  // Local to system, a whole 8 MiB chunk: 2048 window entries in stores of at most 0x1FE qwords, then one page-mode MEM_COPY.
  const std::vector<uint64_t> pages = fake_pages(0x7000000000ull, 2048);
  {
    Batches b;
    CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_local(0x10000), Xe2MigrateMemory::in_system(ArrayView<const uint64_t>(pages.data(), pages.size())),
                       8 * kMiB) == MigrateStatus::Ok);
    const BatchRun r = run_update(arena, m.vm_root(), b.update_written());
    CHECK(r.ok && r.stores == 5 && r.largest == 0x1FE);
    for (uint32_t p = 0; p < 2048; ++p) {
      const Xe2Walk w = xe2_walk(arena, m.vm_root(), migrate_window_base(MigrateWindow::Destination) + p * 4096ull + 0x10);
      CHECK(w.kind == Xe2Walk::Page && w.level == 0 && w.physical == pages[p] + 0x10 && pte_pat_index(w.entry, 0) == 1 &&
            (w.entry & (pte::kDevice | pte::kWritable)) == pte::kWritable);
    }
    const uint64_t src = kMigrateIdentityBase + 0x10000, dst = migrate_window_base(MigrateWindow::Destination);
    const std::vector<uint32_t> expect = {0x56800000u | (1u << 19) | 8, 8 * kMiB / 256 - 1, 0, 0, 0, lo(src), hi(src), lo(dst), hi(dst),
                                          (kMocs << 28) | (kMocs << 3), 0x05000000};
    CHECK(b.copy_written() == expect);
  }
  // System to system, unaligned length: both windows written, a linear byte copy.
  {
    const std::vector<uint64_t> a = fake_pages(0x100000000ull, 2), c = fake_pages(0x200000000ull, 2);
    Batches b;
    CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_system(ArrayView<const uint64_t>(a.data(), 2)),
                       Xe2MigrateMemory::in_system(ArrayView<const uint64_t>(c.data(), 2)), 4096 + 100) == MigrateStatus::Ok);
    const BatchRun r = run_update(arena, m.vm_root(), b.update_written());
    CHECK(r.ok && r.stores == 2);
    CHECK(xe2_walk(arena, m.vm_root(), migrate_window_base(MigrateWindow::Source) + 4096).physical == a[1]);
    CHECK(xe2_walk(arena, m.vm_root(), migrate_window_base(MigrateWindow::Destination) + 4096).physical == c[1]);
    const uint64_t src = migrate_window_base(MigrateWindow::Source), dst = migrate_window_base(MigrateWindow::Destination);
    const std::vector<uint32_t> expect = {0x56800000u | 8, 4096 + 100 - 1, 0, 0, 0, lo(src), hi(src), lo(dst), hi(dst),
                                          (kMocs << 28) | (kMocs << 3), 0x05000000};
    CHECK(b.copy_written() == expect);
  }
  // Local to local: no window entries at all.
  {
    Batches b;
    CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_local(0), Xe2MigrateMemory::in_local(kGiB), 64 * kKiB) == MigrateStatus::Ok);
    CHECK(b.update_written() == std::vector<uint32_t>{0x05000000});
    CHECK(b.copy_written().size() == 11 && b.copy_written()[7] == lo(kMigrateIdentityBase + kGiB));
  }
  // CCS save: a 4 MiB chunk local -> system, the CCS (8 KiB, two pages) to the CCS window: indirect source, direct destination.
  const std::vector<uint64_t> ccs = fake_pages(0x300000000ull, 2);
  const std::vector<uint64_t> four = fake_pages(0x400000000ull, 1024);
  {
    Batches b;
    CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_local(2 * kMiB), Xe2MigrateMemory::in_system(ArrayView<const uint64_t>(four.data(), 1024)),
                       4 * kMiB, MigrateCcs::Save, ArrayView<const uint64_t>(ccs.data(), 2)) == MigrateStatus::Ok);
    const BatchRun r = run_update(arena, m.vm_root(), b.update_written());
    CHECK(r.ok && r.stores == 3 + 1);
    CHECK(xe2_walk(arena, m.vm_root(), migrate_window_base(MigrateWindow::Ccs) + 4096 + 5).physical == ccs[1] + 5);
    const std::vector<uint32_t> out = b.copy_written();
    const uint64_t src = kMigrateIdentityBase + 2 * kMiB, data = migrate_window_base(MigrateWindow::Ccs);
    CHECK(out.size() == 10 + 5 + 1);
    const std::vector<uint32_t> blt(out.begin() + 10, out.begin() + 15);
    CHECK(blt == (std::vector<uint32_t>{0x52000003u | (1u << 20) | (1023u << 9), lo(src), hi(src) | (kMocs << 28), lo(data),
                                        hi(data) | (kMocs << 28)}));
  }
  // CCS restore: system -> local, direct source, indirect destination.
  {
    Batches b;
    CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_system(ArrayView<const uint64_t>(four.data(), 1)), Xe2MigrateMemory::in_local(0x3000), 4096,
                       MigrateCcs::Restore, ArrayView<const uint64_t>(ccs.data(), 1)) == MigrateStatus::Ok);
    const std::vector<uint32_t> out = b.copy_written();
    const uint64_t dst = kMigrateIdentityBase + 0x3000, data = migrate_window_base(MigrateWindow::Ccs);
    CHECK(out.size() == 16 && out[10] == (0x52000003u | (1u << 21)) && out[11] == lo(data) && out[13] == lo(dst));
  }
  // Refusals.
  Batches b;
  const ArrayView<const uint64_t> p1(pages.data(), 1);
  CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_local(0), Xe2MigrateMemory::in_local(4096), 0) == MigrateStatus::BadArgument);
  CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_local(0), Xe2MigrateMemory::in_local(16 * kMiB), 8 * kMiB + 4096) == MigrateStatus::BadArgument);
  CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_local(0), Xe2MigrateMemory::in_local(16 * kMiB), 8 * kMiB, MigrateCcs::Save,
                     ArrayView<const uint64_t>(ccs.data(), 2)) == MigrateStatus::BadArgument);   // 4 MiB with CCS
  CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_local(0), Xe2MigrateMemory::in_system(p1), 4096, MigrateCcs::Save, {}) ==
        MigrateStatus::BadArgument);   // CCS pages missing
  CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_local(0), Xe2MigrateMemory::in_system(p1), 4000, MigrateCcs::Save, p1) ==
        MigrateStatus::BadArgument);   // CCS with a partial page
  CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_local(0), Xe2MigrateMemory::in_system(p1), 4096, MigrateCcs::None, p1) ==
        MigrateStatus::BadArgument);   // CCS pages without a CCS operation
  CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_local(0), Xe2MigrateMemory::in_system(p1), 8192) == MigrateStatus::BadArgument);
  const uint64_t odd[1] = {0x1000800};
  CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_local(0), Xe2MigrateMemory::in_system(ArrayView<const uint64_t>(odd)), 4096) ==
        MigrateStatus::BadArgument);
  const uint64_t huge[1] = {1ull << 52};
  CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_local(0), Xe2MigrateMemory::in_system(ArrayView<const uint64_t>(huge)), 4096) ==
        MigrateStatus::BadArgument);
  CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_local(3 * kGiB + 6 * kMiB - 4096), Xe2MigrateMemory::in_local(0), 8192) ==
        MigrateStatus::OutOfRange);
  CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_local(~0ull - 100), Xe2MigrateMemory::in_local(0), 4096) == MigrateStatus::OutOfRange);
  CHECK(b.u.size() == 0 && b.c.size() == 0);   // nothing written by a refusal

  // Integrated without flat CCS: local memory and CCS are refused.
  Xe2MigrateConfig igpu = discrete_config();
  igpu.discrete = false;
  igpu.local_memory_bytes = 0;
  igpu.flat_ccs = false;
  CHECK(m.initialize(igpu) == PtStatus::Ok);
  CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_local(0), Xe2MigrateMemory::in_system(p1), 4096) == MigrateStatus::OutOfRange);
  CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_system(p1), Xe2MigrateMemory::in_system(p1), 4096, MigrateCcs::Save, p1) ==
        MigrateStatus::NoFlatCcs);
  CHECK(m.build_clear(b.u, b.c, Xe2MigrateMemory::in_system(p1), 4096, true) == MigrateStatus::NoFlatCcs);
  m.shutdown();
  CHECK(m.build_copy(b.u, b.c, Xe2MigrateMemory::in_system(p1), Xe2MigrateMemory::in_system(p1), 4096) == MigrateStatus::NotReady);
  CHECK(m.build_clear(b.u, b.c, Xe2MigrateMemory::in_system(p1), 4096, false) == MigrateStatus::NotReady);
}

void test_clear() {
  DmaArena arena;
  IntelXe2Migrate m(arena);
  CHECK(m.initialize(discrete_config()) == PtStatus::Ok);
  // Local memory, 8 MiB: one MEM_SET in matrix mode, rows of 4 KiB (9.8: DW0 0x56C00000 | bit 17 | 5).
  {
    Batches b;
    CHECK(m.build_clear(b.u, b.c, Xe2MigrateMemory::in_local(4 * kMiB), 8 * kMiB, false) == MigrateStatus::Ok);
    CHECK(b.update_written() == std::vector<uint32_t>{0x05000000});
    const uint64_t dst = kMigrateIdentityBase + 4 * kMiB;
    CHECK(b.copy_written() == (std::vector<uint32_t>{0x56C00000u | (1u << 17) | 5, 4095, 2047, 4095, lo(dst), hi(dst), kMocs << 3, 0x05000000}));
  }
  // With the CCS: a 4 MiB chunk, then a CCS copy from the zeroed direct source to the indirect destination.
  {
    Batches b;
    CHECK(m.build_clear(b.u, b.c, Xe2MigrateMemory::in_local(0), 4 * kMiB, true) == MigrateStatus::Ok);
    const std::vector<uint32_t> out = b.copy_written();
    CHECK(out.size() == 7 + 5 + 1);
    CHECK(out[7] == (0x52000003u | (1u << 21) | (1023u << 9)) && out[8] == lo(kMigrateZeroBase) &&
          out[9] == (hi(kMigrateZeroBase) | (kMocs << 28)) && out[10] == lo(kMigrateIdentityBase) && out[12] == 0x05000000);
    CHECK(m.build_clear(b.u, b.c, Xe2MigrateMemory::in_local(0), 8 * kMiB, true) == MigrateStatus::BadArgument);
    CHECK(m.build_clear(b.u, b.c, Xe2MigrateMemory::in_local(0), 100, true) == MigrateStatus::BadArgument);
  }
  // System memory, a partial page: the destination window is written, one row of 100 bytes.
  {
    const std::vector<uint64_t> pages = fake_pages(0x500000000ull, 1);
    Batches b;
    CHECK(m.build_clear(b.u, b.c, Xe2MigrateMemory::in_system(ArrayView<const uint64_t>(pages.data(), 1)), 100, false) == MigrateStatus::Ok);
    CHECK(run_update(arena, m.vm_root(), b.update_written()).ok);
    CHECK(xe2_walk(arena, m.vm_root(), migrate_window_base(MigrateWindow::Destination) + 50).physical == pages[0] + 50);
    const uint64_t dst = migrate_window_base(MigrateWindow::Destination);
    CHECK(b.copy_written() == (std::vector<uint32_t>{0x56C00000u | (1u << 17) | 5, 99, 0, 99, lo(dst), hi(dst), kMocs << 3, 0x05000000}));
  }
  // Every batch size too small: NoSpace, and the writers report the failure.
  const std::vector<uint64_t> pages = fake_pages(0x600000000ull, 600);
  const Xe2MigrateMemory dst = Xe2MigrateMemory::in_system(ArrayView<const uint64_t>(pages.data(), pages.size()));
  uint32_t update_needed = 0, copy_needed = 0;
  {
    Batches b;
    CHECK(m.build_clear(b.u, b.c, dst, 600 * 4096, true) == MigrateStatus::Ok);
    update_needed = b.u.size();
    copy_needed = b.c.size();
    CHECK(update_needed == 3 + 2 * 0x1FE + 3 + 2 * (600 - 0x1FE) + 1 && copy_needed == 13);
  }
  for (uint32_t n = 0; n < update_needed; ++n) {
    std::vector<uint32_t> u(n + 1), c(64);
    Xe2CommandWriter uw(ArrayView<uint32_t>(u.data(), n)), cw(ArrayView<uint32_t>(c.data(), c.size()));
    CHECK(m.build_clear(uw, cw, dst, 600 * 4096, true) == MigrateStatus::NoSpace && uw.size() <= n);
  }
  for (uint32_t n = 0; n < copy_needed; ++n) {
    std::vector<uint32_t> u(2048), c(n + 1);
    Xe2CommandWriter uw(ArrayView<uint32_t>(u.data(), u.size())), cw(ArrayView<uint32_t>(c.data(), n));
    CHECK(m.build_clear(uw, cw, dst, 600 * 4096, true) == MigrateStatus::NoSpace && cw.size() <= n);
  }
}

}  // namespace

int main() {
  test_rules();
  test_reserved_tables();
  test_vm();
  test_copy();
  test_clear();
  if (g_failed != 0) {
    printf("IntelXe2MigrateTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2MigrateTest: all checks passed\n");
  return 0;
}

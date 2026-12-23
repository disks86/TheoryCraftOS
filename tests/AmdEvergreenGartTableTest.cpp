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

// The GART table and the VM page-table memory of docs/Hardware/AMD/EvergreenNorthernIslands.md 9.3 and 9.4: the entry format through
// RadeonKmsCore's AmdRadeonGart (init to the dummy page, bind, unbind, restore, the flush per change and its failure count), refused
// writes, the VRAM pool (alignment, exhaustion, release, CPU views, several threads at once), and a Cayman VM mapping whose update IB
// runs on the DMA model: the page directory and the page-table entries end up in "VRAM" equal to the GART's entries.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdEvergreenSubmitBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenGartTable.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSubmit.hpp"

using namespace hardware::amd_evergreen;
using hardware::amd_radeon::RingIndex;
namespace amd_radeon = hardware::amd_radeon;
using drivertest::DmaArena;
using drivertest::FakeAmdEvergreenGpu;
using drivertest::FakeAmdEvergreenSubmitBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kCypress = 0x6898, kCayman = 0x6718;

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

void respond(FakeAmdEvergreenGpu& gpu, uint32_t type) {
  gpu.mmio.define(0x1470).on_write([&gpu, type](uint64_t v) { gpu.mmio.poke(0x1470, (v & 0xF) | (type << 4)); });
}

void test_encode() {
  FakeAmdEvergreenGpu gpu(chip(kCypress));
  AmdEvergreenGart gart(gpu.hw);
  alignas(8) uint8_t storage[64] = {};
  AmdEvergreenGartTable table(gart, ByteView(storage, sizeof(storage)), 0x3F000000);
  using namespace amd_radeon::gart_flag;
  // 9.3: bits 39:12 address, 1 system always, 0 valid, 2 snooped, 5 readable, 6 writeable.
  CHECK(table.encode(0x12'3456'7000ull, kValid | kReadable | kWritable | kSnooped) == (0x12'3456'7000ull | 0x67));
  CHECK(table.encode(0x12'3456'7000ull, 0) == (0x12'3456'7000ull | 0x2));
  CHECK(table.encode(0x12'3456'7FFFull, kValid) == (0x12'3456'7000ull | 0x3));        // the offset bits are dropped
  CHECK(table.encode(0xFF12'3456'7000ull, kValid) == (0x12'3456'7000ull | 0x3));      // bits above 39 do not fit the entry
  CHECK(table.encode(0x1000, kValid | kReadable) == (0x1000 | 0x23));
  CHECK(table.encode(0x1000, kValid | kWritable) == (0x1000 | 0x43));
  CHECK(table.valid() && table.entry_count() == 8 && table.gart_table_address() == 0x3F000000);
  table.write_entry(3, 0x1122334455667788ull);
  CHECK(table.entry(3) == 0x1122334455667788ull && storage[24] == 0x88 && storage[31] == 0x11);   // little-endian (6.5)
  CHECK(table.gart_entry(3 * 4096 + 123) == 0x1122334455667788ull);
  // Outside the table: refused and counted, nothing written.
  table.write_entry(8, 1);
  CHECK(table.refused_writes() == 1 && table.entry(8) == 0);
  // A table view that is not 8-byte aligned is empty: every write is refused.
  AmdEvergreenGartTable odd(gart, ByteView(storage + 1, 16), 0);
  CHECK(!odd.valid() && odd.entry_count() == 0);
  odd.write_entry(0, 5);
  CHECK(odd.refused_writes() == 1);
}

void test_common_gart(uint16_t device) {
  FakeAmdEvergreenGpu gpu(chip(device));
  respond(gpu, 1);
  AmdEvergreenGart gart(gpu.hw);
  DmaArena arena(4ull << 20);
  constexpr uint64_t kGtt = 256 * 4096;
  std::vector<uint64_t> vram(gart_table_bytes(kGtt) / 8, 0xDEADDEADDEADDEADull);
  CHECK(gart_table_bytes(kGtt) == 2048);
  AmdEvergreenGartTable table(gart, ByteView(reinterpret_cast<uint8_t*>(vram.data()), vram.size() * 8), 0x10000000);
  amd_radeon::AmdRadeonGart common(arena, table);
  const uint64_t dummy = 0x7654'3000;
  CHECK(common.init(kGtt, dummy) == amd_radeon::GartStatus::Ok && common.entry_count() == 256);
  GartConfig config;
  config.gtt_start = 0x20000000;
  config.gtt_end = config.gtt_start + kGtt - 1;
  config.table_address = 0x10000000;
  config.dummy_page = 0x100000;
  config.max_pfn = 1u << 18;
  CHECK(gart.enable(config));
  common.restore();   // the table is written from the shadow: every entry the dummy page
  const uint64_t dummy_entry = dummy | 0x63;   // valid, system, readable, writeable; not snooped
  for (uint32_t i = 0; i < 256; ++i) CHECK(table.entry(i) == dummy_entry);
  const size_t flushes_before = gpu.mmio.writes_to(0x5480).size();
  // Bind three CPU pages of 8 KiB at GTT offset 16 KiB: two entries each.
  const uint64_t pages[3] = {0x1'0000'0000ull, 0x1'0001'0000ull, 0x2000};
  using namespace amd_radeon::gart_flag;
  CHECK(common.bind(4 * 4096, ArrayView<const uint64_t>(pages, 3), 8192, kValid | kReadable | kWritable | kSnooped) ==
        amd_radeon::GartStatus::Ok);
  CHECK(table.entry(3) == dummy_entry && table.entry(10) == dummy_entry);
  CHECK(table.entry(4) == (0x1'0000'0000ull | 0x67) && table.entry(5) == (0x1'0000'1000ull | 0x67));
  CHECK(table.entry(6) == (0x1'0001'0000ull | 0x67) && table.entry(9) == (0x3000 | 0x67));
  CHECK(gpu.mmio.writes_to(0x5480).size() == flushes_before + 1);   // one HDP flush and TLB flush for the bind
  if (gpu.chip.cayman_path()) CHECK(gpu.mmio.writes_to(0x1478).back() == 1);
  else CHECK(gpu.mmio.writes_to(0x1470).back() == 1);
  CHECK(table.flush_failures() == 0);
  // Out of range: nothing changes.
  CHECK(common.bind(255 * 4096, ArrayView<const uint64_t>(pages, 1), 8192, kValid) == amd_radeon::GartStatus::OutOfRange);
  CHECK(table.entry(255) == dummy_entry);
  // Unbind points the entries at the dummy page again.
  CHECK(common.unbind(4 * 4096, 3, 8192) == amd_radeon::GartStatus::Ok);
  for (uint32_t i = 0; i < 256; ++i) CHECK(table.entry(i) == dummy_entry);
  // Resume: VRAM lost its contents, the shadow writes them back.
  CHECK(common.bind(0, ArrayView<const uint64_t>(pages, 1), 4096, kValid | kReadable) == amd_radeon::GartStatus::Ok);
  for (uint64_t& e : vram) e = 0;
  common.restore();
  CHECK(table.entry(0) == (0x1'0000'0000ull | 0x23) && table.entry(1) == dummy_entry && table.entry(255) == dummy_entry);
  CHECK(table.refused_writes() == 0);
}

void test_flush_failure() {
  FakeAmdEvergreenGpu gpu(chip(kCypress));
  respond(gpu, 2);   // 9.3: response 2 means the flush failed
  AmdEvergreenGart gart(gpu.hw);
  std::vector<uint64_t> vram(64, 0);
  AmdEvergreenGartTable table(gart, ByteView(reinterpret_cast<uint8_t*>(vram.data()), vram.size() * 8), 0x10000000);
  table.flush_tlb();
  CHECK(table.flush_failures() == 1);
  // No response at all: the poll runs out, also counted.
  FakeAmdEvergreenGpu silent(chip(kCypress));
  AmdEvergreenGart silent_gart(silent.hw);
  AmdEvergreenGartTable silent_table(silent_gart, ByteView(reinterpret_cast<uint8_t*>(vram.data()), vram.size() * 8), 0x10000000);
  silent_table.flush_tlb();
  CHECK(silent_table.flush_failures() == 1);
}

void test_pool() {
  std::vector<uint8_t> vram(1u << 20, 0);
  AmdEvergreenVramPool pool;
  CHECK(!pool.ready() && !pool.allocate(4096, 4096));
  CHECK(!pool.init(ByteView(), 0));
  CHECK(!pool.init(ByteView(vram.data(), vram.size()), ~uint64_t{0} - 100));   // the MC range would wrap
  CHECK(pool.init(ByteView(vram.data(), vram.size()), 0x0F00'0000));
  const Optional<uint64_t> a = pool.allocate(100, 1);   // rounded to one page, page aligned
  CHECK(a && *a == 0x0F00'0000 && pool.bytes_used() == 4096);
  const Optional<uint64_t> b = pool.allocate(4096, 32768);
  CHECK(b && (*b & 32767) == 0 && *b > *a);
  CHECK(!pool.allocate(0, 4096) && !pool.allocate(4096, 3000));
  CHECK(!pool.allocate(2u << 20, 4096));   // larger than the window
  ByteView view;
  CHECK(pool.cpu_view(*b, 4096, &view) && view.data() == vram.data() + (*b - 0x0F00'0000) && view.size() == 4096);
  CHECK(!pool.cpu_view(0x0EFF'F000, 4096, &view) && !pool.cpu_view(0x0F00'0000 + (1u << 20) - 4095, 4096, &view));
  CHECK(pool.release(*a) && !pool.release(*a) && !pool.release(0x1234));
  CHECK(pool.bytes_used() == 4096);
  // IAmdRadeonVmTables.
  uint64_t table = 0;
  CHECK(pool.allocate_table(32768, 32768, &table) && (table & 32767) == 0);
  pool.free_table(table);
  CHECK(pool.bytes_used() == 4096);
  // Exhaustion and recovery.
  std::vector<uint64_t> taken;
  for (;;) {
    const Optional<uint64_t> p = pool.allocate(64u << 10, 4096);
    if (!p) break;
    taken.push_back(*p);
  }
  CHECK(!taken.empty() && pool.bytes_used() <= vram.size());
  for (const uint64_t p : taken) CHECK(pool.release(p));
  CHECK(pool.release(*b) && pool.bytes_used() == 0);
  // Several threads allocate and release at once.
  std::vector<std::thread> threads;
  std::atomic<int> failures{0};
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&pool, &failures] {
      for (int i = 0; i < 500; ++i) {
        const Optional<uint64_t> p = pool.allocate(4096 * (1 + i % 3), 4096);
        if (!p || !pool.release(*p)) failures.fetch_add(1);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(failures.load() == 0 && pool.bytes_used() == 0);
}

// 9.4 end to end on Cayman: GART table and page tables in "VRAM" seen by the DMA model, the VM update IB on DMA0.
void test_vm_update_on_dma() {
  FakeAmdEvergreenSubmitBoard b(chip(kCayman));
  respond(b.gpu, 1);
  constexpr uint64_t kVramMc = 0x0010'0000, kVramBytes = 1u << 20;
  std::vector<uint32_t> vram(kVramBytes / 4, 0xA5A5A5A5u);
  b.memory.map(kVramMc, vram.data(), kVramBytes);
  AmdEvergreenVramPool pool;
  CHECK(pool.init(ByteView(reinterpret_cast<uint8_t*>(vram.data()), kVramBytes), kVramMc));

  // The GART: 1 MiB of GTT (256 entries, 2 KiB of table) in the pool.
  constexpr uint64_t kGtt = 1u << 20;
  const Optional<uint64_t> table_mc = pool.allocate(gart_table_bytes(kGtt), 4096);
  CHECK(table_mc.has_value());
  ByteView table_view;
  CHECK(pool.cpu_view(*table_mc, gart_table_bytes(kGtt), &table_view));
  AmdEvergreenGart gart(b.gpu.hw);
  AmdEvergreenGartTable table(gart, table_view, *table_mc);
  DmaArena arena(8ull << 20);
  amd_radeon::AmdRadeonGart common(arena, table);
  CHECK(common.init(kGtt, 0x9000) == amd_radeon::GartStatus::Ok);
  common.restore();
  const uint64_t pages[4] = {0x1'2340'0000ull, 0x1'2340'1000ull, 0x1'2340'5000ull, 0x8000};
  using namespace amd_radeon::gart_flag;
  CHECK(common.bind(8 * 4096, ArrayView<const uint64_t>(pages, 4), 4096, kValid | kReadable | kWritable | kSnooped) ==
        amd_radeon::GartStatus::Ok);

  // DMA0 with the scheduler.
  DmaRingSetup setup;
  setup.engine = 0;
  setup.ring_address = b.gpu_address(FakeAmdEvergreenSubmitBoard::kDma0Ring);
  setup.ring_bytes = FakeAmdEvergreenSubmitBoard::kDmaRingBytes;
  setup.writeback_address = b.gpu_address(FakeAmdEvergreenSubmitBoard::kWb);
  CHECK(dma_resume(b.gpu.hw, setup));
  AmdEvergreenDmaRing pointers(b.gpu.mmio, 0, b.writeback());
  amd_radeon::AmdRadeonRing ring(pointers);
  CHECK(ring.init(b.view(FakeAmdEvergreenSubmitBoard::kDma0Ring, FakeAmdEvergreenSubmitBoard::kDmaRingBytes), AmdEvergreenDmaRing::kNopWord,
                  AmdEvergreenDmaRing::kAlignWords));
  amd_radeon::AmdRadeonIbPool ib_pool(arena);
  CHECK(ib_pool.init(b.view(FakeAmdEvergreenSubmitBoard::kPool, amd_radeon::ib_pool::kBytes),
                     b.gpu_address(FakeAmdEvergreenSubmitBoard::kPool)));
  RingPacketConfig config;
  config.writeback_address = b.gpu_address(FakeAmdEvergreenSubmitBoard::kWb);
  AmdEvergreenRingPackets packets(b.gpu.chip, config);
  amd_radeon::AmdRadeonScheduler scheduler(b.gpu.chip.radeon(), packets, ib_pool, nullptr);
  AmdEvergreenFenceSource source(ring, pointers, b.gpu.time, b.writeback(), RingIndex::Dma0);
  amd_radeon::AmdRadeonFenceRing fences(source);
  b.dma0.on_trap = [&fences] { (void)fences.process(); };

  amd_radeon::AmdRadeonVm vm(arena, b.gpu.chip.radeon(), pool);
  CHECK(vm.init(amd_radeon::vm_geometry(1, 9), 0) == amd_radeon::VmStatus::Ok);
  amd_radeon::AmdRadeonVmUpdate update(arena);
  amd_radeon::VmPlacement placement;
  placement.domain = amd_radeon::VmDomain::Gtt;
  placement.offset = 8 * 4096;
  const uint64_t va = amd_radeon::vm::kReservedBytes;
  CHECK(vm.map(va, 4 * 4096, placement, amd_radeon::vm::kPageReadable | amd_radeon::vm::kPageWritable, false, &table, update) ==
        amd_radeon::VmStatus::Ok);
  CHECK(!update.ops().empty());
  amd_radeon::RingFence fence;
  // Before the ring is attached the update cannot go anywhere.
  CHECK(submit_vm_update(scheduler, ib_pool, RingIndex::Dma0, update, &fence) == VmUpdateStatus::NotReady);
  CHECK(submit_vm_update(scheduler, ib_pool, RingIndex::Gfx, update, &fence) == VmUpdateStatus::Refused);
  scheduler.attach(RingIndex::Dma0, ring, fences);
  CHECK(submit_vm_update(scheduler, ib_pool, RingIndex::Dma0, update, &fence) == VmUpdateStatus::Ok);
  CHECK(scheduler.wait(fence, 1'000'000) == amd_radeon::ScheduleStatus::Ok);
  CHECK(b.dma0.unknown() == 0 && b.dma0.bad_addresses() == 0 && b.dma0.ibs() == 1 && packets.refused() == 0);

  // What the GPU wrote: the directory entry of the table for va, and the four PTEs equal to the GART entries 8..11.
  auto vram64 = [&](uint64_t mc) {
    const uint64_t i = (mc - kVramMc) / 4;
    return uint64_t{vram[i]} | (uint64_t{vram[i + 1]} << 32);
  };
  const uint64_t pfn = va / 4096;
  const uint64_t pde_index = pfn >> vm.geometry().block_size;
  const uint64_t table_address = vm.table_address(pde_index);
  CHECK(table_address != 0);
  CHECK(vram64(vm.directory_address() + pde_index * 8) == amd_radeon::vm_directory_entry(table_address));
  const uint64_t first = table_address + (pfn & (vm.geometry().table_entries - 1)) * 8;
  for (uint32_t i = 0; i < 4; ++i) CHECK(vram64(first + 8 * i) == table.entry(8 + i));
  CHECK(vram64(first + 8 * 4) == 0);   // the rest of the new table was cleared
  CHECK(vram64(table_address + (vm.geometry().table_entries - 1) * 8) == 0);

  // An empty update submits nothing.
  update.clear();
  CHECK(submit_vm_update(scheduler, ib_pool, RingIndex::Dma0, update, &fence) == VmUpdateStatus::Empty);
  CHECK(b.dma0.ibs() == 1);
  // Unmap writes invalid entries.
  CHECK(vm.unmap(va, 4 * 4096, update) == amd_radeon::VmStatus::Ok);
  CHECK(submit_vm_update(scheduler, ib_pool, RingIndex::Dma0, update, &fence) == VmUpdateStatus::Ok);
  CHECK(scheduler.wait(fence, 1'000'000) == amd_radeon::ScheduleStatus::Ok);
  for (uint32_t i = 0; i < 4; ++i) CHECK((vram64(first + 8 * i) & 1) == 0);
  scheduler.detach(RingIndex::Dma0);
  vm.shutdown();
  CHECK(pool.bytes_used() == 4096);   // only the GART table is left
  CHECK(ib_pool.reclaim(scheduler) <= 2);
}

}  // namespace

int main() {
  test_encode();
  test_common_gart(kCypress);
  test_common_gart(kCayman);
  test_common_gart(0x9640);   // Sumo (an IGP: the FUS L1 TLB copies)
  test_flush_failure();
  test_pool();
  test_vm_update_on_dma();
  if (g_failed != 0) {
    printf("AmdEvergreenGartTableTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenGartTableTest: all passed\n");
  return 0;
}

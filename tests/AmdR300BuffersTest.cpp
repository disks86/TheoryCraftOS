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

// Buffer placement of R300-R500 (AMD/R300/AmdR300Buffers) against docs/Hardware/AMD/R300.md 7.1 step 9 and 9.6: the GART table in
// video memory (PCIE, RS600) or DMA memory (PCI, chipset), the dummy page, video-memory buffers with and without a CPU view, GTT
// buffers bound page by page through RadeonKmsCore's AmdRadeonGart, AGP refused, allocation failure at every index, and threads.
#include <stdint.h>
#include <stdio.h>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Buffers.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;
namespace ar = hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kMiBytes = 1024 * 1024;

AmdR300Chip make(uint16_t id, BusFacts bus) {
  AmdR300Chip chip;
  if (!AmdR300Chip::identify(id, bus, &chip)) CHECK(false);
  return chip;
}
BusFacts pcie() {
  BusFacts b;
  b.pcie_capability = true;
  return b;
}

// The family half of a GART, recording each entry (the encoding is the address with the flags in the low bits).
struct FakeGartHardware final : ar::IAmdRadeonGartHardware {
  explicit FakeGartHardware(uint32_t entries) : table(entries, 0) {}
  uint64_t encode(uint64_t address, uint32_t flags) override { return address | flags; }
  void write_entry(uint32_t index, uint64_t entry) override {
    std::lock_guard<std::mutex> g(lock);
    if (index < table.size()) table[index] = entry; else ++outside;
  }
  void flush_tlb() override { std::lock_guard<std::mutex> g(lock); ++flushes; }
  uint64_t at(uint32_t i) { std::lock_guard<std::mutex> g(lock); return table[i]; }
  std::mutex lock;
  std::vector<uint64_t> table;
  uint32_t outside = 0, flushes = 0;
};

AddressLayout layout(uint64_t vram, uint64_t gtt) {
  AddressLayout l;
  l.vram_start = 0xC0000000, l.vram_end = 0xC0000000 + vram - 1, l.real_size = vram, l.mc_size = vram;
  l.gtt_start = 0xA0000000, l.gtt_end = 0xA0000000 + gtt - 1, l.gtt_size = gtt;
  return l;
}

void test_pcie_table_in_vram() {
  DmaArena arena;
  const AmdR300Chip chip = make(0x5B60, pcie());   // RV380 PCIE
  CHECK(chip.gart_kind() == GartKind::Pcie);
  std::vector<uint8_t> aperture(8 * kMiBytes, 0xAA);
  AmdR300Buffers buffers(arena, chip);
  GpuBuffer early;
  CHECK(buffers.create(Domain::Vram, 4096, 4096, &early) == BufferStatus::NotReady);
  CHECK(buffers.init_vram(layout(64 * kMiBytes, 32 * kMiBytes), ByteView(aperture.data(), aperture.size())) == BufferStatus::Ok);
  ByteView table;
  uint64_t table_address = 0;
  CHECK(buffers.init_gart_memory(&table, &table_address) == BufferStatus::Ok);
  CHECK(table_address == 0xC0000000 && table.data() == aperture.data() && table.size() == 32 * kMiBytes / 4096 * 4);
  CHECK(table[0] == 0 && table[table.size() - 1] == 0);   // cleared
  CHECK(buffers.dummy_page_bus() != 0 && buffers.dummy_page_bus() < 0x100000000ull && buffers.dummy_page_bus() % 4096 == 0);
  CHECK(arena.live_device_allocations() == 1);            // the dummy page only: the table is in video memory

  FakeGartHardware hardware(32 * kMiBytes / 4096);
  ar::AmdRadeonGart gart(arena, hardware);
  CHECK(gart.init(32 * kMiBytes, buffers.dummy_page_bus()) == ar::GartStatus::Ok);
  CHECK(buffers.init_gtt(gart) == BufferStatus::Ok);

  // Video memory: first fit after the table; a CPU view inside the aperture, none beyond it.
  GpuBuffer near, far;
  CHECK(buffers.create(Domain::Vram, 5000, 65536, &near) == BufferStatus::Ok);
  CHECK(near.offset == 65536 && near.gpu_address == 0xC0000000 + near.offset && near.bytes == 8192);
  CHECK(near.cpu.data() == aperture.data() + near.offset && near.cpu.size() == 8192);
  CHECK(buffers.create(Domain::Vram, 16 * kMiBytes, 4096, &far) == BufferStatus::Ok);
  CHECK(far.cpu.empty());
  CHECK(buffers.create(Domain::Vram, 4096, 4096, &near) == BufferStatus::BadRequest);   // already live
  GpuBuffer huge;
  CHECK(buffers.create(Domain::Vram, 64 * kMiBytes, 4096, &huge) == BufferStatus::NoSpace);
  CHECK(buffers.create(Domain::Vram, 4096, 3000, &huge) == BufferStatus::BadRequest);

  // GTT: each 4 KiB page bound to the buffer's own page.
  GpuBuffer ring;
  CHECK(buffers.create(Domain::Gtt, 1 * kMiBytes, 4096, &ring) == BufferStatus::Ok);
  CHECK(ring.gpu_address == 0xA0000000 && ring.cpu.size() == kMiBytes && arena.device_range_ok(ring.bus_address(), kMiBytes));
  for (uint32_t i = 0; i < 256; ++i) CHECK(hardware.at(i) == ((ring.bus_address() + i * 4096) | AmdR300Buffers::kGartFlags));
  CHECK((hardware.at(256) & ~0xFFFull) == buffers.dummy_page_bus());
  GpuBuffer page;
  CHECK(buffers.create(Domain::Gtt, 1, 4096, &page) == BufferStatus::Ok && page.offset == kMiBytes && page.bytes == 4096);
  buffers.destroy(ring);
  CHECK(!ring.live());
  for (uint32_t i = 0; i < 256; ++i) CHECK((hardware.at(i) & ~0xFFFull) == buffers.dummy_page_bus());
  buffers.destroy(page);
  buffers.destroy(near);
  buffers.destroy(far);
  CHECK(buffers.vram_free_bytes() == 64 * kMiBytes - 32 * 1024);
  buffers.shutdown();
  CHECK(arena.live_device_allocations() == 0 && hardware.outside == 0);
}

void test_table_in_dma() {
  DmaArena arena;
  const AmdR300Chip chip = make(0x4E44, BusFacts{});   // R300 on PCI: PCI GART, 32-bit table address
  CHECK(chip.gart_kind() == GartKind::Pci);
  AmdR300Buffers buffers(arena, chip);
  CHECK(buffers.init_vram(layout(128 * kMiBytes, 64 * kMiBytes), ByteView()) == BufferStatus::Ok);
  ByteView table;
  uint64_t address = 0;
  CHECK(buffers.init_gart_memory(&table, &address) == BufferStatus::Ok);
  CHECK(address == reinterpret_cast<uint64_t>(table.data()) && address < 0x100000000ull && table.size() == 64 * kMiBytes / 4096 * 4);
  CHECK(arena.live_device_allocations() == 2);
  GpuBuffer vram;
  CHECK(buffers.create(Domain::Vram, 4096, 4096, &vram) == BufferStatus::Ok && vram.offset == 0 && vram.cpu.empty());   // no aperture mapped
  buffers.destroy(vram);
  buffers.shutdown();
  CHECK(arena.live_device_allocations() == 0);

  // The chipset GART of an RS690 takes its table from DMA memory too.
  const AmdR300Chip igp = make(0x791E, BusFacts{});
  AmdR300Buffers chipset(arena, igp);
  CHECK(chipset.init_vram(layout(64 * kMiBytes, 32 * kMiBytes), ByteView()) == BufferStatus::Ok);
  CHECK(chipset.init_gart_memory(&table, &address) == BufferStatus::Ok && table.size() == 32 * kMiBytes / 4096 * 4);
  chipset.shutdown();
  // A PCIE GART whose table would not be CPU-visible: refused, nothing kept.
  AmdR300Buffers hidden(arena, make(0x5B60, pcie()));
  CHECK(hidden.init_vram(layout(64 * kMiBytes, 32 * kMiBytes), ByteView()) == BufferStatus::Ok);
  CHECK(hidden.init_gart_memory(&table, &address) == BufferStatus::NoSpace);
  CHECK(hidden.vram_free_bytes() == 64 * kMiBytes);
  CHECK(arena.live_device_allocations() == 0);
  CHECK(hidden.init_vram(layout(0, 32 * kMiBytes), ByteView()) == BufferStatus::BadRequest);
}

void test_agp() {
  DmaArena arena;
  BusFacts bus;
  bus.agp_capability = true, bus.agp_requested = true;
  const AmdR300Chip chip = make(0x4E44, bus);
  CHECK(chip.gart_kind() == GartKind::Agp);
  AmdR300Buffers buffers(arena, chip);
  CHECK(buffers.init_vram(layout(64 * kMiBytes, 32 * kMiBytes), ByteView()) == BufferStatus::Ok);
  ByteView table;
  uint64_t address = 0;
  CHECK(buffers.init_gart_memory(&table, &address) == BufferStatus::NoGart);
  GpuBuffer b;
  CHECK(buffers.create(Domain::Gtt, 4096, 4096, &b) == BufferStatus::NoGart);
  CHECK(buffers.create(Domain::Vram, 4096, 4096, &b) == BufferStatus::Ok);
  buffers.destroy(b);
  CHECK(arena.live_device_allocations() == 0);
  CHECK(buffer_status_name(BufferStatus::NoGart)[0] != '?');
}

void test_allocation_failures() {
  for (uint32_t n = 0;; ++n) {
    DmaArena arena;
    const AmdR300Chip chip = make(0x5B60, pcie());
    std::vector<uint8_t> aperture(1 * kMiBytes, 0);
    AmdR300Buffers buffers(arena, chip);
    CHECK(buffers.init_vram(layout(64 * kMiBytes, 32 * kMiBytes), ByteView(aperture.data(), aperture.size())) == BufferStatus::Ok);
    FakeGartHardware hardware(32 * kMiBytes / 4096);
    ar::AmdRadeonGart gart(arena, hardware);
    const uint64_t device_before = arena.live_device_allocations(), heap_before = arena.live_heap_allocations();
    arena.fail_after(n);
    ByteView table;
    uint64_t address = 0;
    BufferStatus status = buffers.init_gart_memory(&table, &address);
    bool done = false;
    if (status == BufferStatus::Ok && gart.init(32 * kMiBytes, buffers.dummy_page_bus()) == ar::GartStatus::Ok &&
        buffers.init_gtt(gart) == BufferStatus::Ok) {
      GpuBuffer b;
      status = buffers.create(Domain::Gtt, 600 * 1024, 4096, &b);
      if (status == BufferStatus::Ok) {
        done = true;
        buffers.destroy(b);
      } else {
        CHECK(status == BufferStatus::OutOfMemory && !b.live());
        for (uint32_t i = 0; i < 200; ++i) CHECK((hardware.at(i) & ~0xFFFull) == buffers.dummy_page_bus());
      }
    } else {
      CHECK(status == BufferStatus::OutOfMemory || status == BufferStatus::Ok);
    }
    arena.clear_failures();
    buffers.shutdown();
    CHECK(arena.live_device_allocations() == device_before);
    (void)heap_before;
    if (done) break;
    if (n > 16) {
      CHECK(false);
      break;
    }
  }
}

void test_threads() {
  DmaArena arena(256 * kMiBytes);
  const AmdR300Chip chip = make(0x7140, pcie());
  std::vector<uint8_t> aperture(4 * kMiBytes, 0);
  AmdR300Buffers buffers(arena, chip);
  CHECK(buffers.init_vram(layout(256 * kMiBytes, 64 * kMiBytes), ByteView(aperture.data(), aperture.size())) == BufferStatus::Ok);
  ByteView table;
  uint64_t address = 0;
  CHECK(buffers.init_gart_memory(&table, &address) == BufferStatus::Ok);
  FakeGartHardware hardware(64 * kMiBytes / 4096);
  ar::AmdRadeonGart gart(arena, hardware);
  CHECK(gart.init(64 * kMiBytes, buffers.dummy_page_bus()) == ar::GartStatus::Ok);
  CHECK(buffers.init_gtt(gart) == BufferStatus::Ok);
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 200; ++i) {
        GpuBuffer b;
        const Domain domain = (i + t) % 2 == 0 ? Domain::Gtt : Domain::Vram;
        const BufferStatus status = buffers.create(domain, 4096 * (1 + (i % 7)), 4096, &b);
        CHECK(status == BufferStatus::Ok);
        if (domain == Domain::Gtt && status == BufferStatus::Ok) {
          CHECK((hardware.at(static_cast<uint32_t>(b.offset / 4096)) & ~0xFFFull) == b.bus_address());
        }
        buffers.destroy(b);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  for (uint32_t i = 0; i < 64; ++i) CHECK((hardware.at(i) & ~0xFFFull) == buffers.dummy_page_bus());
  buffers.shutdown();
  CHECK(arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_pcie_table_in_vram();
  test_table_in_dma();
  test_agp();
  test_allocation_failures();
  test_threads();
  if (g_failed != 0) {
    printf("AmdR300BuffersTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300BuffersTest: all passed\n");
  return 0;
}

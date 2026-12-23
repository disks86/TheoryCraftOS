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

// Ethos-U memory (EthosUMemory, docs/Hardware/Arm/EthosU.md 4, 9, 7.2 step 6): region buffers (alignment, rounding, the device's reach, allocation
// failure), the SRAM pool found through the `sram` phandle (every refusal), the SRAM window and its zeroing, and the zeroing after every reset of the
// core (C7), in order after the memory configuration.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeEthosUNpu.hpp"
#include "FakeEthosUSram.hpp"
#include "FakePlatformBus.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUCore.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUMemory.hpp"

using namespace hardware;
using namespace hardware::ethos_u;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// Device memory from the host heap: wherever the C library puts it (on a 64-bit host normally far above 4 GiB and above 2^40).
class HighAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return allocate_aligned(size, 64); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    void* p = aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
    if (p) ++live;
    return p;
  }
  void deallocate(void* pointer) override {
    if (pointer) --live;
    free(pointer);
  }
  int live = 0;
};

void test_region_buffers() {
  DmaArena arena;
  for (Product product : {Product::U55, Product::U65, Product::U85}) {
    driver::DmaBuffer buffer;
    CHECK(allocate_region_buffer(arena, product, 100, buffer) == MemoryError::None);
    CHECK(buffer.size() == 4096 && buffer.bus() % 4096 == 0 && device_reaches(product, buffer.bus(), buffer.size()));
    bool zero = true;
    for (uint8_t b : buffer.view()) zero &= b == 0;
    CHECK(zero);
    CHECK(arena.device_range_ok(buffer.bus(), buffer.size()));
  }
  driver::DmaBuffer empty;
  CHECK(allocate_region_buffer(arena, Product::U65, 0, empty) == MemoryError::Empty && !empty.valid());
  CHECK(allocate_region_buffer(arena, Product::U55, uint64_t{1} << 32, empty) == MemoryError::Unreachable);
  // Allocation failure: nothing kept.
  const uint64_t before = arena.live_device_allocations();
  arena.fail_after(0);
  CHECK(allocate_region_buffer(arena, Product::U65, 4096, empty) == MemoryError::OutOfMemory && !empty.valid());
  arena.clear_failures();
  CHECK(arena.live_device_allocations() == before);
  // A block beyond the device's reach is given back (U55: 32 bits; U65: 40 bits).
  HighAllocator high;
  for (Product product : {Product::U55, Product::U65}) {
    driver::DmaBuffer buffer;
    const MemoryError error = allocate_region_buffer(high, product, 4096, buffer);
    if (error == MemoryError::None) {
      CHECK(device_reaches(product, buffer.bus(), buffer.size()));
    } else {
      CHECK(error == MemoryError::Unreachable && !buffer.valid() && high.live == 0);
    }
  }
  CHECK(device_address_limit(Product::U55) == (uint64_t{1} << 32) && device_address_limit(Product::U85) == (uint64_t{1} << 40));
  CHECK(device_reaches(Product::U55, 0xFFFFF000, 0x1000) && !device_reaches(Product::U55, 0xFFFFF000, 0x1001) && !device_reaches(Product::U65, ~0ull, 1));
}

std::vector<uint8_t> be32(uint32_t value) {
  return {static_cast<uint8_t>(value >> 24), static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
}

void test_sram_pool() {
  // The i.MX93 nodes (4): the NPU at 0x4a900000, its SRAM pool at 0x20480000, 96 KiB.
  FakePlatformBus bus;
  FakePlatformBus::Device npu = FakePlatformBus::make("npu@4a900000", "fsl,imx93-npu");
  FakePlatformBus::add_range(npu, "", 0x4a900000, 0x1000);
  FakePlatformBus::Device sram = FakePlatformBus::make("sram@20480000", "mmio-sram");
  sram.phandle = 0x41;
  FakePlatformBus::add_range(sram, "", 0x20480000, 0x18000);
  const uint32_t npu_index = bus.add(npu);
  const uint32_t sram_index = bus.add(sram);
  driver::PlatformRange range;
  CHECK(find_sram_pool(bus, *bus.device(npu_index), &range) == MemoryError::NoProperty);   // no SRAM: ordinary
  bus.set_property(npu_index, "sram", be32(0x41));
  CHECK(find_sram_pool(bus, *bus.device(npu_index), &range) == MemoryError::None && range.base == 0x20480000 && range.bytes == 0x18000);
  bus.set_property(npu_index, "sram", {0, 0, 0x41});
  CHECK(find_sram_pool(bus, *bus.device(npu_index), &range) == MemoryError::BadProperty);
  bus.set_property(npu_index, "sram", {0, 0, 0, 0x41, 0, 0, 0, 0x42});
  CHECK(find_sram_pool(bus, *bus.device(npu_index), &range) == MemoryError::BadProperty);
  bus.set_property(npu_index, "sram", be32(0x99));
  CHECK(find_sram_pool(bus, *bus.device(npu_index), &range) == MemoryError::NoNode);
  bus.set_property(npu_index, "sram", be32(0));
  CHECK(find_sram_pool(bus, *bus.device(npu_index), &range) == MemoryError::NoNode);
  bus.set_property(npu_index, "sram", be32(0x41));
  bus.at(sram_index).enabled = false;
  CHECK(find_sram_pool(bus, *bus.device(npu_index), &range) == MemoryError::NotSram);
  bus.at(sram_index).enabled = true;
  bus.at(sram_index).compatible[0].assign("vendor,other");
  CHECK(find_sram_pool(bus, *bus.device(npu_index), &range) == MemoryError::NotSram);
  bus.at(sram_index).compatible[0].assign("mmio-sram");
  bus.at(sram_index).ranges[0].bytes = 0;
  CHECK(find_sram_pool(bus, *bus.device(npu_index), &range) == MemoryError::Empty);
  bus.at(sram_index).range_count = 0;
  CHECK(find_sram_pool(bus, *bus.device(npu_index), &range) == MemoryError::NoRange);
  for (uint32_t e = 0; e <= static_cast<uint32_t>(MemoryError::NoWindow); ++e) CHECK(memory_error_name(static_cast<MemoryError>(e))[0] != '?');
}

void test_sram_window() {
  FakeEthosUSram window(1006);   // a tail of 6 bytes after the 64-bit stores: one 32-bit store, then two 8-bit ones
  EthosUSram sram;
  CHECK(sram.bind(Product::U65, 0x20480000, 0, &window) == MemoryError::Empty);
  CHECK(sram.bind(Product::U65, 0x20480000, 1006, nullptr) == MemoryError::NoWindow);
  CHECK(sram.bind(Product::U65, 0x20480000, 2048, &window) == MemoryError::NoWindow);
  CHECK(sram.bind(Product::U55, 0xFFFFFF00, 1006, &window) == MemoryError::Unreachable);
  CHECK(sram.bind(Product::U65, (uint64_t{1} << 40) - 512, 1006, &window) == MemoryError::Unreachable);
  CHECK(!sram.present());
  sram.zero();   // nothing bound: nothing written
  CHECK(window.writes() == 0);
  CHECK(sram.bind(Product::U65, 0x20480000, 1006, &window) == MemoryError::None && sram.present() && sram.base() == 0x20480000 && sram.bytes() == 1006);
  sram.zero();
  CHECK(window.all_zero() && window.writes() == 125 + 1 + 2 && window.violations().empty() && sram.zeroed() == 1);
  sram.release();
  CHECK(!sram.present());
}

void test_zero_after_reset() {
  for (FakeEthosUNpu::Kind kind : {FakeEthosUNpu::Kind::U65, FakeEthosUNpu::Kind::U85}) {
    EventLog log;
    FakeDriverTime time(&log);
    FakeEthosUNpu npu(kind, &log);
    FakeEthosUSram window(0x18000, &log);
    EthosUSram sram;
    EthosUCore core(npu.registers(), time);
    CHECK(core.identify() == CoreError::None);
    CHECK(sram.bind(core.identity().product, 0x20480000, 0x18000, &window) == MemoryError::None);
    core.set_sram(&sram);
    CHECK(core.reset() == CoreError::None);
    // After the region configuration (7.2 step 4), before the PMU is read.
    const std::string pmcr = kind == FakeEthosUNpu::Kind::U85 ? "ethosu r 0x1180 0x4000" : "ethosu r 0x180 0x2000";
    CHECK(window.all_zero() && log.in_order({"ethosu w 0xc 0x3", "ethosu w 0x3c 0xaa8a", "sram zeroed", pmcr}));
    // A later job's data does not survive the next reset (15.1).
    window.fill(0x5A);
    CHECK(core.reset() == CoreError::None && window.all_zero() && sram.zeroed() == 2);
    // A reset that fails before the configuration does not touch the SRAM.
    window.fill(0x5A);
    npu.reset_never_completes = true;
    CHECK(core.reset() == CoreError::ResetTimeout && !window.all_zero() && sram.zeroed() == 2);
    CHECK(npu.violations().empty() && window.violations().empty());
  }
}

}  // namespace

int main() {
  test_region_buffers();
  test_sram_pool();
  test_sram_window();
  test_zero_after_reset();
  if (g_failed) {
    printf("EthosUMemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("EthosUMemoryTest: all passed\n");
  return 0;
}

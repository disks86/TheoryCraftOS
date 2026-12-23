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

// Vc4V3dBinnerPool: the 16 MiB pool in one 256 MiB window of bus addresses (an allocation that crosses a boundary is kept aside and the next one
// taken, and the rejected ones freed), allocation failure at every try, no fit at all, the 32 slots of 512 KiB, and the lock-free slot bitmap under
// several threads.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dBinnerPool.hpp"

using namespace hardware;
using namespace hardware::vc4_v3d;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kArenaBytes = 320ull << 20;   // room for all sixteen tries and the one that fits

// The arena hands out addresses below 2 GiB; host bus = CPU address. A window with bus = physical + offset.
DmaWindow plain_window() { return DmaWindow{0, 0xffffffffull}; }

// A window whose offset puts the next allocation (at `address`) 8 MiB below a 256 MiB boundary, so that it crosses it.
DmaWindow crossing_window(uint64_t address) {
  const uint64_t offset = (0x0f800000ull - (address & 0x0fffffff)) & 0x0fffffff;
  return DmaWindow{offset, 0xffffffffull - offset};
}

uint64_t next_address(DmaArena& arena) {
  void* probe = arena.allocate_dma(Vc4V3dBinnerPool::kBytes, 4096);
  const uint64_t address = reinterpret_cast<uint64_t>(probe);
  arena.deallocate(probe);   // (the arena gives an exact-size freed block back first)
  return address;
}

void fits() {
  DmaArena arena(kArenaBytes);
  Vc4V3dBinnerPool pool;
  CHECK(!pool.valid() && !pool.take());
  CHECK(pool.allocate(arena, plain_window()) == Vc4V3dBinnerPool::Error::None);
  CHECK(pool.valid());
  CHECK((pool.bus_base() & 0xf0000000) == ((pool.bus_base() + Vc4V3dBinnerPool::kBytes - 1) & 0xf0000000));
  CHECK(arena.live_device_allocations() == 1 && arena.device_range_ok(pool.bus_base(), Vc4V3dBinnerPool::kBytes));
  CHECK(pool.free_count() == 32);
  CHECK(pool.slot_bus(1) == pool.bus_base() + 512 * 1024);
  CHECK(pool.slot_view(31).size() == 512 * 1024 && pool.slot_view(31).data() == pool.slot_view(0).data() + 31 * 512 * 1024);
  pool.clean_slot(0);
  pool.release();
  CHECK(!pool.valid() && arena.live_device_allocations() == 0);
}

void crossing() {
  DmaArena arena(kArenaBytes);
  const uint64_t first = next_address(arena);
  const DmaWindow window = crossing_window(first);
  Vc4V3dBinnerPool pool;
  CHECK(pool.allocate(arena, window) == Vc4V3dBinnerPool::Error::None);
  // The first try crossed and was put aside; the pool is elsewhere, inside one window, and the rejected try is freed again.
  CHECK(pool.valid());
  const uint32_t bus = pool.bus_base();
  CHECK((bus & 0xf0000000) == ((bus + Vc4V3dBinnerPool::kBytes - 1) & 0xf0000000));
  CHECK(bus - window.bus_offset != first);
  CHECK(arena.live_device_allocations() == 1);
  CHECK(pool.slot_bus(0) == bus && pool.slot_view(0).data() == reinterpret_cast<uint8_t*>(bus - window.bus_offset));
  // Allocating again releases the old pool first.
  CHECK(pool.allocate(arena, window) == Vc4V3dBinnerPool::Error::None && arena.live_device_allocations() == 1);
}

void failures() {
  // Allocation fails at the first try, and after a crossing try: everything is given back.
  for (uint32_t fail_at = 0; fail_at < 2; ++fail_at) {
    DmaArena arena(kArenaBytes);
    const DmaWindow window = crossing_window(next_address(arena));
    arena.fail_after(fail_at, true);
    Vc4V3dBinnerPool pool;
    CHECK(pool.allocate(arena, window) == Vc4V3dBinnerPool::Error::OutOfMemory);
    CHECK(!pool.valid() && arena.live_device_allocations() == 0 && !pool.take());
  }
  // No try ever fits (the window is too small for 16 MiB): sixteen tries, then NoFit, nothing kept.
  {
    DmaArena arena(kArenaBytes);
    Vc4V3dBinnerPool pool;
    CHECK(pool.allocate(arena, DmaWindow{0, 1u << 20}) == Vc4V3dBinnerPool::Error::NoFit);
    CHECK(!pool.valid() && arena.live_device_allocations() == 0);
  }
  // A window whose bus addresses do not fit 32 bits.
  {
    DmaArena arena(kArenaBytes);
    Vc4V3dBinnerPool pool;
    CHECK(pool.allocate(arena, DmaWindow{0xfff00000, 0xffffffffull}) == Vc4V3dBinnerPool::Error::NoFit);
    CHECK(arena.live_device_allocations() == 0);
  }
}

void slots() {
  DmaArena arena(kArenaBytes);
  Vc4V3dBinnerPool pool;
  CHECK(pool.allocate(arena, plain_window()) == Vc4V3dBinnerPool::Error::None);
  for (uint32_t i = 0; i < 32; ++i) CHECK(pool.take().value_or(99) == i);
  CHECK(!pool.take() && pool.free_count() == 0 && pool.used_mask() == 0xffffffff);
  pool.give_back((1u << 5) | (1u << 17));
  CHECK(pool.free_count() == 2);
  CHECK(pool.take().value_or(99) == 5 && pool.take().value_or(99) == 17 && !pool.take());
  pool.give_back(0xffffffff);
  CHECK(pool.free_count() == 32);
  pool.give_back(0xffffffff);   // giving back free slots changes nothing
  CHECK(pool.used_mask() == 0);
}

void threads() {
  DmaArena arena(kArenaBytes);
  Vc4V3dBinnerPool pool;
  CHECK(pool.allocate(arena, plain_window()) == Vc4V3dBinnerPool::Error::None);
  std::atomic<uint32_t> owners[32] = {};
  std::atomic<bool> clash{false};
  std::vector<std::thread> workers;
  for (int t = 0; t < 6; ++t) {
    workers.emplace_back([&] {
      for (int round = 0; round < 20000; ++round) {
        const Optional<uint32_t> slot = pool.take();
        if (!slot) continue;
        if (owners[*slot].fetch_add(1) != 0) clash = true;
        owners[*slot].fetch_sub(1);
        pool.give_back(1u << *slot);
      }
    });
  }
  for (std::thread& worker : workers) worker.join();
  CHECK(!clash && pool.free_count() == 32);
}

}  // namespace

int main() {
  fits();
  crossing();
  failures();
  slots();
  threads();
  if (g_failed) return 1;
  printf("Vc4V3dBinnerPoolTest: all passed\n");
  return 0;
}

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

// The command-buffer area of GCSeries.md section 9: 512 KiB of 32-bit memory, 4 KiB granules, power-of-two runs aligned to their size, a
// 10 s wait for space, and the user-stream copy size ALIGN(size, 8) + 8.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommandArea.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace drivertest;
using Block = VivGcCommandArea::Block;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_sizes_and_alignment() {
  DmaArena arena;
  VivGcCommandArea area;
  CHECK(!area.allocate(4096).has_value());   // not initialized
  CHECK(area.initialize(arena));
  CHECK(area.physical_base() + VivGcCommandArea::kBytes <= (uint64_t{1} << 32));
  CHECK(arena.device_range_ok(area.physical_base(), VivGcCommandArea::kBytes));
  CHECK(area.free_granules() == 128);

  Optional<Block> one = area.allocate(1);
  CHECK(one.has_value() && one->offset == 0 && one->bytes == 4096);
  Optional<Block> two = area.allocate(5000);          // 2 granules, aligned to 8 KiB: skips granule 1
  CHECK(two.has_value() && two->offset == 8192 && two->bytes == 8192);
  Optional<Block> three = area.allocate(4096);        // granule 1 is still free
  CHECK(three.has_value() && three->offset == 4096);
  Optional<Block> big = area.allocate(3 * 4096);      // rounds to 4 granules at a 16 KiB boundary
  CHECK(big.has_value() && big->offset == 16384 && big->bytes == 16384);
  CHECK(area.free_granules() == 128 - 8);
  CHECK(!area.allocate(0).has_value());
  CHECK(!area.allocate(VivGcCommandArea::kBytes + 1).has_value());
  CHECK(!area.allocate(VivGcCommandArea::kBytes).has_value());   // not all free

  // Views and addresses.
  area.set_gpu_base(0x40000000);
  CHECK(area.gpu_address(*big) == 0x40000000u + 16384);
  CHECK(area.physical(*big) == area.physical_base() + 16384);
  CHECK(area.view(*big).size() == 16384);
  CHECK(area.words(*big).size() == 4096);
  area.words(*big)[0] = 0x12345678;
  area.clean(*big, 0, 4);

  // Release: exact shape only, once.
  CHECK(!area.release(Block{16384, 4096}));            // a part of a block
  CHECK(!area.release(Block{20480, 4096}));            // not a block start
  CHECK(!area.release(Block{100, 4096}));              // misaligned
  CHECK(!area.release(Block{VivGcCommandArea::kBytes, 4096}));
  CHECK(area.release(*big));
  CHECK(!area.release(*big));                          // twice
  CHECK(area.release(*one) && area.release(*two) && area.release(*three));
  CHECK(area.free_granules() == 128);
  Optional<Block> all = area.allocate(VivGcCommandArea::kBytes);
  CHECK(all.has_value() && all->offset == 0 && all->bytes == VivGcCommandArea::kBytes);
  CHECK(!area.allocate(1).has_value());
  CHECK(area.release(*all));
  area.shutdown();
  CHECK(arena.live_device_allocations() == 0);
}

void test_fragmentation() {
  DmaArena arena;
  VivGcCommandArea area;
  CHECK(area.initialize(arena));
  std::vector<Block> blocks;
  for (uint32_t i = 0; i < 128; ++i) {
    Optional<Block> b = area.allocate(4096);
    CHECK(b.has_value() && b->offset == i * 4096);
    if (b.has_value()) blocks.push_back(*b);
  }
  CHECK(!area.allocate(1).has_value());
  // Free every other granule: 64 granules free, but no aligned run of 2.
  for (uint32_t i = 0; i < 128; i += 2) CHECK(area.release(blocks[i]));
  CHECK(area.free_granules() == 64);
  CHECK(!area.allocate(8192).has_value());
  CHECK(area.release(blocks[5]));                     // granules 4 and 5 free: an aligned pair
  Optional<Block> pair = area.allocate(8192);
  CHECK(pair.has_value() && pair->offset == 4 * 4096);
  CHECK(area.release(blocks[1]) && area.release(blocks[3]));   // granules 0..3 free
  Optional<Block> quad = area.allocate(16384);
  CHECK(quad.has_value() && quad->offset == 0);
}

struct PumpState {
  VivGcCommandArea* area;
  Block held;
  uint32_t calls = 0;
  uint32_t release_on = 0;
};

void pump(void* context) {
  PumpState& state = *static_cast<PumpState*>(context);
  ++state.calls;
  if (state.calls == state.release_on) (void)state.area->release(state.held);
}

void test_waiting() {
  DmaArena arena;
  FakeDriverTime time;
  VivGcCommandArea area;
  CHECK(area.initialize(arena));
  Optional<Block> all = area.allocate(VivGcCommandArea::kBytes);
  CHECK(all.has_value());
  // Space appears on the third pump.
  PumpState state{&area, *all, 0, 3};
  Optional<Block> got = area.allocate_waiting(4096, time, VivGcCommandArea::kWaitTimeoutUs, &pump, &state);
  CHECK(got.has_value() && got->offset == 0);
  CHECK(state.calls == 3);
  CHECK(time.total_delay_us() == 3 * VivGcCommandArea::kWaitIntervalUs);
  // Never: the wait ends after 10 s.
  PumpState never{&area, Block{}, 0, 0};
  const uint64_t before = time.total_delay_us();
  Optional<Block> again = area.allocate_waiting(VivGcCommandArea::kBytes, time, VivGcCommandArea::kWaitTimeoutUs, &pump, &never);
  CHECK(!again.has_value());
  CHECK(time.total_delay_us() - before >= VivGcCommandArea::kWaitTimeoutUs);
  CHECK(time.total_delay_us() - before <= VivGcCommandArea::kWaitTimeoutUs + VivGcCommandArea::kWaitIntervalUs);
  // No pump at all is allowed; a request that can never fit returns at once.
  const uint64_t before2 = time.total_delay_us();
  CHECK(!area.allocate_waiting(VivGcCommandArea::kBytes + 1, time, VivGcCommandArea::kWaitTimeoutUs, nullptr, nullptr).has_value());
  CHECK(time.total_delay_us() == before2);
}

void test_allocation_failure() {
  DmaArena arena;
  VivGcCommandArea area;
  arena.fail_after(0);
  CHECK(!area.initialize(arena));
  CHECK(!area.ready());
  CHECK(arena.live_device_allocations() == 0);
  arena.clear_failures();
  CHECK(area.initialize(arena));
  CHECK(area.initialize(arena));   // again: the old area is given back first
  CHECK(arena.live_device_allocations() == 1);
}

void test_user_copy_bytes() {
  CHECK(VivGcCommandArea::user_copy_bytes(4) == 16);
  CHECK(VivGcCommandArea::user_copy_bytes(8) == 16);
  CHECK(VivGcCommandArea::user_copy_bytes(12) == 24);
  CHECK(VivGcCommandArea::user_copy_bytes(128 * 1024) == 128 * 1024 + 8);
  CHECK(VivGcCommandArea::user_copy_bytes(UINT32_MAX) == 0);
  CHECK(VivGcCommandArea::user_copy_bytes(UINT32_MAX - 15) != 0);
}

}  // namespace

int main() {
  test_sizes_and_alignment();
  test_fragmentation();
  test_waiting();
  test_allocation_failure();
  test_user_copy_bytes();
  if (g_failed) {
    printf("VivGcCommandAreaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcCommandAreaTest: all passed\n");
  return 0;
}

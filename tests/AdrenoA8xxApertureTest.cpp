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

// The pipe and slice aperture (AdrenoA8xx.md section 6): the field layout, the selections of KGSL's table, the cache and its reset on power loss,
// the clear at the end of every scope, refusal of slices that are not enabled, and several threads using it at once against the banked model.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAdrenoA8xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxAperture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

using namespace hardware::adreno_a8xx;
using drivertest::FakeAdrenoA8xxGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

void test_value_layout() {
  // The generated field layout and the helper agree (section 5).
  CHECK(reg::kApertureContextid3d.shift == 4 && reg::kApertureClusterid.shift == 8);
  CHECK(reg::kAperturePipeid.shift == 12 && reg::kApertureSliceid.shift == 16);
  CHECK(aperture_value(Pipe::Br, 0, false) == 0x1000);
  CHECK(aperture_value(Pipe::DdeBv, 2, true) == (0x7000u | 0x20000u | 0x800000u));
  CHECK(aperture_value(Pipe::None, 7, false, 0xf, 3) == (0x70000u | 0xf00u | 0x30u));
  CHECK(pipe_of(hardware::adreno_cs::CpPipe::Br) == Pipe::Br && pipe_of(hardware::adreno_cs::CpPipe::Dde1) == Pipe::DdeBv);
  CHECK(pipe_of(hardware::adreno_cs::CpPipe::Lpac) == Pipe::Lpac && pipe_of(hardware::adreno_cs::CpPipe::Aqe0) == Pipe::Aqe0);
}

void test_select_and_clear() {
  FakeAdrenoA8xxGpu gpu;
  AdrenoA8xxAperture aperture(gpu);
  {
    AdrenoA8xxAperture::Scope scope(aperture);
    scope.select(Pipe::Br);
    scope.write(0x84e, 0x11);
    scope.select(Pipe::Bv);
    scope.write(0x84e, 0x22);
    scope.clear();
    scope.write(0x84e, 0x33);
    scope.select(Pipe::Bv);   // left selected: the scope clears it
  }
  CHECK(gpu.peek(0x84e, 1) == 0x11 && gpu.peek(0x84e, 2) == 0x22 && gpu.peek(0x84e, 0) == 0x33);
  CHECK(gpu.aperture() == 0);
  CHECK(aperture.cached() == 0);
  // Writes: BR, BV, clear, BV, clear (the cleared value is written each time it changes).
  const std::vector<uint32_t> expected = {0x1000, 0x2000, 0x0, 0x2000, 0x0};
  CHECK(gpu.aperture_writes() == expected);
  CHECK(gpu.violations().empty());
}

void test_cache_and_power_loss() {
  FakeAdrenoA8xxGpu gpu;
  AdrenoA8xxAperture aperture(gpu);
  CHECK(aperture.cached() == AdrenoA8xxAperture::kUnknown);
  {
    AdrenoA8xxAperture::Scope scope(aperture);
    scope.clear();          // unknown -> written
    scope.clear();          // cached: not written again
    scope.select(Pipe::Br);
    scope.select(Pipe::Br); // cached
  }
  CHECK(gpu.aperture_writes().size() == 3);
  { AdrenoA8xxAperture::Scope scope(aperture); }   // already clear: nothing written
  CHECK(gpu.aperture_writes().size() == 3);
  // GX lost power: the register is back at reset, and the next clear is written even though it equals the old cached value.
  gpu.power_cycle();
  aperture.power_lost();
  CHECK(aperture.cached() == AdrenoA8xxAperture::kUnknown);
  { AdrenoA8xxAperture::Scope scope(aperture); }
  CHECK(gpu.aperture_writes().size() == 4);
}

void test_slices() {
  FakeAdrenoA8xxGpu gpu;
  AdrenoA8xxAperture aperture(gpu);
  CHECK(!aperture.set_slice_mask(0));          // nothing enabled: refused
  CHECK(!aperture.set_slice_mask(0x100));      // more than the field holds
  CHECK(aperture.slice_mask() == 1 && aperture.first_slice() == 0);
  CHECK(aperture.set_slice_mask(0x6));         // slice 0 fused off
  CHECK(aperture.first_slice() == 1);
  {
    AdrenoA8xxAperture::Scope scope(aperture);
    // Unsliced through a pipe: SLICEID 0, USESLICEID 0.
    scope.select(Pipe::Br);
    CHECK(gpu.aperture() == 0x1000);
    // Power-up list read: pipe and the first enabled slice, USESLICEID 0.
    scope.select_for_read(Pipe::Bv);
    CHECK(gpu.aperture() == (0x2000u | (1u << 16)));
    // One slice's copy.
    CHECK(scope.select_slice(Pipe::Br, 2));
    CHECK(gpu.aperture() == (0x1000u | (2u << 16) | (1u << 23)));
    scope.write(0x8e09, 0xabc);
    // A fused-off slice and one beyond the field are refused and nothing is written.
    const size_t before = gpu.aperture_writes().size();
    CHECK(!scope.select_slice(Pipe::Br, 0));
    CHECK(!scope.select_slice(Pipe::Br, 9));
    CHECK(gpu.aperture_writes().size() == before);
  }
  CHECK(gpu.peek(0x8e09, 1, 2) == 0xabc && !gpu.written(0x8e09, 1, 0));
  // The global view carries the first enabled slice.
  CHECK(gpu.aperture() == (1u << 16));
}

// The model honours SLICEID even without USESLICEID: the driver's unsliced selections still reach slice 0's bank (SLICEID 0), so the question
// the document leaves open does not change where they land.
void test_slice_without_use() {
  FakeAdrenoA8xxGpu gpu;
  gpu.slice_without_use = true;
  AdrenoA8xxAperture aperture(gpu);
  CHECK(aperture.set_slice_mask(0x6));
  {
    AdrenoA8xxAperture::Scope scope(aperture);
    scope.select(Pipe::Bv);
    scope.write(0x8702, 5);
  }
  CHECK(gpu.peek(0x8702, 2, 0) == 5);
}

// Section 6: the aperture is shared state; two users must never interleave a select with another's access. Several threads each select their own
// pipe and write a value naming it; every write must land in that thread's pipe.
void test_threads() {
  FakeAdrenoA8xxGpu gpu;
  AdrenoA8xxAperture aperture(gpu);
  constexpr int kRounds = 400;
  const Pipe pipes[] = {Pipe::Br, Pipe::Bv, Pipe::Aqe0, Pipe::DdeBr};
  std::vector<std::thread> threads;
  for (const Pipe pipe : pipes) {
    threads.emplace_back([&aperture, pipe] {
      for (int i = 0; i < kRounds; ++i) {
        AdrenoA8xxAperture::Scope scope(aperture);
        scope.select(pipe);
        scope.write(0x900, static_cast<uint32_t>(pipe) << 16 | static_cast<uint32_t>(i));
        (void)scope.read(0x900);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  uint32_t misplaced = 0, writes = 0;
  for (const FakeAdrenoA8xxGpu::Access& a : gpu.accesses()) {
    if (!a.write || a.reg != 0x900) continue;
    ++writes;
    misplaced += ((a.aperture >> 12) & 0xf) != (a.value >> 16);
  }
  CHECK(writes == 4u * kRounds);
  CHECK(misplaced == 0);
  for (const Pipe pipe : pipes) CHECK(gpu.peek(0x900, static_cast<uint32_t>(pipe)) == (static_cast<uint32_t>(pipe) << 16 | (kRounds - 1)));
  CHECK(gpu.aperture() == 0 && !gpu.written(0x900, 0));
}

}  // namespace

int main() {
  test_value_layout();
  test_select_and_clear();
  test_cache_and_power_loss();
  test_slices();
  test_slice_without_use();
  test_threads();
  if (g_failed) {
    printf("AdrenoA8xxApertureTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxApertureTest: all passed\n");
  return 0;
}

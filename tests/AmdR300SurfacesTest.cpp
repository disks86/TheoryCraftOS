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

// Surface registers of R300-R500 (AMD/R300/AmdR300Surfaces) against docs/Hardware/AMD/R300.md 9.7: the info word, the bounds, the
// write order, every rule a description can break, overlap and exhaustion, free and resume, and several threads at once.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdR300Chip.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Surfaces.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

struct Rig {
  Rig() : model("mmio", 0x10000), spaces(model, FakeMc::None, 0xFF), access(model, chip(), time) {}
  static AmdR300Chip chip() {
    AmdR300Chip c;
    if (!AmdR300Chip::identify(0x4E44, BusFacts{}, &c)) CHECK(false);
    return c;
  }
  RegisterModel model;
  FakeAmdR300Spaces spaces;
  FakeDriverTime time;
  AmdR300Access access;
};

SurfaceDesc desc(uint64_t offset, uint64_t size, uint32_t pitch) {
  SurfaceDesc d;
  d.offset = offset, d.size = size, d.pitch_pixels = pitch;
  return d;
}

void test_encoding() {
  uint32_t info = 0;
  SurfaceDesc d = desc(0x100000, 0x200000, 1024);
  d.macro_tiled = true, d.micro_tiled = true, d.swap_aperture0 = SurfaceSwap::Swap32, d.swap_aperture1 = SurfaceSwap::Swap16;
  CHECK(AmdR300Surfaces::encode_info(d, &info));
  CHECK(info == (128u | (1u << 16) | (1u << 17) | (2u << 20) | (1u << 22)));
  CHECK(AmdR300Surfaces::encode_info(desc(0, 4096, 8 * 0x1FFF), &info) && info == 0x1FFF);
  // Every rule.
  CHECK(!AmdR300Surfaces::encode_info(desc(0x800, 4096, 64), &info));           // offset not 4 KiB aligned
  CHECK(!AmdR300Surfaces::encode_info(desc(0, 4097, 64), &info));               // size not a multiple
  CHECK(!AmdR300Surfaces::encode_info(desc(0, 0, 64), &info));                  // empty
  CHECK(!AmdR300Surfaces::encode_info(desc(0, 4096, 60), &info));               // pitch not a multiple of 8
  CHECK(!AmdR300Surfaces::encode_info(desc(0, 4096, 0), &info));
  CHECK(!AmdR300Surfaces::encode_info(desc(0, 4096, 8 * 0x2000), &info));       // pitch field overflows
  CHECK(!AmdR300Surfaces::encode_info(desc(0xFFFFF000, 0x2000, 64), &info));    // past 4 GiB
  CHECK(!AmdR300Surfaces::encode_info(desc(0x100000000ull, 4096, 64), &info));
  CHECK(!AmdR300Surfaces::encode_info(desc(0x1000, ~0ull - 0xFFF, 64), &info)); // a size that would wrap
  CHECK(AmdR300Surfaces::encode_info(desc(0xFFFFF000, 0x1000, 64), &info));     // the last page
  SurfaceDesc bad = desc(0, 4096, 64);
  bad.swap_aperture0 = static_cast<SurfaceSwap>(3);
  CHECK(!AmdR300Surfaces::encode_info(bad, &info));
}

void test_allocate_free() {
  Rig rig;
  AmdR300Surfaces surfaces(rig.access);
  uint32_t slot = 99;
  rig.model.clear_log();
  CHECK(surfaces.allocate(desc(0x10000, 0x10000, 256), &slot) == SurfaceStatus::Ok && slot == 0);
  CHECK(rig.model.wrote_exactly({{0x0B04, 0x10000}, {0x0B08, 0x1FFFF}, {0x0B0C, 32}}));
  CHECK(surfaces.allocate(desc(0x18000, 0x1000, 256), &slot) == SurfaceStatus::Overlaps);
  CHECK(surfaces.allocate(desc(0x0F000, 0x2000, 256), &slot) == SurfaceStatus::Overlaps);
  CHECK(surfaces.allocate(desc(0x20000, 0x1000, 64), &slot) == SurfaceStatus::Ok && slot == 1);   // adjacent: no overlap
  CHECK(rig.model.peek(0x0B14) == 0x20000 && rig.model.peek(0x0B18) == 0x20FFF);
  CHECK(surfaces.allocate(desc(0, 4096, 63), &slot) == SurfaceStatus::BadDescription);
  for (uint32_t i = 2; i < 8; ++i) CHECK(surfaces.allocate(desc(0x100000 * i, 0x1000, 64), &slot) == SurfaceStatus::Ok && slot == i);
  CHECK(surfaces.allocate(desc(0x1000000, 0x1000, 64), &slot) == SurfaceStatus::Full);
  CHECK(surfaces.in_use() == 8);
  rig.model.clear_log();
  CHECK(surfaces.free(1) == SurfaceStatus::Ok);
  CHECK(rig.model.wrote_exactly({{0x0B1C, 0}, {0x0B14, 0}, {0x0B18, 0}}));
  CHECK(surfaces.free(1) == SurfaceStatus::NotAllocated && surfaces.free(8) == SurfaceStatus::NotAllocated);
  CHECK(surfaces.allocate(desc(0x1000000, 0x1000, 64), &slot) == SurfaceStatus::Ok && slot == 1);
  // Resume: the chip forgot everything; every slot is written again.
  rig.model.reset();
  rig.model.clear_log();
  surfaces.resume();
  CHECK(rig.model.write_count() == 24);
  CHECK(rig.model.peek(0x0B04) == 0x10000 && rig.model.peek(0x0B0C) == 32 && rig.model.peek(0x0B14) == 0x1000000);
  CHECK(rig.model.violations().empty());
}

void test_threads() {
  Rig rig;
  AmdR300Surfaces surfaces(rig.access);
  std::atomic<uint32_t> overlaps{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 500; ++i) {
        uint32_t slot = 0;
        // Threads 0 and 1 ask for the same range: at most one can hold it at a time.
        const uint64_t offset = (t < 2 ? 0 : t) * 0x100000ull;
        const SurfaceStatus status = surfaces.allocate(desc(offset, 0x10000, 64), &slot);
        if (status == SurfaceStatus::Ok) {
          CHECK(rig.model.peek(0x0B04 + slot * 16) == offset);
          CHECK(surfaces.free(slot) == SurfaceStatus::Ok);
        } else {
          CHECK(status == SurfaceStatus::Overlaps);
          overlaps.fetch_add(1);
        }
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(surfaces.in_use() == 0);
  CHECK(rig.model.violations().empty());
}

}  // namespace

int main() {
  test_encoding();
  test_allocate_free();
  test_threads();
  if (g_failed != 0) {
    printf("AmdR300SurfacesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300SurfacesTest: all passed\n");
  return 0;
}

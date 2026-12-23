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

// Host test of the RLC clear-state buffer (docs/Hardware/AMD/Navi4x.md 7.3.3, 7.3.1 step 4; Navi4x.Structures.md section 5): the
// stream layout worked out by hand from the six extents of section 5, a short output, the placement in CPU-visible video memory with
// the HDP flush after the writes, a place the CPU cannot reach, a full allocator, and the RLC_CSIB programming.
#include <stdio.h>
#include <vector>
#include "FakeAmdNavi4xGpu.hpp"
#include "FakeAmdNavi4xVram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xClearState.hpp"

using namespace hardware::amd_navi4x;
using drivertest::FakeNavi4xGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kVramStart = 0x8000000000ull;

MemoryPlan make_plan(uint64_t visible, uint64_t reserved_low) {
  VramLocation v;
  v.fb_base = kVramStart;
  v.bytes = 16ull << 30;
  MemoryPlan p;
  const MemoryStatus status = plan_memory(v, IpVersion{12, 0, 1}, 0xC0, visible, reserved_low, &p);
  CHECK(status == MemoryStatus::kOk);
  return p;
}

void test_stream() {
  std::vector<uint32_t> out(kClearStateDwords, 0xDEADBEEF);
  CHECK(kClearStateDwords == 75 && kClearStateBytes == 300);
  CHECK(build_clear_state(ArrayView<uint32_t>(out.data(), out.size())));
  // Section 5 by hand: 6 runs; (34 @ 0xA03E), (2 @ 0xA0CC), (1 @ 0xA0D8), (6 @ 0xA0DB), (11 @ 0xA2E5), (8 @ 0xA3C0); every value 0.
  CHECK(out[0] == 6);
  const uint32_t heads[6][3] = {{1, 34, 0xA03E}, {37, 2, 0xA0CC}, {41, 1, 0xA0D8}, {44, 6, 0xA0DB}, {52, 11, 0xA2E5}, {65, 8, 0xA3C0}};
  for (const auto& h : heads) {
    CHECK(out[h[0]] == h[1] && out[h[0] + 1] == h[2]);
    for (uint32_t i = 0; i < h[1]; ++i) CHECK(out[h[0] + 2 + i] == 0);
  }
  // A run's first index times four is its context byte offset (0x280F8 for SC_MEM_TEMPORAL, 0x28F00 for CB_MEM0_INFO).
  CHECK(out[2] * 4 == 0x280F8 && out[66] * 4 == 0x28F00);
  // A short output is refused and left alone.
  std::vector<uint32_t> short_out(kClearStateDwords - 1, 0x12345678);
  CHECK(!build_clear_state(ArrayView<uint32_t>(short_out.data(), short_out.size())));
  for (uint32_t v : short_out) CHECK(v == 0x12345678);
}

void test_place_and_program() {
  FakeNavi4xGpu gpu;
  constexpr uint64_t kAperture = 4ull << 20;
  drivertest::FakeNavi4xVram aperture(kAperture);
  const MemoryPlan plan = make_plan(kAperture, 0x10000);
  AmdNavi4xVram vram;
  CHECK(vram.reset(plan));
  const HdpRemap hdp = hdp_remap(gpu.mmio, 4096, false);
  gpu.regs.clear_log();

  AmdNavi4xClearState cs;
  CHECK(!cs.program(gpu.mmio));   // nothing placed yet
  CHECK(cs.place(gpu.mmio, vram, aperture, plan, hdp) == MemoryStatus::kOk);
  CHECK(cs.placed() && cs.vram_offset() == 0x10000 && cs.gpu_address() == kVramStart + 0x10000);
  CHECK(aperture.writes() == kClearStateDwords);
  CHECK((aperture.peek64(0x10000) & 0xFFFFFFFFu) == 6 && (aperture.peek64(0x10000) >> 32) == 34);
  CHECK((aperture.peek64(0x10000 + 65 * 4) & 0xFFFFFFFFu) == 8 && (aperture.peek64(0x10000 + 65 * 4) >> 32) == 0xA3C0);
  // The HDP flush follows the writes.
  CHECK(!gpu.regs.writes_to(hdp.mem_flush_byte).empty());
  // A second place() while placed is refused.
  CHECK(cs.place(gpu.mmio, vram, aperture, plan, hdp) == MemoryStatus::kNotReady);

  gpu.regs.clear_log();
  CHECK(cs.program(gpu.mmio));
  CHECK(gpu.regs.wrote_exactly({{gpu.at(reg::kRlcCsibAddrHi), (kVramStart + 0x10000) >> 32},
                                {gpu.at(reg::kRlcCsibAddrLo), (kVramStart + 0x10000) & 0xFFFFFFFFu},
                                {gpu.at(reg::kRlcCsibLength), kClearStateBytes}}));
  // Released: the page is free again (the next place takes it), program() refuses.
  cs.release(vram);
  CHECK(!cs.placed() && !cs.program(gpu.mmio));
  CHECK(cs.place(gpu.mmio, vram, aperture, plan, hdp) == MemoryStatus::kOk && cs.vram_offset() == 0x10000);
  cs.release(vram);
  CHECK(aperture.violations().empty() && gpu.regs.violations().empty());
}

void test_no_room() {
  FakeNavi4xGpu gpu;
  const HdpRemap hdp = hdp_remap(gpu.mmio, 4096, false);
  // The first free page lies beyond what the CPU sees: the allocator's place is given back.
  {
    drivertest::FakeNavi4xVram aperture(64 << 10);   // a 64 KiB window, smaller than the plan says
    const MemoryPlan plan = make_plan(4ull << 20, 0x10000);
    AmdNavi4xVram vram;
    CHECK(vram.reset(plan));
    AmdNavi4xClearState cs;
    CHECK(cs.place(gpu.mmio, vram, aperture, plan, hdp) == MemoryStatus::kNoRoom && !cs.placed());
    CHECK(aperture.writes() == 0);
    CHECK(vram.allocate(kGpuPageBytes, kGpuPageBytes).value() == 0x10000);   // the page was released
  }
  // A full allocator.
  {
    drivertest::FakeNavi4xVram aperture(4ull << 20);
    const MemoryPlan plan = make_plan(4ull << 20, 0x10000);
    AmdNavi4xVram vram;
    CHECK(vram.reset(plan));
    CHECK(vram.allocate(plan.gart_table_offset - 0x10000, kGpuPageBytes).has_value());   // below the GART table
    const uint64_t above = plan.gart_table_offset + plan.gart_table_bytes;
    CHECK(vram.allocate(plan.vram.bytes - above, kGpuPageBytes).has_value());            // and above it
    AmdNavi4xClearState cs;
    CHECK(cs.place(gpu.mmio, vram, aperture, plan, hdp) == MemoryStatus::kNoRoom && aperture.writes() == 0);
  }
}

}  // namespace

int main() {
  test_stream();
  test_place_and_program();
  test_no_room();
  if (g_failed) {
    printf("AmdNavi4xClearStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xClearStateTest: all passed\n");
  return 0;
}

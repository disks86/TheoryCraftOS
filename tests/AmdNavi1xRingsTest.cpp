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

// Host test of Navi1x.md 10.9: the placement of every kernel compute ring for every ring count (pipes before queues, the doorbells of 4.1,
// the high-priority first ring only when there are several), the SET_RESOURCES queue mask, the graphics queue priority, the cleaner
// shader's chip and microcode rule at each limit, its installation checks, the RUN_CLEANER_SHADER packet and SET_RESOURCES carrying the
// installed address.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRings.hpp"

using namespace hardware::amd_navi1x;
namespace ac = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_compute_rings() {
  for (uint32_t rings = 1; rings <= 8; ++rings) {
    for (uint32_t ring = 0; ring < rings; ++ring) {
      ComputeRingPlace p;
      CHECK(compute_ring_place(ring, rings, &p));
      CHECK(p.me == 1 && p.pipe == ring % 4 && p.queue == ring / 4 && p.doorbell == 0x003 + ring);
      CHECK(p.high_priority == (rings > 1 && ring == 0));
    }
    ComputeRingPlace p;
    CHECK(!compute_ring_place(rings, rings, &p));
  }
  ComputeRingPlace p;
  CHECK(!compute_ring_place(0, 0, &p) && !compute_ring_place(0, 9, &p));
  // Bits MEC * 32 + pipe * 8 + queue: queue 0 of the four pipes, then queue 1.
  CHECK(kernel_queue_mask(1) == 0x1);
  CHECK(kernel_queue_mask(2) == 0x101);
  CHECK(kernel_queue_mask(4) == 0x01010101ull);
  CHECK(kernel_queue_mask(8) == 0x03030303ull);
  CHECK(kernel_queue_mask(0) == 0 && kernel_queue_mask(9) == 0);
  CHECK(kKernelGfxRings == 1);
  CHECK(gfx_queue_priority(15) == 1 && gfx_queue_priority(14) == 0 && gfx_queue_priority(0) == 0);
}

void test_cleaner_shader() {
  constexpr CpFirmware kAt{101, 0, 158, 0, 151, 0};
  CHECK(cleaner_shader_supported(Chip::kNavi10, kAt) && cleaner_shader_supported(Chip::kNavi14, kAt) &&
        cleaner_shader_supported(Chip::kNavi12, kAt));
  CHECK(!cleaner_shader_supported(Chip::kCyanSkillfish, {500, 0, 500, 0, 500, 0}));
  CHECK(!cleaner_shader_supported(Chip::kNavi10, {100, 0, 158, 0, 151, 0}));
  CHECK(!cleaner_shader_supported(Chip::kNavi10, {101, 0, 157, 0, 151, 0}));
  CHECK(!cleaner_shader_supported(Chip::kNavi10, {101, 0, 158, 0, 150, 0}));

  AmdNavi1xCleanerShader none(Chip::kNavi10, {100, 0, 158, 0, 151, 0});
  CHECK(!none.supported() && !none.install(0x0000008000001000ull, kCleanerShaderDwords) && none.address() == 0 && !none.emit_for(true));
  AmdNavi1xCleanerShader cs(Chip::kNavi14, kAt);
  CHECK(cs.supported() && !cs.installed() && !cs.emit_for(true));
  CHECK(!cs.install(0, kCleanerShaderDwords) && !cs.install(0x0000008000001100ull, kCleanerShaderDwords) &&
        !cs.install(0x0000008000001000ull, 0) && !cs.install(0x0000008000001000ull, 1025));
  CHECK(!cs.installed());
  CHECK(cs.install(0x0000008000001000ull, kCleanerShaderDwords) && cs.installed() && cs.address() == 0x0000008000001000ull);
  CHECK(cs.emit_for(true) && !cs.emit_for(false));

  std::vector<uint32_t> buffer(16, 0xFFFFFFFFu);
  ac::AmdCorePm4Writer w(ArrayView<uint32_t>(buffer.data(), buffer.size()), ac::CpGeneration::kGfx10);
  emit_run_cleaner_shader(w);
  CHECK(w.ok() && w.written() == kRunCleanerShaderWords && buffer[0] == 0xC000D200u && buffer[1] == 0);
  ac::AmdCorePm4Writer tight(ArrayView<uint32_t>(buffer.data(), 1), ac::CpGeneration::kGfx10);
  emit_run_cleaner_shader(tight);
  CHECK(!tight.ok() && tight.written() == 0);
  // SET_RESOURCES carries the installed address >> 8 in words 4 and 5 and the kernel queues' mask in words 2 and 3.
  ac::AmdCorePm4Writer sr(ArrayView<uint32_t>(buffer.data(), buffer.size()), ac::CpGeneration::kGfx10);
  emit_set_resources(sr, kernel_queue_mask(2), cs.address());
  CHECK(sr.ok() && buffer[2] == 0x101 && buffer[3] == 0 && buffer[4] == 0x80000010u && buffer[5] == 0);
}

}  // namespace

int main() {
  test_compute_rings();
  test_cleaner_shader();
  if (g_failed != 0) {
    printf("AmdNavi1xRingsTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xRingsTest: all passed\n");
  return 0;
}

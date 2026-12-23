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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRings.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDoorbells.hpp"

namespace hardware::amd_navi1x {

bool compute_ring_place(uint32_t ring, uint32_t rings, ComputeRingPlace* out) {
  if (rings == 0 || rings > kKernelComputeRings || ring >= rings) [[unlikely]] return false;
  uint32_t number = 0;
  if (!doorbell::compute_ring(ring, &number)) [[unlikely]] return false;
  out->me = 1;
  out->pipe = ring % kComputePipes;
  out->queue = ring / kComputePipes;
  out->doorbell = number;
  out->high_priority = rings > 1 && ring == 0;
  return true;
}

uint64_t kernel_queue_mask(uint32_t rings) {
  uint64_t mask = 0;
  for (uint32_t i = 0; i < rings; ++i) {
    ComputeRingPlace place;
    if (!compute_ring_place(i, rings, &place)) [[unlikely]] return 0;
    mask |= uint64_t{1} << amd_core::kiq_queue_bit(place.me - 1, place.pipe, place.queue);
  }
  return mask;
}

void emit_run_cleaner_shader(amd_core::AmdCorePm4Writer& w) {
  if (w.room() < kRunCleanerShaderWords) [[unlikely]] {
    w.refuse();
    return;
  }
  w.word(amd_core::pm4::type3_header(kRunCleanerShaderOpcode, 0));
  w.word(0);
}

bool AmdNavi1xCleanerShader::install(uint64_t gpu_address, uint32_t dwords) {
  if (!supported_ || gpu_address == 0 || (gpu_address & 0xFFF) != 0 || dwords == 0 || dwords > 1024) [[unlikely]] return false;
  address_ = gpu_address;
  return true;
}

}  // namespace hardware::amd_navi1x

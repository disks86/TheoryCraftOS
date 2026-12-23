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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xClearState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGfx.hpp"

namespace hardware::amd_navi4x {

static_assert(kClearStateDwords == 75, "GFX12: 6 extents of 62 registers");
static_assert(kClearStateBytes <= kGpuPageBytes, "the buffer fits one page");

bool build_clear_state(ArrayView<uint32_t> out) {
  if (out.size() < kClearStateDwords) [[unlikely]] return false;
  uint32_t at = 0;
  out[at++] = kClearStateExtentCount;
  for (const ClearStateExtent& extent : kClearStateExtents) {
    out[at++] = extent.count;
    out[at++] = extent.first_index;
    for (uint32_t i = 0; i < extent.count; ++i) out[at++] = kClearStateValues[extent.value_offset + i];
  }
  return true;
}

MemoryStatus AmdNavi4xClearState::place(AmdNavi4xMmio& mmio, AmdNavi4xVram& vram, driver::IRegisterSpace& aperture,
                                        const MemoryPlan& plan, const HdpRemap& hdp) {
  if (placed_) [[unlikely]] return MemoryStatus::kNotReady;
  const Optional<uint64_t> offset = vram.allocate(kGpuPageBytes, kGpuPageBytes);
  if (!offset.has_value()) [[unlikely]] return MemoryStatus::kNoRoom;
  const uint64_t length = aperture.length();
  if (offset.value() > length || kGpuPageBytes > length - offset.value()) [[unlikely]] {
    (void)vram.release(offset.value());   // the CPU cannot reach it
    return MemoryStatus::kNoRoom;
  }
  uint32_t stream[kClearStateDwords] = {};
  if (!build_clear_state(ArrayView<uint32_t>(stream, kClearStateDwords))) [[unlikely]] {
    (void)vram.release(offset.value());
    return MemoryStatus::kBadRange;
  }
  for (uint32_t i = 0; i < kClearStateDwords; ++i) aperture.write32(offset.value() + uint64_t{i} * 4, stream[i]);
  hdp_flush(mmio, hdp);   // the CPU's writes through BAR 0 reach video memory before the RLC reads them
  offset_ = offset.value();
  gpu_address_ = plan.mc_address(offset_);
  placed_ = true;
  return MemoryStatus::kOk;
}

bool AmdNavi4xClearState::program(AmdNavi4xMmio& mmio) const {
  if (!placed_) [[unlikely]] return false;
  return rlc_program_csib(mmio, gpu_address_, kClearStateBytes);
}

void AmdNavi4xClearState::release(AmdNavi4xVram& vram) {
  if (!placed_) return;
  (void)vram.release(offset_);
  placed_ = false;
  offset_ = gpu_address_ = 0;
}

}  // namespace hardware::amd_navi4x

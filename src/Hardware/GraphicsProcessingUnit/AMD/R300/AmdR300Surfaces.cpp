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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Surfaces.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Asic.hpp"

namespace hardware::amd_r300 {

static_assert(surface_reg::kInfo0 == asic_reg::kSurface0Info && surface_reg::kLowerBound0 == asic_reg::kSurface0LowerBound);
static_assert(surface_reg::kCount == asic_reg::kSurfaceCount && surface_reg::kStride == asic_reg::kSurfaceStride);

bool AmdR300Surfaces::encode_info(const SurfaceDesc& desc, uint32_t* info) {
  using namespace surface_reg;
  const bool aligned = (desc.offset % kGranule) == 0 && (desc.size % kGranule) == 0 && desc.size != 0;
  // Both bounds are 32-bit offsets: the last byte must lie below 4 GiB (no wrap: checked as size > limit - offset).
  const bool fits = desc.offset <= 0xFFFFFFFFull && desc.size <= 0x100000000ull - desc.offset;
  const bool pitch_ok = desc.pitch_pixels != 0 && (desc.pitch_pixels % 8) == 0 && desc.pitch_pixels / 8 <= kPitchMask;
  const bool swap_ok = static_cast<uint32_t>(desc.swap_aperture0) <= 2 && static_cast<uint32_t>(desc.swap_aperture1) <= 2;
  if (!(aligned & fits & pitch_ok & swap_ok)) [[unlikely]] return false;
  *info = (desc.pitch_pixels / 8) | (desc.macro_tiled ? kMacroTiled : 0) | (desc.micro_tiled ? kMicroTiled : 0) |
          (static_cast<uint32_t>(desc.swap_aperture0) << kAperture0SwapShift) |
          (static_cast<uint32_t>(desc.swap_aperture1) << kAperture1SwapShift);
  return true;
}

void AmdR300Surfaces::program(uint32_t index, const Slot& slot) {
  const uint32_t base = index * surface_reg::kStride;
  if (slot.used) {
    access_.write(surface_reg::kLowerBound0 + base, slot.lower);
    access_.write(surface_reg::kUpperBound0 + base, slot.upper);
    access_.write(surface_reg::kInfo0 + base, slot.info);
  } else {
    access_.write(surface_reg::kInfo0 + base, 0);
    access_.write(surface_reg::kLowerBound0 + base, 0);
    access_.write(surface_reg::kUpperBound0 + base, 0);
  }
}

SurfaceStatus AmdR300Surfaces::allocate(const SurfaceDesc& desc, uint32_t* slot_out) {
  uint32_t info = 0;
  if (!encode_info(desc, &info)) [[unlikely]] return SurfaceStatus::BadDescription;
  const uint32_t lower = static_cast<uint32_t>(desc.offset);
  const uint32_t upper = static_cast<uint32_t>(desc.offset + desc.size - 1);
  kernel::ScopedMutex guard(lock_);
  uint32_t free_index = surface_reg::kCount;
  for (uint32_t i = 0; i < surface_reg::kCount; ++i) {
    const Slot& s = slots_[i];
    if (!s.used) {
      free_index = free_index == surface_reg::kCount ? i : free_index;
      continue;
    }
    if (lower <= s.upper && s.lower <= upper) [[unlikely]] return SurfaceStatus::Overlaps;
  }
  if (free_index == surface_reg::kCount) return SurfaceStatus::Full;
  Slot& slot = slots_[free_index];
  slot.used = true, slot.lower = lower, slot.upper = upper, slot.info = info;
  program(free_index, slot);
  *slot_out = free_index;
  return SurfaceStatus::Ok;
}

SurfaceStatus AmdR300Surfaces::free(uint32_t index) {
  kernel::ScopedMutex guard(lock_);
  if (index >= surface_reg::kCount || !slots_[index].used) [[unlikely]] return SurfaceStatus::NotAllocated;
  slots_[index] = Slot();
  program(index, slots_[index]);
  return SurfaceStatus::Ok;
}

void AmdR300Surfaces::resume() {
  kernel::ScopedMutex guard(lock_);
  for (uint32_t i = 0; i < surface_reg::kCount; ++i) program(i, slots_[i]);
}

uint32_t AmdR300Surfaces::in_use() const {
  kernel::ScopedMutex guard(lock_);
  uint32_t count = 0;
  for (const Slot& s : slots_) count += s.used;
  return count;
}

}  // namespace hardware::amd_r300

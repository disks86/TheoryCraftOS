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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGem.hpp"

namespace hardware::nv_tegra {

bool NvTegraBuffer::create(allocators::IAllocator& allocator, uint64_t bytes, driver::DmaZone zone, uint64_t mmap_offset) {
  if (bytes == 0 || bytes > ~uint64_t{0} - (kGemPageBytes - 1)) [[unlikely]] return false;
  const uint64_t rounded = (bytes + kGemPageBytes - 1) & ~(kGemPageBytes - 1);
  if (!memory_.allocate(allocator, rounded, kGemPageBytes, zone)) [[unlikely]] return false;
  mmap_offset_ = mmap_offset;
  return true;
}

NvTegraTiling NvTegraBuffer::tiling() {
  kernel::ScopedMutex guard(mutex_);
  return tiling_;
}

void NvTegraBuffer::set_tiling(const NvTegraTiling& tiling) {
  kernel::ScopedMutex guard(mutex_);
  tiling_ = tiling;
}

uint32_t NvTegraBuffer::flags() {
  kernel::ScopedMutex guard(mutex_);
  return flags_;
}

void NvTegraBuffer::set_flags(uint32_t flags) {
  kernel::ScopedMutex guard(mutex_);
  flags_ = flags;
}

}  // namespace hardware::nv_tegra

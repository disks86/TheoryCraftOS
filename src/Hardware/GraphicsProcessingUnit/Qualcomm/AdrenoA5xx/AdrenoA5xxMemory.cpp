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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxMemory.hpp"

namespace hardware::adreno_a5xx {

bool AdrenoA5xxGpuBuffer::create(allocators::IAllocator& allocator, IAdrenoA5xxGpuMap& map, uint64_t bytes, uint32_t flags, uint64_t alignment) {
  if (mapped_) [[unlikely]] return false;
  if (!buffer_.allocate(allocator, bytes, alignment)) [[unlikely]] return false;
  buffer_.clean();   // the zeros reach memory before the GPU can see the buffer
  uint64_t iova = 0;
  if (!map.map(buffer_, flags, &iova)) [[unlikely]] {
    buffer_.release();
    return false;
  }
  iova_ = iova;
  mapped_ = true;
  return true;
}

bool AdrenoA5xxGpuBuffer::release(IAdrenoA5xxGpuMap& map) {
  if (!mapped_) {
    buffer_.release();
    return true;
  }
  if (!map.unmap(iova_)) [[unlikely]] return false;
  mapped_ = false;
  iova_ = 0;
  buffer_.release();
  return true;
}

}  // namespace hardware::adreno_a5xx

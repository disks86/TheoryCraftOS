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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGp.hpp"

namespace hardware::mali_utgard {

namespace {
constexpr uint64_t kBelow4G = uint64_t{1} << 32;
bool below_4g(const driver::DmaBuffer& memory) { return memory.bus() < kBelow4G && memory.size() <= kBelow4G - memory.bus(); }
}  // namespace

bool create_buffer(allocators::IAllocator& allocator, MaliUtgardAddressSpace& space, uint64_t bytes, MaliUtgardBuffer* out, TouchedPages* touched) {
  out->va = 0;
  out->space = nullptr;
  if (bytes == 0 || bytes > kBelow4G || !space.ready()) [[unlikely]] return false;
  if (!out->memory.allocate(allocator, bytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return false;
  if (!below_4g(out->memory) || !space.map(out->memory, kPageDefault, &out->va, touched)) [[unlikely]] {
    out->memory.release();
    out->va = 0;
    return false;
  }
  out->space = &space;
  return true;
}

void destroy_buffer(MaliUtgardBuffer& buffer, TouchedPages* touched) {
  if (!buffer.valid()) return;
  if (buffer.space) (void)buffer.space->release(buffer.va, touched);
  buffer.memory.release();
  buffer.va = 0;
  buffer.space = nullptr;
}

bool MaliUtgardHeap::create(allocators::IAllocator& allocator, MaliUtgardAddressSpace& space, uint64_t bytes, TouchedPages* touched) {
  destroy(touched);
  if (!space.ready() || bytes > kBelow4G - kPageBytes) [[unlikely]] return false;
  uint64_t rounded = (bytes + kPageBytes - 1) & ~uint64_t{kPageBytes - 1};
  rounded = rounded < kHeapInitialBytes ? kHeapInitialBytes : rounded;
  uint32_t va = 0;
  if (!space.reserve(rounded, kPageBytes, &va)) [[unlikely]] return false;
  allocator_ = &allocator;
  space_ = &space;
  va_ = va;
  size_ = static_cast<uint32_t>(rounded);
  backed_ = 0;
  if (!grow_to(kHeapInitialBytes, touched)) [[unlikely]] {
    (void)space.release(va, touched);
    allocator_ = nullptr;
    space_ = nullptr;
    va_ = size_ = 0;
    return false;
  }
  return true;
}

bool MaliUtgardHeap::grow_to(uint32_t backed_bytes, TouchedPages* touched) {
  if (!space_ || backed_bytes <= backed_ || backed_bytes > size_ || (backed_bytes & (kPageBytes - 1)) != 0 || piece_count_ == kMaxPieces) [[unlikely]]
    return false;
  driver::DmaBuffer& piece = pieces_[piece_count_];
  if (!piece.allocate(*allocator_, backed_bytes - backed_, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return false;
  if (!below_4g(piece) || !space_->map_at(va_ + backed_, piece.bus(), backed_bytes - backed_, kPageDefault, touched)) [[unlikely]] {
    piece.release();
    return false;
  }
  ++piece_count_;
  backed_ = backed_bytes;
  return true;
}

void MaliUtgardHeap::destroy(TouchedPages* touched) {
  if (!space_) return;
  (void)space_->release(va_, touched);
  for (uint32_t i = 0; i < piece_count_; ++i) pieces_[i].release();
  piece_count_ = 0;
  allocator_ = nullptr;
  space_ = nullptr;
  va_ = size_ = backed_ = 0;
}

}  // namespace hardware::mali_utgard

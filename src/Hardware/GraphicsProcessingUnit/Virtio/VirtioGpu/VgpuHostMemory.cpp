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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuHostMemory.hpp"

namespace hardware::virtio_gpu {

namespace {
// The one place where the mapped address becomes a pointer: the mapper returned a mapping of exactly [address, address + length) for the
// kernel, which stays mapped for the kernel's lifetime (IRegisterMapper has no unmap).
ByteView view_of(const MmioRegion& region) {
  return ByteView(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(region.address())), region.length());
}
}  // namespace

bool VgpuHostMemory::map(IRegisterMapper& mapper, const VgpuBlobMapping& mapping, uint64_t bytes) {
  view_ = ByteView();
  if (bytes == 0 || bytes > mapping.bytes || mapping.physical == 0) [[unlikely]] return false;
  MmioRegion region;
  bool ok = false;
  switch (mapping.caching) {
    case VgpuCaching::Cached:
      ok = mapper.map_cached(mapping.physical, bytes, &region);
      break;
    case VgpuCaching::Uncached:
      ok = mapper.map_uncached(mapping.physical, bytes, &region) || mapper.map_registers(mapping.physical, bytes, &region);
      break;
    case VgpuCaching::WriteCombined:
      ok = mapper.map_registers(mapping.physical, bytes, &region);
      if (ok) (void)mapper.combine_writes(mapping.physical, bytes);   // uncached if refused: slower, never incoherent
      break;
  }
  if (!ok || region.length() < bytes || region.address() == 0) [[unlikely]] return false;
  view_ = view_of(region).first(bytes);
  caching_ = mapping.caching;
  return true;
}

namespace {
// Memory mapped uncached may be Device memory on Arm, where an unaligned or multi-word access (what memmove does) faults: such copies go
// byte by byte up to an aligned address and then as aligned 32-bit words. Cached mappings are plain memory and use the view copy.
void copy_words(ByteView to, ConstByteView from) {
  uint64_t i = 0;
  const uint64_t n = to.size();
  const uintptr_t to_at = reinterpret_cast<uintptr_t>(to.data()), from_at = reinterpret_cast<uintptr_t>(from.data());
  if (((to_at ^ from_at) & 3u) == 0) {
    for (; i < n && ((to_at + i) & 3u) != 0; ++i) to[i] = from[i];
    for (; n - i >= 4; i += 4) {
      // Safe: both addresses are 4-byte aligned here (same misalignment, advanced to a multiple of 4) and inside their views.
      const uint32_t word = __atomic_load_n(reinterpret_cast<const uint32_t*>(from.subview(i, 4).data()), __ATOMIC_RELAXED);
      __atomic_store_n(reinterpret_cast<uint32_t*>(to.subview(i, 4).data()), word, __ATOMIC_RELAXED);
    }
  }
  for (; i < n; ++i) to[i] = from[i];
}

}  // namespace

bool VgpuHostMemory::read(uint64_t offset, ByteView out) const {
  if (offset > view_.size() || out.size() > view_.size() - offset) [[unlikely]] return false;
  const ConstByteView from = ConstByteView(view_).subview(offset, out.size());
  if (caching_ == VgpuCaching::Cached) (void)out.copy_from(from);
  else copy_words(out, from);
  return true;
}

bool VgpuHostMemory::write(uint64_t offset, ConstByteView in) const {
  if (offset > view_.size() || in.size() > view_.size() - offset) [[unlikely]] return false;
  const ByteView to = view_.subview(offset, in.size());
  if (caching_ == VgpuCaching::Cached) (void)to.copy_from(in);
  else copy_words(to, in);
  return true;
}

}  // namespace hardware::virtio_gpu

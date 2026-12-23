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

// The CPU's view of a mapped host blob (docs/Hardware/Virtual/VirtioGpu.md section 9 "Mapping host memory", step 3): the range MAP_BLOB placed in the
// host-visible window, mapped for the kernel with the caching the device answered in map_info. Shared pages of the context-type protocols (the DRM
// native-context control page, the Venus rings) live there; the host reads and writes them while the CPU does.
//
// Caching (section 9 step 3): CACHED (and NONE, which the Linux driver maps cached) through IRegisterMapper::map_cached, UNCACHED through
// map_uncached (or map_registers, which maps device memory uncached), WC through map_registers with combine_writes asked for. A cached mapping
// that cannot be had is refused rather than replaced by an uncached one: the host writes the memory through its own cached mapping, and on Arm an
// uncached guest alias of cacheable host memory can read stale lines (the attribute mismatch of the Arm architecture).
//
// The view is a ByteView over the mapping, so every access goes through the bounds-checked accessors of VgpuShared.hpp (atomics with acquire and
// release order, naturally aligned). The mapping is never unmapped: IRegisterMapper has no unmap, and the window range is the blob's until the
// device answers UNMAP_BLOB, after which the view must not be used (the owner drops it before unmapping the blob).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuBlobs.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::virtio_gpu {

class VgpuHostMemory {
 public:
  constexpr VgpuHostMemory() = default;
  // Maps the first `bytes` of `mapping` (at most mapping.bytes). False: no view (the mapper refused the caching the device asked for).
  [[nodiscard]] bool map(IRegisterMapper& mapper, const VgpuBlobMapping& mapping, uint64_t bytes);
  void drop() { view_ = ByteView(); }
  bool valid() const { return !view_.empty(); }
  ByteView view() const { return view_; }
  uint64_t size() const { return view_.size(); }
  VgpuCaching caching() const { return caching_; }

  // Copies [offset, offset + out.size()) out of the shared memory; false (nothing copied) if it does not lie inside.
  [[nodiscard]] bool read(uint64_t offset, ByteView out) const;
  // Copies `in` to `offset`; false (nothing written) if it does not lie inside.
  [[nodiscard]] bool write(uint64_t offset, ConstByteView in) const;

 private:
  ByteView view_;
  VgpuCaching caching_ = VgpuCaching::Cached;
};

}  // namespace hardware::virtio_gpu

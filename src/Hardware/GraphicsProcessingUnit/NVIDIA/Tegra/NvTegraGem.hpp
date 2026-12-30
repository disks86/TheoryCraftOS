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

// A GEM object of the Tegra DRM interface (docs/Hardware/Nvidia/Tegra.md 9.1, 17.1): one block of device memory, its fake mmap offset, its tiling and
// its flags. Every buffer is physically contiguous (a driver::DmaBuffer). Without an IOMMU it lies within the DMA mask of the devices that use it (9.1) and
// the IOVA an engine sees is its bus address; with the shared domain (NvTegraIovaSpace) it is also mapped there, below the carveout, for as long as it
// lives, and the clients attached to that domain see it at shared_iova(). (A buffer mapped into a process's memory context is mapped there by the
// channel mapping, not here.) The shared domain must outlive its buffers.
//
// Objects are shared (SharedPointer): a file's handle, a channel mapping and a job in flight each hold one, so a buffer outlives its handle while the
// hardware may still read it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraIommu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraModifiers.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::nv_tegra {

inline constexpr uint64_t kGemPageBytes = 4096;
// DRM's fake mmap offsets start above the first 4 GiB (DRM_FILE_PAGE_OFFSET_START on a 64-bit kernel).
inline constexpr uint64_t kGemMmapOffsetStart = 0x100000000ull;
inline constexpr uint64_t kGemMmapOffsetEnd = 1ull << 62;

class NvTegraBuffer {
 public:
  NvTegraBuffer() = default;
  NvTegraBuffer(const NvTegraBuffer&) = delete;
  NvTegraBuffer& operator=(const NvTegraBuffer&) = delete;

  // `bytes` rounded up to whole pages, zeroed, in `zone`, and mapped into `shared` when it is given and ready. False: out of device memory or of shared
  // IOVA space (nothing kept).
  [[nodiscard]] bool create(allocators::IAllocator& allocator, uint64_t bytes, driver::DmaZone zone, uint64_t mmap_offset, NvTegraIovaSpace* shared = nullptr);

  uint64_t size() const { return memory_.size(); }
  uint64_t bus() const { return memory_.bus(); }
  bool in_shared_domain() const { return shared_.mapped(); }
  uint64_t shared_iova() const { return shared_.iova(); }
  // The address a client sees: in the shared domain if the client is attached to it (and the buffer is mapped there), else the bus address.
  uint64_t device_address(bool client_in_shared_domain) const { return client_in_shared_domain && shared_.mapped() ? shared_.iova() : memory_.bus(); }
  ByteView view() { return memory_.view(); }
  ConstByteView view() const { return memory_.view(); }
  uint64_t mmap_offset() const { return mmap_offset_; }
  // The CPU wrote, a device will read; a device wrote, the CPU will read.
  void clean() { memory_.clean(); }
  void invalidate() { memory_.invalidate(); }

  NvTegraTiling tiling();
  void set_tiling(const NvTegraTiling& tiling);
  uint32_t flags();   // kGemBottomUp
  void set_flags(uint32_t flags);

 private:
  driver::DmaBuffer memory_;
  NvTegraIovaMapping shared_;   // (after memory_: unmapped before the memory goes)
  uint64_t mmap_offset_ = 0;
  kernel::Mutex mutex_;   // tiling and flags (several files may share the object)
  NvTegraTiling tiling_;
  uint32_t flags_ = 0;
};

}  // namespace hardware::nv_tegra

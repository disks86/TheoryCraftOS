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
// System memory the GPU reaches through VMID 0 (docs/Hardware/AMD/VolcanicIslandsPolaris.md 10.1: "ring buffers ... in GPU-visible
// memory mapped through VMID 0"; 8.3: the firmware buffer and the table of contents in GPU memory): one zeroed DMA block mapped into the
// GART as System | Snooped | Readable | Writeable. The GPU address is the GART address; the block is unmapped and freed by release() or
// the destructor. Also the dword accessors for memory the device writes (write-back slots, fences) and the CPU fills (rings, IBs).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisVm.hpp"

namespace hardware::amd_polaris {

class AmdPolarisGartBuffer {
 public:
  AmdPolarisGartBuffer() = default;
  ~AmdPolarisGartBuffer() { release(); }
  AmdPolarisGartBuffer(const AmdPolarisGartBuffer&) = delete;
  AmdPolarisGartBuffer& operator=(const AmdPolarisGartBuffer&) = delete;

  // `bytes` is rounded up to whole 4 KiB pages. OutOfMemory (no DMA memory), NoSpace (the GART window is full), or the GART's map error;
  // nothing is kept on failure.
  [[nodiscard]] VmResult allocate(allocators::IAllocator& allocator, AmdPolarisGart& gart, uint64_t bytes,
                                  driver::DmaZone zone = driver::DmaZone::Anywhere);
  void release();

  bool valid() const { return gart_ != nullptr; }
  ByteView view() const { return block_.view(); }
  uint64_t size() const { return block_.size(); }
  uint64_t gpu_address() const { return gpu_address_; }   // the GART (MC) address
  uint64_t bus() const { return block_.bus(); }
  // The GPU address of byte `offset` (inside the block).
  uint64_t gpu_address(uint64_t offset) const { return gpu_address_ + offset; }

 private:
  driver::DmaBuffer block_;
  AmdPolarisGart* gart_ = nullptr;
  uint64_t gpu_address_ = 0;
};

// One dword of device-shared memory at byte `offset` of `view` (4-byte aligned, inside the view): a 32-bit access the compiler may not
// split, cache or reorder (acquire on load, release on store). A misaligned or outside offset reads 0 and writes nothing.
uint32_t load_shared_dword(ByteView view, uint64_t offset);
void store_shared_dword(ByteView view, uint64_t offset, uint32_t value);

}  // namespace hardware::amd_polaris

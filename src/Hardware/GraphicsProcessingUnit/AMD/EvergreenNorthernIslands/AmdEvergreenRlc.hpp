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

// The two RLC buffers of the IGPs (docs/Hardware/AMD/EvergreenNorthernIslands.md 8.3): the register save/restore list and the
// clear-state buffer, built from the GoldenRegisters companion (sections 3 and 5) into memory the GPU reads (little-endian dwords).
// The builders write into a caller's view; AmdEvergreenRlcBuffers allocates both and keeps them for the RLC's lifetime.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMicrocode.hpp"

namespace hardware::amd_evergreen {

// The register list of the chip (Sumo list for Palm/Sumo/Sumo2, Trinity list for Aruba) and the clear-state extents (Evergreen
// sections for Palm/Sumo/Sumo2, Cayman sections for Aruba); empty on discrete chips.
ArrayView<const uint32_t> rlc_save_restore_list(const AmdEvergreenChip& chip);
ArrayView<const tables::ClearExtent> rlc_clear_state_extents(const AmdEvergreenChip& chip);

// Save/restore: (3 * ceil(n / 2) + 1) dwords. Pair k at dword 3k as ((reg[2k+1] >> 2) << 16) | (reg[2k] >> 2), the two save slots after
// it left as they are (zero in a new buffer), the end marker 0 at dword 3 * ceil(n / 2).
uint64_t save_restore_buffer_bytes(ArrayView<const uint32_t> registers);
[[nodiscard]] bool build_save_restore_buffer(ArrayView<const uint32_t> registers, ByteView out);

// Clear state: (3E + 2 + sum of counts) dwords for E extents, at GPU address `gpu_address` (see 8.3 for the layout). False when `out`
// is too small, an extent has no values, or an address would not fit (the data area must lie below 2^32 above the upper half
// written in dword 0, as the RLC reads one upper half for all extents).
uint64_t clear_state_buffer_bytes(ArrayView<const tables::ClearExtent> extents);
[[nodiscard]] bool build_clear_state_buffer(ArrayView<const tables::ClearExtent> extents, uint64_t gpu_address, ByteView out);

// Both buffers of an IGP, page-aligned. `gpu_address_of` maps the CPU view to the address the GPU uses (the carve-out on an IGP; a test
// passes its own).
class AmdEvergreenRlcBuffers {
 public:
  AmdEvergreenRlcBuffers() = default;
  AmdEvergreenRlcBuffers(const AmdEvergreenRlcBuffers&) = delete;
  AmdEvergreenRlcBuffers& operator=(const AmdEvergreenRlcBuffers&) = delete;

  using GpuAddressOf = uint64_t (*)(const void* context, const driver::DmaBuffer& buffer);
  // False (and nothing kept) on a discrete chip, when memory runs out or a builder refuses.
  [[nodiscard]] bool create(const AmdEvergreenChip& chip, allocators::IAllocator& allocator, GpuAddressOf gpu_address_of,
                            const void* context);
  void release();
  bool valid() const { return save_restore_.valid() && clear_state_.valid(); }
  RlcBufferAddresses addresses() const { return addresses_; }
  ConstByteView save_restore() const { return save_restore_.view(); }
  ConstByteView clear_state() const { return clear_state_.view(); }

 private:
  driver::DmaBuffer save_restore_;
  driver::DmaBuffer clear_state_;
  RlcBufferAddresses addresses_;
};

}  // namespace hardware::amd_evergreen

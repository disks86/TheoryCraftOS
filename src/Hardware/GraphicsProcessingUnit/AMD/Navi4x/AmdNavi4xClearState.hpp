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

// The RLC clear-state buffer of docs/Hardware/AMD/Navi4x.md 7.3.3 and 7.3.1 step 4: a little-endian dword stream (the number of runs,
// then per run the register count, the dword index of the first context register and the values) built from the GFX12 extents of
// Navi4x.Structures.md section 5 (AmdNavi4xClearStateTables.hpp, generated), placed in video memory the CPU can reach through the
// frame-buffer BAR, flushed through HDP and handed to the RLC (RLC_CSIB_ADDR_HI/LO and RLC_CSIB_LENGTH in bytes).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xClearStateTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi4x {

// 1 + per extent (2 + registers): 75 dwords for GFX12.
constexpr uint32_t clear_state_dwords() {
  uint32_t n = 1;
  for (const ClearStateExtent& e : kClearStateExtents) n += 2 + e.count;
  return n;
}
inline constexpr uint32_t kClearStateDwords = clear_state_dwords();
inline constexpr uint32_t kClearStateBytes = kClearStateDwords * 4;

// The stream into `out` (at least kClearStateDwords). False, with nothing written, when `out` is shorter.
[[nodiscard]] bool build_clear_state(ArrayView<uint32_t> out);

// The buffer in video memory. Not synchronised: the graphics bring-up owns it.
class AmdNavi4xClearState {
 public:
  // Allocates one page of video memory below the end of `aperture` (the CPU-visible part), writes the stream through the aperture and
  // flushes HDP. kNoRoom when the allocator's place is not CPU-visible or the allocator is full (nothing kept then).
  [[nodiscard]] MemoryStatus place(AmdNavi4xMmio& mmio, AmdNavi4xVram& vram, driver::IRegisterSpace& aperture, const MemoryPlan& plan,
                                   const HdpRemap& hdp);
  // 7.3.1 step 4: RLC_CSIB_ADDR_HI/LO = the buffer's MC address, RLC_CSIB_LENGTH = kClearStateBytes. False before place().
  [[nodiscard]] bool program(AmdNavi4xMmio& mmio) const;
  // The page given back to `vram`.
  void release(AmdNavi4xVram& vram);

  bool placed() const { return placed_; }
  uint64_t vram_offset() const { return offset_; }
  uint64_t gpu_address() const { return gpu_address_; }

 private:
  uint64_t offset_ = 0, gpu_address_ = 0;
  bool placed_ = false;
};

}  // namespace hardware::amd_navi4x

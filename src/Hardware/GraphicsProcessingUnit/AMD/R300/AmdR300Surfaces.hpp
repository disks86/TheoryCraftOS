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

// The eight surface registers of an R300-R500 Radeon (docs/Hardware/AMD/R300.md 9.7): a CPU view of a tiled or byte-swapped buffer
// through the frame-buffer aperture. A surface covers [offset, offset + size) of video memory (relative to the frame-buffer start, in
// 4 KiB units); its info word holds the pitch in units of 8 pixels (bits 12:0, the R300-and-later encoding), macro tiling (bit 16),
// micro tiling (bit 17) and the byte swaps of aperture 0 (bits 21:20) and aperture 1 (bits 23:22). Freeing writes 0 to all three.
//
// Thread-safe (one lock over the slot table). The slots are kept, so resume() can program them again after the chip lost them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_r300 {

namespace surface_reg {
inline constexpr uint32_t kSurfaceCntl = 0x0B00;
inline constexpr uint32_t kLowerBound0 = 0x0B04, kUpperBound0 = 0x0B08, kInfo0 = 0x0B0C, kStride = 16, kCount = 8;
inline constexpr uint32_t kPitchMask = 0x1FFFu, kMacroTiled = 1u << 16, kMicroTiled = 1u << 17;
inline constexpr uint32_t kAperture0SwapShift = 20, kAperture1SwapShift = 22;
inline constexpr uint64_t kGranule = 4096;
}  // namespace surface_reg

// Byte swap of an aperture (bit 20/22: 16-bit swap, bit 21/23: 32-bit swap).
enum class SurfaceSwap : uint8_t { None = 0, Swap16 = 1, Swap32 = 2 };

struct SurfaceDesc {
  uint64_t offset = 0;          // from the frame-buffer start; 4 KiB aligned
  uint64_t size = 0;            // a non-zero multiple of 4 KiB
  uint32_t pitch_pixels = 0;    // a multiple of 8, at most 8 * 0x1FFF
  bool macro_tiled = false;
  bool micro_tiled = false;
  SurfaceSwap swap_aperture0 = SurfaceSwap::None;
  SurfaceSwap swap_aperture1 = SurfaceSwap::None;
};

enum class SurfaceStatus : uint8_t { Ok, BadDescription, Overlaps, Full, NotAllocated };

class AmdR300Surfaces {
 public:
  explicit AmdR300Surfaces(AmdR300Access& access) : access_(access) {}

  // The info word for a description; false when it breaks a rule above (nothing is encoded).
  [[nodiscard]] static bool encode_info(const SurfaceDesc& desc, uint32_t* info);

  // Programs a free slot (bounds first, then the info word). Overlaps: another surface covers part of the range.
  [[nodiscard]] SurfaceStatus allocate(const SurfaceDesc& desc, uint32_t* slot);
  // Info, then the bounds, written 0.
  [[nodiscard]] SurfaceStatus free(uint32_t slot);
  // After resume or a reset: every allocated slot programmed again, the free ones cleared.
  void resume();
  uint32_t in_use() const;

 private:
  struct Slot {
    bool used = false;
    uint32_t lower = 0, upper = 0, info = 0;
  };
  void program(uint32_t index, const Slot& slot);

  AmdR300Access& access_;
  mutable kernel::Mutex lock_;
  Slot slots_[surface_reg::kCount];
};

}  // namespace hardware::amd_r300

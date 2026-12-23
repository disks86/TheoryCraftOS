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

// The HVS's on-chip memories (docs/Hardware/Broadcom/Vc4Display.md section 9): the display-list SRAM, the line buffer (LBM) and, on BCM2712, the unified
// prefetch memory (UPM) with its 32 handles. Allocators only: nothing here touches a register. Not synchronized: the HVS owner serializes (commits run one
// at a time).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::vc4_display {

// Words 0..31 hold the firmware's boot list, which keeps the screen up until the OS replaces it: never handed out (sections 7.2, 8, 16).
inline constexpr uint32_t kBootloaderDlistEnd = 32;
// GEN6 DISPx_LPTRS.HEADE is 12 bits: a channel list must start below word 4096.
inline constexpr uint32_t kGen6HeadLimit = 4096;
// How many display-list allocations may live at once: three channel lists, old and new, plus the filter kernels, with room to spare.
inline constexpr uint32_t kDlistAllocations = 64;

class DlistAllocator {
 public:
  // [32, words) usable. False if `words` leaves nothing after the reserved words.
  [[nodiscard]] bool reset(uint32_t words);
  // `count` words anywhere; empty when the SRAM is full (an ordinary outcome: the commit is refused).
  [[nodiscard]] Optional<uint32_t> allocate(uint32_t count);
  // `count` words starting below `limit` (a GEN6 channel list: kGen6HeadLimit).
  [[nodiscard]] Optional<uint32_t> allocate_below(uint32_t count, uint32_t limit);
  [[nodiscard]] bool release(uint32_t start);
  uint32_t words() const { return words_; }
  uint32_t free_words() const { return static_cast<uint32_t>(ranges_.free_bytes()); }
  uint32_t allocation_count() const { return ranges_.allocation_count(); }

 private:
  RangeAllocator<kDlistAllocations> ranges_;
  uint32_t words_ = 0;
};

// The line buffer: GEN4 48 Ki words with 32-word alignment, GEN5 60 Ki words with 64-word alignment, GEN6 1024 units (section 7.2 step 3, 7.3 step 3,
// section 9).
class LbmAllocator {
 public:
  [[nodiscard]] bool reset(const ChipInfo& chip);
  [[nodiscard]] Optional<uint32_t> allocate(uint32_t units);
  [[nodiscard]] bool release(uint32_t start);
  uint32_t units() const { return units_; }
  uint32_t free_units() const { return static_cast<uint32_t>(ranges_.free_bytes()); }

 private:
  RangeAllocator<kDlistAllocations> ranges_;
  uint32_t units_ = 0, alignment_ = 1;
};

// BCM2712 UPM: 1024 * 256 bytes in 256-byte units, and the pool of handles 1..32 (section 7.3 step 3, section 9).
inline constexpr uint32_t kUpmUnitBytes = 256;
inline constexpr uint32_t kUpmUnits = 1024;
inline constexpr uint32_t kUpmHandles = 32;
class UpmAllocator {
 public:
  void reset();
  // An allocation of `bytes` (a multiple of 256 from upm_size()); the start in 256-byte units.
  [[nodiscard]] Optional<uint32_t> allocate(uint32_t bytes);
  [[nodiscard]] bool release(uint32_t start_units);
  // A handle 1..32; empty when all are taken.
  [[nodiscard]] Optional<uint32_t> take_handle();
  [[nodiscard]] bool give_handle(uint32_t handle);
  uint32_t handles_in_use() const { return static_cast<uint32_t>(__builtin_popcount(handles_)); }
  uint32_t free_units() const { return static_cast<uint32_t>(ranges_.free_bytes()); }

 private:
  RangeAllocator<kUpmHandles + 8> ranges_;
  uint32_t handles_ = 0;   // bit h - 1 set: handle h in use
};

// --- Sizes (section 9 and Vc4Display.Downstream.md section 4)

enum class Filter : uint8_t { None, Ppf, Tpz };

// What the LBM size of a plane depends on. Channel 0 is luma (or RGB), channel 1 chroma (YUV only).
struct LbmPlane {
  bool yuv = false;
  bool yuv444 = false;              // YUV444/YVU444: the downstream rule doubles the chroma width
  bool format_has_alpha = false;
  bool plane_alpha_opaque = true;
  uint32_t hsub = 1;                // chroma subsampling of the format (1 or 2)
  uint32_t src_w[2] = {0, 0};       // integer source width (span) per channel in luma pixels: the GEN6 formulas divide channel 1 by hsub themselves
  uint32_t crtc_w = 0;              // destination width
  Filter h[2] = {Filter::None, Filter::None};
  Filter v[2] = {Filter::None, Filter::None};
};

// GEN4/GEN5 (section 9): 0 when no channel scales vertically, else LBM words (the allocator aligns).
uint32_t lbm_size_gen45(Generation generation, const LbmPlane& plane);
// GEN6 in LBM units: mainline's formula (never halving, as both drivers do in effect) or the Raspberry Pi kernel's corrected one.
enum class LbmRule : uint8_t { Mainline, Downstream };
uint32_t lbm_size_gen6(const LbmPlane& plane, LbmRule rule);

// GEN6 UPM bytes for a plane of `stride` bytes per line with BUFF_SIZE `buffer_size_code` (0 = 2 lines, as Linux uses): section 9. Empty if it does not fit
// in the UPM at all.
[[nodiscard]] Optional<uint32_t> upm_size(uint32_t stride, uint32_t buffer_size_code);

}  // namespace hardware::vc4_display

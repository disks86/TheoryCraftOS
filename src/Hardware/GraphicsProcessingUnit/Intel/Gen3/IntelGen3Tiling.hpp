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

// Tiling, fences and swizzling of Gen2/Gen3 (docs/Hardware/Intel/Gen3.md 5.1, 9.3, 9.4, 9.5): tile shapes per chip, the allocator's
// pitch and size rules, the fence register encodings of both generations, fence allocation with least-recently-used stealing, the bit-6
// swizzle detection and the bit-17 fix-up.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Memory.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen3 {

enum class Tiling : uint8_t { None, X, Y };

struct TileShape {
  uint32_t width = 0;    // bytes
  uint32_t height = 0;   // rows
  uint32_t bytes = 0;
};
// 9.3 table. None gives width 64 (the untiled pitch alignment) and height 2.
TileShape tile_shape(const Chip& chip, Tiling tiling);

struct SurfaceLayout {
  Tiling tiling = Tiling::None;   // None when the rules of 9.3 made a requested tiling untiled
  uint32_t pitch = 0;
  uint32_t height = 0;            // rows after alignment
  uint64_t bytes = 0;             // object size
  uint64_t fence_bytes = 0;       // the binding a tiled object needs (power of two, at least the minimum fence); 0 untiled
};
// 9.3 rules 1 to 5 for a surface of `pitch` bytes per row and `height` rows. False for 0 or a size that overflows.
[[nodiscard]] bool surface_layout(const Chip& chip, Tiling tiling, uint32_t pitch, uint32_t height, bool relaxed_fencing, SurfaceLayout* out);
// The smallest fence region (power of two, at least 1 MiB on Gen3 / 512 KiB on Gen2) that covers `bytes`; 0 if none of the register can.
uint64_t fence_region_bytes(const Chip& chip, uint64_t bytes);

// 5.1: the fence register value for a region of the aperture. False when the constraints of 5.1 and 9.3 are not met: power-of-two
// size at least the minimum, start aligned to the size, inside the field ranges (256 MiB on Gen3, 128 MiB on Gen2), pitch a power of two
// and a multiple of the tile width, at most 8192, within the pitch field (4 on Gen3, 6 on Gen2), Y tiling not on 85x as a render target
// (that is the caller's choice: fences themselves allow it).
[[nodiscard]] bool fence_encode(const Chip& chip, uint64_t start, uint64_t bytes, Tiling tiling, uint32_t pitch, uint32_t* value);

// What a stolen fence's previous owner must do (9.4 step 2).
class IIntelGen3FenceOwner {
 public:
  // Wait until the owner is idle on the GPU and drop its CPU mappings through the aperture. False if it could not (the fence is not
  // taken then).
  [[nodiscard]] virtual bool revoke_fence(uint32_t owner) = 0;

 protected:
  constexpr IIntelGen3FenceOwner() = default;
  ~IIntelGen3FenceOwner() = default;
};

// 9.4. Not synchronized: the memory manager that owns the buffers serializes its calls.
class IntelGen3Fences {
 public:
  static constexpr uint32_t kMaxFences = 16;
  static constexpr uint32_t kNoOwner = 0;

  IntelGen3Fences(const Chip& chip, driver::IRegisterSpace& mmio, IIntelGen3FenceOwner& owners) : chip_(chip), mmio_(mmio), owners_(owners) {}

  // A fence for `owner` (not kNoOwner) with register value `value` (from fence_encode). An owner that already has one gets it rewritten.
  // Busy when every fence is pinned or no owner gave its fence up, Dead when the register reads all-ones after the write.
  [[nodiscard]] Status acquire(uint32_t owner, uint32_t value, uint32_t* index);
  // Writes 0 and frees the fence of `owner`. Nothing if it has none.
  void release(uint32_t owner);
  // A pinned fence is never stolen (a scanout buffer, a fence a command in flight uses).
  void pin(uint32_t index);
  void unpin(uint32_t index);
  // Marks the fence of `owner` most recently used.
  void touch(uint32_t owner);
  // After a reset or resume: every fence register rewritten from the software copy (the registers are lost).
  [[nodiscard]] Status restore();

  uint32_t count() const { return chip_.fence_count(); }
  uint32_t owner_of(uint32_t index) const { return index < kMaxFences ? slots_[index].owner : kNoOwner; }
  uint32_t value_of(uint32_t index) const { return index < kMaxFences ? slots_[index].value : 0; }
  bool find(uint32_t owner, uint32_t* index) const;

 private:
  struct Slot {
    uint32_t owner = kNoOwner;
    uint32_t value = 0;
    uint64_t used = 0;
    uint32_t pins = 0;
  };
  [[nodiscard]] Status write(uint32_t index, uint32_t value);

  Chip chip_;
  driver::IRegisterSpace& mmio_;
  IIntelGen3FenceOwner& owners_;
  Slot slots_[kMaxFences];
  uint64_t clock_ = 0;
};

// 9.5 swizzle codes.
enum class Swizzle : uint8_t { None = 0, Bit9 = 1, Bit9_10 = 2, Bit9_11 = 3, Bit9_10_11 = 4, Unknown = 5, Bit9_17 = 6, Bit9_10_17 = 7 };
struct SwizzleModes {
  Swizzle x = Swizzle::None;
  Swizzle y = Swizzle::None;
};
// 9.5 table: through the MCHBAR mirror of `mmio` (the window must be on: IntelGen3Mchbar).
SwizzleModes detect_swizzle(const Chip& chip, driver::IRegisterSpace& mmio);
// What user mode is told for a tiling (9.5: "unknown" is reported as none; the physical query gives the real code).
inline Swizzle reported_swizzle(Swizzle s) { return s == Swizzle::Unknown ? Swizzle::None : s; }
inline bool swizzle_uses_bit17(Swizzle s) { return s == Swizzle::Bit9_17 || s == Swizzle::Bit9_10_17; }

// The bit-17 fix-up of one 4 KiB page of a tiled object: the two 64-byte halves of every 128-byte span swapped. False for a view that
// is not a whole number of 128-byte spans.
[[nodiscard]] bool swap_bit17_halves(ByteView page);
// Records bit 17 of each page's bus address in `bits` (one bit per page, `bits` holds at least (pages + 63) / 64 words).
[[nodiscard]] bool record_bit17(ArrayView<const uint64_t> pages, ArrayView<uint64_t> bits);
// Whether page `index` moved across bit 17 since record_bit17.
bool bit17_changed(ArrayView<const uint64_t> bits, uint64_t index, uint64_t page_bus);

}  // namespace hardware::intel_gen3

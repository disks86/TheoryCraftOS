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

// Framebuffer modifiers (docs/Hardware/Nvidia/Tegra.md 17.4) and the GEM tiling modes they stand for (17.1 SET_TILING / GET_TILING).
//
//   const uint64_t modifier = modifier_16bx2_block(4);                  // block linear, 16 GOBs high
//   Optional<NvTegraTiling> tiling = tiling_of_modifier(modifier, soc);    // empty: not a layout this display can scan out
//   const uint64_t back = modifier_of_tiling(*tiling);
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_tegra {

inline constexpr uint64_t kModifierVendorNone = 0x00, kModifierVendorNvidia = 0x03;
constexpr uint64_t fourcc_mod_code(uint64_t vendor, uint64_t value) { return vendor << 56 | (value & 0x00FFFFFFFFFFFFFFull); }

inline constexpr uint64_t kModifierLinear = fourcc_mod_code(kModifierVendorNone, 0);
inline constexpr uint64_t kModifierTegraTiled = fourcc_mod_code(kModifierVendorNvidia, 1);   // Tegra 2/3/4 16x16-byte tiles
inline constexpr uint64_t kModifierSectorLayoutBit = 1ull << 22;                              // s & 1: 1 = desktop GPU sector layout

// DRM_FORMAT_MOD_NVIDIA_BLOCK_LINEAR_2D(c, s, g, k, h).
constexpr uint64_t modifier_block_linear_2d(uint64_t compression, uint64_t sector, uint64_t generation, uint64_t kind, uint64_t height) {
  return fourcc_mod_code(kModifierVendorNvidia, 0x10 | (height & 0xF) | (kind & 0xFF) << 12 | (generation & 3) << 20 | (sector & 1) << 22 |
                                                    (compression & 7) << 23 | ((sector >> 1) & 3) << 26);
}
// DRM_FORMAT_MOD_NVIDIA_16BX2_BLOCK(v), v = 0..5 (a block of 2^v GOBs).
constexpr uint64_t modifier_16bx2_block(uint64_t log2_height) { return modifier_block_linear_2d(0, 0, 0, 0, log2_height); }
inline constexpr uint32_t kMaxBlockHeightLog2 = 5;

// The GEM tiling modes (SET_TILING mode values).
enum class NvTegraTilingMode : uint8_t { Pitch = 0, Tiled = 1, Block = 2 };

struct NvTegraTiling {
  NvTegraTilingMode mode = NvTegraTilingMode::Pitch;
  uint32_t value = 0;              // Block: log2 of the block height in GOBs (0..5); 0 otherwise
  bool gpu_sector_layout = false;  // Tegra194: the desktop GPU sector layout (surface address bit 39)
  bool operator==(const NvTegraTiling& other) const {
    return mode == other.mode && value == other.value && gpu_sector_layout == other.gpu_sector_layout;
  }
};

// Whether the SoC's display can take the GPU sector layout bit (17.4: Tegra194).
constexpr bool supports_sector_layout(const NvTegraSocInfo& soc) { return soc.soc == NvTegraSoc::Tegra194; }

// The tiling a modifier names: LINEAR, TEGRA_TILED and 16BX2_BLOCK(0..5), with the sector-layout bit masked off first and accepted where the SoC has
// it. Empty for every other value (another vendor, a page kind, compression, a later GOB generation, a height above 5).
[[nodiscard]] Optional<NvTegraTiling> tiling_of_modifier(uint64_t modifier, const NvTegraSocInfo& soc);
// The modifier of a tiling (the inverse of the above for every tiling it returns).
uint64_t modifier_of_tiling(const NvTegraTiling& tiling);
// SET_TILING's (mode, value) checked: Pitch and Tiled need value 0, Block 0..5; empty for anything else (EINVAL).
[[nodiscard]] Optional<NvTegraTiling> tiling_of_mode(uint32_t mode, uint32_t value);

}  // namespace hardware::nv_tegra

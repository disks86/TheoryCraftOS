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

// Surface and LRZ layout of A5xx (docs/Hardware/Qualcomm/AdrenoA5xx.md 9): where each mip level and layer of a texture or render target lies, the
// pitch alignment written to descriptors, and the size and parts of the low-resolution Z buffer. Pure arithmetic on 64-bit values with every
// input range checked.
#pragma once
#include <stdint.h>

namespace hardware::adreno_a5xx {

enum class SurfaceKind : uint8_t { Texture2D, Array, Cube, Texture3D };

inline constexpr uint32_t kMaxSurfaceLevels = 15;     // A5XX_TEX_CONST MIPLVLS is 4 bits
inline constexpr uint32_t kMaxSurfaceExtent = 16384;
inline constexpr uint32_t kMaxSurfaceLayers = 2048;
inline constexpr uint32_t kLayerAlignment = 4096;
inline constexpr uint32_t kLinearLevelWidth = 16;     // narrower levels are linear even in a tiled surface
inline constexpr uint32_t k3dSliceRecomputeBytes = 0xf000;

struct SurfaceDesc {
  SurfaceKind kind = SurfaceKind::Texture2D;
  uint32_t width = 1, height = 1, depth = 1;   // depth: Texture3D only
  uint32_t layers = 1;                         // Array; Cube: a multiple of 6
  uint32_t levels = 1;
  uint32_t cpp = 4;                            // bytes per pixel of one sample
  uint32_t samples = 1;                        // 1, 2 or 4
  bool tiled = false;                          // TILE5_3; false: TILE5_LINEAR
};

struct LevelLayout {
  uint64_t offset = 0;        // from the start of layer 0
  uint32_t pitch = 0;         // bytes per row
  uint32_t width = 0, height = 0;   // pixels; height after alignment
  uint32_t depth = 1;         // slices (Texture3D)
  uint64_t slice_bytes = 0;   // one slice (Texture3D) or one layer's level
  uint64_t bytes = 0;         // the whole level of one layer
  bool tiled = false;
};

struct SurfaceLayout {
  LevelLayout level[kMaxSurfaceLevels];
  uint32_t levels = 0;
  uint32_t cpp = 0;            // including samples
  uint8_t pitchalign = 0;      // log2 of the pitch alignment in bytes
  uint8_t descriptor_pitchalign() const { return static_cast<uint8_t>(pitchalign - 6); }   // A5XX_TEX_CONST PITCHALIGN
  uint64_t layer_bytes = 0;    // aligned to 4096 for arrays and cubes
  uint32_t layers = 1;
  uint64_t total_bytes = 0;
};

enum class LayoutError : uint8_t {
  None,
  BadExtent,     // 0 or over 16384, or a 3D depth / array layer count out of range
  BadLevels,     // 0, over 15, or more than the extent allows
  BadFormat,     // bytes per pixel (with samples) not a power of two from 1 to 16 (the document gives log2(cpp) only), or samples not 1/2/4
  BadKind,       // a cube whose layer count is not a multiple of 6, or a 3D surface with samples
};
const char* layout_error_name(LayoutError error);

[[nodiscard]] LayoutError compute_layout(const SurfaceDesc& desc, SurfaceLayout* out);

// --- LRZ (9) ---
inline constexpr uint32_t kLrzFastClearBytes = 0x1000;
struct LrzLayout {
  uint32_t pitch = 0;         // entries (16-bit) per row: GRAS_LRZ_BUFFER_PITCH
  uint32_t height = 0;        // rows
  uint64_t bytes = 0;         // the whole buffer, fast-clear area included
  uint64_t data_offset = kLrzFastClearBytes;   // GRAS_LRZ_BUFFER_BASE = buffer + this; GRAS_LRZ_FAST_CLEAR_BUFFER_BASE = buffer
};
// False for an extent of 0 or over 16384, or a sample count other than 1, 2, 4.
[[nodiscard]] bool compute_lrz(uint32_t width, uint32_t height, uint32_t samples, LrzLayout* out);
// Mesa allocates LRZ for every depth format but Z32F.
enum class DepthFormat : uint8_t { Z16, Z24S8, Z32F };
constexpr bool lrz_wanted(DepthFormat format) { return format != DepthFormat::Z32F; }
constexpr uint32_t depth_cpp(DepthFormat format) { return format == DepthFormat::Z16 ? 2 : 4; }

}  // namespace hardware::adreno_a5xx

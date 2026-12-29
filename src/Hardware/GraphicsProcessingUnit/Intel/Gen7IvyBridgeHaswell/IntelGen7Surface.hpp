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

// Surface layout of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11 ("Surface layout rules") with the formats of the Formats
// companion: the (halign, valign) table and its RENDER_SURFACE_STATE fields, the valign-2-only formats (YUV, and R32G32B32_FLOAT on
// Ivy Bridge and Bay Trail), the mip layout (level 1 below level 0, levels 2 and up in a column right of level 1), the array spacing
// (ARYSPC_LOD0 or ARYSPC_FULL = h0 + h1 + 12 x valign), 3D levels as rows of 2^l slices, the multisample layouts (interleaved for depth,
// stencil and the formats that require it; array for colour, with an optional MCS), the sample positions, the tiling constraints
// (depth Y, stencil W allocated as Y with twice the pitch, display linear or X, multisampled Y) and the size limits of the
// RENDER_SURFACE_STATE and 3DSTATE_DEPTH_BUFFER fields.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

enum class SurfaceKind : uint8_t { Color, Depth, Stencil };
// 3DSTATE_DEPTH_BUFFER surface formats (Commands companion).
enum class DepthFormat : uint8_t { D32Float = 1, D24UnormX8 = 3, D16Unorm = 5 };
enum class SurfaceDim : uint8_t { D1, D2, D3, Cube };
enum class SurfaceTiling : uint8_t { Auto, Linear, X, Y, W };
enum class MsaaLayout : uint8_t { None, Interleaved, Array };

inline constexpr uint32_t kMaxSurfaceLevels = 15;   // 16384 = 2^14: 15 levels
inline constexpr uint32_t kMaxSurfaceDimension = 16384;   // 14-bit width / height fields, value minus 1
inline constexpr uint32_t kMaxSurfaceDepth = 2048;        // 11-bit depth field, value minus 1
inline constexpr uint32_t kMaxSurfacePitch = 1u << 18;    // 18-bit pitch field, value minus 1

struct SurfaceDesc {
  SurfaceKind kind = SurfaceKind::Color;
  uint16_t format = 0;                          // Color: a RENDER_SURFACE_STATE format value of the Formats companion
  DepthFormat depth_format = DepthFormat::D24UnormX8;
  SurfaceDim dim = SurfaceDim::D2;
  uint32_t width = 1, height = 1;               // pixels
  uint32_t depth = 1;                           // 3D: slices
  uint32_t layers = 1;                          // array layers (cube: cubes)
  uint32_t levels = 1;
  uint32_t samples = 1;                         // 1, 4 or 8
  bool render_target = false;
  bool display = false;                         // scanned out
  bool mcs = false;                             // multisampled colour: give it a multisample control surface (CMS)
  SurfaceTiling tiling = SurfaceTiling::Auto;
};

struct SurfaceLayout {
  SurfaceTiling tiling = SurfaceTiling::Linear;
  MsaaLayout msaa = MsaaLayout::None;
  uint32_t cpp = 0;                    // bytes per element (a pixel, or a compressed block)
  uint32_t block_width = 1, block_height = 1;
  uint32_t halign = 4, valign = 2;     // in pixels (samples for an interleaved surface)
  uint32_t rss_halign = 0, rss_valign = 0;   // RENDER_SURFACE_STATE fields: HALIGN_4 / 8 = 0 / 1, VALIGN_2 / 4 = 0 / 1
  bool lod0_spacing = false;           // Surface Array Spacing ARYSPC_LOD0 (otherwise ARYSPC_FULL)
  uint32_t phys_width = 0, phys_height = 0;   // level 0 in samples (the logical size unless interleaved)
  uint32_t slices = 1;                 // array slices (layers, x 6 for cubes, x samples for the array layout)
  uint32_t qpitch = 0;                 // rows of pixels between slices (0 for 3D surfaces)
  uint32_t width_px = 0, height_px = 0;   // the whole surface in pixels / samples
  uint32_t row_pitch = 0;              // bytes per row of elements in memory
  uint32_t hw_pitch = 0;               // the pitch the hardware is told (stencil: twice the W pitch)
  uint64_t size = 0;                   // bytes, a whole number of tiles
  uint32_t level_x[kMaxSurfaceLevels] = {}, level_y[kMaxSurfaceLevels] = {};   // pixel position of each level (slice 0)
  uint32_t mcs_bytes_per_pixel = 0;    // CMS: 1 (4x) or 4 (8x)
};

// The Formats companion's row of a RENDER_SURFACE_STATE format value (null if there is none), and the chip bit of its use columns.
const formats::Format* find_surface_format(uint16_t value);
uint32_t format_chip_bit(const Gen7Variant& variant);
// Whether the format is used for `use` on the variant's chip.
bool format_supports(const Gen7Variant& variant, uint16_t value, formats::Use use);

[[nodiscard]] intel_mem::MemStatus plan_surface(const Gen7Variant& variant, const SurfaceDesc& desc, SurfaceLayout* layout);

// A sample position in sixteenths of a pixel (section 11 gives them in pixels; 3DSTATE_MULTISAMPLE takes x 16).
struct SamplePosition {
  uint8_t x16, y16;
};
// The standard positions of section 11 for 1, 4 or 8 samples (empty for other counts), and 3DSTATE_MULTISAMPLE DW2 and DW3 (sample i's
// y offset in bits 8i + 3:8i and x offset in bits 8i + 7:8i + 4 of the pair).
ArrayView<const SamplePosition> sample_positions(uint32_t samples);
[[nodiscard]] intel_mem::MemStatus sample_position_words(uint32_t samples, uint32_t* low, uint32_t* high);

}  // namespace hardware::intel_gen7

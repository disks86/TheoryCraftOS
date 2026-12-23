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

// Surfaces, binding tables, samplers and the depth buffer of docs/Hardware/Intel/Gen4Gen5.md 11.12 to 11.14:
//
//  - RENDER_SURFACE_STATE (5 dwords on the 965, 6 on G4X/ILK): type, format checked against the Formats companion for the use (sample,
//    render target, blend), sizes minus 1, depth per type (cube: layers / 6 - 1), the array range and level of a render target, the
//    level count and base level of a texture, pitch, tiling and walk, the page-aligned base of tiled surfaces, cube face enables, the
//    per-target blend enable and channel write disables, and on G4X/ILK the X (4-pixel units) and Y (2-row units) offsets.
//  - `image_view`: one level/slice of a laid-out surface (9.3) presented as a plain 2D surface: the tile-aligned base and the intra-tile
//    offset in the X/Y fields; Unsupported where the hardware cannot express it (any offset on the 965, an offset that is not a multiple
//    of 4 x 2 on G4X/ILK), so the caller renders through a temporary (11.12).
//  - The null surface (type 7, R32_UINT, tiled, framebuffer size) and buffer surfaces (type 4, the element count split over the width,
//    height and depth fields, pitch = element size - 1).
//  - Binding tables (offsets from the surface base) and the reference's pixel-table layout (render targets first, at least one).
//  - SAMPLER_STATE with every rule of 11.13 (legacy clamp, cube modes, 1D wrap, the no-mip LOD rule, LOD fixed point, anisotropy code,
//    rounding enables) and SAMPLER_BORDER_COLOR_STATE (four floats on 965/G4X; every representation on Ironlake; alpha-only and
//    luminance-alpha adjustments).
//  - 3DSTATE_DEPTH_BUFFER (11.14): Y-tiled, the five depth formats, the null depth buffer (D32_FLOAT). Hierarchical depth and separate
//    stencil (Ironlake) are left off, as the reference does and 11.14 allows.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4StateCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Surface.hpp"

namespace hardware::intel_gen4 {

enum class SurfaceType : uint8_t { Type1D = 0, Type2D = 1, Type3D = 2, Cube = 3, Buffer = 4, Null = 7 };
enum class SurfaceRole : uint8_t { Texture, RenderTarget };

inline constexpr uint32_t kMaxSurfaceSize = 8192;
inline constexpr uint32_t kMaxRenderTargets = 8;

// Write-disable bits (set = the channel is not written).
inline constexpr uint8_t kWriteDisableBlue = 1, kWriteDisableGreen = 2, kWriteDisableRed = 4, kWriteDisableAlpha = 8;

struct RenderSurfaceDesc {
  SurfaceRole role = SurfaceRole::Texture;
  SurfaceType type = SurfaceType::Type2D;   // 1D, 2D, 3D, cube
  uint16_t format = 0;
  uint32_t width = 1, height = 1;
  uint32_t depth = 1;                // 3D: depth; 1D/2D: array layers; cube: layers (a multiple of 6)
  // Render target: the level rendered to and the layer range. Texture: the level count and the base level.
  uint32_t level = 0;
  uint32_t first_layer = 0, layer_count = 1;
  uint32_t levels = 1, base_level = 0;
  uint32_t pitch = 0;                // bytes per row
  Tiling tiling = Tiling::Linear;
  uint32_t address = 0;              // GGTT address; page aligned when tiled
  uint32_t x_offset = 0, y_offset = 0;   // G4X/ILK: pixels (multiple of 4) and rows (multiple of 2) inside the first tile
  bool blend = false;                // render target: per-target blend enable
  uint8_t write_disables = 0;        // render target: kWriteDisable* bits
};
uint32_t surface_state_dwords(GenIndex gen);
// BadArgument for sizes or fields out of range; Unsupported for a format the use cannot have on this generation, or offsets on the 965.
[[nodiscard]] MemStatus build_surface_state(GenIndex gen, const RenderSurfaceDesc& d, ArrayView<uint32_t> out);
// The null surface of the framebuffer's size (`layers` for layered framebuffers).
[[nodiscard]] MemStatus build_null_surface(GenIndex gen, uint32_t width, uint32_t height, uint32_t layers, ArrayView<uint32_t> out);
// A buffer surface of `elements` elements of `element_bytes` each (1..2048), read through the data port or the sampler.
[[nodiscard]] MemStatus build_buffer_surface(GenIndex gen, uint16_t format, uint32_t address, uint32_t elements, uint32_t element_bytes,
                                             ArrayView<uint32_t> out);
inline constexpr uint32_t kMaxBufferElements = 1u << 27;

// One level/slice of a laid-out surface as a 2D image (11.12, 11.14).
struct ImageView {
  uint32_t address = 0;              // tile-aligned (tiled) or exact (linear)
  uint32_t x_offset = 0, y_offset = 0;   // texels and rows from that address
  uint32_t width = 0, height = 0;    // the level's size in texels
};
[[nodiscard]] MemStatus image_view(GenIndex gen, const SurfaceLayout& layout, Tiling tiling, uint32_t pitch, uint32_t base,
                                   uint32_t level, uint32_t slice, uint32_t level0_width, uint32_t level0_height, ImageView* out);

// Binding table entries: offsets of the surface states from the surface base, 32-byte aligned.
[[nodiscard]] MemStatus build_binding_table(const StateBases& bases, ArrayView<const uint32_t> surface_states, ArrayView<uint32_t> out);
// The reference's pixel binding table: render targets from 0 (at least one entry: a null surface without targets), then textures, then
// buffers.
struct PixelBindingLayout {
  uint32_t render_targets = 0, first_texture = 0, first_buffer = 0, entries = 0;
};
[[nodiscard]] MemStatus pixel_binding_layout(uint32_t render_targets, uint32_t textures, uint32_t buffers, PixelBindingLayout* out);
inline constexpr uint32_t kMaxBindingTableEntries = 255;   // the 8-bit entry count of the unit states

// --- 11.13

enum class TexFilter : uint8_t { Nearest = 0, Linear = 1, Anisotropic = 2 };
enum class MipFilter : uint8_t { None = 0, Nearest = 1, Linear = 3 };
enum class TexWrap : uint8_t { Repeat, MirroredRepeat, ClampToEdge, ClampToBorder, MirrorOnce, LegacyClamp };
struct SamplerDesc {
  TexFilter min = TexFilter::Linear, mag = TexFilter::Linear;
  MipFilter mip = MipFilter::None;
  float lod_bias = 0, min_lod = 0, max_lod = 13;
  bool shadow = false;
  uint32_t shadow_function = 0;     // enums::CompareFunction3d of the API; written in the sampler's inverted sense (3D_Prefilter_Operation)
  TexWrap wrap_s = TexWrap::Repeat, wrap_t = TexWrap::Repeat, wrap_r = TexWrap::Repeat;
  SurfaceType target = SurfaceType::Type2D;   // 1D forces T to wrap; cube uses the cube modes
  bool seamless_cube = true;
  float max_anisotropy = 2;         // ratio, with TexFilter::Anisotropic
  uint32_t border_color = 0;        // general-state pointer of the SAMPLER_BORDER_COLOR_STATE, 32-byte aligned
};
[[nodiscard]] MemStatus build_sampler_state(GenIndex gen, const SamplerDesc& d, ArrayView<uint32_t> out);   // 4 dwords
// 11.12 and section 16 quirk 34: a sampler for a surface of `format`. Formats the sampler cannot read are Unsupported. Formats it can read
// but not filter on this generation (the Formats companion's "Filter" column: the 32-bit float and the two depth formats before Ironlake,
// integer formats always) are given nearest filtering: min and mag Nearest, a linear mip filter Nearest (`*downgraded` says so, may be
// null). Everything else is left as asked.
[[nodiscard]] MemStatus fit_sampler_to_format(GenIndex gen, uint16_t format, SamplerDesc* d, bool* downgraded);
// The shadow comparison as the sampler's prefilter operation: the inverted sense of the API's compare function.
uint32_t prefilter_operation(uint32_t compare_function);
// The anisotropy code: min((ratio - 2) / 2, 7).
uint32_t anisotropy_code(float ratio);

enum class BorderKind : uint8_t { Rgba, AlphaOnly, LuminanceAlpha };
[[nodiscard]] MemStatus build_border_color(GenIndex gen, float r, float g, float b, float a, BorderKind kind, ArrayView<uint32_t> out);
inline constexpr uint32_t kBorderColorDwords = 12;

// --- 11.14

enum class DepthFormat : uint8_t { D32FloatS8X24Uint = 0, D32Float = 1, D24UnormS8Uint = 2, D24UnormX8Uint = 3, D16Unorm = 5 };
struct DepthBufferDesc {
  bool present = true;
  SurfaceType type = SurfaceType::Type2D;   // 1D, 2D, 3D, cube
  DepthFormat format = DepthFormat::D24UnormS8Uint;
  uint32_t pitch = 0;
  Tiling tiling = Tiling::Y;
  uint32_t address = 0;              // page aligned
  uint32_t width = 1, height = 1;
  uint32_t level = 0;
  uint32_t depth = 1;                // layers (3D: depth)
  uint32_t first_layer = 0, layer_count = 1;
};
uint32_t depth_buffer_dwords(GenIndex gen);
// BadArgument: not Y-tiled, pitch against the Y rule, base not page aligned, sizes out of range.
[[nodiscard]] MemStatus emit_depth_buffer(GenIndex gen, const DepthBufferDesc& d, IntelMemCommandWriter& w);
inline bool depth_has_stencil(DepthFormat f) { return f == DepthFormat::D32FloatS8X24Uint || f == DepthFormat::D24UnormS8Uint; }

}  // namespace hardware::intel_gen4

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

// Surfaces, binding tables and samplers of Sandy Bridge (docs/Hardware/Intel/Gen6SandyBridge.md section 11.4, "Surfaces and binding
// tables" and "Samplers"; the layouts of section 9.8):
//
//  - RENDER_SURFACE_STATE for a texture, a render target (with the odd-height 4x quirk), one level and layer of a surface bound as a
//    2D target through the X/Y offset fields, a buffer (entry count split over width, height and depth), and the null surface;
//  - binding tables and the order of the pixel shader's (render targets, a null entry when there are none, textures, constants);
//  - SAMPLER_STATE with every rule of 11.4 (anisotropy, the LOD fields' clamps, rounding enables, cube and 1D address modes) and its
//    SAMPLER_BORDER_COLOR_STATE in the six representations, with the colour swizzled for alpha-only, luminance and depth formats.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Layout.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Render.hpp"

namespace hardware::intel_gen6 {

inline constexpr uint32_t kSurfaceStateDwords = 6;
inline constexpr uint16_t kNullSurfaceFormat = format::kR32Uint;   // R32_UINT (0x0D7)

// ---------------------------------------------------------------- surface states

struct TextureView {
  const SurfaceLayout* layout = nullptr;
  uint64_t address = 0;             // GPU address of the surface (4 KiB aligned when tiled)
  uint16_t format = 0xFFFF;         // the view's format (same bytes per element); 0xFFFF: the layout's. Required for depth surfaces.
  uint32_t base_level = 0;
  uint32_t levels = 0;              // 0: every level from base_level
  uint32_t base_layer = 0;
  uint32_t layers = 0;              // 0: every layer from base_layer
};
// The six dwords of a texture's surface state.
[[nodiscard]] intel_mem::MemStatus texture_surface(const TextureView& view, Packet* out);

struct RenderTargetView {
  const SurfaceLayout* layout = nullptr;
  uint64_t address = 0;
  uint16_t format = 0xFFFF;
  uint32_t level = 0;
  uint32_t base_layer = 0;          // 3D: first slice
  uint32_t layers = 1;
  bool read_write = false;          // the shader reads the render target (render cache read-write mode)
};
[[nodiscard]] intel_mem::MemStatus render_target_surface(const RenderTargetView& view, Packet* out);

// One level and layer of a colour surface as a single-level 2D target: the surface address advanced to the tile holding the image and
// the remainder in the X offset (units of 4 elements) and Y offset (units of 2 rows) fields; BadArgument when the remainder cannot be
// expressed that way.
[[nodiscard]] intel_mem::MemStatus image_as_2d_surface(const SurfaceLayout& layout, uint64_t address, uint32_t level, uint32_t layer,
                                                       uint16_t format, Packet* out);

struct BufferView {
  uint64_t address = 0;
  uint32_t entries = 0;     // 1 to 2^27
  uint32_t pitch = 0;       // bytes per entry, 1 to 2048
  uint16_t format = 0;
};
[[nodiscard]] intel_mem::MemStatus buffer_surface(const BufferView& view, Packet* out);
// The null surface: type NULL, R32_UINT, tiled with a Y-major walk, with the framebuffer's dimensions (1 to 8192).
[[nodiscard]] intel_mem::MemStatus null_surface(uint32_t width, uint32_t height, Packet* out);

// Writes a surface state packet into the state buffer (32-byte aligned).
[[nodiscard]] intel_mem::MemStatus write_surface(StateBuffer& state, const Packet& surface, uint32_t* offset);

// ---------------------------------------------------------------- binding tables

inline constexpr uint32_t kMaxBindingTableEntries = 255;
// The table (32-byte aligned): one dword per entry, each the offset of a surface state (32-byte aligned).
[[nodiscard]] intel_mem::MemStatus write_binding_table(StateBuffer& state, ArrayView<const uint32_t> surfaces, uint32_t* offset);

// The pixel shader's table order: render targets (a null surface stands in for a missing one, and one null entry is used when there
// are none), then textures, then constant and other buffers.
struct PsBindingLayout {
  uint32_t render_target_base = 0, render_targets = 1;
  uint32_t texture_base = 1, textures = 0;
  uint32_t constant_base = 1, constants = 0;
  uint32_t total = 1;
};
[[nodiscard]] bool ps_binding_layout(uint32_t render_targets, uint32_t textures, uint32_t constants, PsBindingLayout* out);

// ---------------------------------------------------------------- samplers

enum class TexelFilter : uint8_t { Nearest, Linear };
enum class MipFilter : uint8_t { None, Nearest, Linear };
enum class SamplerTarget : uint8_t { D1, D2, D3, Cube };

// How an API border colour reaches the channel the hardware reads (11.4).
enum class BorderSwizzle : uint8_t {
  Rgba,
  Rgb,              // alpha forced to 1 (an RGB texture stored with an alpha channel)
  Alpha,            // red, green and blue 0
  Luminance,        // red into red, green and blue, alpha 1
  LuminanceAlpha,   // red into red, green and blue
  Intensity,        // red into all four
  Depth,            // red into all four (the hardware reads the depth border from alpha)
};
struct BorderColor {
  float rgba[4] = {0, 0, 0, 0};
  BorderSwizzle swizzle = BorderSwizzle::Rgba;
};
// The 12 dwords of SAMPLER_BORDER_COLOR_STATE: 8-bit unorm, float, half float, 16-bit unorm, 16-bit snorm, 8-bit snorm (the snorm16
// value shifted right by 8), after the swizzle.
[[nodiscard]] intel_mem::MemStatus border_color_state(const BorderColor& color, Packet* out);

struct SamplerDesc {
  TexelFilter min = TexelFilter::Linear, mag = TexelFilter::Linear;
  MipFilter mip = MipFilter::None;
  uint32_t max_anisotropy = 1;          // 1 to 16; at least 2 turns linear filters anisotropic
  uint8_t wrap_s = 0, wrap_t = 0, wrap_r = 0;   // state::texture_coordinate_mode (CUBE is chosen by the target)
  SamplerTarget target = SamplerTarget::D2;
  bool seamless_cube = true;            // cubes: CUBE on every axis, otherwise CLAMP
  bool compare = false;
  uint8_t compare_function = 0;         // state::x3d_compare_function, written as the shadow function
  float lod_bias = 0;                   // clamped to -16..15
  float min_lod = 0, max_lod = 13;      // clamped to 0..13
  uint32_t base_level = 0;              // 0 to 13
  bool non_normalized = false;
  BorderColor border;
};
// One SAMPLER_STATE whose border colour lies at `border_offset` (from the dynamic state base, 32-byte aligned).
[[nodiscard]] intel_mem::MemStatus sampler_state(const SamplerDesc& desc, uint32_t border_offset, Packet* out);
inline constexpr uint32_t kMaxSamplers = 16;
// The border colours, then the 32-byte aligned SAMPLER_STATE array (1 to 16); `offset` is the array's offset. Nothing is kept on failure.
[[nodiscard]] intel_mem::MemStatus write_samplers(StateBuffer& state, ArrayView<const SamplerDesc> samplers, uint32_t* offset);

}  // namespace hardware::intel_gen6

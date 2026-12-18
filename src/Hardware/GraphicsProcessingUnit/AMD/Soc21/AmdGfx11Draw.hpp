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

// A draw call on the graphics engine of a graphics 11 APU (Strix Halo): what Gfx11GraphicsDevice hands the card. The shaders come from
// rdna3::compile_tgsi; the vertices are records the device has already repacked (attribute i as four 32-bit floats at byte 16 * i), drawn in
// order (an indexed draw is expanded into such a list by the caller); the colour targets are 32-bit pixels (0xAARRGGBB) that hold the picture
// before the draw and receive it after.
//
// The memory is the GPU's own carve-out, which the CPU reaches through the same window (an APU: no copy engine in between): the draw's block
// is laid out by Gfx11DrawLayout, filled, the state and the draw go on the graphics ring (gfx11::build_draw_stream, Mesa radeonsi's GFX11
// state for an NGG passthrough vertex shader and a pixel shader), and a fence at the end of the pipe says when the targets can be read back.
//
// What a request cannot carry (the device refuses those pipelines and draws, so the caller falls back to the CPU renderer): depth and
// stencil (graphics 10 and later have no linear depth surfaces: a depth plane needs the Z swizzle modes), textures other than 2D RGBA8 of
// one level, more than one blend state, multisampling, lines and points, instancing.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Compiler.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

constexpr uint32_t kGfx11MaxTargets = 8;

struct Gfx11Texture {
  // Rows of `width` pixels, 0xAARRGGBB (as the device's images hold them), `height` rows; empty: not bound. With `rgba` the words hold
  // the bytes R, G, B, A in memory order instead (the CPU renderer's R8G8B8A8 images), and go to the card as they are.
  ArrayView<const uint32_t> pixels;
  bool rgba = false;
  uint32_t width = 0, height = 0;
  // The sampler: SQ_TEX_CLAMP values (0 wrap, 1 mirror, 2 clamp to the last texel, 3 mirror once, 6 the border), filtering.
  uint8_t wrap_u = 0, wrap_v = 0;
  bool linear = true;
  uint8_t border = 0;   // SQ_IMG_SAMP_WORD3.BORDER_COLOR_TYPE: 0 transparent black, 1 opaque black, 2 opaque white
};

struct Gfx11Blend {
  bool enable = false;
  // CB_BLEND0_CONTROL's BlendOp and CombFunc numbers (graphics 11: zero 0, one 1, src colour 2, 1 - src colour 3, src alpha 4,
  // 1 - src alpha 5, dst alpha 6, 1 - dst alpha 7, dst colour 8, 1 - dst colour 9, src alpha saturate 10; dst + src 0, src - dst 1,
  // min 2, max 3, dst - src 4).
  uint8_t color_src = 1, color_dst = 0, color_op = 0;
  uint8_t alpha_src = 1, alpha_dst = 0, alpha_op = 0;
  uint8_t write_mask = 0xF;   // red 1, green 2, blue 4, alpha 8
};

struct Gfx11DrawRequest {
  ArrayView<const uint32_t> vertex_code, pixel_code;
  rdna3::ShaderInfo vertex_info, pixel_info;
  ArrayView<const float> constants;           // rows of four floats, the same for both stages
  ConstByteView vertices;                     // `vertex_count` records of `vertex_stride` bytes
  uint32_t vertex_stride = 0, vertex_count = 0;
  uint8_t ps_param[rdna3::abi::kMaxParams] = {};   // the vertex shader's parameter each pixel shader input slot reads
  uint32_t width = 0, height = 0;
  uint32_t target_count = 1;
  ArrayView<uint32_t> targets[kGfx11MaxTargets];   // rows of `width` pixels, in and out
  bool target_rgba[kGfx11MaxTargets] = {};         // (that target's words hold R, G, B, A bytes in memory order, as Gfx11Texture::rgba)
  Gfx11Blend blend;
  uint8_t cull = 0;                           // 0 none, 1 front, 2 back
  bool front_clockwise = false;
  // The viewport in pixels (y down, depth min and max), and the scissor (the pixels the draw may change).
  float viewport_x = 0, viewport_y = 0, viewport_width = 0, viewport_height = 0, min_depth = 0, max_depth = 1;
  uint32_t scissor_x = 0, scissor_y = 0, scissor_width = 0, scissor_height = 0;
  Gfx11Texture textures[rdna3::abi::kMaxSamplers];
};

// Where everything of a request goes in the draw's block (byte offsets from its start), and how big the block must be.
struct Gfx11DrawLayout {
  static constexpr uint64_t kAlignment = 256;
  static constexpr uint64_t kAttrRingPerSe = 0x80000, kShaderEngines = 4;   // the attribute ring: 512 KiB a shader engine, 64 KiB aligned
  uint64_t vertex_code = 0, pixel_code = 0, constants = 0, table = 0, vertices = 0, fence = 0;
  uint64_t targets[kGfx11MaxTargets] = {};
  uint64_t textures[rdna3::abi::kMaxSamplers] = {};
  uint64_t attr_ring = 0;
  uint64_t bytes = 0;
  uint32_t target_pitch = 0;                              // pixels, a multiple of 64 (256 bytes: graphics 10.3 to 11's linear pitch)
  uint32_t texture_pitch[rdna3::abi::kMaxSamplers] = {};
  // False if the request is not one this layer can draw (sizes, counts, what it cannot carry).
  [[nodiscard]] bool compute(const Gfx11DrawRequest& r);
};

namespace gfx11 {

constexpr uint32_t kDrawFenceValue = 0x5EED0002u;

// The PM4 stream of a draw (after the caches are invalidated, before the fence): the state for the request's shaders and targets, the
// descriptors' addresses from `base` (the block's GPU address) and `layout`, and DRAW_INDEX_AUTO, into `out`. The dwords written; 0 if
// they do not fit (kMaxStreamDwords always does).
constexpr uint32_t kMaxStreamDwords = 1024;
[[nodiscard]] uint32_t build_draw_stream(const Gfx11DrawRequest& r, const Gfx11DrawLayout& layout, uint64_t base, ArrayView<uint32_t> out);
// The descriptor table (rdna3::abi::kTableBytes) for the request, at GPU address `base` + the layout's offsets.
void build_descriptor_table(const Gfx11DrawRequest& r, const Gfx11DrawLayout& layout, uint64_t base, ArrayView<uint32_t> table);
// 0xAARRGGBB to the bytes R, G, B, A in memory (the target's and the textures' RGBA8 layout), and back.
// SX_MRTn_BLEND_OPT for a blend state that is on, as radeonsi's si_create_blend_state computes it (the factors' and functions' meaning for the
// SX's optimisation; it must agree with CB_BLENDn_CONTROL, or the SX changes the result).
[[nodiscard]] uint32_t sx_blend_opt(const Gfx11Blend& blend);

constexpr uint32_t argb_to_rgba(uint32_t argb) { return (argb & 0xFF00FF00u) | (argb >> 16 & 0xFFu) | (argb & 0xFFu) << 16; }
constexpr uint32_t rgba_to_argb(uint32_t rgba) { return argb_to_rgba(rgba); }   // (the same swap of red and blue)

}  // namespace gfx11
}  // namespace hardware

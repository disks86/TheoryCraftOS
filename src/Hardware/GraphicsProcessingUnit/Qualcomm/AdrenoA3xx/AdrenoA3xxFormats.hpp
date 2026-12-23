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

// Format queries over the generated table (docs/Hardware/Qualcomm/AdrenoA3xx.md 11.13, section 16 and AdrenoA3xx.Formats.md):
//
//   - which units can use a format (vertex fetch, texture, render target, depth);
//   - the FS output format with the exceptions of the formats file (sRGB, R16_FLOAT, R16G16_FLOAT, R11G11B10_FLOAT use RB_R16G16B16A16_FLOAT;
//     L8_UNORM uses RB_R8G8B8A8_UNORM);
//   - the colour swap of a render target (WZYX when it is tiled, as in GMEM: 11.10 per-bin step 6);
//   - the texture swizzle: the format's own channel mapping composed with a view swizzle (11.8 dword 0);
//   - the depth format, GMEM bytes and the restore view of a depth or stencil format (11.10);
//   - the render-target rules of section 16: integer targets force ROP_COPY and no blending, non-float blending needs CLAMP_ENABLE, alpha-only
//     formats take the shader's w component, BLEND2 only with alpha, READ_DEST for a partial write mask on a format narrower than 8 bits.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxFormatTable.hpp"

namespace hardware::adreno_a3xx {

using fmt::Format;

// The row of `format`; null for Format::Count or a value past it.
const fmt::FormatRow* format_row(Format format);

bool vertex_format_supported(Format format);
bool texture_format_supported(Format format);
bool render_format_supported(Format format);
bool depth_format_supported(Format format);   // usable as the depth (or depth/stencil) buffer
bool is_integer(Format format);               // pure integer (UINT / SINT): ROP_COPY, no blending, NOCONVERT
bool is_srgb(Format format);
bool is_float(Format format);

// SP_FS_IMAGE_OUTPUT[n].MRTFORMAT; kNone when the format cannot be rendered.
uint8_t fs_output_format(Format format);
// RB_MRT[n].BUF_INFO.COLOR_SWAP and RB_COPY_DEST_INFO.SWAP: WZYX for a tiled (GMEM) target, else the format's swap.
uint8_t render_swap(Format format, bool tiled);

// Texture swizzle values (a3xx_tex_swiz): X Y Z W pick a fetched component, ZERO and ONE are constants.
enum class Swizzle : uint8_t { X = 0, Y = 1, Z = 2, W = 3, Zero = 4, One = 5 };
// A view swizzle in API terms: for each of the view's R, G, B, A which API channel it shows (X = R ... W = A) or a constant.
struct ViewSwizzle {
  Swizzle r = Swizzle::X, g = Swizzle::Y, b = Swizzle::Z, a = Swizzle::W;
};
// SWIZ_X..W of the descriptor (dword 0 bits 15:4, already in place): the format's mapping composed with `view`.
uint32_t texture_swizzle_bits(Format format, const ViewSwizzle& view);
// The fetched component (0-3) that holds API channel `channel` (0 R ... 3 A), or -1 when the format has no such channel.
int32_t native_component(Format format, uint32_t channel);

// Depth buffers. DEPTHX_* of RB_DEPTH_INFO, or kNone.
uint8_t depth_format(Format format);
// Bytes per pixel the depth part takes in GMEM (2, 4) and the separate stencil (1 for Z32_FLOAT_S8X24_UINT and S8_UINT, else 0).
uint32_t depth_gmem_cpp(Format format);
uint32_t separate_stencil_cpp(Format format);
// The colour view a GMEM restore samples the resource through (Formats.md depth table), Format::Count when it needs the depth-writing shader
// (32-bit float depth) or is not a depth/stencil format.
Format restore_view(Format format);

// Render-target rules (11.7, 16).
bool blend_needs_clamp(Format format);   // CLAMP_ENABLE: every non-float format
bool blend2_allowed(Format format);      // BLEND2 needs an alpha channel
// READ_DEST_ENABLE is needed for a partial colour write mask (`write_mask` != 0xf) on a format whose narrowest channel has fewer than 8 bits.
bool partial_write_reads_dest(Format format, uint8_t write_mask);
// The output register component the render target reads: w (regid + 3) for an alpha-only format, else x.
uint32_t output_component(Format format);

}  // namespace hardware::adreno_a3xx

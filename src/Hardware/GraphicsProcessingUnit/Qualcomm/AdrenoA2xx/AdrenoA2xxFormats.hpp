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

// A2xx formats and fetch constants (docs/Hardware/Qualcomm/AdrenoA2xx.md 11 "Vertex input", "Textures", "Format mapping"; the Registers companion's
// texture fetch constant):
//
//   fetch_format()          texture and vertex surface formats by channel type, size and count (Mesa's table), with SIGN, NUM_FORMAT and EXP_ADJUST
//   packed_fetch_format()   the packed, depth/stencil, compressed and video formats
//   render_target_format()  RB_COLOR_INFO / RB_COPY_DEST_INFO format and SWAP of each colour format, its bytes per pixel and the fetch format that
//                           reads the same memory; depth_format() for RB_DEPTH_INFO
//   texture_constant()      the six dwords of a texture fetch constant
//   vertex_constant()       the two dwords of a vertex fetch constant
//   vertex_attribute_fetch() the vertex fetch instruction fields of an attribute (for isa::patch_vertex_fetch)
//
// Every builder checks its input against the field widths and the document's limits and refuses what does not fit; nothing is clamped.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxIsa.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxLayout.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a2xx {

// --- Fetch formats (11 "Format mapping", "Vertex input") ---
enum class ChannelType : uint8_t { Unorm, Snorm, Uint, Sint, Float, Fixed16_16 };
enum class FormatUse : uint8_t { Texture, Vertex };
struct FetchFormat {
  uint8_t format = 0;        // a2xx_sq_surfaceformat
  uint8_t sign = 0;          // sq_tex_sign: SIGNED for signed and 16.16 data, else UNSIGNED
  uint8_t num_format = 0;    // sq_tex_num_format: INT for unnormalized integer (and 16.16) data, else FRAC
  int8_t exp_adjust = 0;     // -16 for 16.16 fixed point
  uint8_t bytes = 0;         // bytes the fetch reads per element (three 8- and 16-bit channels read four)
  uint8_t channels = 0;      // channels the format holds (the destination swizzle ignores the rest)
};
// Channel sizes 8, 16 or 32 bits, 1-4 channels. Three channels of 8 or 16 bits (and of 32-bit integers) exist for vertex fetch only (as the
// four-channel format); there is no 8-bit float, and 16.16 fixed point is 32-bit only.
[[nodiscard]] Optional<FetchFormat> fetch_format(ChannelType type, uint32_t bits, uint32_t channels, FormatUse use);

enum class PackedFormat : uint8_t {
  R4G4B4A4, R5G5B5A1, R5G6B5, R10G10B10A2,   // FMT_4_4_4_4, FMT_1_5_5_5, FMT_5_6_5, FMT_2_10_10_10 (unsigned normalized)
  D24S8,                                     // FMT_24_8
  B2G3R3,                                    // FMT_2_3_3 (R and B swapped)
  Etc1Rgb, Dxt1, Dxt3, Dxt5,                 // FMT_ETC1_RGB, FMT_DXT1, FMT_DXT2_3, FMT_DXT4_5 (4 x 4 blocks)
  AtcRgb, AtcExplicitAlpha, AtcInterpolatedAlpha,   // FMT_ATI_TC_555_565_RGB, _RGBA, _RGBA_INTERP (4 x 4 blocks)
  Uyvy, Yuyv,                                // FMT_Y1_Cr_Y0_Cb, FMT_Cr_Y1_Cb_Y0
};
struct PackedFetchFormat {
  FetchFormat fetch;
  uint8_t block_width = 1, block_height = 1, block_bytes = 0;
};
PackedFetchFormat packed_fetch_format(PackedFormat format);

// --- Render targets (11 "Format mapping") ---
enum class ColorFormat : uint8_t {
  R8, R8G8, B2G3R3, B5G6R5, B5G5R5A1, B4G4R4A4, B8G8R8A8, R8G8B8A8, R8G8B8A8Snorm,
  R16Float, R16G16Float, R16G16B16A16Float, R32Float, R32G32Float, R32G32B32A32Float,
};
inline constexpr uint32_t kColorFormatCount = 15;
struct RenderTargetFormat {
  uint8_t colorx = 0;        // a2xx_colorformatx: RB_COLOR_INFO.FORMAT, RB_COPY_DEST_INFO.FORMAT
  uint8_t swap = 0;          // RB_COLOR_INFO.SWAP: 1 for BGR-ordered formats
  uint8_t cpp = 0;           // bytes per pixel in GMEM and memory
  uint8_t fetch = 0;         // the a2xx_sq_surfaceformat reading the same memory (restores, sampling a render target)
  uint8_t sign = 0;          // its SIGN
  bool untested = false;     // marked untested in Mesa (B2G3R3, R8G8B8A8 signed)
};
RenderTargetFormat render_target_format(ColorFormat format);
// Texture swizzle (SWIZ_X..W, sq_tex_swiz) that reads a colour format's memory as (R, G, B, A): BGR-ordered formats take R from Z and B from X;
// one- and two-channel formats give 0 for the missing colour channels and 1 for alpha.
void color_format_swizzle(ColorFormat format, uint8_t (&swizzle)[4]);

enum class DepthFormat : uint8_t { D16, D24S8 };
struct DepthTargetFormat {
  uint8_t depthx = 0;        // RB_DEPTH_INFO.DEPTH_FORMAT
  uint8_t cpp = 0;
  uint8_t fetch = 0;         // FMT_16 or FMT_24_8 (restoring depth through a texture)
};
DepthTargetFormat depth_format(DepthFormat format);

// --- The texture fetch constant (11 "Textures", Registers companion) ---
struct TextureConstant {
  SurfaceKind kind = SurfaceKind::Texture2d;
  uint32_t width = 1, height = 1, depth = 1;   // texels; depth for 3D only (a cube has six faces, 2D has no layers)
  uint32_t pitch_field = 0;                     // SurfaceLayout::texture_pitch_field(): level 0 pitch in pixels / 32
  bool tiled = false;
  uint32_t base_address = 0;                    // level 0, 4 KiB aligned
  uint32_t mip_address = 0;                     // level 1, 4 KiB aligned; needed when mip_max_level > 0
  FetchFormat format;
  uint8_t swizzle[4] = {0, 1, 2, 3};            // sq_tex_swiz per channel (0-5)
  uint8_t clamp_x = 0, clamp_y = 0, clamp_z = 0;   // sq_tex_clamp (0-7)
  uint8_t mag_filter = 0, min_filter = 0;       // POINT or BILINEAR
  uint8_t mip_filter = 2;                       // POINT, BILINEAR or BASEMAP (no mipmapping)
  uint8_t aniso_filter = 0;                     // sq_tex_aniso_filter (DISABLED .. MAX_16_1)
  uint8_t mip_min_level = 0, mip_max_level = 0; // 0-15
  int32_t lod_bias = 0;                         // in 1/32 (signed, 5 fraction bits): -512..511; written only with mip filtering (as Mesa)
  uint8_t vol_mag_filter = 0, vol_min_filter = 0;   // 3D: POINT or BILINEAR
  uint8_t border_color = 0;                     // sq_tex_border_color
};
inline constexpr uint32_t kTextureConstantDwords = 6;
inline constexpr uint32_t kCubeDepthField = 6;   // Mesa writes DEPTH 6 for a cube (not 6 - 1)
// TYPE = VALID_TEXTURE, CLAMP_POLICY = OGL, the rest from `t`. False (nothing written) when a value does not fit.
[[nodiscard]] bool texture_constant(const TextureConstant& t, ArrayView<uint32_t> out);

// --- The vertex fetch constant (11 "Vertex input") ---
inline constexpr uint32_t kVertexConstantDwords = 2;
inline constexpr uint32_t kMaxVertexBufferBytes = (1u << 24) * 4;   // SIZE [25:2] in dwords
// [address | VALID_BUFFER (3), size in bytes] (ENDIAN 0). Address and size are multiples of 4, the size 4 .. kMaxVertexBufferBytes - 4.
[[nodiscard]] bool vertex_constant(uint32_t address, uint32_t size_bytes, ArrayView<uint32_t> out);
// Mesa's placement: stream i in fetch slot 20 + i / 3, sub-slot i % 3; the internal clear/blit buffer in slot 26.
inline constexpr uint32_t kFirstVertexStreamSlot = 20, kInternalVertexSlot = 26;
inline constexpr uint32_t kMaxVertexStreams = 3 * (32 - kFirstVertexStreamSlot);

// --- Vertex attribute fetches (11 "Vertex input"; L3) ---
// The fetch fields of an attribute of `type`, `bits` and `channels` read from stream `stream` (Mesa's slots) at `offset` with `stride`: format, sign,
// number format and exponent adjust of fetch_format(), the destination swizzle (missing y and z read 0, a missing w 1). Empty when the format does not
// exist or the stream, stride (8 bits) or offset (22 bits) does not fit.
[[nodiscard]] Optional<isa::VertexFetchFormat> vertex_attribute_fetch(ChannelType type, uint32_t bits, uint32_t channels, uint32_t stream, uint32_t stride,
                                                                      uint32_t offset);

}  // namespace hardware::adreno_a2xx

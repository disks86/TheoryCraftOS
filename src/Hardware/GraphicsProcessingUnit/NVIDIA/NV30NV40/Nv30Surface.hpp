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

// Surface and texture formats and layouts of the NV30/NV40 family (docs/Hardware/Nvidia/NV30NV40.md section 11 "Render targets",
// "Textures", "Surface and texture layouts"; the TEX_FORMAT row of NV30NV40.Methods3D.md):
//
//   - render-target colour formats (RT_FORMAT bits 4:0) with their sizes, and the clear values packed in them;
//   - texel formats with their Rankine (swizzled and RECT) and Curie codes; X8R8G8B8 on Curie, and on a Rankine RECT texture, is the
//     A8R8G8B8 code with the alpha forced to one in the swizzle (neither has an X8 code);
//   - the eight words of a texture unit from a description (FORMAT with the family's size and mip fields and the unnamed bit Mesa
//     always sets, WRAP with the compare function, ENABLE with the LOD range and anisotropy, SWIZZLE with the Rankine RECT pitch, FILTER,
//     NPOT_SIZE, BORDER_COLOR, Curie TEX_SIZE1), every field checked against the document's limits;
//   - the swizzled (Morton) texel index, the mip-level and cube-face layout of all three storage kinds, and a CPU copy from linear rows
//     into a swizzled level.
//
// Unit decisions (status file): DXT textures carry neither the Rankine RECT code nor the Curie LINEAR bit (the document says only that
// they are stored linearly, packed level by level); the Rankine float formats (FLOAT_RGBA16/RGBA32/R32_NV) have one code for both
// layouts; a Rankine linear texture must use unnormalized coordinates (its codes are the RECT ones).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_nv30 {

inline constexpr uint32_t kNv30MaxSurfaceSize = 4096;
inline constexpr uint32_t kNv30PitchAlignment = 64;
inline constexpr uint32_t kNv30TextureAlignment = 256;   // Mesa's texture allocation alignment
inline constexpr uint32_t kNv30CubeFaceAlignment = 128;  // swizzled cube faces
inline constexpr uint32_t kNv30MaxLevels = 13;            // 4096 down to 1

// ---- render-target colour formats ----

enum class Nv30ColorFormat : uint8_t { R5G6B5, X8R8G8B8, A8R8G8B8, B8, A16B16G16R16Float, A32B32G32R32Float, R32Float, X8B8G8R8, A8B8G8R8 };
uint32_t nv30_color_format_code(Nv30ColorFormat format);    // RT_FORMAT bits 4:0
uint32_t nv30_color_format_bytes(Nv30ColorFormat format);
// The CLEAR_COLOR_VALUE of a colour (8-bit unorm channels) in a format. Unsupported for the float formats except R32_FLOAT, whose
// value is `r32_bits` (the document gives no packing for the 64- and 128-bit formats).
[[nodiscard]] Nv30Status nv30_pack_clear_color(Nv30ColorFormat format, uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint32_t r32_bits, uint32_t* out);
// CLEAR_DEPTH_VALUE: Z16 the 16-bit depth, Z24S8 depth << 8 | stencil. BadArgument for a depth beyond the format's bits.
[[nodiscard]] Nv30Status nv30_pack_clear_depth(bool z24s8, uint32_t depth, uint8_t stencil, uint32_t* out);

// ---- SIFM source and surface formats ----

enum class Nv30SifmFormat : uint8_t { X1R5G5B5 = 2, A8R8G8B8 = 3, X8R8G8B8 = 4, R5G6B5 = 7, Y8 = 8 };
uint32_t nv30_sifm_format_bytes(Nv30SifmFormat format);
// SURFACE_SWZ_FORMAT / SURFACE_2D_FORMAT colour field of the destination for a SIFM format (the two objects share the codes).
uint32_t nv30_sifm_surface_format(Nv30SifmFormat format);

// ---- texel formats ----

enum class Nv30TexelFormat : uint8_t {
  L8, A1R5G5B5, A4R4G4B4, R5G6B5, A8R8G8B8, X8R8G8B8, DXT1, DXT3, DXT5, A8L8, Z24, Z16, A16, A16L16, HILO16, RGBA16F, RGBA32F, R32F
};
enum class Nv30TextureLayout : uint8_t { Swizzled, Linear, Compressed };
struct Nv30TexelInfo {
  uint8_t bytes = 0;            // per texel, or per 4x4 block when `block`
  bool block = false;           // DXT
  bool float32 = false;         // cannot be filtered (section 11)
  bool alpha_one = false;       // read through a code with alpha: the swizzle forces W to one
  int16_t rankine = -1;         // Rankine code (bits 15:8), -1 none
  int16_t rankine_rect = -1;    // Rankine RECT code, -1 none
  int16_t curie = -1;           // Curie code (bits 12:8), -1 none
};
const Nv30TexelInfo& nv30_texel_info(Nv30TexelFormat format);

enum class Nv30Wrap : uint8_t { Repeat = 1, MirroredRepeat, ClampToEdge, ClampToBorder, Clamp, MirrorClampToEdge, MirrorClampToBorder, MirrorClamp };
enum class Nv30Filter : uint8_t { Nearest, Linear };
enum class Nv30MipFilter : uint8_t { None, Nearest, Linear };
enum class Nv30CompareFunc : uint8_t { Never, Greater, Equal, GreaterEqual, Less, NotEqual, LessEqual, Always };
// A component of the output: one of the fetched texel's X, Y, Z, W, or a constant.
enum class Nv30SwizzleSource : uint8_t { X, Y, Z, W, Zero, One };

struct Nv30TextureDesc {
  Nv30TexelFormat format = Nv30TexelFormat::A8R8G8B8;
  Nv30TextureLayout layout = Nv30TextureLayout::Swizzled;   // Compressed exactly for the DXT formats
  uint8_t dimensions = 2;        // 1, 2 or 3
  bool cube = false;             // six 2D faces (square)
  uint32_t width = 1, height = 1, depth = 1;
  uint32_t levels = 1;           // mip levels stored (1-13, at most the chain of the largest dimension)
  uint32_t pitch = 0;            // Linear: bytes per row of every level (a multiple of 64)
  bool unnormalized = false;     // coordinates in texels (Curie RECT bit; required for a Rankine linear texture)
  uint32_t offset = 0;           // in the DMA object
  bool gart = false;             // DMA1
  Nv30Wrap wrap_s = Nv30Wrap::Repeat, wrap_t = Nv30Wrap::Repeat, wrap_r = Nv30Wrap::Repeat;
  bool compare = false;          // depth comparison with `compare_func`
  Nv30CompareFunc compare_func = Nv30CompareFunc::LessEqual;
  Nv30Filter min_filter = Nv30Filter::Linear, mag_filter = Nv30Filter::Linear;
  Nv30MipFilter mip_filter = Nv30MipFilter::None;
  int32_t lod_bias = 0;          // signed 1/256 units (-4096 .. 4095)
  uint32_t min_lod = 0;          // 1/256 units, 0 .. 15 + 255/256, the view's first level already included
  uint32_t max_lod = 15 * 256 + 255;
  uint32_t anisotropy = 1;       // 1, 2, 4, 8 (Rankine); 1, 2, 4, 6, 8, 10, 12, 16 (Curie)
  Nv30SwizzleSource swizzle[4] = {Nv30SwizzleSource::X, Nv30SwizzleSource::Y, Nv30SwizzleSource::Z, Nv30SwizzleSource::W};
  uint32_t border_argb = 0;      // ARGB8888
  uint8_t signed_mask = 0;       // FILTER bits 31:28: bit 3 alpha, 2 red, 1 green, 0 blue are signed
};
struct Nv30TextureWords {
  uint32_t offset = 0, format = 0, wrap = 0, enable = 0, swizzle = 0, filter = 0, npot_size = 0, border = 0;
  uint32_t size1 = 0;            // Curie TEX_SIZE1
};
inline constexpr uint32_t kNv30SwizzleIdentity = 0xaae4;
// BadArgument for any field outside the rules of the header comment; Unsupported for a format, wrap mode, anisotropy or layout the
// family does not have.
[[nodiscard]] Nv30Status nv30_texture_words(bool curie, const Nv30TextureDesc& desc, Nv30TextureWords* out);

// ---- layouts ----

struct Nv30TextureLevels {
  uint64_t offset[kNv30MaxLevels] = {};   // of each level inside a face
  uint32_t pitch[kNv30MaxLevels] = {};    // bytes per row (of blocks for DXT)
  uint32_t rows[kNv30MaxLevels] = {};     // rows (of blocks for DXT)
  uint64_t face_bytes = 0;                // one face (all levels), padded for swizzled cube faces
  uint64_t total_bytes = 0;               // all faces
};
// The level and face layout of section 11. BadArgument as nv30_texture_words would refuse the shape.
[[nodiscard]] Nv30Status nv30_texture_levels(const Nv30TextureDesc& desc, Nv30TextureLevels* out);

// The index of texel (x, y, z) in a swizzled level of w x h x d texels (powers of two): the bits of x, y, z interleaved in that order
// while each still has bits, then the rest of the longer dimensions. 0 for a coordinate outside the level.
uint64_t nv30_swizzle_index(uint32_t x, uint32_t y, uint32_t z, uint32_t width, uint32_t height, uint32_t depth);
// Copies a w x h x d level of `bytes`-byte texels from linear rows (`source_pitch` bytes apart, `source_pitch * h` per slice) into its
// swizzled form. BadArgument for a size that is not a power of two, views that are too small or a texel size other than 1, 2, 4, 8, 16.
[[nodiscard]] Nv30Status nv30_swizzle_copy(ByteView destination, ConstByteView source, uint32_t source_pitch, uint32_t width, uint32_t height,
                                           uint32_t depth, uint32_t bytes);

constexpr bool nv30_power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }
constexpr uint32_t nv30_log2_ceil(uint32_t v) { return v <= 1 ? 0 : 32 - static_cast<uint32_t>(__builtin_clz(v - 1)); }

}  // namespace hardware::nv_nv30

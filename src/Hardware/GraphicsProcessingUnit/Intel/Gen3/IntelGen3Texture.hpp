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

// Textures of the Gen3 3D pipeline (docs/Hardware/Intel/Gen3.md 11.8, 11.9, 11.13): the texel formats with their map state class and
// format codes, map state (MS2 to MS4, the maximum LOD rule), sampler state (SS2 to SS4 with every conversion of 11.9, the shadow
// compare inversion), and the texture memory layouts of the 915 and the 945 (2D, cube, volume, the 945 compressed cube), whose image
// positions the sampler recomputes from MS3/MS4, so they are mandatory.
//
// Formats the document cannot support are absent from TextureFormat (section 19): the palette formats (A4P4, P4A4, the 4-bit indexed
// class: no source says how a Gen3 map selects a palette or what the palette entries hold), MONO8 (only meaningful with the undocumented
// 6x5 mono filter), the bump-map and signed formats (88DVDU, bump 655 LDVDU, QWVU8888, AXVU8888, LXVU8888, XLVU8888, AWVU2101010,
// VU1616: how the fragment program consumes them is not described), and FXT1 (11.13 counts FXT blocks as 4 x 4, while an FXT1 block
// covers 8 x 4 texels, so its layout is not settled).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3State3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Tiling.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen3 {

enum class TextureFormat : uint8_t {
  I8, L8, A8,
  Rgb565, Argb1555, Argb4444, Ay88, I16, L16, A16,
  Argb8888, Abgr8888, Xrgb8888, Xbgr8888, Argb2101010, Abgr2101010, Gr1616, X8I24, X8L24, X8A24,
  YcrcbSwapY, YcrcbNormal, YcrcbSwapUv, YcrcbSwapUvY,
  Dxt1, Dxt23, Dxt45, Dxt1Rgb,
  Count
};

struct TextureFormatInfo {
  uint8_t surface_class;     // MS3 bits 9:7
  uint8_t texel;             // MS3 bits 6:3
  uint8_t bytes_per_block;   // bytes of one pixel, or of one 4 x 4 block
  bool compressed;           // 4 x 4 blocks
  bool yuv422;               // sampler SS2 bit 29
};
// The row of TextureFormat `format`. Count (or anything above) gives an all-zero row.
TextureFormatInfo texture_format_info(TextureFormat format);

// ---- 11.13 layout ----
enum class TextureKind : uint8_t { Tex1D, Tex2D, Rect, Cube, Volume };
inline constexpr uint32_t kMaxTextureLevels = 12;   // 2048 x 2048: levels 0 to 11
inline constexpr uint32_t kCubeFaces = 6;
// Face order of the API and of `image_position`: +X, -X, +Y, -Y, +Z, -Z.
enum class CubeFace : uint8_t { PosX = 0, NegX, PosY, NegY, PosZ, NegZ };

struct TextureDesc {
  TextureKind kind = TextureKind::Tex2D;
  TextureFormat format = TextureFormat::Argb8888;
  uint32_t width = 1, height = 1, depth = 1;   // level 0, pixels
  uint32_t levels = 1;                         // levels laid out (1 to the full chain)
};

struct ImagePosition {
  uint32_t x = 0, y = 0;   // blocks
};

struct TextureLayout {
  TextureDesc desc;
  uint32_t pitch = 0;        // bytes (the minimum: an allocator may enlarge it for tiling, 9.3)
  uint32_t rows = 0;         // block rows of the whole buffer
  uint64_t bytes = 0;        // pitch * rows
  ImagePosition images[kMaxTextureLevels][kCubeFaces] = {};   // level, face (face 0 for 1D/2D/volume slice 0)
  // Volume slices: slice i of level L at (L.x + (i % per_row) * step_x, base_y + (i / per_row) * step_y).
  struct VolumeLevel {
    uint32_t base_y = 0, step_x = 0, step_y = 0, per_row = 1;
  } volume[kMaxTextureLevels] = {};
};

uint32_t texture_full_levels(uint32_t width, uint32_t height, uint32_t depth);
// The layout of `desc` on this chip (Gen3 only). BadArgument for sizes outside 1 to 2048 (depth 1 to 256, cube faces square, a level
// count above the chain), Unsupported for what 11.13 leaves open: compressed volume textures on the 915 class, and 915-class compressed
// cube levels below one block per face step (the step table would overlap them).
[[nodiscard]] Status texture_layout(const Chip& chip, const TextureDesc& desc, TextureLayout* out);
// The layout of `desc` on a Gen2 chip (Gen3.Gen2Render.md 5): the 915 layout of 11.13, for 2D (and rectangle) and cube maps only;
// Unsupported for volume and 1D kinds (use a 2D map of height 1), BadArgument for a cube map with more than 11 levels.
inline constexpr uint32_t kGen2CubeLevels = 11;
[[nodiscard]] Status texture_layout_gen2(const Chip& chip, const TextureDesc& desc, TextureLayout* out);
// Position of image (level, layer) in blocks; layer = face for cube maps, slice for volumes, 0 otherwise. False outside the texture.
[[nodiscard]] bool image_position(const TextureLayout& layout, uint32_t level, uint32_t layer, ImagePosition* pos);
// Byte offset of the image with `pitch` (the layout's or an enlarged one).
[[nodiscard]] bool image_offset(const TextureLayout& layout, uint32_t pitch, uint32_t level, uint32_t layer, uint64_t* offset);

// 11.13 special 2D layouts (single-level textures of 4-byte texels): scanout or shared buffers at least 240 pixels wide get a 64-byte
// aligned pitch, height aligned to 8 and X tiling; a 64 x 64 scanout (cursor) a power-of-two pitch and height 64. False when neither
// applies (use the normal layout).
struct Special2d {
  uint32_t pitch = 0, height = 0;
  bool force_x = false;
};
[[nodiscard]] bool special_2d_layout(uint32_t width, uint32_t height, uint32_t bytes_per_texel, uint32_t levels, bool scanout, bool shared,
                                     Special2d* out);
// The reference's tiling choice (11.13): none for 1D textures, streaming buffers and when tiling is off; X for compressed formats or
// when the "use blitter" option is set; Y otherwise. `force_x` from special_2d_layout wins over Y.
Tiling choose_texture_tiling(const TextureDesc& desc, bool streaming, bool tiling_off, bool use_blitter, bool force_x);

// ---- 11.8 map state ----
struct MapState {
  uint32_t slot = 0;                 // 0 to 15
  uint64_t address = 0;              // GGTT address of the buffer (MS2 28:2)
  uint64_t bytes = 0;                // bound bytes
  TextureLayout const* layout = nullptr;
  uint32_t pitch = 0;                // bytes: the layout's pitch or the allocator's enlarged one
  Tiling tiling = Tiling::None;
  bool use_fence = false;            // MS3 bit 2 (the reference never sets it)
  uint32_t max_lod = 1;              // MS4 field, quarter levels (map_max_lod)
  bool vertical_line_stride = false, vertical_line_offset = false;   // MS2 bits 1, 0 (MPEG client)
};
// 11.8: the MS4 maximum LOD in quarter levels.
uint32_t map_max_lod(bool mip_filter, uint32_t maxlod16, uint32_t first_level, uint32_t last_level);
// MS2 to MS4 of one map. BadArgument when the address, pitch, sizes or LOD do not fit their fields or the image leaves `bytes`.
[[nodiscard]] Status map_words(const Chip& chip, const MapState& map, uint32_t (&words)[3]);
// Map state packet: maps in ascending, distinct slots (1 to 16).
[[nodiscard]] Status emit_map_state(const Chip& chip, intel_mem::IntelMemCommandWriter& w, ArrayView<const MapState> maps);

// ---- 11.9 sampler state ----
enum class TexFilter : uint8_t { Nearest = 0, Linear = 1, Anisotropic = 2, Kernel4x4_1 = 3, Kernel4x4_2 = 4, Flat4x4 = 5, Mono6x5 = 6 };
enum class MipFilter : uint8_t { None = 0, Nearest = 1, Linear = 3 };
enum class AddressMode : uint8_t { Wrap = 0, Mirror = 1, ClampEdge = 2, Cube = 3, ClampBorder = 4, MirrorOnce = 5 };

struct SamplerDesc {
  uint32_t unit = 0;                 // 0 to 15; reads map `unit`
  TextureKind kind = TextureKind::Tex2D;
  TexFilter min = TexFilter::Linear, mag = TexFilter::Linear;   // nearest or linear (the kernels' coefficients are not documented)
  MipFilter mip = MipFilter::None;
  uint32_t max_anisotropy = 1;
  float lod_bias = 0.0f, min_lod = 0.0f, max_lod = 1000.0f;
  AddressMode wrap_u = AddressMode::Wrap, wrap_v = AddressMode::Wrap, wrap_w = AddressMode::Wrap;
  bool normalized = true;            // false for rectangle textures
  uint32_t border_argb = 0;
  bool shadow = false;
  CompareFunc shadow_func = CompareFunc::LessEqual;   // the API's function: inverted for the hardware (11.9)
  bool srgb = false;
  uint32_t first_level = 0, last_level = 0;            // the view's level range
};
struct SamplerWords {
  uint32_t unit = 0;
  uint32_t ss2 = 0, ss3 = 0, ss4 = 0;
  uint32_t maxlod16 = 0;   // for map_max_lod
};
CompareFunc shadow_hardware_func(CompareFunc api);
// SS2 to SS4 with the rules of 11.9. BadArgument for the 4x4 and 6x5 kernels (coefficients not documented), the cube address mode on a
// texture that is not a cube, a unit above 15, NaN LODs, levels out of order; `format` sets the 4:2:2 conversion bit.
[[nodiscard]] Status sampler_words(const SamplerDesc& desc, TextureFormat format, SamplerWords* out);
[[nodiscard]] Status emit_sampler_state(intel_mem::IntelMemCommandWriter& w, ArrayView<const SamplerWords> samplers);

}  // namespace hardware::intel_gen3

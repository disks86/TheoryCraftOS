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

// Textures and samplers of A3xx (docs/Hardware/Qualcomm/AdrenoA3xx.md 11.8, 9.3, 16):
//
//   - the sampler (A3XX_TEX_SAMP, 2 dwords): filters, wrap modes, anisotropy (log2, anisotropic min/mag for linear filters above 1x), the
//     depth compare function, seamless cube filtering, unnormalized coordinates, LOD bias and range in 6 fraction bits, both LODs clamped to
//     0.125 without a mip filter; mirror-clamp only on power-of-two textures;
//   - the texture descriptor (A3XX_TEX_CONST, 4 dwords) from a surface layout (AdrenoA3xxLayout) or a buffer: format, sRGB, the swizzle composed
//     from the format's mapping and the view's, levels, type, NOCONVERT, size, PITCHALIGN, pitch, the mip-table index (14 * slot), array and 3D
//     layer sizes;
//   - the mip-address table (14 dwords per texture, from the base level up, the rest 0; a buffer has one entry);
//   - the three CP_LOAD_STATE loads per stage (samplers, descriptors, mip addresses) with the stage bases (VS slots 0-15, FS 16-31, mip table
//     at 0 / 224), after a CP_WAIT_FOR_IDLE when earlier draws may still sample;
//   - border colours: 64-byte entries per sampler slot + stage base, each component at the format's native channel, and the two
//     TPL1_TP_xS_BORDER_COLOR_BASE_ADDR registers.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a3xx {

inline constexpr uint32_t kTextureSlotsPerStage = 16;
inline constexpr uint32_t kMipAddressesPerTexture = 14;
inline constexpr uint32_t kFragmentTextureBase = 16;          // FS samplers / descriptors / border entries start at slot 16
inline constexpr uint32_t kFragmentMipBase = kFragmentTextureBase * kMipAddressesPerTexture;   // 224
inline constexpr uint32_t kBorderColorEntryBytes = 64;
inline constexpr uint32_t kBorderColorTableBytes = 2 * kTextureSlotsPerStage * kBorderColorEntryBytes;
inline constexpr uint32_t kMaxBufferTextureElements = 8192;
inline constexpr uint32_t kBufferTextureOffsetAlignment = 16;
inline constexpr uint32_t kSamplerDwords = 2, kDescriptorDwords = 4;

enum class TextureError : uint8_t { None, BadArgument, BadFormat, MirrorClampNpot, TooLarge };
const char* texture_error_name(TextureError error);

// --- sampler ---
enum class Filter : uint8_t { Nearest = 0, Linear = 1 };
enum class MipFilter : uint8_t { None, Nearest, Linear };
enum class Wrap : uint8_t { Repeat = 0, ClampToEdge = 1, MirrorRepeat = 2, ClampToBorder = 3, MirrorClamp = 4 };   // a3xx_tex_clamp
struct SamplerDesc {
  Filter min_filter = Filter::Nearest, mag_filter = Filter::Nearest;
  MipFilter mip_filter = MipFilter::None;
  Wrap wrap_s = Wrap::Repeat, wrap_t = Wrap::Repeat, wrap_r = Wrap::Repeat;
  uint32_t max_anisotropy = 1;      // 1, 2, 4, 8, 16 (other values round down to a power of two)
  bool compare = false;
  uint32_t compare_func = 0;        // adreno_compare_func, when `compare`
  bool seamless_cube = true;
  bool unnormalized = false;
  uint32_t lod_bias = 0, min_lod = 0, max_lod = 0x41700000;   // float bits (max 15.0)
};
// The two sampler dwords. `power_of_two`: the texture it samples has power-of-two sizes (mirror-clamp is refused otherwise, 16).
[[nodiscard]] TextureError encode_sampler(const SamplerDesc& sampler, bool power_of_two, uint32_t (&out)[kSamplerDwords]);

// --- texture descriptor ---
struct TextureView {
  Format format = Format::Count;
  // Image views.
  SurfaceType type = SurfaceType::Tex2D;
  const SurfaceLayout* layout = nullptr;   // computed for the resource (compute_layout)
  uint32_t width = 0, height = 0, depth = 1;   // the resource's level-0 size
  uint32_t address = 0;                    // the resource's base GPU address
  uint32_t base_level = 0, last_level = 0;
  uint32_t first_layer = 0, layer_count = 1;
  bool tiled = false;                      // TILE_4X4 (the layout was computed tiled)
  ViewSwizzle swizzle;
  // Buffer views (`buffer`): the address, the offset into it and the size.
  bool buffer = false;
  uint32_t buffer_offset = 0, buffer_bytes = 0;
};
// The descriptor of `view` bound at slot `slot` of its stage (INDX = 14 * slot), and its mip-address entries.
[[nodiscard]] TextureError encode_texture(const TextureView& view, uint32_t slot, uint32_t (&descriptor)[kDescriptorDwords],
                                          uint32_t (&mips)[kMipAddressesPerTexture]);
bool is_power_of_two_texture(const TextureView& view);

// --- loads ---
struct StageTextures {
  ArrayView<const uint32_t> samplers;      // 2 dwords per sampler
  ArrayView<const uint32_t> descriptors;   // 4 dwords per texture
  ArrayView<const uint32_t> mips;          // 14 dwords per texture
};
// CP_WAIT_FOR_IDLE (when `wait_idle`), then the three loads of the stage's samplers, descriptors and mip addresses. Refuses more than 16 of either,
// views that are not whole entries, mip entries that do not match the descriptors.
void emit_textures(adreno_cs::StreamWriter& out, ShaderStage stage, const StageTextures& textures, bool wait_idle);

// --- border colours ---
// The 64-byte entry of a sampler's border colour for textures of `format`: `color` is four floats (bit patterns) for non-integer formats and four
// 32-bit integers for integer ones (API channel order R, G, B, A). Each value is placed at the format's native component. False on a short view or
// an unknown format.
[[nodiscard]] bool encode_border_color(Format format, const uint32_t (&color)[4], ByteView entry);
// The byte offset of the entry of sampler `slot` of `stage` in the table.
constexpr uint32_t border_color_offset(ShaderStage stage, uint32_t slot) {
  return ((stage == ShaderStage::Fragment ? kFragmentTextureBase : 0u) + slot) * kBorderColorEntryBytes;
}
// TPL1_TP_VS_BORDER_COLOR_BASE_ADDR and TPL1_TP_FS_BORDER_COLOR_BASE_ADDR = the table (64-byte aligned).
void emit_border_color_base(adreno_cs::StreamWriter& out, uint32_t table_address);

}  // namespace hardware::adreno_a3xx

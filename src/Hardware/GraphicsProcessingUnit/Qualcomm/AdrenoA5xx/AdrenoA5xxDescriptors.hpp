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

// Texture, sampler, border-colour, SSBO/image and UBO state of an A5xx (docs/Hardware/Qualcomm/AdrenoA5xx.md 11 "Constants, textures, samplers,
// images"):
//
//   emit_load_state4           CP_LOAD_STATE4, direct (payload follows) or indirect (from GPU memory)
//   encode_sampler             A5XX_TEX_SAMP (4 dwords), with Mesa's LOD clamp when there is no mip filter
//   encode_texture / encode_texel_buffer   A5XX_TEX_CONST (12 dwords) from the surface layout of section 9
//   encode_border_color        one 128-byte entry with the colour in every format the hardware may read
//   encode_ssbo                the three SSBO/image descriptors (A5XX_SSBO_0/1/2) and their three loads
//   emit_ubos                  the UBO base addresses and sizes (ST4_UBO, then ST4_CONSTANTS)
//   write_texture_table        the indirect TPL1_xS_TEX_CONST / TEX_SAMP tables (16-dword stride, 64-byte aligned)
//
// No floating point: LODs are 8.8 fixed point (1/256), colours IEEE-754 bit patterns converted with integer arithmetic.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a5xx {

enum class ShaderStage : uint8_t { Vertex, Fragment, Compute };

enum class DescriptorError : uint8_t {
  None,
  BadArgument,   // a field the descriptor cannot hold, a misaligned address, a slot past the table
  BadFormat,     // a format that cannot be used in that role (the Formats companion has "-")
  Stream,        // the command writer failed
};
const char* descriptor_error_name(DescriptorError error);

// --- CP_LOAD_STATE4 ---
inline constexpr uint32_t kLoadStateMaxUnits = 0x3FF;     // NUM_UNIT, 10 bits
inline constexpr uint32_t kLoadStateMaxOffset = 0x3FFF;   // DST_OFF, 14 bits
// Direct when `payload` is non-empty (the CP takes the payload); indirect from `address` (4-byte aligned) otherwise.
[[nodiscard]] DescriptorError emit_load_state4(adreno_cs::StreamWriter& out, uint32_t block, uint32_t type, uint32_t dst_offset, uint32_t units,
                                               ArrayView<const uint32_t> payload, uint64_t address = 0);
// a4xx_state_block of a stage's textures/samplers, UBOs and SSBOs.
uint32_t texture_block(ShaderStage stage);
uint32_t ubo_block(ShaderStage stage);
uint32_t ssbo_block(ShaderStage stage);   // Vertex has no SSBO block (11): the caller must not ask

// --- Samplers ---
enum class Filter : uint8_t { Nearest, Linear };
enum class MipFilter : uint8_t { None, Nearest, Linear };
enum class Wrap : uint8_t { Repeat, ClampToEdge, MirrorRepeat, ClampToBorder, MirrorClampToEdge };
struct SamplerDesc {
  Filter mag = Filter::Linear, min = Filter::Linear;
  MipFilter mip = MipFilter::None;
  Wrap wrap_s = Wrap::Repeat, wrap_t = Wrap::Repeat, wrap_r = Wrap::Repeat;
  uint8_t max_anisotropy = 1;      // 1, 2, 4, 8, 16 (others round down)
  int32_t lod_bias_256 = 0;        // 1/256 units; -16.0 to 15.996
  uint32_t min_lod_256 = 0;        // 1/256 units, 0 to 15.996
  uint32_t max_lod_256 = 15 * 256;
  bool compare = false;
  uint8_t compare_func = 0;        // adreno_compare_func
  bool seamless_cube = true;
  bool unnormalized = false;
  uint32_t border_color_index = 0; // entry in the border-colour table
};
inline constexpr uint32_t kSamplerDwords = 4;
[[nodiscard]] DescriptorError encode_sampler(const SamplerDesc& desc, ArrayView<uint32_t> out);

// --- Textures ---
enum class Swizzle : uint8_t { X, Y, Z, W, Zero, One };
struct TextureDesc {
  SurfaceKind kind = SurfaceKind::Texture2D;
  uint64_t address = 0;            // 32-byte aligned (BASE_LO holds bits 31:5)
  uint32_t width = 1, height = 1, depth = 1, layers = 1;
  uint32_t texture_format = 0;     // a5xx_tex_fmt
  uint8_t swap = 0;                // a3xx_color_swap
  uint8_t samples = 1;
  bool srgb = false;
  Swizzle swizzle[4] = {Swizzle::X, Swizzle::Y, Swizzle::Z, Swizzle::W};
  uint32_t base_level = 0;         // first level the view sees (the address is moved to it)
  uint32_t level_count = 1;
};
inline constexpr uint32_t kTextureDwords = 12;
// From the layout compute_layout() gave for the surface.
[[nodiscard]] DescriptorError encode_texture(const TextureDesc& desc, const SurfaceLayout& layout, ArrayView<uint32_t> out);
// A texel buffer of `elements` texels: low 15 bits in WIDTH, the rest in HEIGHT.
[[nodiscard]] DescriptorError encode_texel_buffer(uint64_t address, uint32_t texture_format, uint8_t swap, uint32_t elements,
                                                  ArrayView<uint32_t> out);

// --- Border colours ---
inline constexpr uint32_t kBorderColorBytes = 128;
enum class BorderKind : uint8_t { Float, Uint, Sint };
struct BorderColor {
  uint32_t value[4] = {};          // Float: IEEE-754 single bit patterns; Uint/Sint: the raw integers
  BorderKind kind = BorderKind::Float;
  uint8_t channel_bits = 8;        // Uint/Sint: 8, 10, 16 or 32 (the format's channel width, for the clamp of the fp16 slots)
};
// One 128-byte entry (the offsets of 11): fp32, uint16, sint16, fp16, RGB565, RGB5A1, RGBA4, uint8, sint8, RGB10A2, Z24, clamped fp16.
[[nodiscard]] DescriptorError encode_border_color(const BorderColor& color, ByteView out);
// The entry of sampler `index` of `stage` in the graphics table (VS samplers first, then FS) or the compute table.
constexpr uint32_t border_color_entry(ShaderStage stage, uint32_t index, uint32_t vertex_samplers) {
  return stage == ShaderStage::Fragment ? vertex_samplers + index : index;
}
// TPL1_GFX_BORDER_COLOR_BASE or TPL1_CS_BORDER_COLOR_BASE.
[[nodiscard]] DescriptorError emit_border_color_base(adreno_cs::StreamWriter& out, bool compute, uint64_t address);

// IEEE single (bits) to half, round to nearest even, with infinities and NaN kept.
uint16_t float_to_half(uint32_t bits);
// IEEE single to an unsigned or signed normalized integer of `bits` bits (clamped, NaN to 0, round to nearest).
uint32_t float_to_unorm(uint32_t f32, uint32_t bits);
int32_t float_to_snorm(uint32_t f32, uint32_t bits);

// --- SSBOs and images ---
struct SsboDesc {
  uint64_t address = 0;
  uint32_t texture_format = 0;     // a5xx_tex_fmt (an image), or the buffer's element format
  uint8_t swap = 0;
  uint32_t cpp = 4;                // bytes per element
  bool buffer = true;              // a buffer: `elements` split at bit 16 into WIDTH/HEIGHT
  uint32_t elements = 0;
  uint32_t width = 0, height = 0, depth = 1;   // an image
  uint32_t pitch = 0, array_pitch = 0;         // an image, bytes
};
struct SsboWords {
  uint32_t d0[4];   // A5XX_SSBO_0, type ST4_SHADER
  uint32_t d1[2];   // A5XX_SSBO_1, type ST4_CONSTANTS
  uint32_t d2[2];   // A5XX_SSBO_2, type ST4_UBO
};
[[nodiscard]] DescriptorError encode_ssbo(const SsboDesc& desc, SsboWords* out);
// The three loads for `count` slots from `first` (Fragment or Compute).
[[nodiscard]] DescriptorError emit_ssbos(adreno_cs::StreamWriter& out, ShaderStage stage, uint32_t first, ArrayView<const SsboWords> slots);

// --- UBOs ---
struct UboBinding {
  uint64_t address = 0;            // 0: unbound (size 0)
  uint64_t bytes = 0;
};
inline constexpr uint32_t kMaxUbos = 16;
// The base addresses at DST_OFF 0 (VS, CS) or 80 (FS), then the sizes in vec4s (two 16-bit counts per dword, units of four UBOs) at DST_OFF 0
// (VS, CS) or 16 (FS). Unbound UBOs get size 0.
[[nodiscard]] DescriptorError emit_ubos(adreno_cs::StreamWriter& out, ShaderStage stage, ArrayView<const UboBinding> ubos);

// --- Textures and samplers through CP_LOAD_STATE4 ---
[[nodiscard]] DescriptorError emit_textures(adreno_cs::StreamWriter& out, ShaderStage stage, uint32_t first, ArrayView<const uint32_t> descriptors);
[[nodiscard]] DescriptorError emit_samplers(adreno_cs::StreamWriter& out, ShaderStage stage, uint32_t first, ArrayView<const uint32_t> samplers);
// TPL1_xS_TEX_COUNT for a stage.
void emit_texture_count(adreno_cs::StreamWriter& out, ShaderStage stage, uint32_t count);

// --- Indirect tables ---
inline constexpr uint32_t kTextureTableStride = 16;   // dwords per descriptor in memory
// Writes descriptor `slot` (12 dwords) into a table of 16-dword entries.
[[nodiscard]] DescriptorError write_texture_table(ArrayView<uint32_t> table, uint32_t slot, ArrayView<const uint32_t> descriptor);
[[nodiscard]] DescriptorError write_sampler_table(ArrayView<uint32_t> table, uint32_t slot, ArrayView<const uint32_t> sampler);
// TPL1_xS_TEX_CONST and TPL1_xS_TEX_SAMP for the stage; both 64-byte aligned.
[[nodiscard]] DescriptorError emit_texture_tables(adreno_cs::StreamWriter& out, ShaderStage stage, uint64_t descriptors, uint64_t samplers);

}  // namespace hardware::adreno_a5xx

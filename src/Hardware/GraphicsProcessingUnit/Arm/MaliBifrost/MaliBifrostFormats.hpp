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

// Pixel formats of an Arm Mali Bifrost GPU (docs/Hardware/Arm/MaliBifrost.md section 11 "Pixel format encoding"): the 22-bit pixel format word of
// textures, attributes and blend conversions (v6: a 12-bit channel swizzle, v7: an RGB Component Order; then the format index at bit 12 and sRGB at
// bit 20), and what each image and vertex format of the graphics interface is on this GPU: its format index on each architecture, its memory order,
// block size, tile-buffer form (Color Buffer Internal Format, writeback Color Format, the AU/PU blend conversions) and AFBC eligibility.
//
//   const FormatInfo* info = find_format(graphics::Format::B8G8R8A8Unorm);
//   uint32_t word = 0;
//   if (!info || !texture_format_word(7, *info, &word)) -> not a format this GPU samples
//   const uint32_t caps = format_caps(properties, graphics::Format::Bc1Unorm);   // kFormatSampled | ... | kFormatNative when TEXTURE_FEATURES(0) has it
#pragma once
#include <stdint.h>
#include "Graphics/GraphicsTypes.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostProperties.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_bifrost {

// A channel swizzle: for each output channel R, G, B, A the Channel it takes (desc::common::channel: R 0, G 1, B 2, A 3, 0 4, 1 5).
struct Swizzle {
  uint8_t r = 0, g = 1, b = 2, a = 3;
  constexpr uint8_t at(uint32_t i) const { return i == 0 ? r : i == 1 ? g : i == 2 ? b : a; }
  constexpr bool operator==(const Swizzle&) const = default;
};
inline constexpr uint8_t kChannelZero = 4, kChannelOne = 5;
inline constexpr Swizzle kSwizzleIdentity{0, 1, 2, 3};
// The 12-bit Component Swizzle: R at bits 0-2, G 3-5, B 6-8, A 9-11. False for a selector above 5.
[[nodiscard]] bool swizzle_bits(Swizzle swizzle, uint32_t* out);
// `outer` applied to the result of `inner`: channel i of the result is inner[outer[i]] (constants pass through).
constexpr Swizzle compose(Swizzle outer, Swizzle inner) {
  auto pick = [&](uint8_t s) -> uint8_t { return s < 4 ? inner.at(s) : s; };
  return Swizzle{pick(outer.r), pick(outer.g), pick(outer.b), pick(outer.a)};
}

// The v7 RGB Component Order that stands for a memory-order swizzle (RGBA, BGRA, RGB1, BGR1, RRRR, RRR1, RRRA, 000A, 0001, 0000, R000, RBGA,
// GRBA, GRB1). Channels a v7 format does not have read as 0 (alpha 1) by themselves, so R001 and RG01 are RGB1. Empty for any other swizzle.
[[nodiscard]] Optional<uint32_t> v7_component_order(Swizzle memory);
// The orders that v7 accepts for an AFBC image (section 11 "AFBC and ASTC pointer tags"), and the split of any other order into an allowed "pre"
// order and the "post" swizzle the view composes: memory = compose(post, pre). False when the order cannot be split (a non-bijective order).
[[nodiscard]] bool v7_afbc_order_allowed(uint32_t order);
struct AfbcOrderSplit {
  uint32_t pre_order = 0;
  Swizzle post;
};
[[nodiscard]] bool v7_afbc_split(Swizzle memory, AfbcOrderSplit* out);

enum class FormatKind : uint8_t { Unorm, Snorm, Uint, Sint, Float, Depth, Compressed };

// A graphics format on this GPU.
struct FormatInfo {
  graphics::Format format;
  uint8_t index_v6, index_v7;       // the Format enumeration value on each architecture (0: none there)
  Swizzle memory;                   // which channel each memory component is (the v6 swizzle; the v7 order is derived from it)
  bool srgb;
  FormatKind kind;
  uint8_t components;               // 1 to 4
  uint8_t block_width, block_height, block_bytes;   // 1 x 1 and the pixel size for uncompressed formats
  uint8_t max_channel_bits;         // the widest channel (the blend constant's precision)
  bool blendable;                   // the Bifrost tile buffer blends it (8-bit UNORM/sRGB, RGB565, RGBA4, RGB5A1, RGB10A2)
  uint8_t internal_format;          // Color Buffer Internal Format (render targets); RAW8 .. RAW128 for the formats that are not blendable
  uint8_t writeback_format;         // Color Format (render targets); RAW8 .. RAW128 for the formats that are not blendable
  uint8_t blend_pu_index, blend_au_index;   // the tile-buffer conversion formats of a blendable format (premultiplied, unpremultiplied)
  bool renderable;                  // a colour target (or the depth target for Depth)
  bool afbc;                        // may be AFBC-compressed (v6 and v7, sparse)
};

// The formats the GPU has, null for one it does not (Undefined, R9G9B9E5 as a target is only refused by renderable).
const FormatInfo* find_format(graphics::Format format);
// The pixel format word for a texture or a texel-buffer attribute: the swizzle (v6) or component order (v7) of the memory order, the index, sRGB.
// False when the format has no index on that architecture or the order has no v7 encoding. `arch`: 6 or 7.
[[nodiscard]] bool texture_format_word(uint32_t arch, const FormatInfo& info, uint32_t* out);
// The same word with an explicit swizzle (v6) or order (v7) and index (the CONSTANT format, blend conversions, YUV).
uint32_t pack_format_word_v6(uint32_t index, Swizzle swizzle, bool srgb);
uint32_t pack_format_word_v7(uint32_t index, uint32_t order, bool srgb);
// The format of an attribute the shader reads but the application did not bind: CONSTANT with swizzle 0000 (reads zero).
uint32_t constant_zero_format_word(uint32_t arch);
// The view swizzle a texture of this format needs on top of the application's: depth reads its value in R (v6: the RRRR swizzle is in the format
// word; v7 has no replicating order and composes it here). Identity for the other formats.
Swizzle format_view_swizzle(uint32_t arch, const FormatInfo& info);
// Bytes per sample in the tile buffer (section 11 "Tile size selection" step 2): 4 for a blendable format, else the pixel size rounded up to a power of
// two. A depth format counts 4.
uint32_t tile_buffer_bytes_per_sample(const FormatInfo& info);
// The Internal Conversion memory format of the blend descriptor: blendable formats take their AU (dithered) or PU conversion format with the RGBA
// order (never RGB1 on v7, section 11 "Blending"), RGB565 its RGB1 order; other formats their own pixel format word.
[[nodiscard]] bool blend_memory_format(uint32_t arch, const FormatInfo& info, bool dithered, uint32_t* out);

// What the GPU does with a format (graphics::FormatCap bits): sampled, filtered (not the integer formats), render target, blendable, storage, mipmaps,
// multisample; the block-compressed formats are sampled natively (kFormatNative) only when TEXTURE_FEATURES(0) has their index.
uint32_t format_caps(const Properties& properties, graphics::Format format);

// A vertex attribute format: the pixel format word of its type and component count (missing components read 0, the fourth 1). False for a
// format value outside the enumeration.
[[nodiscard]] bool vertex_format_word(uint32_t arch, uint8_t vertex_format, uint32_t* out);
uint32_t vertex_format_byte_size(uint8_t vertex_format);

}  // namespace hardware::mali_bifrost

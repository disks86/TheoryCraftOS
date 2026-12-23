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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptors.hpp"

namespace hardware::mali_bifrost {

namespace {

namespace fmt = desc::v7::format;   // the indices this unit uses are the same on v6 (A8 UNORM and Z32 exist on v7 only)
namespace order = desc::v7::rgb_component_order;
using graphics::Format;

constexpr uint8_t R = 0, G = 1, B = 2, A = 3, Z = kChannelZero, O = kChannelOne;
constexpr Swizzle kRGBA{R, G, B, A}, kBGRA{B, G, R, A}, kRGB1{R, G, B, O}, kBGR1{B, G, R, O}, kR001{R, Z, Z, O}, kRG01{R, G, Z, O},
    kRRRR{R, R, R, R}, k000R{Z, Z, Z, R}, k000A{Z, Z, Z, A};

// Color Buffer Internal Format and Color Format values (MaliBifrost.Descriptors.md).
constexpr uint8_t kIfR8G8B8A8 = 1, kIfR10G10B10A2 = 2, kIfR4G4B4A4 = 4, kIfR5G6B5A0 = 5, kIfR5G5B5A1 = 6, kIfRaw8 = 32, kIfRaw16 = 33, kIfRaw32 = 34,
                  kIfRaw64 = 35, kIfRaw128 = 36;
constexpr uint8_t kCfRaw8 = 0, kCfRaw16 = 1, kCfRaw32 = 3, kCfRaw64 = 5, kCfRaw96 = 6, kCfRaw128 = 7, kCfR8 = 16, kCfR8G8 = 17, kCfR8G8B8A8 = 19,
                  kCfR4G4B4A4 = 20, kCfR5G6B5 = 21, kCfR10G10B10A2 = 24, kCfR5G5B5A1 = 28;

constexpr uint8_t raw_internal(uint32_t bytes) {
  return bytes <= 1 ? kIfRaw8 : bytes <= 2 ? kIfRaw16 : bytes <= 4 ? kIfRaw32 : bytes <= 8 ? kIfRaw64 : kIfRaw128;
}
constexpr uint8_t raw_writeback(uint32_t bytes) {
  return bytes <= 1 ? kCfRaw8 : bytes <= 2 ? kCfRaw16 : bytes <= 4 ? kCfRaw32 : bytes <= 8 ? kCfRaw64 : bytes <= 12 ? kCfRaw96 : kCfRaw128;
}

// A colour format whose tile-buffer form is raw (not blendable by the fixed-function unit).
constexpr FormatInfo raw(Format f, uint32_t index, Swizzle memory, FormatKind kind, uint8_t components, uint8_t bytes, uint8_t bits, bool renderable) {
  return FormatInfo{f, static_cast<uint8_t>(index), static_cast<uint8_t>(index), memory, false, kind, components, 1, 1, bytes, bits, false,
                    raw_internal(bytes), raw_writeback(bytes), 0, 0, renderable, false};
}
// A blendable format: its internal and writeback formats and the PU / AU blend conversions.
constexpr FormatInfo blendable(Format f, uint32_t index, Swizzle memory, bool srgb, uint8_t components, uint8_t bytes, uint8_t bits, uint8_t internal,
                               uint8_t writeback, uint32_t pu, uint32_t au, bool afbc) {
  return FormatInfo{f, static_cast<uint8_t>(index), static_cast<uint8_t>(index), memory, srgb, FormatKind::Unorm, components, 1, 1, bytes, bits, true,
                    internal, writeback, static_cast<uint8_t>(pu), static_cast<uint8_t>(au), true, afbc};
}
constexpr FormatInfo compressed(Format f, uint32_t index, Swizzle memory, bool srgb, uint8_t components, uint8_t block_bytes) {
  return FormatInfo{f, static_cast<uint8_t>(index), static_cast<uint8_t>(index), memory, srgb, FormatKind::Compressed, components, 4, 4, block_bytes, 8,
                    false, 0, 0, 0, 0, false, false};
}

constexpr FormatKind U = FormatKind::Unorm, SN = FormatKind::Snorm, UI = FormatKind::Uint, SI = FormatKind::Sint, F = FormatKind::Float;

constexpr FormatInfo kFormats[] = {
    blendable(Format::B8G8R8A8Unorm, fmt::kRGBA8UNORM, kBGRA, false, 4, 4, 8, kIfR8G8B8A8, kCfR8G8B8A8, fmt::kRGBA8TB, fmt::kRGBA8TB, true),
    blendable(Format::R8G8B8A8Unorm, fmt::kRGBA8UNORM, kRGBA, false, 4, 4, 8, kIfR8G8B8A8, kCfR8G8B8A8, fmt::kRGBA8TB, fmt::kRGBA8TB, true),
    blendable(Format::B8G8R8A8Srgb, fmt::kRGBA8UNORM, kBGRA, true, 4, 4, 8, kIfR8G8B8A8, kCfR8G8B8A8, fmt::kRGBA8TB, fmt::kRGBA8TB, true),
    blendable(Format::R8G8B8A8Srgb, fmt::kRGBA8UNORM, kRGBA, true, 4, 4, 8, kIfR8G8B8A8, kCfR8G8B8A8, fmt::kRGBA8TB, fmt::kRGBA8TB, true),
    blendable(Format::R8Unorm, fmt::kR8UNORM, kR001, false, 1, 1, 8, kIfR8G8B8A8, kCfR8, fmt::kRGBA8TB, fmt::kRGBA8TB, true),
    blendable(Format::R8G8Unorm, fmt::kRG8UNORM, kRG01, false, 2, 2, 8, kIfR8G8B8A8, kCfR8G8, fmt::kRGBA8TB, fmt::kRGBA8TB, true),
    // A8: v6 reads it as R8 with the 000R swizzle, v7 has A8 UNORM (000A). The tile buffer keeps it as RGBA8 and writes back one byte.
    FormatInfo{Format::A8Unorm, static_cast<uint8_t>(fmt::kR8UNORM), static_cast<uint8_t>(fmt::kA8UNORM), k000A, false, U, 1, 1, 1, 1, 8, true,
               kIfR8G8B8A8, kCfR8, static_cast<uint8_t>(fmt::kRGBA8TB), static_cast<uint8_t>(fmt::kRGBA8TB), true, false},
    blendable(Format::B5G6R5Unorm, fmt::kRGB565, kBGR1, false, 3, 2, 6, kIfR5G6B5A0, kCfR5G6B5, fmt::kR5G6B5PU, fmt::kR5G6B5AU, true),
    blendable(Format::B5G5R5A1Unorm, fmt::kRGB5A1UNORM, kBGRA, false, 4, 2, 5, kIfR5G5B5A1, kCfR5G5B5A1, fmt::kRGB5A1PU, fmt::kRGB5A1AU, true),
    blendable(Format::B4G4R4A4Unorm, fmt::kRGBA4UNORM, kBGRA, false, 4, 2, 4, kIfR4G4B4A4, kCfR4G4B4A4, fmt::kRGBA4PU, fmt::kRGBA4AU, true),
    blendable(Format::R10G10B10A2Unorm, fmt::kRGB10A2UNORM, kRGBA, false, 4, 4, 10, kIfR10G10B10A2, kCfR10G10B10A2, fmt::kRGB10A2TB, fmt::kRGB10A2TB, true),
    // Depth: v6 samples it as R32F replicated (RRRR), v7 as Z32 (the replicating swizzle goes into the view).
    FormatInfo{Format::D32Float, static_cast<uint8_t>(fmt::kR32F), static_cast<uint8_t>(fmt::kZ32), kRRRR, false, FormatKind::Depth, 1, 1, 1, 4, 32, false,
               0, 0, 0, 0, true, false},
    raw(Format::R16G16B16A16Float, fmt::kRGBA16F, kRGBA, F, 4, 8, 16, true),
    raw(Format::R32G32B32A32Float, fmt::kRGBA32F, kRGBA, F, 4, 16, 32, true),
    raw(Format::R16G16B16A16Unorm, fmt::kRGBA16UNORM, kRGBA, U, 4, 8, 16, true),
    raw(Format::R32G32B32A32Uint, fmt::kRGBA32UI, kRGBA, UI, 4, 16, 32, true),
    raw(Format::R32G32B32A32Sint, fmt::kRGBA32I, kRGBA, SI, 4, 16, 32, true),
    raw(Format::R16G16B16A16Uint, fmt::kRGBA16UI, kRGBA, UI, 4, 8, 16, true),
    raw(Format::R16G16B16A16Sint, fmt::kRGBA16I, kRGBA, SI, 4, 8, 16, true),
    raw(Format::R8G8B8A8Uint, fmt::kRGBA8UI, kRGBA, UI, 4, 4, 8, true),
    raw(Format::R16G16B16A16Snorm, fmt::kRGBA16SNORM, kRGBA, SN, 4, 8, 16, true),
    compressed(Format::Bc1Unorm, fmt::kBC1UNORM, kRGBA, false, 4, 8),
    compressed(Format::Bc2Unorm, fmt::kBC2UNORM, kRGBA, false, 4, 16),
    compressed(Format::Bc3Unorm, fmt::kBC3UNORM, kRGBA, false, 4, 16),
    compressed(Format::Bc1Srgb, fmt::kBC1UNORM, kRGBA, true, 4, 8),
    compressed(Format::Bc2Srgb, fmt::kBC2UNORM, kRGBA, true, 4, 16),
    compressed(Format::Bc3Srgb, fmt::kBC3UNORM, kRGBA, true, 4, 16),
    raw(Format::R32Uint, fmt::kR32UI, kR001, UI, 1, 4, 32, true),
    raw(Format::R32Sint, fmt::kR32I, kR001, SI, 1, 4, 32, true),
    raw(Format::R32Float, fmt::kR32F, kR001, F, 1, 4, 32, true),
    raw(Format::R8Snorm, fmt::kR8SNORM, kR001, SN, 1, 1, 8, true),
    raw(Format::R8Uint, fmt::kR8UI, kR001, UI, 1, 1, 8, true),
    raw(Format::R8Sint, fmt::kR8I, kR001, SI, 1, 1, 8, true),
    raw(Format::R8G8Snorm, fmt::kRG8SNORM, kRG01, SN, 2, 2, 8, true),
    raw(Format::R8G8Uint, fmt::kRG8UI, kRG01, UI, 2, 2, 8, true),
    raw(Format::R8G8Sint, fmt::kRG8I, kRG01, SI, 2, 2, 8, true),
    raw(Format::R8G8B8A8Snorm, fmt::kRGBA8SNORM, kRGBA, SN, 4, 4, 8, true),
    raw(Format::R8G8B8A8Sint, fmt::kRGBA8I, kRGBA, SI, 4, 4, 8, true),
    raw(Format::R16Unorm, fmt::kR16UNORM, kR001, U, 1, 2, 16, true),
    raw(Format::R16Snorm, fmt::kR16SNORM, kR001, SN, 1, 2, 16, true),
    raw(Format::R16Uint, fmt::kR16UI, kR001, UI, 1, 2, 16, true),
    raw(Format::R16Sint, fmt::kR16I, kR001, SI, 1, 2, 16, true),
    raw(Format::R16Float, fmt::kR16F, kR001, F, 1, 2, 16, true),
    raw(Format::R16G16Unorm, fmt::kRG16UNORM, kRG01, U, 2, 4, 16, true),
    raw(Format::R16G16Snorm, fmt::kRG16SNORM, kRG01, SN, 2, 4, 16, true),
    raw(Format::R16G16Uint, fmt::kRG16UI, kRG01, UI, 2, 4, 16, true),
    raw(Format::R16G16Sint, fmt::kRG16I, kRG01, SI, 2, 4, 16, true),
    raw(Format::R16G16Float, fmt::kRG16F, kRG01, F, 2, 4, 16, true),
    raw(Format::R32G32Uint, fmt::kRG32UI, kRG01, UI, 2, 8, 32, true),
    raw(Format::R32G32Sint, fmt::kRG32I, kRG01, SI, 2, 8, 32, true),
    raw(Format::R32G32Float, fmt::kRG32F, kRG01, F, 2, 8, 32, true),
    // The 96-bit formats: sampled and read as attributes; no power-of-two tile-buffer form, so not render targets.
    raw(Format::R32G32B32Uint, fmt::kRGB32UI, kRGB1, UI, 3, 12, 32, false),
    raw(Format::R32G32B32Sint, fmt::kRGB32I, kRGB1, SI, 3, 12, 32, false),
    raw(Format::R32G32B32Float, fmt::kRGB32F, kRGB1, F, 3, 12, 32, false),
    raw(Format::R11G11B10Float, fmt::kR11FG11FB10F, kRGB1, F, 3, 4, 11, true),
    raw(Format::R9G9B9E5Float, fmt::kR9FG9FB9FE5F, kRGB1, F, 3, 4, 14, false),
    raw(Format::R10G10B10A2Uint, fmt::kRGB10A2UI, kRGBA, UI, 4, 4, 10, true),
    compressed(Format::Bc4Unorm, fmt::kBC4UNORM, kR001, false, 1, 8),
    compressed(Format::Bc4Snorm, fmt::kBC4SNORM, kR001, false, 1, 8),
    compressed(Format::Bc5Unorm, fmt::kBC5UNORM, kRG01, false, 2, 16),
    compressed(Format::Bc5Snorm, fmt::kBC5SNORM, kRG01, false, 2, 16),
    compressed(Format::Bc6hUfloat, fmt::kBC6HUF16, kRGB1, false, 3, 16),
    compressed(Format::Bc6hSfloat, fmt::kBC6HSF16, kRGB1, false, 3, 16),
    compressed(Format::Bc7Unorm, fmt::kBC7UNORM, kRGBA, false, 4, 16),
    compressed(Format::Bc7Srgb, fmt::kBC7UNORM, kRGBA, true, 4, 16),
};

// The v7 orders that have a swizzle meaning (memory order of the channels), and that order's swizzle.
struct OrderSwizzle {
  uint32_t order;
  Swizzle swizzle;
};
constexpr OrderSwizzle kOrders[] = {
    {order::kRGBA, kRGBA},          {order::kBGRA, kBGRA},          {order::kRGB1, kRGB1},          {order::kBGR1, kBGR1},
    {order::kGRBA, {G, R, B, A}},   {order::kGRB1, {G, R, B, O}},   {order::kRBGA, {R, B, G, A}},   {order::kRRRR, kRRRR},
    {order::kRRR1, {R, R, R, O}},   {order::kRRRA, {R, R, R, A}},   {order::k000A, k000A},          {order::k0001, {Z, Z, Z, O}},
    {order::k0000, {Z, Z, Z, Z}},   {order::kR000, {R, Z, Z, Z}},
};
constexpr uint32_t kAfbcAllowed[] = {order::kRGBA, order::kRGB1, order::kRRRR, order::kRRR1, order::kRRRA, order::k000A, order::k0001, order::k0000};

constexpr uint32_t kFormatWordIndexShift = 12, kFormatWordSrgb = 1u << 20;

bool is_integer(FormatKind kind) { return kind == FormatKind::Uint || kind == FormatKind::Sint; }

}  // namespace

bool swizzle_bits(Swizzle s, uint32_t* out) {
  uint32_t bits = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t c = s.at(i);
    if (c > kChannelOne) [[unlikely]] return false;
    bits |= c << (3 * i);
  }
  *out = bits;
  return true;
}

Optional<uint32_t> v7_component_order(Swizzle memory) {
  // A missing channel reads 0 on v7 (alpha 1): R001 and RG01 are written RGB1.
  if (memory == kR001 || memory == kRG01) return Optional<uint32_t>(uint32_t{order::kRGB1});
  for (const OrderSwizzle& o : kOrders) {
    if (o.swizzle == memory) return Optional<uint32_t>(o.order);
  }
  return {};
}

bool v7_afbc_order_allowed(uint32_t value) {
  for (uint32_t allowed : kAfbcAllowed) {
    if (allowed == value) return true;
  }
  return false;
}

bool v7_afbc_split(Swizzle memory, AfbcOrderSplit* out) {
  const Optional<uint32_t> direct = v7_component_order(memory);
  if (direct && v7_afbc_order_allowed(*direct)) {
    *out = AfbcOrderSplit{*direct, kSwizzleIdentity};
    return true;
  }
  // A permutation of the colour channels (alpha and constants staying where they are): store as RGBA or RGB1 and let the view put the channels back.
  bool seen[4] = {};
  Swizzle post = kSwizzleIdentity;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint8_t c = memory.at(i);
    if (c < 4) {
      if (seen[c]) [[unlikely]] return false;   // not bijective: no pre order reproduces it
      seen[c] = true;
    }
    if (i == 0) post.r = c;
    if (i == 1) post.g = c;
    if (i == 2) post.b = c;
    if (i == 3) post.a = c;
  }
  const bool alpha_one = memory.a == kChannelOne;
  if (!alpha_one && memory.a != A) [[unlikely]] return false;
  *out = AfbcOrderSplit{alpha_one ? uint32_t{order::kRGB1} : uint32_t{order::kRGBA}, post};
  return true;
}

const FormatInfo* find_format(Format format) {
  for (const FormatInfo& info : kFormats) {
    if (info.format == format) return &info;
  }
  return nullptr;
}

uint32_t pack_format_word_v6(uint32_t index, Swizzle swizzle, bool srgb) {
  uint32_t bits = 0;
  (void)swizzle_bits(swizzle, &bits);   // (an invalid selector leaves its bits 0: R)
  return bits | (index & 0xFF) << kFormatWordIndexShift | (srgb ? kFormatWordSrgb : 0);
}

uint32_t pack_format_word_v7(uint32_t index, uint32_t value, bool srgb) {
  return (value & 0xFFF) | (index & 0xFF) << kFormatWordIndexShift | (srgb ? kFormatWordSrgb : 0);
}

bool texture_format_word(uint32_t arch, const FormatInfo& info, uint32_t* out) {
  if (arch == 6) {
    if (info.index_v6 == 0) [[unlikely]] return false;
    // v6 has no A8 UNORM: A8 is the R8 UNORM byte moved into alpha.
    *out = pack_format_word_v6(info.index_v6, info.format == Format::A8Unorm ? k000R : info.memory, info.srgb);
    return true;
  }
  if (arch != 7 || info.index_v7 == 0) [[unlikely]] return false;
  // v7 Z32 is read as itself (RGBA); the depth replication goes into the view swizzle.
  const Swizzle memory = info.kind == FormatKind::Depth ? kRGBA : info.memory;
  const Optional<uint32_t> value = v7_component_order(memory);
  if (!value) [[unlikely]] return false;
  *out = pack_format_word_v7(info.index_v7, *value, info.srgb);
  return true;
}

uint32_t constant_zero_format_word(uint32_t arch) {
  return arch == 6 ? pack_format_word_v6(fmt::kConstant, Swizzle{Z, Z, Z, Z}, false) : pack_format_word_v7(fmt::kConstant, order::k0000, false);
}

Swizzle format_view_swizzle(uint32_t arch, const FormatInfo& info) {
  if (arch == 7 && info.kind == FormatKind::Depth) return kRRRR;
  return kSwizzleIdentity;
}

uint32_t tile_buffer_bytes_per_sample(const FormatInfo& info) {
  if (info.blendable || info.kind == FormatKind::Depth) return 4;
  const uint32_t bytes = info.block_bytes;
  return bytes <= 1 ? 1 : 1u << (32 - __builtin_clz(bytes - 1));
}

bool blend_memory_format(uint32_t arch, const FormatInfo& info, bool dithered, uint32_t* out) {
  if (info.kind == FormatKind::Compressed || info.kind == FormatKind::Depth || !info.renderable) [[unlikely]] return false;
  if (!info.blendable) return texture_format_word(arch, info, out);
  const uint32_t index = dithered ? info.blend_au_index : info.blend_pu_index;
  // RGB565 has no alpha: its conversion keeps the RGB1 order; every other blendable conversion is RGBA (never RGB1 on v7).
  const bool no_alpha = info.internal_format == kIfR5G6B5A0;
  if (arch == 6) {
    *out = pack_format_word_v6(index, no_alpha ? kRGB1 : kRGBA, info.srgb);
    return true;
  }
  if (arch != 7) [[unlikely]] return false;
  *out = pack_format_word_v7(index, no_alpha ? uint32_t{order::kRGB1} : uint32_t{order::kRGBA}, info.srgb);
  return true;
}

uint32_t format_caps(const Properties& properties, Format format) {
  const FormatInfo* info = find_format(format);
  if (!info) return 0;
  if (info->kind == FormatKind::Compressed) {
    // TEXTURE_FEATURES(0) bit n: the compressed format with index n (section 5).
    const bool native = info->index_v7 < 32 && (properties.raw.texture_features[0] >> info->index_v7 & 1) != 0;
    return native ? graphics::kFormatSampled | graphics::kFormatFiltered | graphics::kFormatMipmaps | graphics::kFormatNative : 0;
  }
  uint32_t caps = graphics::kFormatSampled | graphics::kFormatMipmaps;
  if (!is_integer(info->kind)) caps |= graphics::kFormatFiltered;
  if (info->renderable) {
    caps |= graphics::kFormatRenderTarget | graphics::kFormatMultisample;
    if (info->blendable) caps |= graphics::kFormatBlendable;
  }
  // Storage images go through the attribute path (section 11 "Attribute buffers and instancing"): every uncompressed colour format except A8,
  // RGBA4 and the shared-exponent one.
  if (info->kind != FormatKind::Depth && format != Format::A8Unorm && format != Format::B4G4R4A4Unorm && format != Format::R9G9B9E5Float)
    caps |= graphics::kFormatStorage;
  return caps;
}

// --- Vertex formats (graphics::VertexFormat): type * 4 + components - 1 for the plain ones, 48 to 52 the packed ones.
namespace {
constexpr uint32_t kVertexTypeCount = 12, kVertexPackedFirst = 48, kVertexFormatEnd = 53;
// Index of the 1, 2, 3 and 4-component format for each VertexType (Float, Unorm8, Snorm8, Uint8, Sint8, Unorm16, Snorm16, Uint16, Sint16, Half, Uint32,
// Sint32).
constexpr uint8_t kVertexIndex[kVertexTypeCount][4] = {
    {fmt::kR32F, fmt::kRG32F, fmt::kRGB32F, fmt::kRGBA32F},
    {fmt::kR8UNORM, fmt::kRG8UNORM, fmt::kRGB8UNORM, fmt::kRGBA8UNORM},
    {fmt::kR8SNORM, fmt::kRG8SNORM, fmt::kRGB8SNORM, fmt::kRGBA8SNORM},
    {fmt::kR8UI, fmt::kRG8UI, fmt::kRGB8UI, fmt::kRGBA8UI},
    {fmt::kR8I, fmt::kRG8I, fmt::kRGB8I, fmt::kRGBA8I},
    {fmt::kR16UNORM, fmt::kRG16UNORM, fmt::kRGB16UNORM, fmt::kRGBA16UNORM},
    {fmt::kR16SNORM, fmt::kRG16SNORM, fmt::kRGB16SNORM, fmt::kRGBA16SNORM},
    {fmt::kR16UI, fmt::kRG16UI, fmt::kRGB16UI, fmt::kRGBA16UI},
    {fmt::kR16I, fmt::kRG16I, fmt::kRGB16I, fmt::kRGBA16I},
    {fmt::kR16F, fmt::kRG16F, fmt::kRGB16F, fmt::kRGBA16F},
    {fmt::kR32UI, fmt::kRG32UI, fmt::kRGB32UI, fmt::kRGBA32UI},
    {fmt::kR32I, fmt::kRG32I, fmt::kRGB32I, fmt::kRGBA32I},
};
constexpr uint8_t kVertexTypeBytes[kVertexTypeCount] = {4, 1, 1, 1, 1, 2, 2, 2, 2, 2, 4, 4};
constexpr Swizzle kComponentSwizzle[4] = {kR001, kRG01, kRGB1, kRGBA};
struct PackedVertex {
  uint8_t index;
  Swizzle memory;
};
constexpr PackedVertex kPackedVertex[kVertexFormatEnd - kVertexPackedFirst] = {
    {fmt::kRGBA8UNORM, kBGRA},       // Bgra8Unorm
    {fmt::kRGB10A2UNORM, kRGBA},     // Rgb10A2Unorm
    {fmt::kRGB10A2UI, kRGBA},        // Rgb10A2Uint
    {fmt::kR11FG11FB10F, kRGB1},     // Rg11B10Float
    {fmt::kRGBA8UNORM, kBGR1},       // Bgrx8Unorm
};
}  // namespace

bool vertex_format_word(uint32_t arch, uint8_t vertex_format, uint32_t* out) {
  if (vertex_format >= kVertexFormatEnd || (arch != 6 && arch != 7)) [[unlikely]] return false;
  uint32_t index = 0;
  Swizzle memory;
  if (vertex_format >= kVertexPackedFirst) {
    index = kPackedVertex[vertex_format - kVertexPackedFirst].index;
    memory = kPackedVertex[vertex_format - kVertexPackedFirst].memory;
  } else {
    index = kVertexIndex[vertex_format / 4][vertex_format % 4];
    memory = kComponentSwizzle[vertex_format % 4];
  }
  if (arch == 6) {
    *out = pack_format_word_v6(index, memory, false);
    return true;
  }
  const Optional<uint32_t> value = v7_component_order(memory);
  if (!value) [[unlikely]] return false;
  *out = pack_format_word_v7(index, *value, false);
  return true;
}

uint32_t vertex_format_byte_size(uint8_t vertex_format) {
  if (vertex_format >= kVertexFormatEnd) return 0;
  if (vertex_format >= kVertexPackedFirst) return 4;
  return kVertexTypeBytes[vertex_format / 4] * (vertex_format % 4 + 1u);
}

}  // namespace hardware::mali_bifrost

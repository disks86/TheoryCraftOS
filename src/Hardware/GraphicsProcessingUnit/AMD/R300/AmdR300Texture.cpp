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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Texture.hpp"

namespace hardware::amd_r300 {

namespace {

using S = Swizzle;

struct ApiRow {
  uint8_t code;
  bool second_table;
  Swizzle a, r, g, b;
  bool srgb;
  bool yuv;
};

// Indexed by ApiFormat. Each row is the hardware format of 11.12 and the selectors that put its components where the API wants them.
constexpr ApiRow kApi[static_cast<uint32_t>(ApiFormat::Count)] = {
    {0x00, false, S::One, S::X, S::Zero, S::Zero, false, false},   // R8
    {0x00, false, S::X, S::Zero, S::Zero, S::Zero, false, false},  // A8
    {0x00, false, S::One, S::X, S::X, S::X, false, false},         // L8
    {0x00, false, S::X, S::X, S::X, S::X, false, false},           // I8
    {0x03, false, S::Y, S::X, S::X, S::X, false, false},           // L8A8
    {0x03, false, S::One, S::X, S::Y, S::Zero, false, false},      // R8G8
    {0x06, false, S::One, S::Z, S::Y, S::X, false, false},         // B5G6R5 (blue in the low bits)
    {0x0B, false, S::W, S::Z, S::Y, S::X, false, false},           // B5G5R5A1
    {0x0A, false, S::W, S::Z, S::Y, S::X, false, false},           // B4G4R4A4
    {0x0C, false, S::W, S::Z, S::Y, S::X, false, false},           // B8G8R8A8
    {0x0C, false, S::One, S::Z, S::Y, S::X, false, false},         // B8G8R8X8
    {0x0C, false, S::W, S::X, S::Y, S::Z, false, false},           // R8G8B8A8
    {0x0C, false, S::One, S::X, S::Y, S::Z, false, false},         // R8G8B8X8
    {0x0D, false, S::W, S::Z, S::Y, S::X, false, false},           // B10G10R10A2
    {0x0D, false, S::W, S::X, S::Y, S::Z, false, false},           // R10G10B10A2
    {0x01, false, S::One, S::X, S::Zero, S::Zero, false, false},   // R16
    {0x04, false, S::One, S::X, S::Y, S::Zero, false, false},      // R16G16
    {0x0E, false, S::W, S::X, S::Y, S::Z, false, false},           // R16G16B16A16
    {0x18, false, S::One, S::X, S::Zero, S::Zero, false, false},   // R16F
    {0x19, false, S::One, S::X, S::Y, S::Zero, false, false},      // R16G16F
    {0x1A, false, S::W, S::X, S::Y, S::Z, false, false},           // R16G16B16A16F
    {0x1B, false, S::One, S::X, S::Zero, S::Zero, false, false},   // R32F
    {0x1C, false, S::One, S::X, S::Y, S::Zero, false, false},      // R32G32F
    {0x1D, false, S::W, S::X, S::Y, S::Z, false, false},           // R32G32B32A32F
    {0x0F, false, S::W, S::X, S::Y, S::Z, false, false},           // DXT1
    {0x10, false, S::W, S::X, S::Y, S::Z, false, false},           // DXT3
    {0x11, false, S::W, S::X, S::Y, S::Z, false, false},           // DXT5
    {0x05, true, S::One, S::X, S::Zero, S::Zero, false, false},    // RGTC1 = ATI1N (R500)
    {0x1F, false, S::One, S::X, S::Y, S::Zero, false, false},      // RGTC2 = ATI2N (R400 class and later)
    {0x01, false, S::X, S::X, S::X, S::X, false, false},           // Z16 read as X16
    {0x06, true, S::X, S::X, S::X, S::X, false, false},            // Z24S8: Y8X24 on R500 (replaced below before R500)
    {0x15, false, S::W, S::X, S::Y, S::Z, false, true},            // UYVY: bytes U Y0 V Y1 are YVYU from the top
    {0x14, false, S::W, S::X, S::Y, S::Z, false, true},            // YUY2: bytes Y0 U Y1 V are VYUY from the top
    {0x0C, false, S::W, S::Z, S::Y, S::X, true, false},            // B8G8R8A8 sRGB
    {0x0C, false, S::W, S::X, S::Y, S::Z, true, false},            // R8G8B8A8 sRGB
    {0x0F, false, S::W, S::X, S::Y, S::Z, true, false},            // DXT1 sRGB
    {0x10, false, S::W, S::X, S::Y, S::Z, true, false},            // DXT3 sRGB
    {0x11, false, S::W, S::X, S::Y, S::Z, true, false},            // DXT5 sRGB
};

constexpr bool is_dxt(uint32_t code, bool second_table) { return !second_table && code >= 0x0F && code <= 0x11; }

}  // namespace

bool api_texture_view(const AmdR300Chip& chip, ApiFormat format, TextureView* out) {
  const uint32_t index = static_cast<uint32_t>(format);
  if (index >= static_cast<uint32_t>(ApiFormat::Count)) [[unlikely]] return false;
  const ApiRow& row = kApi[index];
  TextureView view;
  view.format = row.code;
  view.second_table = row.second_table;
  view.a = row.a, view.r = row.r, view.g = row.g, view.b = row.b;
  view.srgb = row.srgb;
  view.yuv_to_rgb = row.yuv;
  if (format == ApiFormat::Z24S8 && !chip.r500_group()) {
    // Before R500 24-bit depth is sampled as Y16X16 and recombined in the shader (11.12).
    view.format = 0x04;
    view.second_table = false;
    view.depth_fixup = true;
  }
  if (!texture_format_supported(chip, view.format, view.second_table)) return false;
  *out = view;
  return true;
}

const char* texture_status_name(TextureStatus status) {
  switch (status) {
    case TextureStatus::Ok: return "ok";
    case TextureStatus::BadUnit: return "bad unit";
    case TextureStatus::BadLayout: return "layout does not match";
    case TextureStatus::BadFormat: return "bad format";
    case TextureStatus::BadSampler: return "bad sampler";
    case TextureStatus::BadAddress: return "bad address";
  }
  return "?";
}

TexWrap effective_wrap(TexWrap wrap, const SamplerState& sampler) {
  const bool nearest = sampler.mag == TexFilter::Nearest && sampler.min == TexFilter::Nearest;
  if (!nearest) return wrap;
  if (wrap == TexWrap::Clamp) return TexWrap::ClampToEdge;
  if (wrap == TexWrap::MirrorOnceClamp) return TexWrap::MirrorOnceToEdge;
  return wrap;
}

bool anisotropy_code(uint32_t ratio, uint32_t* code) {
  if (!is_power_of_two(ratio) || ratio > 16) [[unlikely]] return false;
  *code = log2_floor(ratio);
  return true;
}

uint32_t lod_bias_field(int32_t bias_32nds) {
  const int32_t clamped = bias_32nds < -512 ? -512 : bias_32nds > 511 ? 511 : bias_32nds;
  return static_cast<uint32_t>(clamped) & 0x3FFu;
}

TextureStatus encode_texture(const AmdR300Chip& chip, uint32_t unit, const TextureDesc& desc, const BufferLayout& layout,
                             const SamplerState& sampler, uint64_t gpu_address, TextureRegisters* out) {
  if (unit >= tex_reg::kUnits) [[unlikely]] return TextureStatus::BadUnit;
  const TextureView& view = desc.view;
  FormatInfo format;
  if (!texture_format_info(view.format, view.second_table, &format)) [[unlikely]] return TextureStatus::BadFormat;
  if (!texture_format_supported(chip, view.format, view.second_table)) [[unlikely]] return TextureStatus::BadFormat;
  const uint32_t swizzles[4] = {static_cast<uint32_t>(view.a), static_cast<uint32_t>(view.r), static_cast<uint32_t>(view.g),
                                static_cast<uint32_t>(view.b)};
  for (uint32_t s : swizzles) {
    if (s > static_cast<uint32_t>(Swizzle::One)) [[unlikely]] return TextureStatus::BadFormat;
  }
  constexpr uint32_t kSignedAll = tex_reg::kSignedW | tex_reg::kSignedZ | tex_reg::kSignedY | tex_reg::kSignedX;
  if ((view.signed_components & ~kSignedAll) != 0 || desc.endian_swap > 3) [[unlikely]] return TextureStatus::BadFormat;

  // The layout must be the one made for this format and at least as large as the API size.
  if (layout.level_count == 0 || layout.level_count > kMaxLayoutLevels) [[unlikely]] return TextureStatus::BadLayout;
  if (layout.format.bits != format.bits || layout.format.block_width != format.block_width ||
      layout.format.block_height != format.block_height) [[unlikely]] {
    return TextureStatus::BadLayout;
  }
  const LevelLayout& base = layout.level[0];
  const uint32_t depth = desc.kind == TextureKind::Texture3D ? desc.depth : 1u;
  if (desc.width == 0 || desc.height == 0 || depth == 0 || desc.width > base.width || desc.height > base.height || depth > base.depth)
      [[unlikely]] {
    return TextureStatus::BadLayout;
  }
  if (desc.width > max_texture_dimension(chip) || desc.height > max_texture_dimension(chip)) [[unlikely]] return TextureStatus::BadLayout;

  // Sampler fields.
  const uint32_t wraps[3] = {static_cast<uint32_t>(effective_wrap(sampler.wrap_s, sampler)),
                             static_cast<uint32_t>(effective_wrap(sampler.wrap_t, sampler)),
                             static_cast<uint32_t>(effective_wrap(sampler.wrap_r, sampler))};
  for (uint32_t w : wraps) {
    if (w > 7) [[unlikely]] return TextureStatus::BadSampler;
  }
  const uint32_t mag = static_cast<uint32_t>(sampler.mag), min = static_cast<uint32_t>(sampler.min);
  const uint32_t mip = static_cast<uint32_t>(sampler.mip);
  if (mag - 1 > 2 || min - 1 > 2 || mip > 2 || sampler.chroma_key_mode > 2) [[unlikely]] return TextureStatus::BadSampler;
  uint32_t aniso = 0;
  if (!anisotropy_code(sampler.max_anisotropy, &aniso)) [[unlikely]] return TextureStatus::BadSampler;
  if (sampler.max_level >= layout.level_count) [[unlikely]] return TextureStatus::BadSampler;

  // TX_OFFSET: 32-byte aligned level-0 address with the tiling of level 0.
  if ((gpu_address & 31) != 0 || gpu_address > 0xFFFFFFFFull || layout.total_bytes > 0x100000000ull - gpu_address) [[unlikely]] {
    return TextureStatus::BadAddress;
  }

  TextureRegisters regs;
  regs.filter0 = wraps[0] | wraps[1] << 3 | wraps[2] << 6 | mag << 9 | min << 11 | mip << 13 | (sampler.max_level & 0xFu) << 17 |
                 aniso << 21 | (unit & 0xFu) << 28;
  regs.filter1 = sampler.chroma_key_mode | lod_bias_field(sampler.lod_bias_32nds) << 3;
  if (chip.capabilities().dxtc_swizzle && is_dxt(view.format, view.second_table)) regs.filter1 |= tex_reg::kDxtcSwizzle;
  if (chip.r500_group()) regs.filter1 |= tex_reg::kBorderFix;   // always set on R500

  const uint32_t w1 = desc.width - 1, h1 = desc.height - 1;
  const uint32_t log_depth = desc.kind == TextureKind::Texture3D ? log2_ceil(desc.depth) : 0u;
  regs.format0 = (w1 & 0x7FFu) | (h1 & 0x7FFu) << 11 | (log_depth & 0xFu) << 22 | ((layout.level_count - 1) & 0xFu) << 26;
  if (layout.explicit_pitch) regs.format0 |= tex_reg::kPitchEnable;

  const uint32_t coord = desc.kind == TextureKind::Texture3D ? 1u : desc.kind == TextureKind::Cube ? 2u : 0u;
  regs.format1 = (view.format & 0x1Fu) | view.signed_components | swizzles[0] << 9 | swizzles[1] << 12 | swizzles[2] << 15 |
                 swizzles[3] << 18 | coord << 25;
  if (view.srgb) regs.format1 |= tex_reg::kGamma;
  if (view.yuv_to_rgb) regs.format1 |= tex_reg::kYuvToRgb;

  regs.format2 = layout.explicit_pitch ? ((layout.pitch_texels - 1) & 0x3FFFu) : 0u;
  if (view.second_table) regs.format2 |= tex_reg::kFormatMsb;
  if (chip.r500_group()) {
    if ((w1 >> 11) & 1) regs.format2 |= tex_reg::kWidthBit11;
    if ((h1 >> 11) & 1) regs.format2 |= tex_reg::kHeightBit11;
  }

  regs.offset = static_cast<uint32_t>(gpu_address) | desc.endian_swap | (base.macro ? 1u << 2 : 0u) |
                static_cast<uint32_t>(base.micro) << 3;
  regs.chroma_key = sampler.chroma_key;
  regs.border_color = sampler.border_argb;

  if (chip.capabilities().us_format0) {
    // R520: a dimension above 2048 is folded into the 11-bit field, with a marker in the depth field.
    uint32_t us_w = w1 & 0x7FFu, us_h = h1 & 0x7FFu, us_d = log_depth & 0xFu;
    if (desc.width > 2048) us_w = (0x7FFu + us_w) >> 1, us_d |= 0xDu;
    if (desc.height > 2048) us_h = (0x7FFu + us_h) >> 1, us_d |= 0xEu;
    regs.has_us_format0 = true;
    regs.us_format0 = us_w | us_h << 11 | us_d << 22;
  }
  *out = regs;
  return TextureStatus::Ok;
}

void append_texture(AmdR300CommandWriter& writer, uint32_t unit, const TextureRegisters& regs) {
  if (unit >= tex_reg::kUnits) [[unlikely]] {
    writer.packet3(packet::kNop, ArrayView<const uint32_t>());   // an empty packet fails the writer
    return;
  }
  const uint32_t step = unit * 4;
  writer.reg(tex_reg::kFilter0 + step, regs.filter0);
  writer.reg(tex_reg::kFilter1 + step, regs.filter1);
  writer.reg(tex_reg::kFormat0 + step, regs.format0);
  writer.reg(tex_reg::kFormat1 + step, regs.format1);
  writer.reg(tex_reg::kFormat2 + step, regs.format2);
  writer.reg(tex_reg::kOffset + step, regs.offset);
  writer.reg(tex_reg::kChromaKey + step, regs.chroma_key);
  writer.reg(tex_reg::kBorderColor + step, regs.border_color);
  if (regs.has_us_format0) writer.reg(tex_reg::kUsFormat0 + step, regs.us_format0);
}

void append_texture_enable(AmdR300CommandWriter& writer, uint32_t unit_mask) {
  writer.reg(tex_reg::kInvalTags, 0);
  writer.reg(tex_reg::kEnable, unit_mask & 0xFFFFu);
}

}  // namespace hardware::amd_r300

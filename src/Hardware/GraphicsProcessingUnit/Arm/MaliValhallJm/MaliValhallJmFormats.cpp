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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDescriptors.hpp"

namespace hardware::mali_valhall_jm::formats {

namespace {

static_assert(sizeof(kFormats) / sizeof(kFormats[0]) == kPixelFormatCount);

constexpr uint32_t kOrderMask = 0xFFFu;
constexpr uint32_t kSitingShift = 9, kSitingMask = 7u << kSitingShift;

const BlendableInfo* blendable(PixelFormat format) {
  for (const BlendableInfo& entry : kBlendable) {
    if (entry.format == format) {
      return &entry;
    }
  }
  return nullptr;
}

constexpr uint32_t next_power_of_two(uint32_t value) { return value <= 1 ? 1 : 1u << (32 - __builtin_clz(value - 1)); }

}  // namespace

const FormatInfo& info(PixelFormat format) {
  const uint32_t index = static_cast<uint32_t>(format);
  return kFormats[index < kPixelFormatCount ? index : 0];
}

Optional<PixelFormat> find(StringView name) {
  for (uint32_t i = 0; i < kPixelFormatCount; ++i) {
    if (name == StringView(kFormats[i].name)) {
      return static_cast<PixelFormat>(i);
    }
  }
  return {};
}

bool supported(PixelFormat format, uint8_t bindings, const uint32_t (&texture_features)[4]) {
  const FormatInfo& entry = info(format);
  if ((entry.bindings & bindings) != bindings) {
    return false;
  }
  if (entry.kind != Kind::Compressed) {
    return true;
  }
  const uint32_t bit = entry.family;   // < 128: the generator takes it from the Format enum (8 bits, compressed values below 32)
  return bit < 128 && ((texture_features[bit / 32] >> (bit % 32)) & 1u) != 0;
}

Optional<uint32_t> pixel_format_word(PixelFormat format) {
  const FormatInfo& entry = info(format);
  if (entry.kind == Kind::RenderOnly) [[unlikely]] {
    return {};
  }
  return entry.word;
}

Optional<uint32_t> yuv_word_with_siting(PixelFormat format, uint32_t cr_siting) {
  const FormatInfo& entry = info(format);
  if (entry.kind != Kind::Yuv || cr_siting > 7) [[unlikely]] {
    return {};
  }
  return (entry.word & ~kSitingMask) | (cr_siting << kSitingShift);
}

Optional<uint32_t> blend_conversion_word(PixelFormat format) {
  const FormatInfo& entry = info(format);
  if (entry.kind == Kind::RenderOnly) [[unlikely]] {
    return {};
  }
  uint32_t word = entry.word;
  if (entry.kind != Kind::Yuv && (word & kOrderMask) == desc::RgbComponentOrder::kRgb1) {
    word = (word & ~kOrderMask) | desc::RgbComponentOrder::kRgba;
  }
  return word;
}

Optional<RenderTargetFormat> render_target_format(PixelFormat format) {
  const FormatInfo& entry = info(format);
  if ((entry.bindings & kRender) == 0) [[unlikely]] {
    return {};
  }
  RenderTargetFormat out;
  out.bits = entry.bits;
  if (const BlendableInfo* blend = blendable(format)) {
    out.internal = blend->internal;
    out.writeback = blend->writeback;
    out.float_writeback = blend->float_writeback;
    out.srgb = blend->srgb;
    out.blendable = true;
    return out;
  }
  // RAW. A YUV render target has no pixel bits here (it is written by the YUV writeback path, not as RAW): refused.
  if (entry.bits == 0) [[unlikely]] {
    return {};
  }
  const uint32_t internal_bits = next_power_of_two(entry.bits < 8 ? 8 : entry.bits);
  bool have_internal = false, have_writeback = false;
  for (const RawFormat& raw : kRawInternal) {
    if (raw.bits == internal_bits) {
      out.internal = raw.value;
      have_internal = true;
    }
  }
  for (const RawFormat& raw : kRawWriteback) {
    if (raw.bits == entry.bits) {
      out.writeback = raw.value;
      have_writeback = true;
    }
  }
  if (!have_internal || !have_writeback) [[unlikely]] {
    return {};
  }
  out.srgb = entry.srgb;
  return out;
}

Optional<uint64_t> tight_surface_bytes(PixelFormat format, uint32_t width, uint32_t height, uint32_t depth) {
  const FormatInfo& entry = info(format);
  if (entry.kind == Kind::Yuv || entry.kind == Kind::RenderOnly || entry.block_bytes == 0) [[unlikely]] {
    return {};
  }
  if (width == 0 || height == 0 || depth == 0) [[unlikely]] {
    return {};
  }
  const uint64_t blocks_x = (uint64_t{width} + entry.block_width - 1) / entry.block_width;
  const uint64_t blocks_y = (uint64_t{height} + entry.block_height - 1) / entry.block_height;
  const uint64_t blocks_z = (uint64_t{depth} + entry.block_depth - 1) / entry.block_depth;
  uint64_t bytes = 0;
  if (__builtin_mul_overflow(blocks_x, blocks_y, &bytes) || __builtin_mul_overflow(bytes, blocks_z, &bytes) ||
      __builtin_mul_overflow(bytes, uint64_t{entry.block_bytes}, &bytes)) [[unlikely]] {
    return {};
  }
  return bytes;
}

}  // namespace hardware::mali_valhall_jm::formats

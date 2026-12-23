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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmScratch.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmTiler.hpp"

namespace hardware::mali_valhall_jm::state {

namespace {

using detail::is_power_of_two;
using detail::log2_ceil;
using detail::log2_floor;
using formats::PixelFormat;

constexpr uint32_t kMaxExtent = 65536;
constexpr uint64_t kAlign64 = 64;
constexpr uint32_t kRgbRenderTargetOffset = 0;   // the Render Target union: every variant starts at byte 0

// --- Sample positions (11.8): offsets from the pixel centre in 1/16 pixel, per pattern in Sample Pattern order.
struct SampleOffset {
  int8_t x, y;
};
constexpr SampleOffset kSingle[] = {{0, 0}};
constexpr SampleOffset kOrdered4[] = {{-4, -4}, {4, -4}, {-4, 4}, {4, 4}};
constexpr SampleOffset kRotated4[] = {{-2, -6}, {6, -2}, {-6, 2}, {2, 6}};
constexpr SampleOffset kD3d8[] = {{1, -3}, {-1, 3}, {5, 1}, {-3, -5}, {-5, 5}, {-7, -1}, {3, 7}, {7, -7}};
constexpr SampleOffset kD3d16[] = {{1, 1},  {-1, -3}, {-3, 2}, {4, -1}, {-5, -2}, {2, 5},  {5, 3},  {3, -5},
                                   {-2, 6}, {0, -7},  {-4, -6}, {-6, 4}, {-8, 0}, {7, -4}, {6, 7}, {-7, -8}};
struct PatternTable {
  const SampleOffset* offsets;
  uint32_t count;
};
constexpr PatternTable kPatterns[kSamplePatternCount] = {
    {kSingle, 1}, {kOrdered4, 4}, {kRotated4, 4}, {kD3d8, 8}, {kD3d16, 16},
};
constexpr uint32_t kOriginPair = 32;    // pair 32: the pixel origin (the centre)
constexpr uint16_t kPixelCentre = 128;  // in 1/256 pixel

// --- Tile-buffer layouts of the blendable fixed-point internal formats: {integer bits, fraction bits} for R, G, B, A, packed from bit 0. Integer
// bits are what a plain clear keeps; the fraction bits hold the dither precision. Every layout fills 32 bits.
struct ChannelBits {
  uint8_t integer, fraction;
};
struct TileBufferLayout {
  uint8_t internal;
  ChannelBits channel[4];
};
constexpr TileBufferLayout kTileBufferLayouts[] = {
    {desc::ColorBufferInternalFormat::kR8g8b8a8, {{8, 0}, {8, 0}, {8, 0}, {8, 0}}},
    {desc::ColorBufferInternalFormat::kR10g10b10a2, {{10, 0}, {10, 0}, {10, 0}, {2, 0}}},
    {desc::ColorBufferInternalFormat::kR8g8b8a2, {{8, 2}, {8, 2}, {8, 2}, {2, 0}}},
    {desc::ColorBufferInternalFormat::kR4g4b4a4, {{4, 4}, {4, 4}, {4, 4}, {4, 4}}},
    {desc::ColorBufferInternalFormat::kR5g6b5a0, {{5, 5}, {6, 4}, {5, 5}, {0, 2}}},
    {desc::ColorBufferInternalFormat::kR5g5b5a1, {{5, 5}, {5, 5}, {5, 5}, {1, 1}}},
};
const TileBufferLayout* tile_buffer_layout(uint32_t internal) {
  for (const TileBufferLayout& layout : kTileBufferLayouts) {
    if (layout.internal == internal) return &layout;
  }
  return nullptr;
}

// round_half_even(numerator / denominator) for denominator > 0.
constexpr uint64_t divide_round_even(uint64_t numerator, uint64_t denominator) {
  const uint64_t quotient = numerator / denominator, remainder = numerator % denominator;
  const uint64_t twice = 2 * remainder;
  return quotient + (twice > denominator) + ((twice == denominator) & (quotient & 1));
}

// Whether the format has an alpha channel in memory: its component order names A (orders 0..12 are the four-channel permutations with A; RRRA and
// 000A also carry alpha). The RenderOnly formats are L8A8.
bool has_alpha(const formats::FormatInfo& info) {
  if (info.kind == formats::Kind::RenderOnly) return true;
  return info.order <= 12 || info.order == 228 || info.order == 229;
}

// --- Render-target swizzle from the RGB Component Order (memory order: slot i holds the named channel).
constexpr uint32_t pack_swizzle(uint32_t s0, uint32_t s1, uint32_t s2, uint32_t s3) { return s0 | (s1 << 3) | (s2 << 6) | (s3 << 9); }
constexpr uint32_t R = desc::Channel::kR, G = desc::Channel::kG, B = desc::Channel::kB, A = desc::Channel::kA, Z = desc::Channel::kN0,
                   O = desc::Channel::kN1;
Optional<uint32_t> swizzle_for_order(uint32_t order) {
  switch (order) {
    case 0: return pack_swizzle(R, G, B, A);     // RGBA
    case 2: return pack_swizzle(G, R, B, A);     // GRBA
    case 4: return pack_swizzle(B, G, R, A);     // BGRA
    case 8: return pack_swizzle(A, R, G, B);     // ARGB
    case 10: return pack_swizzle(A, G, R, B);    // AGRB
    case 12: return pack_swizzle(A, B, G, R);    // ABGR
    case 16: return pack_swizzle(R, G, B, O);    // RGB1
    case 18: return pack_swizzle(G, R, B, O);    // GRB1
    case 20: return pack_swizzle(B, G, R, O);    // BGR1
    case 24: return pack_swizzle(O, R, G, B);    // 1RGB
    case 26: return pack_swizzle(O, G, R, B);    // 1GRB
    case 28: return pack_swizzle(O, B, G, R);    // 1BGR
    case 226: case 227: return pack_swizzle(R, Z, Z, Z);   // RRRR, RRR1: luminance/intensity in slot 0
    case 228: return pack_swizzle(R, A, Z, Z);   // RRRA: luminance and alpha
    case 229: return pack_swizzle(A, Z, Z, Z);   // 000A: alpha alone, in slot 0 of the one-channel writeback
    case 240: return pack_swizzle(R, Z, Z, Z);   // R000
    case 242: return pack_swizzle(R, B, G, A);   // RBGA
    default: return {};
  }
}

// Every channel in the writeback of a format: the AFBC compression mode of the blendable writeback formats (11.11 / 9.6).
Optional<uint32_t> afbc_compression_mode(const formats::RenderTargetFormat& rt) {
  if (!rt.blendable) return {};
  if (rt.float_writeback) {
    return rt.writeback == desc::FloatColorFormat::kRg11fB10f ? Optional<uint32_t>(desc::AfbcCompressionMode::kR11g11b10) : Optional<uint32_t>();
  }
  switch (rt.writeback) {
    case desc::ColorFormat::kR8: return uint32_t{desc::AfbcCompressionMode::kR8};
    case desc::ColorFormat::kR8g8: return uint32_t{desc::AfbcCompressionMode::kR8g8};
    case desc::ColorFormat::kR8g8b8: return uint32_t{desc::AfbcCompressionMode::kR8g8b8};
    case desc::ColorFormat::kR8g8b8a8: return uint32_t{desc::AfbcCompressionMode::kR8g8b8a8};
    case desc::ColorFormat::kR4g4b4a4: return uint32_t{desc::AfbcCompressionMode::kR4g4b4a4};
    case desc::ColorFormat::kR5g6b5: return uint32_t{desc::AfbcCompressionMode::kR5g6b5};
    case desc::ColorFormat::kR10g10b10a2: return uint32_t{desc::AfbcCompressionMode::kR10g10b10a2};
    case desc::ColorFormat::kR5g5b5a1: return uint32_t{desc::AfbcCompressionMode::kR5g5b5a1};
    default: return {};
  }
}

constexpr uint32_t block_format_for(layout::Modifier modifier, bool tiled_headers) {
  return modifier == layout::Modifier::Linear         ? desc::BlockFormat::kLinear
         : modifier == layout::Modifier::UInterleaved ? desc::BlockFormat::kTiledUInterleaved
         : tiled_headers                              ? desc::BlockFormat::kAfbcTiled
                                                      : desc::BlockFormat::kAfbc;
}

// The MSAA mode of a target (Mesa's mali_sampling_mode): Layered for a multisampled image, Average when a single-sampled image resolves a
// multisampled framebuffer, else Single. Empty: an image whose samples differ from the framebuffer's otherwise.
Optional<uint32_t> msaa_mode(uint32_t image_samples, uint32_t framebuffer_samples) {
  if (image_samples == framebuffer_samples) return framebuffer_samples > 1 ? desc::Msaa::kLayered : desc::Msaa::kSingle;
  if (image_samples == 1) return uint32_t{desc::Msaa::kAverage};
  return {};
}

bool surface_ok(uint64_t base, uint64_t row_stride, layout::Modifier modifier) {
  if (base == 0 || (base & (kAlign64 - 1)) != 0) return false;
  if (row_stride == 0 || row_stride > 0xFFFFFFFFull) return false;
  return modifier == layout::Modifier::Linear || (row_stride & (kAlign64 - 1)) == 0;
}

// The ZS formats: the ZS Target write format, the Z Internal Format, the separate stencil plane and the bytes per pixel the tile budget counts.
struct ZsFormatInfo {
  PixelFormat format;
  int8_t zs_write;          // ZS Format, -1: no depth plane
  uint8_t z_internal;       // Z Internal Format
  int8_t s_write;           // S Format of the separate stencil plane, -1: none
  bool interleaved_stencil; // the stencil lives in the depth plane (D24S8)
};
constexpr ZsFormatInfo kZsFormats[] = {
    {PixelFormat::kZ16_UNORM, desc::ZsFormat::kD16, desc::ZInternalFormat::kD16, -1, false},
    {PixelFormat::kZ24_UNORM_S8_UINT, desc::ZsFormat::kD24s8, desc::ZInternalFormat::kD24, -1, true},
    {PixelFormat::kZ24X8_UNORM, desc::ZsFormat::kD24x8, desc::ZInternalFormat::kD24, -1, false},
    {PixelFormat::kZ24_UNORM_PACKED, desc::ZsFormat::kD24, desc::ZInternalFormat::kD24, -1, false},
    {PixelFormat::kZ32_FLOAT, desc::ZsFormat::kD32, desc::ZInternalFormat::kD32, -1, false},
    {PixelFormat::kZ32_FLOAT_S8X24_UINT, desc::ZsFormat::kD32, desc::ZInternalFormat::kD32, desc::SFormat::kS8, false},
    {PixelFormat::kS8_UINT, -1, desc::ZInternalFormat::kD24, desc::SFormat::kS8, false},
    {PixelFormat::kX24S8_UINT, -1, desc::ZInternalFormat::kD24, desc::SFormat::kX24s8, false},
};
const ZsFormatInfo* zs_format_info(PixelFormat format) {
  for (const ZsFormatInfo& info : kZsFormats) {
    if (info.format == format) return &info;
  }
  return nullptr;
}

// One Render Target descriptor. `offset` is the internal buffer offset in bytes.
StateError write_render_target(ByteView out, const ColourTarget& rt, uint32_t framebuffer_samples, uint32_t offset) {
  detail::Scratch<kRenderTargetBytes> s;
  if (!rt.write) {
    // A discarded target: nothing is written back, the tile buffer still reserves its space (as Mesa packs it).
    bool ok = s.put(desc::RgbRenderTarget::kInternalBufferOffset, offset);
    ok &= s.put(desc::RgbRenderTarget::kInternalFormat, desc::ColorBufferInternalFormat::kR8g8b8a8);
    ok &= s.put(desc::RgbRenderTarget::kWritebackBlockFormat, desc::BlockFormat::kTiledUInterleaved);
    ok &= s.put(desc::RgbRenderTarget::kDitheringEnable, 1);
    ok &= s.put(desc::RgbRenderTarget::kSwizzle, pack_swizzle(R, G, B, A));
    if (!ok) [[unlikely]] return StateError::BadArguments;
    return s.commit(out) ? StateError::None : StateError::NoSpace;
  }
  const Optional<formats::RenderTargetFormat> format = formats::render_target_format(rt.format);
  const Optional<uint32_t> swizzle = render_target_swizzle(rt.format);
  if (!format || !swizzle) [[unlikely]] return StateError::BadArguments;
  const Optional<uint32_t> msaa = msaa_mode(rt.samples, framebuffer_samples);
  if (!msaa) [[unlikely]] return StateError::BadArguments;
  if (!surface_ok(rt.base, rt.row_stride, rt.modifier)) [[unlikely]] return StateError::Misaligned;
  bool ok = s.put(desc::RgbRenderTarget::kInternalBufferOffset, offset);
  ok &= s.put(desc::RgbRenderTarget::kInternalFormat, format->internal);
  ok &= s.put(desc::RgbRenderTarget::kWriteEnable, 1);
  ok &= s.put(desc::RgbRenderTarget::kWritebackFormat, format->writeback);   // the Color Format and Float Color Format share the field
  ok &= s.put(desc::RgbRenderTarget::kWritebackBlockFormat, block_format_for(rt.modifier, rt.afbc.tiled_headers));
  ok &= s.put(desc::RgbRenderTarget::kWritebackMsaa, *msaa);
  ok &= s.put(desc::RgbRenderTarget::kSRGB, format->srgb ? 1 : 0);
  ok &= s.put(desc::RgbRenderTarget::kDitheringEnable, rt.dithering ? 1 : 0);
  ok &= s.put(desc::RgbRenderTarget::kSwizzle, *swizzle);
  ok &= s.put(desc::RgbRenderTarget::kCleanTileWriteEnable, rt.clear ? 1 : 0);
  if (rt.clear) {
    ok &= s.put_at(desc::RgbRenderTarget::kClear.bit / 8, desc::RtClear::kColor0, rt.clear_words[0]);
    ok &= s.put_at(desc::RgbRenderTarget::kClear.bit / 8, desc::RtClear::kColor1, rt.clear_words[1]);
    ok &= s.put_at(desc::RgbRenderTarget::kClear.bit / 8, desc::RtClear::kColor2, rt.clear_words[2]);
    ok &= s.put_at(desc::RgbRenderTarget::kClear.bit / 8, desc::RtClear::kColor3, rt.clear_words[3]);
  }
  if (rt.modifier == layout::Modifier::Afbc) {
    const Optional<uint32_t> mode = afbc_compression_mode(*format);
    if (!mode || rt.afbc.superblock > desc::AfbcSuperblockSize::kN64x4) [[unlikely]] return StateError::Unsupported;
    if (rt.afbc_body_offset == 0 || rt.afbc_body_offset > 0xFFFFFFFFull || (rt.afbc_body_offset & (kAlign64 - 1)) != 0) [[unlikely]] {
      return StateError::Misaligned;
    }
    ok &= s.put(desc::AfbcRgbRenderTarget::kYuvTransform, rt.afbc_yuv_transform ? 1 : 0);
    ok &= s.put(desc::AfbcRgbRenderTarget::kSplitBlock, rt.afbc_split_block ? 1 : 0);
    ok &= s.put(desc::AfbcRgbRenderTarget::kWideBlock, rt.afbc.superblock != desc::AfbcSuperblockSize::kN16x16 ? 1 : 0);
    ok &= s.put(desc::AfbcRgbRenderTarget::kCompressionMode, *mode);
    ok &= s.put(desc::AfbcRgbRenderTarget::kHeader, rt.base);
    ok &= s.put(desc::AfbcRgbRenderTarget::kRowStride, rt.row_stride);
    ok &= s.put(desc::AfbcRgbRenderTarget::kBodyOffset, rt.afbc_body_offset);
  } else {
    if (rt.surface_stride > 0xFFFFFFFFull || (rt.samples > 1 && rt.surface_stride == 0)) [[unlikely]] return StateError::BadArguments;
    const uint32_t buffer = desc::RgbRenderTarget::kWritebackBuffer.bit / 8 + kRgbRenderTargetOffset;
    ok &= s.put_at(buffer, desc::RtBuffer::kBase, rt.base);
    ok &= s.put_at(buffer, desc::RtBuffer::kRowStride, rt.row_stride);
    ok &= s.put_at(buffer, desc::RtBuffer::kSurfaceStride, rt.surface_stride);
  }
  if (!ok) [[unlikely]] return StateError::BadArguments;
  return s.commit(out) ? StateError::None : StateError::NoSpace;
}

// The ZS/CRC extension: depth target, stencil target, CRC buffer.
StateError write_zs_crc_extension(ByteView out, const FramebufferDesc& fb) {
  detail::Scratch<kZsCrcExtensionBytes> s;
  bool ok = true;
  if (const DepthStencilTarget* zs = fb.zs) {
    const ZsFormatInfo* info = zs_format_info(zs->format);
    if (!info) [[unlikely]] return StateError::BadArguments;
    const Optional<uint32_t> msaa = msaa_mode(zs->samples, fb.samples);
    if (!msaa || *msaa == desc::Msaa::kAverage) [[unlikely]] return StateError::BadArguments;   // depth is not resolved on writeback
    if (info->zs_write >= 0) {
      if (!surface_ok(zs->base, zs->row_stride, zs->modifier)) [[unlikely]] return StateError::Misaligned;
      ok &= s.put(desc::ZsTarget::kWriteFormat, static_cast<uint32_t>(info->zs_write));
      ok &= s.put(desc::ZsTarget::kBlockFormat, block_format_for(zs->modifier, false));
      ok &= s.put(desc::ZsTarget::kMsaa, *msaa);
      if (zs->modifier == layout::Modifier::Afbc) {
        if (zs->afbc_body_offset == 0 || zs->afbc_body_offset > 0xFFFFFFFFull || (zs->afbc_body_offset & (kAlign64 - 1)) != 0) [[unlikely]] {
          return StateError::Misaligned;
        }
        ok &= s.put(desc::AfbcZsTarget::kHeader, zs->base);
        ok &= s.put(desc::AfbcZsTarget::kHeaderRowStride, zs->row_stride);
        ok &= s.put(desc::AfbcZsTarget::kBodyOffset, zs->afbc_body_offset);
      } else {
        if (zs->surface_stride > 0xFFFFFFFFull) [[unlikely]] return StateError::BadArguments;
        ok &= s.put(desc::ZsTarget::kBase, zs->base);
        ok &= s.put(desc::ZsTarget::kRowStride, zs->row_stride);
        ok &= s.put(desc::ZsTarget::kSurfaceStride, zs->surface_stride);
      }
    }
    if (info->s_write >= 0) {
      if (zs->stencil_modifier == layout::Modifier::Afbc) [[unlikely]] return StateError::Unsupported;
      if (!surface_ok(zs->stencil_base, zs->stencil_row_stride, zs->stencil_modifier)) [[unlikely]] return StateError::Misaligned;
      if (zs->stencil_surface_stride > 0xFFFFFFFFull) [[unlikely]] return StateError::BadArguments;
      ok &= s.put(desc::STarget::kWriteFormat, static_cast<uint32_t>(info->s_write));
      ok &= s.put(desc::STarget::kBlockFormat, block_format_for(zs->stencil_modifier, false));
      ok &= s.put(desc::STarget::kMsaa, *msaa);
      ok &= s.put(desc::STarget::kBase, zs->stencil_base);
      ok &= s.put(desc::STarget::kRowStride, zs->stencil_row_stride);
      ok &= s.put(desc::STarget::kSurfaceStride, zs->stencil_surface_stride);
    }
    // Clean tiles are written back when the depth or the stencil is cleared (bit 31 is shared by the ZS and S targets).
    const bool depth_clear = info->zs_write >= 0 && zs->clear_depth;
    const bool stencil_clear = (info->s_write >= 0 || info->interleaved_stencil) && zs->clear_stencil;
    ok &= s.put(desc::ZsTarget::kCleanTileWriteEnable, (depth_clear || stencil_clear) ? 1 : 0);
  }
  if (const CrcBuffer* crc = fb.crc) {
    if (crc->base == 0 || (crc->base & (kAlign64 - 1)) != 0 || crc->row_stride == 0 || (crc->row_stride & (kAlign64 - 1)) != 0) [[unlikely]] {
      return StateError::Misaligned;
    }
    if (crc->render_target >= fb.colour.size()) [[unlikely]] return StateError::BadArguments;
    ok &= s.put(desc::Crc::kRenderTarget, crc->render_target);
    ok &= s.put(desc::Crc::kRowStride, crc->row_stride);
    ok &= s.put(desc::Crc::kClearColor, crc->clear_value);
    ok &= s.put(desc::Crc::kBase, crc->base);
  }
  if (!ok) [[unlikely]] return StateError::BadArguments;
  return s.commit(out) ? StateError::None : StateError::NoSpace;
}

}  // namespace

Optional<uint32_t> afbc_compression_mode_of(formats::PixelFormat format) {
  const Optional<formats::RenderTargetFormat> rt = formats::render_target_format(format);
  if (!rt) return {};
  return afbc_compression_mode(*rt);
}

// --- Tile size

Optional<uint32_t> tile_buffer_bytes_per_pixel(PixelFormat format) {
  const Optional<formats::RenderTargetFormat> rt = formats::render_target_format(format);
  if (!rt) [[unlikely]] return {};
  if (rt->blendable && !rt->float_writeback) return uint32_t{4};
  const uint32_t bytes = (uint32_t{rt->bits} + 7) / 8;
  return static_cast<uint32_t>(detail::next_power_of_two64(bytes));
}

Optional<TileSize> select_tile_size(const ModelInfo& model, const TileSizeRequest& request) {
  const uint32_t colour_budget = model.tile_colour_bytes / 2, depth_budget = model.tile_depth_bytes / 2;
  if (colour_budget < kColourAllocationAlign || !is_power_of_two(colour_budget)) [[unlikely]] return {};
  const uint32_t colour_bytes = request.colour_bytes_per_pixel ? request.colour_bytes_per_pixel : 1;
  const uint32_t colour_shift = log2_ceil(colour_bytes);
  uint32_t pixels = colour_shift >= 32 ? 0 : colour_budget >> colour_shift;
  if (request.zs_bytes_per_pixel != 0) {
    if (depth_budget < kColourAllocationAlign || !is_power_of_two(depth_budget)) [[unlikely]] return {};
    const uint32_t zs_shift = log2_ceil(request.zs_bytes_per_pixel);
    const uint32_t by_depth = zs_shift >= 32 ? 0 : depth_budget >> zs_shift;
    pixels = by_depth < pixels ? by_depth : pixels;
  }
  // Give up pipelining (use the other half of the tile buffer) when the tile is too small, or too small to downscale.
  if (pixels < kMinEffectiveTilePixels || (request.downscale && pixels < 32 * 32)) pixels *= 2;
  pixels = pixels > kMaxEffectiveTilePixels ? kMaxEffectiveTilePixels : pixels;
  if (pixels < kMinEffectiveTilePixels) [[unlikely]] return {};
  const uint64_t allocation = (uint64_t{request.colour_bytes_per_pixel} * pixels + kColourAllocationAlign - 1) & ~uint64_t{kColourAllocationAlign - 1};
  if (allocation > model.tile_colour_bytes) [[unlikely]] return {};
  TileSize size;
  size.pixels = pixels;
  size.colour_buffer_allocation = static_cast<uint32_t>(allocation);
  return size;
}

// --- Sample positions

StateError write_sample_positions(ByteView out) {
  if (out.size() < kSamplePositionBufferBytes) [[unlikely]] return StateError::NoSpace;
  uint8_t buffer[kSamplePositionBufferBytes] = {};
  ByteView view(buffer, sizeof(buffer));
  bool ok = true;
  for (uint32_t pattern = 0; pattern < kSamplePatternCount; ++pattern) {
    const uint64_t table = uint64_t{pattern} * kSamplePositionTableBytes;
    for (uint32_t sample = 0; sample < kPatterns[pattern].count; ++sample) {
      const SampleOffset offset = kPatterns[pattern].offsets[sample];
      const uint32_t x = static_cast<uint32_t>(offset.x + 8) * 16, y = static_cast<uint32_t>(offset.y + 8) * 16;
      ok &= pack::put_u32(view, table + 4ull * sample, x | (y << 16));
    }
    ok &= pack::put_u32(view, table + 4ull * kOriginPair, uint32_t{kPixelCentre} | (uint32_t{kPixelCentre} << 16));
  }
  if (!ok) [[unlikely]] return StateError::NoSpace;
  return out.first(sizeof(buffer)).copy_from(ConstByteView(buffer, sizeof(buffer))) ? StateError::None : StateError::NoSpace;
}

Optional<uint64_t> sample_locations(uint64_t buffer, uint32_t samples) {
  const Optional<uint32_t> pattern = sample_pattern_for(samples);
  if (!pattern || buffer == 0) [[unlikely]] return {};
  return buffer + uint64_t{kSamplePositionTableBytes} * *pattern;
}

// --- Clear colours

StateError pack_clear_raw(ConstByteView pixel, uint32_t (&words)[4]) {
  const uint64_t size = pixel.size();
  const bool size_ok = size == 1 || size == 2 || size == 3 || size == 4 || size == 6 || size == 8 || size == 12 || size == 16;
  if (!size_ok) [[unlikely]] return StateError::BadArguments;
  uint8_t bytes[16] = {};
  if (size <= 4) {
    // Repeat the pixel at its natural period (1, 2 or 4 bytes) through all 16 bytes.
    const uint64_t period = size == 3 ? 4 : size;
    for (uint64_t i = 0; i < 16; ++i) {
      const uint64_t index = i % period;
      bytes[i] = index < size ? pixel[index] : 0;
    }
  } else if (size <= 8) {
    for (uint64_t i = 0; i < 16; ++i) {
      const uint64_t index = i % 8;
      bytes[i] = index < size ? pixel[index] : 0;
    }
  } else {
    for (uint64_t i = 0; i < size; ++i) bytes[i] = pixel[i];
  }
  for (uint32_t w = 0; w < 4; ++w) {
    words[w] = uint32_t{bytes[4 * w]} | (uint32_t{bytes[4 * w + 1]} << 8) | (uint32_t{bytes[4 * w + 2]} << 16) | (uint32_t{bytes[4 * w + 3]} << 24);
  }
  return StateError::None;
}

StateError pack_clear_unorm(PixelFormat format, const uint16_t (&rgba)[4], bool dithered, uint32_t (&words)[4]) {
  const Optional<formats::RenderTargetFormat> rt = formats::render_target_format(format);
  if (!rt) [[unlikely]] return StateError::BadArguments;
  const TileBufferLayout* layout = rt->blendable && !rt->float_writeback ? tile_buffer_layout(rt->internal) : nullptr;
  if (!layout) [[unlikely]] return StateError::Unsupported;
  uint16_t channels[4] = {rgba[0], rgba[1], rgba[2], has_alpha(formats::info(format)) ? rgba[3] : uint16_t{0xFFFF}};
  uint32_t word = 0, shift = 0;
  for (uint32_t c = 0; c < 4; ++c) {
    const ChannelBits bits = layout->channel[c];
    const uint64_t maximum = (uint64_t{1} << bits.integer) - 1;
    // value / 65535 scaled to the integer bits (or to integer + fraction bits when dithered), rounded half to even as the reference does.
    const uint64_t value = dithered ? divide_round_even(uint64_t{channels[c]} * (maximum << bits.fraction), 0xFFFF)
                                    : divide_round_even(uint64_t{channels[c]} * maximum, 0xFFFF) << bits.fraction;
    word |= static_cast<uint32_t>(value) << shift;
    shift += bits.integer + bits.fraction;
  }
  for (uint32_t& w : words) w = word;
  return StateError::None;
}

Optional<uint32_t> render_target_swizzle(PixelFormat format) {
  const formats::FormatInfo& info = formats::info(format);
  if ((info.bindings & formats::kRender) == 0) [[unlikely]] return {};
  if (format == PixelFormat::kL8A8_UNORM || format == PixelFormat::kL8A8_SRGB) return pack_swizzle(R, A, Z, Z);
  if (info.kind == formats::Kind::RenderOnly) return pack_swizzle(R, G, B, A);
  return swizzle_for_order(info.order);
}

// --- Framebuffer

Optional<uint64_t> framebuffer_pointer(uint64_t address, bool zs_crc_extension, uint32_t render_targets) {
  if (address == 0 || (address & (kAlign64 - 1)) != 0 || render_targets == 0 || render_targets > kMaxColourTargets) [[unlikely]] return {};
  return address | 1u | (uint64_t{zs_crc_extension} << 1) | (uint64_t{render_targets - 1} << 2);
}

StateError write_framebuffer(ByteView out, uint64_t gpu_address, const FramebufferDesc& fb, const ModelInfo& model, FramebufferResult* result) {
  if (!result) [[unlikely]] return StateError::BadArguments;
  if (gpu_address == 0 || (gpu_address & (desc::FramebufferParameters::kAlign - 1)) != 0) [[unlikely]] return StateError::Misaligned;
  if (fb.width == 0 || fb.height == 0 || fb.width > kMaxExtent || fb.height > kMaxExtent) [[unlikely]] return StateError::BadArguments;
  if (fb.colour.size() > kMaxColourTargets) [[unlikely]] return StateError::BadArguments;
  const uint32_t max_x = fb.bound_max_x >= fb.width ? fb.width - 1 : fb.bound_max_x;
  const uint32_t max_y = fb.bound_max_y >= fb.height ? fb.height - 1 : fb.bound_max_y;
  if (fb.bound_min_x > max_x || fb.bound_min_y > max_y) [[unlikely]] return StateError::BadArguments;
  const Optional<uint32_t> pattern = sample_pattern_for(fb.samples);
  const Optional<uint64_t> locations = sample_locations(fb.sample_positions, fb.samples);
  if (!pattern || !locations) [[unlikely]] return StateError::BadArguments;
  if ((fb.tiler & (desc::TilerContext::kAlign - 1)) != 0) [[unlikely]] return StateError::Misaligned;
  const FrameShaders& shaders = fb.frame_shaders;
  if (shaders.pre_frame0 > desc::PrePostFrameShaderMode::kEarlyZsAlways || shaders.pre_frame1 > desc::PrePostFrameShaderMode::kEarlyZsAlways ||
      shaders.post_frame > desc::PrePostFrameShaderMode::kEarlyZsAlways) [[unlikely]] {
    return StateError::BadArguments;
  }
  const bool any_frame_shader = (shaders.pre_frame0 | shaders.pre_frame1 | shaders.post_frame) != desc::PrePostFrameShaderMode::kNever;
  if (any_frame_shader && (shaders.draws == 0 || (shaders.draws & (desc::Draw::kAlign - 1)) != 0)) [[unlikely]] return StateError::Misaligned;
  if (fb.internal_layer_index > 0xFF) [[unlikely]] return StateError::BadArguments;

  // Tile buffer: colour bytes per pixel summed over the targets (each times its samples; a disabled RGBA8 target when there is none).
  uint32_t colour_bytes = 0;
  uint32_t per_target[kMaxColourTargets] = {};
  for (uint32_t i = 0; i < fb.colour.size(); ++i) {
    const ColourTarget& rt = fb.colour[i];
    const Optional<uint32_t> bytes = rt.write ? tile_buffer_bytes_per_pixel(rt.format) : Optional<uint32_t>(4u);
    if (!bytes) [[unlikely]] return StateError::BadArguments;
    if (rt.samples != 1 && rt.samples != fb.samples) [[unlikely]] return StateError::BadArguments;
    // The tile buffer holds every sample of the framebuffer, whatever the image keeps.
    per_target[i] = *bytes;
    colour_bytes += *bytes * fb.samples;
  }
  if (fb.colour.size() == 0) colour_bytes = 4 * fb.samples;
  uint32_t zs_bytes = 0;
  if (fb.zs) {
    if (!zs_format_info(fb.zs->format)) [[unlikely]] return StateError::BadArguments;
    zs_bytes = (uint32_t{formats::info(fb.zs->format).bits} + 7) / 8 * fb.samples;
  }
  TileSizeRequest request;
  request.colour_bytes_per_pixel = colour_bytes;
  request.zs_bytes_per_pixel = zs_bytes;
  request.downscale = fb.downscale;
  const Optional<TileSize> tile = select_tile_size(model, request);
  if (!tile) [[unlikely]] return StateError::Overflow;

  const bool extension = fb.zs != nullptr || fb.crc != nullptr;
  const uint32_t render_targets = fb.colour.size() ? static_cast<uint32_t>(fb.colour.size()) : 1;
  const uint32_t bytes = framebuffer_bytes(static_cast<uint32_t>(fb.colour.size()), extension);
  if (out.size() < bytes) [[unlikely]] return StateError::NoSpace;
  if (gpu_address > ~uint64_t{0} - bytes) [[unlikely]] return StateError::Overflow;

  // Everything is built in a scratch copy of the whole descriptor and committed at the end.
  uint8_t scratch[framebuffer_bytes(kMaxColourTargets, true)] = {};
  ByteView whole(scratch, bytes);
  uint32_t offset = kFramebufferHeaderBytes;
  if (extension) {
    const StateError error = write_zs_crc_extension(whole.subview(offset, kZsCrcExtensionBytes), fb);
    if (error != StateError::None) [[unlikely]] return error;
    offset += kZsCrcExtensionBytes;
  }
  bool any_clean_write = fb.zs && ((fb.zs->clear_depth) || (fb.zs->clear_stencil));
  uint32_t internal_offset = 0;
  for (uint32_t i = 0; i < render_targets; ++i) {
    ColourTarget disabled;
    disabled.write = false;
    const ColourTarget& rt = fb.colour.size() ? fb.colour[i] : disabled;
    if (internal_offset > 0xFFF0u) [[unlikely]] return StateError::Overflow;   // 12 bits stored >> 4
    const StateError error = write_render_target(whole.subview(offset, kRenderTargetBytes), rt, fb.samples, internal_offset);
    if (error != StateError::None) [[unlikely]] return error;
    any_clean_write |= rt.write && rt.clear;
    const uint32_t step = (fb.colour.size() ? per_target[i] : 4) * fb.samples;
    // Downscaling renders every target into the same tile-buffer space.
    if (!fb.downscale) internal_offset += step * tile->pixels;
    offset += kRenderTargetBytes;
  }

  // Framebuffer Parameters.
  ByteView parameters = whole.first(desc::FramebufferParameters::kBytes);
  // A pre-frame shader limited to the tiles with primitives ("intersect") would skip the clean tiles that a clear writes back: run it always then.
  const auto pre_mode = [&](uint32_t mode) {
    return (any_clean_write && mode == desc::PrePostFrameShaderMode::kIntersect) ? desc::PrePostFrameShaderMode::kAlways : mode;
  };
  const DepthStencilTarget* zs = fb.zs;
  const ZsFormatInfo* zs_info = zs ? zs_format_info(zs->format) : nullptr;
  const bool has_depth = zs_info && zs_info->zs_write >= 0;
  const bool has_stencil = zs_info && (zs_info->s_write >= 0 || zs_info->interleaved_stencil);
  bool ok = pack::put(parameters, desc::FramebufferParameters::kPreFrame0, pre_mode(shaders.pre_frame0));
  ok &= pack::put(parameters, desc::FramebufferParameters::kPreFrame1, pre_mode(shaders.pre_frame1));
  ok &= pack::put(parameters, desc::FramebufferParameters::kPostFrame, shaders.post_frame);
  ok &= pack::put(parameters, desc::FramebufferParameters::kDownscaleGeometry, desc::Downscale::kNone);
  ok &= pack::put(parameters, desc::FramebufferParameters::kInternalLayerIndex, fb.internal_layer_index);
  ok &= pack::put(parameters, desc::FramebufferParameters::kFrameArgument, fb.frame_argument);
  ok &= pack::put(parameters, desc::FramebufferParameters::kSampleLocations, *locations);
  ok &= pack::put(parameters, desc::FramebufferParameters::kFrameShaderDCDs, any_frame_shader ? shaders.draws : 0);
  ok &= pack::put(parameters, desc::FramebufferParameters::kWidth, fb.width);
  ok &= pack::put(parameters, desc::FramebufferParameters::kHeight, fb.height);
  ok &= pack::put(parameters, desc::FramebufferParameters::kBoundMinX, fb.bound_min_x);
  ok &= pack::put(parameters, desc::FramebufferParameters::kBoundMinY, fb.bound_min_y);
  ok &= pack::put(parameters, desc::FramebufferParameters::kBoundMaxX, max_x);
  ok &= pack::put(parameters, desc::FramebufferParameters::kBoundMaxY, max_y);
  ok &= pack::put(parameters, desc::FramebufferParameters::kSampleCount, fb.samples);
  ok &= pack::put(parameters, desc::FramebufferParameters::kSamplePattern, *pattern);
  // Mesa's rule: 16x MSAA covers the samples on the pixel edge with the other tie-break.
  ok &= pack::put(parameters, desc::FramebufferParameters::kTieBreakRule,
                  fb.samples == 16 ? desc::TieBreakRule::kMinus180Out0In : desc::TieBreakRule::kMinus180In0Out);
  ok &= pack::put(parameters, desc::FramebufferParameters::kEffectiveTileSize, tile->pixels);
  ok &= pack::put(parameters, desc::FramebufferParameters::kFirstProvokingVertex, fb.first_provoking_vertex ? 1 : 0);
  ok &= pack::put(parameters, desc::FramebufferParameters::kPointSpriteCoordOriginMaxY, fb.point_sprite_origin_max_y ? 1 : 0);
  ok &= pack::put(parameters, desc::FramebufferParameters::kRenderTargetCount, render_targets);
  ok &= pack::put(parameters, desc::FramebufferParameters::kColorBufferAllocation, tile->colour_buffer_allocation);
  ok &= pack::put(parameters, desc::FramebufferParameters::kSClear, zs ? zs->stencil_clear : 0);
  ok &= pack::put(parameters, desc::FramebufferParameters::kSWriteEnable, (has_stencil && zs->write_stencil) ? 1 : 0);
  ok &= pack::put(parameters, desc::FramebufferParameters::kSPreloadEnable, (has_stencil && zs->preload_stencil) ? 1 : 0);
  ok &= pack::put(parameters, desc::FramebufferParameters::kSUnloadEnable, (has_stencil && zs->unload_stencil) ? 1 : 0);
  ok &= pack::put(parameters, desc::FramebufferParameters::kZInternalFormat, zs_info ? zs_info->z_internal : desc::ZInternalFormat::kD24);
  ok &= pack::put(parameters, desc::FramebufferParameters::kZWriteEnable, (has_depth && zs->write_depth) ? 1 : 0);
  ok &= pack::put(parameters, desc::FramebufferParameters::kZPreloadEnable, (has_depth && zs->preload_depth) ? 1 : 0);
  ok &= pack::put(parameters, desc::FramebufferParameters::kZUnloadEnable, (has_depth && zs->unload_depth) ? 1 : 0);
  ok &= pack::put(parameters, desc::FramebufferParameters::kHasZsCrcExtension, extension ? 1 : 0);
  if (const CrcBuffer* crc = fb.crc) {
    ok &= pack::put(parameters, desc::FramebufferParameters::kCrcReadEnable, crc->read ? 1 : 0);
    ok &= pack::put(parameters, desc::FramebufferParameters::kCrcWriteEnable, crc->write ? 1 : 0);
    ok &= pack::put(parameters, desc::FramebufferParameters::kEmptyTileReadEnable, crc->empty_tile_read ? 1 : 0);
    ok &= pack::put(parameters, desc::FramebufferParameters::kEmptyTileWriteEnable, crc->empty_tile_write ? 1 : 0);
  }
  ok &= pack::put(parameters, desc::FramebufferParameters::kZClear, zs ? zs->depth_clear : 0);
  ok &= pack::put(parameters, desc::FramebufferParameters::kTiler, fb.tiler);
  if (!ok) [[unlikely]] return StateError::BadArguments;

  const Optional<uint64_t> pointer = framebuffer_pointer(gpu_address, extension, render_targets);
  if (!pointer) [[unlikely]] return StateError::Misaligned;
  if (!out.first(bytes).copy_from(ConstByteView(scratch, bytes))) [[unlikely]] return StateError::NoSpace;
  result->pointer = *pointer;
  result->bytes = bytes;
  result->render_targets = render_targets;
  result->tile = *tile;
  return StateError::None;
}

// --- Fragment job

ChainError add_fragment_job(MaliValhallJmChainBuilder& chain, const FragmentJobDesc& job, const JobOptions& options, uint64_t* job_address) {
  const uint64_t pointer = job.framebuffer_pointer;
  if ((pointer & 1u) == 0 || (pointer & ~uint64_t{63}) == 0) [[unlikely]] return ChainError::BadArguments;   // the type tag, an address
  if (((pointer >> 2) & 0xFu) >= kMaxColourTargets) [[unlikely]] return ChainError::BadArguments;
  if (job.min_x > job.max_x || job.min_y > job.max_y || job.max_x >= kMaxExtent || job.max_y >= kMaxExtent) [[unlikely]] {
    return ChainError::BadArguments;
  }
  if (job.tile_render_order > desc::TileRenderOrder::kReverseVertical) [[unlikely]] return ChainError::BadArguments;
  const bool map = job.tile_enable_map != 0;
  if (map && (job.tile_enable_map_row_stride == 0 || job.tile_enable_map_row_stride > 0xFF)) [[unlikely]] return ChainError::BadArguments;
  detail::Scratch<desc::FragmentJobPayload::kBytes> s;
  bool ok = s.put(desc::FragmentJobPayload::kBoundMinX, job.min_x / kTilePixels);
  ok &= s.put(desc::FragmentJobPayload::kBoundMinY, job.min_y / kTilePixels);
  ok &= s.put(desc::FragmentJobPayload::kBoundMaxX, job.max_x / kTilePixels);
  ok &= s.put(desc::FragmentJobPayload::kBoundMaxY, job.max_y / kTilePixels);
  ok &= s.put(desc::FragmentJobPayload::kTileRenderOrder, job.tile_render_order);
  ok &= s.put(desc::FragmentJobPayload::kHasTileEnableMap, map ? 1 : 0);
  ok &= s.put(desc::FragmentJobPayload::kFramebuffer, pointer);
  ok &= s.put(desc::FragmentJobPayload::kTileEnableMap, job.tile_enable_map);
  ok &= s.put(desc::FragmentJobPayload::kTileEnableMapRowStride, map ? job.tile_enable_map_row_stride : 0);
  if (!ok) [[unlikely]] return ChainError::BadArguments;
  ByteView payload;
  const ChainError error = chain.add(desc::JobType::kFragment, desc::FragmentJobPayload::kBytes, options, &payload, job_address);
  if (error != ChainError::None) [[unlikely]] return error;
  return s.commit(payload) ? ChainError::None : ChainError::NoSpace;
}

}  // namespace hardware::mali_valhall_jm::state

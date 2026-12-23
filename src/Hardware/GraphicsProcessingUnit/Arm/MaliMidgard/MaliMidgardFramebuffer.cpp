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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardMath.hpp"

namespace hardware::mali_midgard::framebuffer {

namespace P4 = desc::v4::FramebufferParameters;
namespace P5 = desc::v5::FramebufferParameters;
namespace RT = desc::v5::RgbRenderTarget;
namespace AR = desc::v5::AfbcRgbRenderTarget;
namespace MS = desc::enums::Msaa;
namespace CI = desc::enums::ColorBufferInternalFormat;

static_assert(desc::v4::Framebuffer::kParameters == 32 && desc::v4::Framebuffer::kTiler == 192 && desc::v4::Framebuffer::kTilerWeights == 256);
static_assert(desc::v5::Framebuffer::kTiler == 56 && desc::v5::Framebuffer::kTilerWeights == 96 && desc::v4::FramebufferParameters::kBytes == 160);
static_assert(kSfbdWords * 4 == desc::v4::Framebuffer::kPadding2 + desc::v4::FramebufferPadding2::kBytes);

namespace {

constexpr uint64_t kVaLimit = uint64_t{1} << 48;
constexpr uint32_t kMaxWords = mfbd_bytes(kMaxRenderTargets, true) / 4;

bool address_ok(uint64_t address, uint64_t alignment) { return address != 0 && address < kVaLimit && (address & (alignment - 1)) == 0; }

// A colour target's surface is needed when it is written back or preloaded.
bool color_ok(const ColorTarget& c, uint8_t architecture, uint32_t samples) {
  if (!c.present) return true;
  if (c.preload && c.clear) [[unlikely]] return false;
  if (c.swizzle > 0xFFF || c.msaa > MS::kLayered || (samples == 1) != (c.msaa == MS::kSingle)) [[unlikely]] return false;
  const bool afbc = c.block_format == desc::enums::v5::BlockFormat::kAfbc;
  if (architecture == 4 && c.block_format != desc::enums::v4::BlockFormat::kLinear &&
      c.block_format != desc::enums::v4::BlockFormat::kTiledUInterleaved) [[unlikely]] return false;
  if (architecture == 5 && c.block_format == desc::enums::v5::BlockFormat::kTiledLinear) [[unlikely]] return false;   // no layout known
  if (afbc && (c.preload || !address_ok(c.base, 64) || !address_ok(c.afbc_body, 64) || c.afbc_body_size == 0)) [[unlikely]] return false;
  if (!afbc && c.afbc_ytr) [[unlikely]] return false;
  if ((c.write || c.preload) && !afbc && (!address_ok(c.base, 1) || c.row_stride == 0)) [[unlikely]] return false;
  if (c.tile_bytes == 0 || c.tile_bytes > 256) [[unlikely]] return false;
  return true;
}

bool zs_ok(const DepthStencilTarget& z, uint8_t architecture) {
  if (z.depth) {
    if (z.zs_bytes == 0 || z.zs_bytes > 16) [[unlikely]] return false;
    if (z.zs_preload && z.z_clear) [[unlikely]] return false;
    const bool afbc = z.zs_block_format == desc::enums::v5::BlockFormat::kAfbc;
    if (afbc && (architecture == 4 || z.zs_preload || !address_ok(z.zs_base, 64) || !address_ok(z.zs_afbc_body, 64) || z.zs_afbc_body_size == 0))
        [[unlikely]] return false;
    if (!afbc && (z.zs_write || z.zs_preload) && (!address_ok(z.zs_base, 1) || z.zs_row_stride == 0)) [[unlikely]] return false;
    if (z.v5_z_internal > desc::enums::v5::ZInternalFormat::kD32) [[unlikely]] return false;
  }
  if (z.stencil && z.s_base != 0) {
    if ((z.s_write || z.s_preload) && z.s_row_stride == 0) [[unlikely]] return false;
    if (z.s_preload && z.s_clear) [[unlikely]] return false;
    if (z.s_block_format == desc::enums::v5::BlockFormat::kAfbc) [[unlikely]] return false;   // S8 is not AFBC-compressible (11.11)
  }
  if (z.stencil && z.s_base == 0 && !z.depth) [[unlikely]] return false;   // stencil in the ZS surface needs that surface
  return true;
}

bool pass_ok(const Pass& pass, uint8_t architecture) {
  if (pass.width == 0 || pass.height == 0 || pass.width > 65536 || pass.height > 65536) [[unlikely]] return false;
  if (pass.color_count > kMaxRenderTargets || (architecture == 4 && pass.color_count != 1) || (architecture == 5 && pass.color_count == 0))
      [[unlikely]] return false;
  for (uint32_t i = 0; i < pass.color_count; ++i) {
    if (!color_ok(pass.color[i], architecture, pass.samples)) [[unlikely]] return false;
  }
  if (!zs_ok(pass.zs, architecture)) [[unlikely]] return false;
  if (pass.crc.enable && (!address_ok(pass.crc.base, 64) || pass.crc.row_stride == 0)) [[unlikely]] return false;
  return true;
}

bool pack_buffer(Words w, uint32_t word, uint64_t base, uint32_t row, uint32_t surface) {
  bool ok = pack(w, desc::DescriptorField{static_cast<uint8_t>(word), 0, 64}, base);
  ok &= pack(w, desc::DescriptorField{static_cast<uint8_t>(word + 2), 0, 32}, row);
  ok &= pack(w, desc::DescriptorField{static_cast<uint8_t>(word + 3), 0, 32}, surface);
  return ok;
}

// The shared head of the frame: Local Storage at 0, the tiler context and the zero weights.
bool encode_common(Words w, const Pass& pass, uint32_t tiler_word, uint32_t weights_word) {
  bool ok = local_storage::encode(w.subview(0, local_storage::kWords), pass.local_storage);
  ok &= tiler::encode_context(w.subview(tiler_word, tiler::kContextWords), pass.tiler, pass.polygon_list, pass.heap_start, pass.heap_end);
  ok &= tiler::encode_weights(w.subview(weights_word, tiler::kWeightWords));
  return ok;
}

// A v5 render-target slot.
bool encode_target(Words t, const ColorTarget& c, uint32_t offset, uint32_t samples) {
  if (!c.present) {
    // Discarded or missing: RGBA8 internal, dithering on, no writes (11.8).
    bool ok = pack(t, RT::kInternalFormat, CI::kR8g8b8a8);
    ok &= pack(t, RT::kInternalBufferOffset, offset >> 4);
    ok &= pack(t, RT::kDitheringEnable, 1);
    ok &= pack(t, RT::kWritebackMsaa, samples > 1 ? MS::kMultiple : MS::kSingle);
    return ok;
  }
  const bool afbc = c.block_format == desc::enums::v5::BlockFormat::kAfbc;
  // The first two words are the same in the RGB and AFBC layouts.
  bool ok = pack(t, RT::kInternalBufferOffset, offset >> 4);
  ok &= pack(t, RT::kInternalFormat, c.internal_format);
  ok &= pack(t, RT::kWriteEnable, c.write);
  ok &= pack(t, RT::kWritebackFormat, c.writeback_format);
  ok &= pack(t, RT::kWritebackBlockFormat, c.block_format);
  ok &= pack(t, RT::kWritebackMsaa, c.msaa);
  ok &= pack(t, RT::kSRGB, c.srgb);
  ok &= pack(t, RT::kDitheringEnable, c.dither);
  ok &= pack(t, RT::kSwizzle, c.swizzle);
  ok &= pack(t, RT::kCleanPixelWriteEnable, c.clear);
  if (afbc) {
    ok &= pack(t, AR::kHeader, c.base);
    ok &= pack(t, AR::kChunkSize, kAfbcChunkSize);
    ok &= pack(t, AR::kSparse, 1);
    ok &= pack(t, AR::kYuvTransform, c.afbc_ytr);
    ok &= pack(t, AR::kBody, c.afbc_body);
    ok &= pack(t, AR::kBodySize, c.afbc_body_size);
  } else {
    ok &= pack(t, RT::kPreloadEnable, c.preload);
    ok &= pack(t, RT::kPreloadFormat, c.writeback_format);
    ok &= pack(t, RT::kPreloadBlockFormat, c.block_format);
    ok &= pack(t, RT::kPreloadMsaa, c.msaa);
    ok &= pack_buffer(t, RT::kWritebackBuffer.word, c.base, c.row_stride, c.surface_stride);
    if (c.preload) ok &= pack_buffer(t, RT::kPreloadBuffer.word, c.base, c.row_stride, c.surface_stride);
  }
  if (c.clear) {
    for (uint32_t i = 0; i < 4; ++i) ok &= pack(t, desc::DescriptorField{static_cast<uint8_t>(RT::kClear.word + i), 0, 32}, c.clear_words[i]);
  }
  return ok;
}

}  // namespace

Optional<uint64_t> mfbd_pointer(uint64_t mfbd, uint32_t targets, bool extension) {
  if (!address_ok(mfbd, 64) || targets == 0 || targets > kMaxRenderTargets) [[unlikely]] return {};
  return mfbd | 1u | (extension ? 2u : 0u) | ((targets - 1) << 2);
}

Optional<SampleSetup> sample_setup(uint32_t samples, uint8_t architecture) {
  SampleSetup s;
  s.tie_break = desc::enums::TieBreakRule::kMinus180In0Out;
  switch (samples) {
    case 1:
      s.v5_pattern = desc::enums::v5::SamplePattern::kSingleSampled;
      s.v4_layout = desc::enums::SampleLayout::kOrdered4xGrid;
      break;
    case 4:
      s.log2_samples = 2;
      s.v5_pattern = desc::enums::v5::SamplePattern::kRotated4xGrid;
      s.v4_layout = desc::enums::SampleLayout::kRotated4xGrid;
      break;
    case 8:
      s.log2_samples = 3;
      s.v5_pattern = desc::enums::v5::SamplePattern::kD3d8xGrid;
      s.v4_layout = desc::enums::SampleLayout::kD3d8xGrid;
      break;
    case 16:
      if (architecture == 4) [[unlikely]] return {};   // the 16x grid exists on v5 only (1.1)
      s.log2_samples = 4;
      s.v5_pattern = desc::enums::v5::SamplePattern::kD3d16xGrid;
      s.v4_layout = desc::enums::SampleLayout::kD3d16xGrid;
      s.tie_break = desc::enums::TieBreakRule::kMinus180Out0In;
      break;
    default:
      return {};   // two samples are never offered on Midgard
  }
  return s;
}

Optional<TileSize> select_tile_size(const Pass& pass, uint32_t colour_budget, uint32_t depth_budget, bool downsampling) {
  if (pass.color_count > kMaxRenderTargets || pass.samples == 0 || !math::is_pow2(colour_budget) || !math::is_pow2(depth_budget)) [[unlikely]]
    return {};
  TileSize t;
  uint64_t bpp = 0;
  bool empty_slot = pass.color_count == 0;
  for (uint32_t i = 0; i < pass.color_count; ++i) {
    if (pass.color[i].present) bpp += uint64_t{pass.color[i].tile_bytes} * pass.samples;
    else empty_slot = true;
  }
  if (empty_slot && bpp < uint64_t{4} * pass.samples) bpp = uint64_t{4} * pass.samples;
  uint64_t tile = colour_budget >> math::ceil_log2(bpp);
  if (pass.zs.depth || pass.zs.stencil) {
    const uint64_t zs_bpp = uint64_t{pass.zs.depth ? pass.zs.zs_bytes : 1} * pass.samples;
    const uint64_t zs_tile = depth_budget >> math::ceil_log2(zs_bpp);
    tile = zs_tile < tile ? zs_tile : tile;
  }
  if (tile < (downsampling ? 1024u : 16u)) tile *= 2;   // give up pipelining: the whole tile buffer
  if (tile > kMaxTilePixels) tile = kMaxTilePixels;
  if (tile == 0) [[unlikely]] return {};   // a target too large for the tile buffer
  t.tile_pixels = static_cast<uint32_t>(tile);
  t.bytes_per_pixel = static_cast<uint32_t>(bpp);
  const uint64_t allocation = math::align_up_unchecked(bpp * tile, 1024);
  if (allocation > (uint64_t{0xFF} << 10)) [[unlikely]] return {};
  t.colour_allocation = static_cast<uint32_t>(allocation);
  uint64_t offset = 0;
  for (uint32_t i = 0; i < pass.color_count; ++i) {
    t.offsets[i] = static_cast<uint32_t>(offset);
    if (pass.color[i].present) offset += uint64_t{pass.color[i].tile_bytes} * tile * pass.samples;
  }
  if (offset > 0xFFF0) [[unlikely]] return {};   // the 12-bit offset field in units of 16
  return t;
}

bool encode_sfbd(Words words, uint64_t sfbd, const Pass& pass, Encoded* out) {
  if (words.size() < kSfbdWords || !address_ok(sfbd, 64) || !pass_ok(pass, 4)) [[unlikely]] return false;
  const Optional<SampleSetup> samples = sample_setup(pass.samples, 4);
  if (!samples.has_value()) [[unlikely]] return false;
  const ColorTarget& c = pass.color[0];
  if (c.present && c.internal_format > 7) [[unlikely]] return false;   // v4's 3-bit field: RAW targets use Raw Value (0)
  uint32_t w[kSfbdWords] = {};
  Words v(w, kSfbdWords);
  bool ok = encode_common(v, pass, desc::v4::Framebuffer::kTiler / 4, desc::v4::Framebuffer::kTilerWeights / 4);
  Words p = v.subview(desc::v4::Framebuffer::kParameters / 4, P4::kBytes / 4);
  const DepthStencilTarget& z = pass.zs;
  if (c.present) {
    ok &= pack(p, P4::kInternalFormat, c.internal_format);
    ok &= pack(p, P4::kSwizzle, c.swizzle);
    ok &= pack(p, P4::kColorWritebackFormat, c.writeback_format);
    ok &= pack(p, P4::kMsaa, c.msaa);
    ok &= pack(p, P4::kSRGB, c.srgb);
    ok &= pack(p, P4::kColorBlockFormat, c.block_format);
    ok &= pack(p, P4::kDitheringEnable, c.dither);
    ok &= pack(p, P4::kCleanPixelWriteEnable, c.clear);
    ok &= pack(p, P4::kColorPreloadEnable, c.preload);
    ok &= pack(p, P4::kColorWriteEnable, c.write);
    ok &= pack_buffer(p, P4::kColorWriteback.word, c.base, c.row_stride, c.surface_stride);
    if (c.preload) {
      ok &= pack(p, P4::kColorLoadAddress, c.base);
      ok &= pack(p, P4::kColorLoadRowStride, c.row_stride);
      ok &= pack(p, P4::kColorLoadSurfaceStride, c.surface_stride);
    } else if (c.clear) {
      ok &= pack(p, P4::kClearColor0, c.clear_words[0]);
      ok &= pack(p, P4::kClearColor1, c.clear_words[1]);
      ok &= pack(p, P4::kClearColor2, c.clear_words[2]);
      ok &= pack(p, P4::kClearColor3, c.clear_words[3]);
    }
  } else {
    ok &= pack(p, P4::kInternalFormat, CI::kR8g8b8a8);
    ok &= pack(p, P4::kDitheringEnable, 1);
  }
  ok &= pack(p, P4::kSampleCount, samples.value().log2_samples);
  ok &= pack(p, P4::kSampleLayout, samples.value().v4_layout);
  ok &= pack(p, P4::kTieBreakRule, samples.value().tie_break);
  const bool crc = pass.crc.enable && c.present;   // v4 tiles are always 16 x 16 with one target
  if (crc) {
    ok &= pack(p, P4::kCrcReadEnable, pass.crc.read);
    ok &= pack(p, P4::kCrcWriteEnable, pass.crc.write);
    ok &= pack_buffer(p, P4::kCrcBuffer.word, pass.crc.base, pass.crc.row_stride, 0);
  }
  if (z.depth) {
    ok &= pack(p, P4::kZsBlockFormat, z.zs_block_format);
    ok &= pack(p, P4::kZsFormat, z.zs_format);
    ok &= pack(p, P4::kZsPreloadEnable, z.zs_preload);
    ok &= pack(p, P4::kZsWriteEnable, z.zs_write);
    ok &= pack_buffer(p, P4::kZsWriteback.word, z.zs_base, z.zs_row_stride, z.zs_surface_stride);
    if (z.zs_preload) {
      ok &= pack(p, P4::kZsLoadAddress, z.zs_base);
      ok &= pack(p, P4::kZsLoadRowStride, z.zs_row_stride);
      ok &= pack(p, P4::kZsLoadSurfaceStride, z.zs_surface_stride);
    } else {
      ok &= pack(p, P4::kZClear, z.z_clear_bits);
    }
  }
  if (z.stencil && z.s_base != 0) {
    ok &= pack(p, P4::kSBlockFormat, z.s_block_format);
    ok &= pack(p, P4::kSFormat, z.s_format);
    ok &= pack(p, P4::kSWriteEnable, z.s_write);
    ok &= pack_buffer(p, P4::kSWriteback.word, z.s_base, z.s_row_stride, z.s_surface_stride);
  }
  if (z.stencil) ok &= pack(p, P4::kSClear, z.s_clear_value);
  ok &= pack(p, P4::kBoundMaxX, pass.width - 1);
  ok &= pack(p, P4::kBoundMaxY, pass.height - 1);
  if (!ok) [[unlikely]] return false;
  if (!words.first(kSfbdWords).copy_from(ConstWords(w, kSfbdWords))) [[unlikely]] return false;
  out->pointer = sfbd;
  out->bytes = kSfbdWords * 4;
  out->crc_used = crc;
  out->tile_pixels = kMaxTilePixels;
  return true;
}

bool encode_mfbd(Words words, uint64_t mfbd, const Pass& pass, uint32_t colour_budget, uint32_t depth_budget, Encoded* out) {
  if (!address_ok(mfbd, 64) || !pass_ok(pass, 5)) [[unlikely]] return false;
  const Optional<SampleSetup> samples = sample_setup(pass.samples, 5);
  const Optional<TileSize> tile = select_tile_size(pass, colour_budget, depth_budget);
  if (!samples.has_value() || !tile.has_value()) [[unlikely]] return false;
  for (uint32_t i = 0; i < pass.color_count; ++i) {
    if (pass.color[i].present && pass.color[i].internal_format > 63) [[unlikely]] return false;
  }
  const DepthStencilTarget& z = pass.zs;
  const bool crc = pass.crc.enable && tile.value().tile_pixels == kMaxTilePixels && pass.color_count == 1 && pass.color[0].present;
  const bool separate_stencil = z.stencil && z.s_base != 0;
  const bool extension = z.depth || separate_stencil || crc;
  const uint32_t bytes = mfbd_bytes(pass.color_count, extension);
  if (words.size() < bytes / 4) [[unlikely]] return false;
  uint32_t w[kMaxWords] = {};
  Words v(w, bytes / 4);
  bool ok = encode_common(v, pass, desc::v5::Framebuffer::kTiler / 4, desc::v5::Framebuffer::kTilerWeights / 4);
  Words p = v.subview(desc::v5::Framebuffer::kParameters / 4, P5::kBytes / 4);
  ok &= pack(p, P5::kWidth, pass.width - 1);
  ok &= pack(p, P5::kHeight, pass.height - 1);
  ok &= pack(p, P5::kBoundMaxX, pass.width - 1);
  ok &= pack(p, P5::kBoundMaxY, pass.height - 1);
  ok &= pack(p, P5::kSampleCount, samples.value().log2_samples);
  ok &= pack(p, P5::kSamplePattern, samples.value().v5_pattern);
  ok &= pack(p, P5::kTieBreakRule, samples.value().tie_break);
  ok &= pack(p, P5::kEffectiveTileSize, math::floor_log2(tile.value().tile_pixels));
  ok &= pack(p, P5::kRenderTargetCount, pass.color_count - 1);
  ok &= pack(p, P5::kColorBufferAllocation, tile.value().colour_allocation >> 10);
  ok &= pack(p, P5::kZInternalFormat, z.depth ? z.v5_z_internal : desc::enums::v5::ZInternalFormat::kD24);
  ok &= pack(p, P5::kHasZsCrcExtension, extension);
  if (z.depth) {
    ok &= pack(p, P5::kZWriteEnable, z.zs_write);
    ok &= pack(p, P5::kZPreloadEnable, z.zs_preload);
    ok &= pack(p, P5::kZClear, z.z_clear_bits);
  }
  if (z.stencil) {
    ok &= pack(p, P5::kSClear, z.s_clear_value);
    ok &= pack(p, P5::kSWriteEnable, separate_stencil ? z.s_write : z.zs_write);
    ok &= pack(p, P5::kSPreloadEnable, separate_stencil ? z.s_preload : z.zs_preload);
  }
  if (crc) {
    ok &= pack(p, P5::kCrcReadEnable, pass.crc.read);
    ok &= pack(p, P5::kCrcWriteEnable, pass.crc.write);
  }
  uint32_t target_word = kMfbdBaseBytes / 4;
  if (extension) {
    Words e = v.subview(kMfbdBaseBytes / 4, kExtensionBytes / 4);
    const uint32_t zs_msaa = pass.samples > 1 ? MS::kMultiple : MS::kSingle;
    if (crc) {
      ok &= pack(e, desc::v5::Crc::kBase, pass.crc.base);
      ok &= pack(e, desc::v5::Crc::kRowStride, pass.crc.row_stride);
    }
    if (z.depth) {
      namespace Z = desc::v5::ZsTarget;
      namespace AZ = desc::v5::AfbcZsTarget;
      ok &= pack(e, Z::kWriteFormat, z.zs_format);
      ok &= pack(e, Z::kBlockFormat, z.zs_block_format);
      ok &= pack(e, Z::kMsaa, zs_msaa);
      ok &= pack(e, Z::kCleanPixelWriteEnable, z.z_clear);
      if (z.zs_block_format == desc::enums::v5::BlockFormat::kAfbc) {
        ok &= pack(e, AZ::kHeader, z.zs_base);
        ok &= pack(e, AZ::kChunkSize, kAfbcChunkSize);
        ok &= pack(e, AZ::kSparse, 1);
        ok &= pack(e, AZ::kBody, z.zs_afbc_body);
        ok &= pack(e, AZ::kBodySize, z.zs_afbc_body_size);
      } else {
        ok &= pack(e, Z::kBase, z.zs_base);
        ok &= pack(e, Z::kRowStride, z.zs_row_stride);
        ok &= pack(e, Z::kSurfaceStride, z.zs_surface_stride);
      }
    }
    if (separate_stencil) {
      namespace S = desc::v5::STarget;
      ok &= pack(e, S::kWriteFormat, z.s_format);
      ok &= pack(e, S::kBlockFormat, z.s_block_format);
      ok &= pack(e, S::kMsaa, zs_msaa);
      if (z.s_clear) ok &= pack(e, S::kCleanPixelWriteEnable, 1);   // (the bit is shared with the ZS target's)
      ok &= pack(e, S::kBase, z.s_base);
      ok &= pack(e, S::kRowStride, z.s_row_stride);
      ok &= pack(e, S::kSurfaceStride, z.s_surface_stride);
    }
    target_word += kExtensionBytes / 4;
  }
  for (uint32_t i = 0; i < pass.color_count; ++i) {
    ok &= encode_target(v.subview(target_word + i * (kRenderTargetBytes / 4), kRenderTargetBytes / 4), pass.color[i], tile.value().offsets[i],
                        pass.samples);
  }
  const Optional<uint64_t> pointer = mfbd_pointer(mfbd, pass.color_count, extension);
  if (!ok || !pointer.has_value()) [[unlikely]] return false;
  if (!words.first(bytes / 4).copy_from(ConstWords(w, bytes / 4))) [[unlikely]] return false;
  out->pointer = pointer.value();
  out->bytes = bytes;
  out->crc_used = crc;
  out->tile_pixels = tile.value().tile_pixels;
  return true;
}

Optional<TileEnableMap> tile_enable_map(uint32_t width, uint32_t height) {
  if (width == 0 || height == 0 || width > 65536 || height > 65536) [[unlikely]] return {};
  TileEnableMap m;
  const uint64_t stride = math::align_up_unchecked(math::div_round_up(width, 256), 64);
  if (stride > 0xFF) [[unlikely]] return {};   // the payload's 8-bit row stride
  m.row_stride = static_cast<uint32_t>(stride);
  m.rows = static_cast<uint32_t>(math::div_round_up(height, 32));
  return m;
}

bool mark_damage(ArrayView<uint8_t> map, const TileEnableMap& layout, uint32_t width, uint32_t height, uint32_t x0, uint32_t y0, uint32_t x1,
                 uint32_t y1) {
  if (map.size() < layout.bytes() || layout.row_stride == 0) [[unlikely]] return false;
  x1 = x1 < width ? x1 : width;
  y1 = y1 < height ? y1 : height;
  if (x0 >= x1 || y0 >= y1) return true;   // nothing of the rectangle is inside the frame
  const uint32_t rx1 = (x1 - 1) / 32, ry1 = (y1 - 1) / 32;
  if (ry1 >= layout.rows || rx1 / 8 >= layout.row_stride) [[unlikely]] return false;
  for (uint32_t ry = y0 / 32; ry <= ry1; ++ry) {
    for (uint32_t rx = x0 / 32; rx <= rx1; ++rx) {
      const uint64_t bit = uint64_t{ry} * layout.row_stride * 8 + rx;
      map[bit / 8] = static_cast<uint8_t>(map[bit / 8] | (1u << (bit % 8)));
    }
  }
  return true;
}

}  // namespace hardware::mali_midgard::framebuffer

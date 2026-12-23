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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptorPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDispatch.hpp"

namespace hardware::mali_bifrost {

namespace {

namespace fbp = desc::common::framebuffer_parameters;
namespace ppm = desc::common::pre_post_frame_shader_mode;
namespace fjp = desc::common::fragment_job_payload;

constexpr uint32_t kParametersBytes = 128;   // Framebuffer Parameters and the padding
constexpr uint32_t kExtensionBytes = desc::common::zs_crc_extension::kSize;
constexpr uint32_t kTargetBytes = desc::common::render_target::kSize;
constexpr uint32_t kUnusedTargetBytesPerSample = 4;
constexpr uint32_t kDepthBytesPerSample = 4;
constexpr uint32_t kInternalOffsetLimit = 0xFFF0;   // 12 bits of value >> 4
constexpr uint32_t kAllocationLimit = 0xFF * kColorBufferAllocationUnit;
constexpr uint64_t kCrcPrimes[4] = {16381, 16369, 16363, 16361};

constexpr uint32_t ceil_log2(uint32_t v) { return v <= 1 ? 0 : 32 - static_cast<uint32_t>(__builtin_clz(v - 1)); }
constexpr uint32_t floor_log2(uint32_t v) { return 31 - static_cast<uint32_t>(__builtin_clz(v)); }
constexpr bool aligned(uint64_t v, uint64_t a) { return (v & (a - 1)) == 0; }

// Block Format values for a layout (v6 and v7 differ).
uint32_t block_format(uint32_t arch, ImageLayout layout, bool tiled_headers) {
  if (arch == 6) {
    return layout == ImageLayout::Linear         ? desc::v6::block_format::kLinear
           : layout == ImageLayout::UInterleaved ? desc::v6::block_format::kTiledUInterleaved
                                                 : desc::v6::block_format::kAFBC;
  }
  return layout == ImageLayout::Linear         ? desc::v7::block_format::kLinear
         : layout == ImageLayout::UInterleaved ? desc::v7::block_format::kTiledUInterleaved
         : tiled_headers                       ? desc::v7::block_format::kAFBCTiled
                                               : desc::v7::block_format::kAFBC;
}

// Writeback MSAA: one sample written as is, all samples of a multisampled image, or their average into a single-sampled one.
uint32_t writeback_msaa(uint32_t image_samples, uint32_t pass_samples) {
  if (image_samples > 1) return desc::common::msaa::kMultiple;
  return pass_samples > 1 ? desc::common::msaa::kAverage : desc::common::msaa::kSingle;
}

uint32_t zs_write_format(DepthFormat f) {
  switch (f) {
    case DepthFormat::D16: return desc::common::zs_format::kD16;
    case DepthFormat::D24X8: return desc::common::zs_format::kD24X8;
    case DepthFormat::D24S8: return desc::common::zs_format::kD24S8;
    default: return desc::common::zs_format::kD32;
  }
}
uint32_t z_internal_format(const DepthStencilTarget& zs) {
  if (!zs.depth) return desc::common::z_internal_format::kD24;
  switch (zs.format) {
    case DepthFormat::D16: return desc::common::z_internal_format::kD16;
    case DepthFormat::D32: return desc::common::z_internal_format::kD32;
    default: return desc::common::z_internal_format::kD24;
  }
}

constexpr bool combined_stencil(DepthFormat f) { return f == DepthFormat::D24S8; }

bool full_frame(const FramebufferRequest& r) { return r.min_x == 0 && r.min_y == 0 && r.max_x + 1 == r.width && r.max_y + 1 == r.height; }

FramebufferError check_color(const FramebufferRequest& r, const ColorTarget& t) {
  if (!t.format) return FramebufferError::None;
  const FormatInfo& f = *t.format;
  if (!f.renderable || f.kind == FormatKind::Depth || f.kind == FormatKind::Compressed) [[unlikely]] return FramebufferError::BadTarget;
  if (t.samples != 1 && t.samples != r.samples) [[unlikely]] return FramebufferError::BadTarget;
  if (t.layout == ImageLayout::Afbc) {
    if (!f.afbc || t.samples > 1 || (t.afbc.tiled_headers && r.arch == 6)) [[unlikely]] return FramebufferError::BadTarget;
    if (t.afbc_header == 0 || t.afbc_body == 0 || t.afbc_row_superblocks == 0) [[unlikely]] return FramebufferError::BadArguments;
    if (!aligned(t.afbc_header, kFramebufferAlignment) || !aligned(t.afbc_body, kFramebufferAlignment)) [[unlikely]] return FramebufferError::BadArguments;
  } else if (t.write) {
    if (t.base == 0 || t.row_stride == 0 || !aligned(t.base, kFramebufferAlignment)) [[unlikely]] return FramebufferError::BadArguments;
    if (t.samples > 1 && t.surface_stride == 0) [[unlikely]] return FramebufferError::BadArguments;
  }
  if (t.crc_base != 0 && (!aligned(t.crc_base, kFramebufferAlignment) || t.crc_row_stride == 0)) [[unlikely]] return FramebufferError::BadArguments;
  return FramebufferError::None;
}

FramebufferError check_depth(const FramebufferRequest& r, const DepthStencilTarget& zs) {
  if (zs.depth) {
    if (zs.samples != 1 && zs.samples != r.samples) [[unlikely]] return FramebufferError::BadDepth;
    if (zs.base == 0 || !aligned(zs.base, kFramebufferAlignment)) [[unlikely]] return FramebufferError::BadArguments;
    if (zs.layout == ImageLayout::Afbc) {
      // The AFBC ZS target's body shares its words with the S target, and only the packed 24-bit formats are compressed.
      if ((zs.format != DepthFormat::D24S8 && zs.format != DepthFormat::D24X8) || zs.separate_stencil || zs.samples > 1) [[unlikely]]
        return FramebufferError::BadDepth;
      if (zs.afbc_body == 0 || zs.afbc_row_superblocks == 0 || !aligned(zs.afbc_body, kFramebufferAlignment)) [[unlikely]]
        return FramebufferError::BadArguments;
    } else if (zs.row_stride == 0) [[unlikely]] {
      return FramebufferError::BadArguments;
    }
    if (zs.depth_preload && zs.depth_clear) [[unlikely]] return FramebufferError::BadDepth;
  }
  if (zs.stencil) {
    const bool combined = zs.depth && combined_stencil(zs.format);
    if (combined == zs.separate_stencil) [[unlikely]] return FramebufferError::BadDepth;   // D24S8 holds it, every other format needs the S8 plane
    if (zs.separate_stencil) {
      if (zs.stencil_layout == ImageLayout::Afbc) [[unlikely]] return FramebufferError::BadDepth;
      if (zs.stencil_base == 0 || zs.stencil_row_stride == 0 || !aligned(zs.stencil_base, kFramebufferAlignment)) [[unlikely]]
        return FramebufferError::BadArguments;
    }
    if (zs.stencil_preload && zs.stencil_clear) [[unlikely]] return FramebufferError::BadDepth;
  } else if (zs.separate_stencil) [[unlikely]] {
    return FramebufferError::BadDepth;
  }
  return FramebufferError::None;
}

bool frame_mode_ok(uint32_t mode) { return mode <= ppm::kEarlyZSAlways; }

}  // namespace

const char* framebuffer_error_name(FramebufferError error) {
  switch (error) {
    case FramebufferError::None: return "none";
    case FramebufferError::BadArguments: return "bad arguments";
    case FramebufferError::BadTarget: return "bad colour target";
    case FramebufferError::BadDepth: return "bad depth/stencil target";
    case FramebufferError::TileBuffer: return "tile buffer too small";
    case FramebufferError::ShortView: return "descriptor view too short";
  }
  return "?";
}

bool select_tile_size(uint32_t arch, uint32_t color_budget, uint32_t depth_budget, ArrayView<const TileTarget> targets, uint32_t samples,
                      bool downscaling, TileSizeChoice* out) {
  if ((arch != 6 && arch != 7) || targets.size() == 0 || targets.size() > kMaxRenderTargets || samples == 0 || samples > 16) [[unlikely]] return false;
  // Step 1: v7 can trade pipelining for a larger tile, so it starts from half the colour buffer.
  const uint32_t colour = arch == 7 ? color_budget / 2 : color_budget;
  // Step 2.
  uint32_t bytes = 0;
  for (const TileTarget& target : targets) {
    if (target.format) {
      const FormatInfo& f = *target.format;
      if (!f.renderable || f.kind == FormatKind::Depth || f.kind == FormatKind::Compressed) [[unlikely]] return false;
      bytes += tile_buffer_bytes_per_sample(f) * samples;
    } else {
      bytes += kUnusedTargetBytesPerSample * samples;
    }
  }
  const uint32_t depth_bytes = kDepthBytesPerSample * samples;
  // Step 3 (the budgets are powers of two; another value is taken at the power of two below it).
  if (colour == 0 || depth_budget == 0) [[unlikely]] return false;
  uint32_t pixels = (1u << floor_log2(colour)) >> ceil_log2(bytes);
  const uint32_t depth_pixels = (1u << floor_log2(depth_budget)) >> ceil_log2(depth_bytes);
  pixels = pixels < depth_pixels ? pixels : depth_pixels;
  // Step 4.
  if (arch == 7 && (pixels < 16 || (downscaling && pixels < 32 * 32))) pixels *= 2;
  // Step 5.
  pixels = pixels > kMaxTilePixels ? kMaxTilePixels : pixels;
  if (pixels == 0) [[unlikely]] return false;
  const uint32_t log2 = floor_log2(pixels);
  TileSizeChoice choice;
  choice.pixels = pixels;
  choice.width = 1u << ((log2 + 1) / 2);
  choice.height = 1u << (log2 / 2);
  choice.color_bytes_per_pixel = bytes;
  // Step 6.
  choice.color_buffer_allocation = (bytes * pixels + kColorBufferAllocationUnit - 1) & ~(kColorBufferAllocationUnit - 1);
  *out = choice;
  return true;
}

bool crc_eligible(const ColorTarget& target, const TileSizeChoice& tile) {
  if (!target.format || target.crc_base == 0 || !target.write) return false;
  if (tile.width != kCrcTileSide || tile.height != kCrcTileSide) return false;
  if (target.layout == ImageLayout::Afbc)
    return afbc_superblock_width(target.afbc) <= tile.width && afbc_superblock_height(target.afbc) <= tile.height;
  return true;
}

uint64_t crc_clear_color(const FramebufferRequest& request) {
  uint64_t hash = 0;
  const uint32_t count = request.color_count < kMaxRenderTargets ? request.color_count : kMaxRenderTargets;
  for (uint32_t i = 0; i < count; ++i) {
    const ColorTarget& t = request.colors[i];
    if (!t.format || !t.clear) continue;
    for (uint32_t c = 0; c < 4; ++c) hash ^= kCrcPrimes[c] * t.clear_words[c] * (i + 1);
  }
  // 16381 x (2^32 - 1) x 8 stays below 2^46: the hash never reaches bit 46.
  return ((uint64_t{1} << 46) | (hash & ((uint64_t{1} << 46) - 1))) << 16;
}

FramebufferError plan_framebuffer(const FramebufferRequest& r, FramebufferPlan* out) {
  if (r.arch != 6 && r.arch != 7) [[unlikely]] return FramebufferError::BadArguments;
  if (r.width == 0 || r.height == 0 || r.width > kMaxImageExtent || r.height > kMaxImageExtent) [[unlikely]] return FramebufferError::BadArguments;
  if (r.min_x > r.max_x || r.min_y > r.max_y || r.max_x >= r.width || r.max_y >= r.height) [[unlikely]] return FramebufferError::BadArguments;
  if (r.color_count == 0 || r.color_count > kMaxRenderTargets) [[unlikely]] return FramebufferError::BadArguments;
  if (r.tiler_context == 0 || !aligned(r.tiler_context, desc::common::tiler_context::kAlign) || r.sample_positions == 0 ||
      !aligned(r.sample_positions, kFramebufferAlignment)) [[unlikely]]
    return FramebufferError::BadArguments;
  const FrameShaders& fs = r.frame_shaders;
  if (!frame_mode_ok(fs.pre_frame0) || !frame_mode_ok(fs.pre_frame1) || !frame_mode_ok(fs.post_frame)) [[unlikely]] return FramebufferError::BadArguments;
  const bool shaders = fs.pre_frame0 != ppm::kNever || fs.pre_frame1 != ppm::kNever || fs.post_frame != ppm::kNever;
  if (shaders && (fs.dcds == 0 || !aligned(fs.dcds, kFramebufferAlignment))) [[unlikely]] return FramebufferError::BadArguments;
  const Optional<uint32_t> pattern = sample_pattern_for(r.samples);
  if (!pattern) [[unlikely]] return FramebufferError::BadArguments;

  for (uint32_t i = 0; i < r.color_count; ++i) {
    const FramebufferError e = check_color(r, r.colors[i]);
    if (e != FramebufferError::None) [[unlikely]] return e;
  }
  {
    const FramebufferError e = check_depth(r, r.zs);
    if (e != FramebufferError::None) [[unlikely]] return e;
  }

  FramebufferPlan plan;
  plan.sample_pattern = *pattern;
  TileTarget tiles[kMaxRenderTargets];
  for (uint32_t i = 0; i < r.color_count; ++i) tiles[i].format = r.colors[i].format;
  if (!select_tile_size(r.arch, r.color_tile_buffer_bytes, r.depth_tile_buffer_bytes, ArrayView<const TileTarget>(ArrayView<TileTarget>(tiles).first(r.color_count)), r.samples,
                        r.downscaling, &plan.tile)) [[unlikely]]
    return FramebufferError::TileBuffer;
  if (plan.tile.color_buffer_allocation > kAllocationLimit) [[unlikely]] return FramebufferError::TileBuffer;

  // Internal Buffer Offsets: the running sum of the earlier targets' tile-buffer bytes.
  uint32_t offset = 0;
  for (uint32_t i = 0; i < r.color_count; ++i) {
    if (offset > kInternalOffsetLimit) [[unlikely]] return FramebufferError::TileBuffer;
    plan.internal_offset[i] = offset;
    const FormatInfo* f = r.colors[i].format;
    const uint32_t per_sample = f ? tile_buffer_bytes_per_sample(*f) : kUnusedTargetBytesPerSample;
    offset += per_sample * plan.tile.pixels * r.samples;
  }

  // Clean-tile writes of the colour targets: cleared, or AFBC with a tile smaller than the superblock.
  for (uint32_t i = 0; i < r.color_count; ++i) {
    const ColorTarget& t = r.colors[i];
    if (!t.format) continue;
    const bool small_tile = t.layout == ImageLayout::Afbc &&
                            (plan.tile.width < afbc_superblock_width(t.afbc) || plan.tile.height < afbc_superblock_height(t.afbc));
    plan.clean_tile[i] = (t.clear && t.write) || small_tile;
  }

  // Transaction elimination.
  const bool whole = full_frame(r);
  if (r.arch == 7) {
    int32_t chosen = -1;
    for (uint32_t i = 0; i < r.color_count && chosen < 0; ++i)
      if (crc_eligible(r.colors[i], plan.tile) && r.colors[i].crc_valid) chosen = static_cast<int32_t>(i);
    for (uint32_t i = 0; i < r.color_count && chosen < 0 && whole; ++i)
      if (crc_eligible(r.colors[i], plan.tile)) chosen = static_cast<int32_t>(i);
    if (chosen >= 0) {
      const ColorTarget& t = r.colors[chosen];
      plan.crc_target = chosen;
      plan.crc_write = true;
      if (t.crc_valid) {
        plan.crc_read = true;
      } else if (t.crc_cpu_visible) {
        plan.zero_crc_buffer = true;   // a zero checksum never matches
        plan.crc_read = true;
      } else {
        plan.clean_tile[chosen] = true;   // every tile written, so every checksum is
      }
    }
    plan.crc_clear_color = crc_clear_color(r);
  } else {
    // v6 computes one CRC over every target, kept in the first target's buffer.
    const ColorTarget& first = r.colors[0];
    bool usable = crc_eligible(first, plan.tile);
    uint32_t write_bytes = 0;
    for (uint32_t i = 0; i < r.color_count && usable; ++i) {
      const ColorTarget& t = r.colors[i];
      if (!t.format) continue;
      if (t.layout == ImageLayout::Afbc && (afbc_superblock_width(t.afbc) > plan.tile.width || afbc_superblock_height(t.afbc) > plan.tile.height))
        usable = false;
      write_bytes += uint32_t{t.format->block_bytes} * plan.tile.pixels * t.samples;
    }
    if (r.color_count > 1 && write_bytes > kV6CrcWriteBudget) usable = false;
    if (usable && (first.crc_valid || whole)) {
      plan.crc_target = 0;
      plan.crc_write = true;
      plan.crc_read = first.crc_valid;
      if (!first.crc_valid) plan.clean_tile[0] = true;
    }
  }
  // Empty-tile elimination: the write follows the CRC write, the read needs exactly one target (it skips the whole tile); v6 only with one target.
  if (r.arch == 7 || r.color_count == 1) {
    plan.empty_tile_write = plan.crc_write;
    plan.empty_tile_read = plan.crc_read && r.color_count == 1;
  }
  for (uint32_t i = 0; i < r.color_count; ++i) {
    const ColorTarget& t = r.colors[i];
    if (!t.format) continue;
    // The chosen buffer holds the new checksums; any other target written loses its checksums, one not written keeps them.
    plan.crc_valid_after[i] = static_cast<int32_t>(i) == plan.crc_target ? plan.crc_write : (!t.write && t.crc_valid);
  }
  // Unused slots follow the CRC state.
  for (uint32_t i = 0; i < r.color_count; ++i)
    if (!r.colors[i].format) plan.clean_tile[i] = plan.crc_write;

  const DepthStencilTarget& zs = r.zs;
  plan.zs_clean_tile = zs.depth && (zs.depth_clear || (zs.stencil && !zs.separate_stencil && zs.stencil_clear));
  plan.s_clean_tile = zs.stencil && zs.separate_stencil && zs.stencil_clear;
  plan.zs_crc_extension = zs.depth || zs.stencil || plan.crc_target >= 0;

  // Issue TSIX-2033: a clean-tile write breaks INTERSECT pre-frame shaders; ALWAYS is correct (INTERSECT is only a hint).
  bool any_clean = plan.zs_clean_tile || plan.s_clean_tile;
  for (uint32_t i = 0; i < r.color_count; ++i) any_clean |= plan.clean_tile[i];
  plan.pre_frame0 = any_clean && fs.pre_frame0 == ppm::kIntersect ? ppm::kAlways : fs.pre_frame0;
  plan.pre_frame1 = any_clean && fs.pre_frame1 == ppm::kIntersect ? ppm::kAlways : fs.pre_frame1;
  plan.post_frame = fs.post_frame;

  plan.descriptor_bytes = kParametersBytes + (plan.zs_crc_extension ? kExtensionBytes : 0) + uint64_t{kTargetBytes} * r.color_count;
  *out = plan;
  return FramebufferError::None;
}

namespace {

#define MB_FIELD(arch, ns, name) ((arch) == 6 ? desc::v6::ns::name : desc::v7::ns::name)

[[nodiscard]] bool write_parameters(ByteView p, uint64_t extension_flag, const FramebufferRequest& r, const FramebufferPlan& plan) {
  const DepthStencilTarget& zs = r.zs;
  bool ok = desc::pack(p, fbp::kPreFrame0, plan.pre_frame0);
  ok &= desc::pack(p, fbp::kPreFrame1, plan.pre_frame1);
  ok &= desc::pack(p, fbp::kPostFrame, plan.post_frame);
  ok &= desc::pack(p, fbp::kSampleLocations, r.sample_positions + uint64_t{plan.sample_pattern} * kSamplePatternBytes);
  ok &= desc::pack(p, fbp::kFrameShaderDCDs, r.frame_shaders.dcds);
  ok &= desc::pack(p, fbp::kWidth, r.width);
  ok &= desc::pack(p, fbp::kHeight, r.height);
  ok &= desc::pack(p, fbp::kBoundMinX, r.min_x);
  ok &= desc::pack(p, fbp::kBoundMinY, r.min_y);
  ok &= desc::pack(p, fbp::kBoundMaxX, r.max_x);
  ok &= desc::pack(p, fbp::kBoundMaxY, r.max_y);
  ok &= desc::pack(p, fbp::kSampleCount, r.samples);
  ok &= desc::pack(p, fbp::kSamplePattern, plan.sample_pattern);
  ok &= desc::pack(p, fbp::kTieBreakRule,
                   r.samples == 16 ? desc::common::tie_break_rule::kMINUS180OUT0IN : desc::common::tie_break_rule::kMINUS180IN0OUT);
  ok &= desc::pack(p, fbp::kEffectiveTileSize, plan.tile.pixels);
  ok &= desc::pack(p, fbp::kRenderTargetCount, r.color_count);
  ok &= desc::pack(p, fbp::kColorBufferAllocation, plan.tile.color_buffer_allocation);
  ok &= desc::pack(p, fbp::kSClear, zs.stencil && zs.stencil_clear ? zs.stencil_clear_value : 0);
  ok &= desc::pack(p, fbp::kSWriteEnable, zs.stencil && zs.stencil_write ? 1 : 0);
  ok &= desc::pack(p, fbp::kSPreloadEnable, zs.stencil && zs.stencil_preload ? 1 : 0);
  ok &= desc::pack(p, fbp::kZInternalFormat, z_internal_format(zs));
  ok &= desc::pack(p, fbp::kZWriteEnable, zs.depth && zs.depth_write ? 1 : 0);
  ok &= desc::pack(p, fbp::kZPreloadEnable, zs.depth && zs.depth_preload ? 1 : 0);
  ok &= desc::pack(p, fbp::kHasZSCRCExtension, extension_flag);
  ok &= desc::pack(p, fbp::kEmptyTileReadEnable, plan.empty_tile_read ? 1 : 0);
  ok &= desc::pack(p, fbp::kEmptyTileWriteEnable, plan.empty_tile_write ? 1 : 0);
  ok &= desc::pack(p, fbp::kCRCReadEnable, plan.crc_read ? 1 : 0);
  ok &= desc::pack(p, fbp::kCRCWriteEnable, plan.crc_write ? 1 : 0);
  ok &= desc::pack(p, fbp::kZClear, zs.depth && zs.depth_clear ? zs.depth_clear_bits : 0);
  ok &= desc::pack(p, fbp::kTiler, r.tiler_context);
  return ok;
}

[[nodiscard]] bool write_extension(ByteView e, const FramebufferRequest& r, const FramebufferPlan& plan) {
  const uint32_t arch = r.arch;
  const DepthStencilTarget& zs = r.zs;
  bool ok = true;
  if (plan.crc_target >= 0) {
    const ColorTarget& t = r.colors[plan.crc_target];
    ok &= desc::pack(e, MB_FIELD(arch, crc, kBase), t.crc_base);
    ok &= desc::pack(e, MB_FIELD(arch, crc, kRowStride), t.crc_row_stride);
    if (arch == 7) {
      ok &= desc::pack(e, desc::v7::crc::kRenderTarget, static_cast<uint32_t>(plan.crc_target));
      ok &= desc::pack(e, desc::v7::crc::kClearColor, plan.crc_clear_color);
    }
  }
  if (zs.depth) {
    const uint32_t samples_mode = writeback_msaa(zs.samples, r.samples);
    if (zs.layout == ImageLayout::Afbc) {
      ok &= desc::pack(e, MB_FIELD(arch, afbc_zs_target, kWriteFormat), zs_write_format(zs.format));
      ok &= desc::pack(e, MB_FIELD(arch, afbc_zs_target, kBlockFormat), block_format(arch, zs.layout, false));
      ok &= desc::pack(e, MB_FIELD(arch, afbc_zs_target, kMSAA), samples_mode);
      ok &= desc::pack(e, MB_FIELD(arch, afbc_zs_target, kCleanTileWriteEnable), plan.zs_clean_tile ? 1 : 0);
      ok &= desc::pack(e, MB_FIELD(arch, afbc_zs_target, kHeader), zs.base);
      ok &= desc::pack(e, MB_FIELD(arch, afbc_zs_target, kHeaderRowStride), zs.afbc_row_superblocks);
      ok &= desc::pack(e, MB_FIELD(arch, afbc_zs_target, kBody), zs.afbc_body);
      // v7: tiles that share a 16 x 16 superblock must not race when the tile is smaller.
      if (arch == 7 && (plan.tile.width < 16 || plan.tile.height < 16)) ok &= desc::pack(e, desc::v7::afbc_zs_target::kReverseIssueOrder, 1);
    } else {
      ok &= desc::pack(e, MB_FIELD(arch, zs_target, kWriteFormat), zs_write_format(zs.format));
      ok &= desc::pack(e, MB_FIELD(arch, zs_target, kBlockFormat), block_format(arch, zs.layout, false));
      ok &= desc::pack(e, MB_FIELD(arch, zs_target, kMSAA), samples_mode);
      ok &= desc::pack(e, MB_FIELD(arch, zs_target, kCleanTileWriteEnable), plan.zs_clean_tile ? 1 : 0);
      ok &= desc::pack(e, MB_FIELD(arch, zs_target, kBase), zs.base);
      ok &= desc::pack(e, MB_FIELD(arch, zs_target, kRowStride), zs.row_stride);
      ok &= desc::pack(e, MB_FIELD(arch, zs_target, kSurfaceStride), zs.surface_stride);
    }
  }
  if (zs.stencil && zs.separate_stencil) {
    ok &= desc::pack(e, MB_FIELD(arch, s_target, kCleanTileWriteEnable), plan.s_clean_tile ? 1 : 0);
    ok &= desc::pack(e, MB_FIELD(arch, s_target, kWriteFormat), desc::common::s_format::kS8);
    ok &= desc::pack(e, MB_FIELD(arch, s_target, kBlockFormat), block_format(arch, zs.stencil_layout, false));
    ok &= desc::pack(e, MB_FIELD(arch, s_target, kMSAA), writeback_msaa(zs.samples, r.samples));
    ok &= desc::pack(e, MB_FIELD(arch, s_target, kBase), zs.stencil_base);
    ok &= desc::pack(e, MB_FIELD(arch, s_target, kRowStride), zs.stencil_row_stride);
    ok &= desc::pack(e, MB_FIELD(arch, s_target, kSurfaceStride), zs.stencil_surface_stride);
  }
  return ok;
}

[[nodiscard]] bool write_clear(ByteView rt, const uint32_t words[4]) {
  namespace rc = desc::common::rt_clear;
  const ByteView c = rt.subview(desc::v7::rgb_render_target::kClearByte, rc::kSize);
  bool ok = desc::pack(c, rc::kColor0, words[0]);
  ok &= desc::pack(c, rc::kColor1, words[1]);
  ok &= desc::pack(c, rc::kColor2, words[2]);
  ok &= desc::pack(c, rc::kColor3, words[3]);
  return ok;
}

[[nodiscard]] bool write_target(ByteView rt, uint32_t index, const FramebufferRequest& r, const FramebufferPlan& plan) {
  const uint32_t arch = r.arch;
  const ColorTarget& t = r.colors[index];
  static_assert(desc::v6::rgb_render_target::kInternalBufferOffset.bit == desc::v7::rgb_render_target::kInternalBufferOffset.bit);
  if (!t.format) {
    // An unused slot: RGBA8, dithered, nothing written back (v7: u-interleaved writeback block).
    bool ok = desc::pack(rt, MB_FIELD(arch, rgb_render_target, kInternalBufferOffset), plan.internal_offset[index]);
    ok &= desc::pack(rt, MB_FIELD(arch, rgb_render_target, kInternalFormat), desc::common::color_buffer_internal_format::kR8G8B8A8);
    ok &= desc::pack(rt, MB_FIELD(arch, rgb_render_target, kDitheringEnable), 1);
    ok &= desc::pack(rt, MB_FIELD(arch, rgb_render_target, kCleanTileWriteEnable), plan.clean_tile[index] ? 1 : 0);
    if (arch == 7) ok &= desc::pack(rt, desc::v7::rgb_render_target::kWritebackBlockFormat, desc::v7::block_format::kTiledUInterleaved);
    return ok;
  }
  const FormatInfo& f = *t.format;
  uint32_t swizzle = 0;
  if (!swizzle_bits(f.memory, &swizzle)) [[unlikely]] return false;
  const uint32_t msaa = writeback_msaa(t.samples, r.samples);
  if (t.layout == ImageLayout::Afbc) {
    bool ok = desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kInternalBufferOffset), plan.internal_offset[index]);
    ok &= desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kDitheredClear), t.dithered ? 1 : 0);
    ok &= desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kInternalFormat), f.internal_format);
    ok &= desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kWriteEnable), t.write ? 1 : 0);
    ok &= desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kWritebackFormat), f.writeback_format);
    ok &= desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kWritebackBlockFormat), block_format(arch, t.layout, t.afbc.tiled_headers));
    ok &= desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kWritebackMSAA), msaa);
    ok &= desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kSRGB), f.srgb ? 1 : 0);
    ok &= desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kDitheringEnable), t.dithered ? 1 : 0);
    ok &= desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kSwizzle), swizzle);
    ok &= desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kCleanTileWriteEnable), plan.clean_tile[index] ? 1 : 0);
    ok &= desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kHeader), t.afbc_header);
    ok &= desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kRowStride), t.afbc_row_superblocks);
    ok &= desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kSplitBlock), t.afbc.split ? 1 : 0);
    ok &= desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kWideBlock), t.afbc.wide ? 1 : 0);
    ok &= desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kYUVTransform), t.afbc.ytr ? 1 : 0);
    // v7: tiles sharing a superblock larger than the tile block are issued in reverse order so they do not race (v6 has no such guarantee).
    const bool larger = afbc_superblock_width(t.afbc) > plan.tile.width || afbc_superblock_height(t.afbc) > plan.tile.height;
    if (arch == 7 && larger) ok &= desc::pack(rt, desc::v7::afbc_rgb_render_target::kReverseIssueOrder, 1);
    ok &= desc::pack(rt, MB_FIELD(arch, afbc_rgb_render_target, kBody), t.afbc_body);
    ok &= write_clear(rt, t.clear_words);
    return ok;
  }
  bool ok = desc::pack(rt, MB_FIELD(arch, rgb_render_target, kInternalBufferOffset), plan.internal_offset[index]);
  ok &= desc::pack(rt, MB_FIELD(arch, rgb_render_target, kDitheredClear), t.dithered ? 1 : 0);
  ok &= desc::pack(rt, MB_FIELD(arch, rgb_render_target, kInternalFormat), f.internal_format);
  ok &= desc::pack(rt, MB_FIELD(arch, rgb_render_target, kWriteEnable), t.write ? 1 : 0);
  ok &= desc::pack(rt, MB_FIELD(arch, rgb_render_target, kWritebackFormat), f.writeback_format);
  ok &= desc::pack(rt, MB_FIELD(arch, rgb_render_target, kWritebackBlockFormat), block_format(arch, t.layout, false));
  ok &= desc::pack(rt, MB_FIELD(arch, rgb_render_target, kWritebackMSAA), msaa);
  ok &= desc::pack(rt, MB_FIELD(arch, rgb_render_target, kSRGB), f.srgb ? 1 : 0);
  ok &= desc::pack(rt, MB_FIELD(arch, rgb_render_target, kDitheringEnable), t.dithered ? 1 : 0);
  ok &= desc::pack(rt, MB_FIELD(arch, rgb_render_target, kSwizzle), swizzle);
  ok &= desc::pack(rt, MB_FIELD(arch, rgb_render_target, kCleanTileWriteEnable), plan.clean_tile[index] ? 1 : 0);
  namespace rb = desc::common::rt_buffer;
  const ByteView buffer = rt.subview(desc::v7::rgb_render_target::kWritebackBufferByte, rb::kSize);
  ok &= desc::pack(buffer, rb::kBase, t.base);
  ok &= desc::pack(buffer, rb::kRowStride, t.row_stride);
  ok &= desc::pack(buffer, rb::kSurfaceStride, t.surface_stride);
  ok &= write_clear(rt, t.clear_words);
  return ok;
}

#undef MB_FIELD

}  // namespace

FramebufferError write_framebuffer(ByteView out, uint64_t va, const FramebufferRequest& r, const FramebufferPlan& plan, uint64_t* tagged_pointer) {
  if (out.size() < plan.descriptor_bytes) [[unlikely]] return FramebufferError::ShortView;
  if (va == 0 || !aligned(va, kFramebufferAlignment) || r.color_count == 0 || r.color_count > kMaxRenderTargets ||
      plan.descriptor_bytes != kParametersBytes + (plan.zs_crc_extension ? kExtensionBytes : 0) + uint64_t{kTargetBytes} * r.color_count) [[unlikely]]
    return FramebufferError::BadArguments;
  const ByteView d = out.first(plan.descriptor_bytes);
  d.fill(0);
  bool ok = write_parameters(d.first(desc::common::framebuffer_parameters::kSize), plan.zs_crc_extension ? 1 : 0, r, plan);
  uint64_t at = kParametersBytes;
  if (plan.zs_crc_extension) {
    ok &= write_extension(d.subview(at, kExtensionBytes), r, plan);
    at += kExtensionBytes;
  }
  for (uint32_t i = 0; i < r.color_count && ok; ++i) {
    ok &= write_target(d.subview(at, kTargetBytes), i, r, plan);
    at += kTargetBytes;
  }
  uint8_t pointer_bytes[desc::common::framebuffer_pointer::kSize] = {};
  const ByteView pointer(pointer_bytes);
  namespace fp = desc::common::framebuffer_pointer;
  ok &= desc::pack(pointer, fp::kType, 1);
  ok &= desc::pack(pointer, fp::kZSCRCExtensionPresent, plan.zs_crc_extension ? 1 : 0);
  ok &= desc::pack(pointer, fp::kRenderTargetCount, r.color_count);
  ok &= desc::pack(pointer, fp::kPointer, va);
  uint64_t tagged = 0;
  ok &= desc::read_bits(ConstByteView(pointer), 0, 64, &tagged);
  if (!ok) [[unlikely]] {
    d.fill(0);
    return FramebufferError::TileBuffer;   // a value past its field (an offset or allocation the plan let through cannot be held)
  }
  *tagged_pointer = tagged;
  return FramebufferError::None;
}

bool write_fragment_job(ByteView job, const JobHeader& header, const FramebufferRequest& r, uint64_t tagged_pointer) {
  if (job.size() < desc::common::fragment_job::kSize || header.type != desc::common::job_type::kFragment) [[unlikely]] return false;
  if ((tagged_pointer & 1) == 0 || r.min_x > r.max_x || r.min_y > r.max_y) [[unlikely]] return false;
  const ByteView j = job.first(desc::common::fragment_job::kSize);
  j.fill(0);
  if (!write_job_header(j, header)) [[unlikely]] return false;
  const ByteView p = j.subview(desc::common::fragment_job::kPayload, fjp::kSize);
  bool ok = desc::pack(p, fjp::kBoundMinX, r.min_x >> kTileShift);
  ok &= desc::pack(p, fjp::kBoundMinY, r.min_y >> kTileShift);
  ok &= desc::pack(p, fjp::kBoundMaxX, r.max_x >> kTileShift);
  ok &= desc::pack(p, fjp::kBoundMaxY, r.max_y >> kTileShift);
  ok &= desc::pack(p, fjp::kFramebuffer, tagged_pointer);
  if (!ok) [[unlikely]] j.fill(0);
  return ok;
}

}  // namespace hardware::mali_bifrost

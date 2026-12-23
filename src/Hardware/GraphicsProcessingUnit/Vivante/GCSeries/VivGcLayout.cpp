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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcLayout.hpp"

namespace hardware::viv_gc {

namespace {

constexpr uint64_t kFourGiB = uint64_t{1} << 32;
constexpr uint32_t kMaxDimension = 1u << (kMaxLevels - 1);   // 16384
constexpr uint32_t kTsShift = 48, kCompressionShift = 52;
constexpr uint64_t kFieldMask = 0xF;
constexpr uint64_t kTilingMask = 0xFF;                       // bits 7:0 carry the tiling value; 47:8 must be 0

// Rounds up to a multiple of `align` (any non-zero value). Inputs are bounded by the caller (no wrap).
constexpr uint64_t round_up(uint64_t value, uint64_t align) { return (value + align - 1) / align * align; }

constexpr bool good_bpp(uint32_t bpp) { return bpp != 0 && bpp <= 16 && (bpp & (bpp - 1)) == 0; }

// True on cores whose colour and depth are spread across two pipes (section 11 "Modifiers": the split-pipe cores).
constexpr bool split_pipes(const LayoutCaps& caps) { return caps.pixel_pipes > 1 && !caps.single_buffer; }

// The modifier value of each tiling (vendor 0x06): TILED 1, SUPER_TILED 2, SPLIT_TILED 3, SPLIT_SUPER_TILED 4.
constexpr uint64_t tiling_value(Tiling t) {
  return t == Tiling::Tiled ? 1 : t == Tiling::SuperTiled ? 2 : t == Tiling::SplitTiled ? 3 : t == Tiling::SplitSuperTiled ? 4 : 0;
}

}  // namespace

const char* tiling_name(Tiling tiling) {
  switch (tiling) {
    case Tiling::Linear: return "linear";
    case Tiling::Tiled: return "tiled";
    case Tiling::SuperTiled: return "super-tiled";
    case Tiling::SplitTiled: return "split tiled";
    case Tiling::SplitSuperTiled: return "split super-tiled";
  }
  return "unknown";
}

const char* layout_status_name(LayoutStatus status) {
  switch (status) {
    case LayoutStatus::Done: return "done";
    case LayoutStatus::BadSize: return "bad size";
    case LayoutStatus::BadFormat: return "bad bytes per pixel";
    case LayoutStatus::BadSamples: return "bad sample count";
    case LayoutStatus::BadLevels: return "bad level count";
    case LayoutStatus::BadTiling: return "tiling not available on this core";
    case LayoutStatus::TooLarge: return "image of 4 GiB or more";
  }
  return "unknown";
}

LayoutCaps layout_caps(const VivGcIdentity& identity) {
  LayoutCaps caps;
  const VivGc3dView& view = identity.view;
  if (view.vendor_entry != nullptr) {
    // A core in the vendor database: the same facts the 3D view (and so the PE, the RS, the BLT and the sampler) works from, which can
    // differ from the feature registers (the database's pixel pipe count of a GC2000 is 2 where HI_CHIP_SPECS reports 1).
    caps.blt = view.has(MesaFeature::BltEngine);
    caps.texture_halign = view.has(MesaFeature::TextureHalign);
    caps.super_tiled = view.has(MesaFeature::SuperTiled);
    caps.supertiled_texture = view.has(MesaFeature::SupertiledTexture);
    caps.single_buffer = view.has(MesaFeature::SingleBuffer);
    caps.fast_clear = view.has(MesaFeature::FastClear) && !identity.fast_clear_disabled_by_window;
    caps.pixel_pipes = view.pixel_pipes == 0 ? 1 : view.pixel_pipes;
    return caps;
  }
  caps.blt = identity.has_blt_engine();
  caps.texture_halign = identity.has(kMinor1_TextureHalign);
  caps.super_tiled = identity.has(kMinor0_SuperTiled);
  caps.supertiled_texture = identity.has(kMinor2_SupertiledTexture);
  caps.single_buffer = identity.has(kMinor4_SingleBuffer);
  caps.fast_clear = identity.has(kFeatures_FastClear) && !identity.fast_clear_disabled_by_window;
  caps.pixel_pipes = identity.pixel_pipes == 0 ? 1 : identity.pixel_pipes;
  return caps;
}

Padding layout_padding(Tiling tiling, const LayoutCaps& caps, bool sampler_only, uint32_t msaa_x, uint32_t msaa_y) {
  const bool rs = rs_align(caps, sampler_only);
  const uint32_t pipes = caps.pixel_pipes == 0 ? 1 : caps.pixel_pipes;
  switch (tiling) {
    case Tiling::Linear: return Padding{rs ? 16u : 4u, caps.blt ? 1u : 4u};
    case Tiling::Tiled: return Padding{rs ? 16u * msaa_x : 4u, 4u * msaa_y};
    case Tiling::SuperTiled: return Padding{kSuperTileSize, kSuperTileSize};
    case Tiling::SplitTiled: return Padding{16u * msaa_x, 4u * msaa_y * pipes};
    case Tiling::SplitSuperTiled: return Padding{kSuperTileSize, kSuperTileSize * pipes};
  }
  return Padding{};
}

Halign halign_code(Tiling tiling, const Padding& padding) {
  switch (tiling) {
    case Tiling::SuperTiled: return Halign::SuperTiled;
    case Tiling::SplitTiled: return Halign::SplitTiled;
    case Tiling::SplitSuperTiled: return Halign::SplitSuperTiled;
    case Tiling::Linear:
    case Tiling::Tiled: return padding.x % 16 == 0 ? Halign::Sixteen : Halign::Four;
  }
  return Halign::Four;
}

uint64_t linear_offset(uint32_t x, uint32_t y, uint32_t bpp, uint32_t stride) { return uint64_t{y} * stride + uint64_t{x} * bpp; }

uint64_t tiled_offset(uint32_t x, uint32_t y, uint32_t bpp, uint32_t stride) {
  const uint64_t tile_row = uint64_t{y / kTileSize} * kTileSize * stride;   // a row of tiles is 4 pixel rows
  const uint64_t tile = uint64_t{x / kTileSize} * kTilePixels * bpp;
  const uint32_t pixel = (y % kTileSize) * kTileSize + x % kTileSize;
  return tile_row + tile + uint64_t{pixel} * bpp;
}

uint64_t super_tiled_offset(uint32_t x, uint32_t y, uint32_t bpp, uint32_t stride) {
  const uint64_t per_row = bpp == 0 ? 0 : stride / (uint64_t{bpp} * kSuperTileSize);
  const uint64_t n = uint64_t{y / kSuperTileSize} * per_row + x / kSuperTileSize;
  const uint32_t sx = x % kSuperTileSize, sy = y % kSuperTileSize;
  const uint32_t group = (sy / 16) * 8 + sx / 8;
  const uint32_t tile = ((sy % 16) / 4) * 2 + (sx % 8) / 4;
  const uint32_t pixel = (sy % 4) * 4 + sx % 4;
  return n * kSuperTilePixels * bpp + uint64_t{(group * 8 + tile) * 16 + pixel} * bpp;
}

SplitAddress split_offset(uint64_t unsplit_offset, uint32_t bpp) {
  const uint64_t tile_bytes = uint64_t{kTilePixels} * bpp;
  if (tile_bytes == 0) [[unlikely]] return SplitAddress{};
  const uint64_t tile = unsplit_offset / tile_bytes;
  return SplitAddress{static_cast<uint32_t>(tile & 1), (tile >> 1) * tile_bytes + unsplit_offset % tile_bytes};
}

SplitAddress texel_address(Tiling tiling, uint32_t x, uint32_t y, uint32_t bpp, uint32_t stride) {
  switch (tiling) {
    case Tiling::Linear: return SplitAddress{0, linear_offset(x, y, bpp, stride)};
    case Tiling::Tiled: return SplitAddress{0, tiled_offset(x, y, bpp, stride)};
    case Tiling::SuperTiled: return SplitAddress{0, super_tiled_offset(x, y, bpp, stride)};
    case Tiling::SplitTiled: return split_offset(tiled_offset(x, y, bpp, stride), bpp);
    case Tiling::SplitSuperTiled: return split_offset(super_tiled_offset(x, y, bpp, stride), bpp);
  }
  return SplitAddress{};
}

LayoutStatus compute_layout(const ImageRequest& r, const LayoutCaps& caps, ImageLayout* layout) {
  if (r.width == 0 || r.height == 0 || r.layers == 0 || r.width > kMaxDimension || r.height > kMaxDimension || (r.is_3d && r.layers > kMaxDimension)) [[unlikely]]
    return LayoutStatus::BadSize;
  if (!good_bpp(r.bpp) || (r.emulate_128bit && r.bpp != 16)) [[unlikely]] return LayoutStatus::BadFormat;
  if ((r.samples != 1 && r.samples != 2 && r.samples != 4) || (r.samples > 1 && (r.levels != 1 || r.is_3d))) [[unlikely]]
    return LayoutStatus::BadSamples;
  uint32_t largest = r.width > r.height ? r.width : r.height;
  if (r.is_3d && r.layers > largest) largest = r.layers;
  const uint32_t chain = 32 - static_cast<uint32_t>(__builtin_clz(largest));   // floor(log2) + 1
  if (r.levels == 0 || r.levels > chain || r.levels > kMaxLevels) [[unlikely]] return LayoutStatus::BadLevels;
  if (is_split(r.tiling) && caps.pixel_pipes != kSplitPipes) [[unlikely]] return LayoutStatus::BadTiling;

  const uint32_t msaa_x = r.samples > 1 ? 2u : 1u, msaa_y = r.samples > 2 ? 2u : 1u;
  const uint32_t bpp = r.emulate_128bit ? 8u : r.bpp;
  const uint32_t planes = r.emulate_128bit ? 2u : 1u;
  ImageLayout out;
  out.tiling = r.tiling;
  out.padding = layout_padding(r.tiling, caps, r.sampler_only, msaa_x, msaa_y);
  out.halign = halign_code(r.tiling, out.padding);
  out.bpp = bpp;
  out.level_count = r.levels;
  uint64_t offset = 0;
  for (uint32_t l = 0; l < r.levels; ++l) {
    LevelLayout& level = out.levels[l];
    const uint32_t w = r.width >> l, h = r.height >> l;
    level.width = (w == 0 ? 1u : w) * msaa_x;
    level.height = (h == 0 ? 1u : h) * msaa_y;
    const uint32_t d = r.is_3d ? r.layers >> l : r.layers;
    level.layers = d == 0 ? 1u : d;
    // All values are bounded: width and height <= 2 x 16384 padded to at most 128, bpp <= 16, layers <= 16384.
    const uint64_t padded_w = round_up(level.width, out.padding.x), padded_h = round_up(level.height, out.padding.y);
    level.padded_width = static_cast<uint32_t>(padded_w);
    level.padded_height = static_cast<uint32_t>(padded_h);
    level.stride = static_cast<uint32_t>(padded_w * bpp);
    level.rs_stride = r.tiling == Tiling::Linear ? level.stride : level.stride * kTileSize;
    level.layer_stride = uint64_t{level.stride} * padded_h;
    uint64_t plane = 0;
    if (__builtin_mul_overflow(level.layer_stride, uint64_t{level.layers}, &plane) || plane >= kFourGiB) [[unlikely]] return LayoutStatus::TooLarge;
    level.size = plane * planes;
    level.offset = round_up(offset, kLevelAlignment);
    level.second_plane = r.emulate_128bit ? level.offset + plane : 0;
    if (level.offset >= kFourGiB || level.size >= kFourGiB - level.offset) [[unlikely]] return LayoutStatus::TooLarge;
    offset = level.offset + level.size;
  }
  out.size = offset;
  *layout = out;
  return LayoutStatus::Done;
}

bool tileable(const ImageUse& use, const LayoutCaps& caps) {
  if (caps.blt) return use.blt_format;
  return use.rs_format && (use.bpp == 2 || use.bpp == 4);
}

Tiling choose_tiling(const ImageUse& use, const LayoutCaps& caps) {
  if (use.scanout || use.linear || use.compressed) return Tiling::Linear;
  if (use.depth_stencil) {
    if (caps.pixel_pipes == kSplitPipes && !caps.single_buffer) return caps.super_tiled ? Tiling::SplitSuperTiled : Tiling::SplitTiled;
    return caps.super_tiled ? Tiling::SuperTiled : Tiling::Tiled;
  }
  if (caps.super_tiled && caps.supertiled_texture && tileable(use, caps)) return Tiling::SuperTiled;
  return Tiling::Tiled;
}

uint64_t make_modifier(const ModifierInfo& info) {
  if (info.tiling == Tiling::Linear) {
    if (info.ts != modifier::TileStatus::None || info.compression != modifier::Compression::None) [[unlikely]] return modifier::kInvalid;
    return modifier::kLinear;
  }
  return (modifier::kVendorVivante << 56) | (uint64_t(info.compression) << kCompressionShift) | (uint64_t(info.ts) << kTsShift) |
         tiling_value(info.tiling);
}

Optional<ModifierInfo> decode_modifier(uint64_t value) {
  if (value == modifier::kLinear) return ModifierInfo{};
  if ((value >> 56) != modifier::kVendorVivante) return {};
  const uint64_t ts = (value >> kTsShift) & kFieldMask, compression = (value >> kCompressionShift) & kFieldMask, tiling = value & kTilingMask;
  const uint64_t known = (kFieldMask << kTsShift) | (kFieldMask << kCompressionShift) | kTilingMask | (uint64_t{0xFF} << 56);
  if ((value & ~known) != 0 || ts > 4 || compression > 1 || tiling == 0 || tiling > 4) return {};
  ModifierInfo info;
  static constexpr Tiling kTilings[5] = {Tiling::Linear, Tiling::Tiled, Tiling::SuperTiled, Tiling::SplitTiled, Tiling::SplitSuperTiled};
  info.tiling = kTilings[tiling];
  info.ts = static_cast<modifier::TileStatus>(ts);
  info.compression = static_cast<modifier::Compression>(compression);
  return info;
}

uint64_t choose_modifier(ArrayView<const uint64_t> candidates, const LayoutCaps& caps, const ModifierChoice& choice) {
  const bool split = split_pipes(caps);
  const bool two_pipes = caps.pixel_pipes >= kSplitPipes;
  // The tilings in preference order, each with whether this core and format may use it.
  const struct {
    Tiling tiling;
    bool allowed;
  } order[] = {
      {Tiling::SuperTiled, !split && choice.tileable && caps.super_tiled},
      {Tiling::Tiled, !split},
      {Tiling::SplitSuperTiled, two_pipes && caps.super_tiled},
      {Tiling::SplitTiled, two_pipes},
      {Tiling::Linear, true},
  };
  const bool ts_allowed = caps.fast_clear && choice.shared_ts;
  for (const auto& option : order) {
    if (!option.allowed) continue;
    uint64_t best = modifier::kInvalid;
    uint32_t best_rank = 0;
    for (const uint64_t candidate : candidates) {
      const Optional<ModifierInfo> info = decode_modifier(candidate);
      if (!info || info->tiling != option.tiling) continue;
      if (info->ts != modifier::TileStatus::None && !ts_allowed) continue;
      if (info->compression != modifier::Compression::None && (!ts_allowed || !choice.allow_compression)) continue;
      // Highest TS bits first, then the highest compression bits.
      const uint32_t rank = (uint32_t(info->ts) << 4 | uint32_t(info->compression)) + 1;
      if (rank > best_rank) best_rank = rank, best = candidate;
    }
    if (best_rank != 0) return best;
  }
  return modifier::kInvalid;
}

}  // namespace hardware::viv_gc

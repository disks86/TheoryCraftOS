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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Surface.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6StateTables.hpp"

namespace hardware::intel_gen6 {

using intel_mem::MemStatus;
namespace rss = state::render_surface_state;

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr uint32_t minify(uint32_t x, uint32_t level) { return (x >> level) > 1u ? (x >> level) : 1u; }

uint32_t surface_type(SurfaceDim dim) {
  constexpr uint32_t kTypes[4] = {rss::kSurfaceType_Surftype1d, rss::kSurfaceType_Surftype2d, rss::kSurfaceType_Surftype3d,
                                  rss::kSurfaceType_SurftypeCube};
  return kTypes[static_cast<uint32_t>(dim) & 3u];
}

// The view format: the layout's own, or another with the same bytes per element (a depth surface needs one explicitly).
bool view_format(const SurfaceLayout& l, uint16_t requested, uint16_t* out) {
  if (requested == 0xFFFF) {
    if (l.desc.usage != SurfaceUsage::Color) [[unlikely]] return false;
    *out = l.desc.format;
    return true;
  }
  const format::FormatInfo* info = format_info(requested);
  if (info == nullptr || info->bits_per_block != l.bytes_per_block * 8u || info->block_width != l.block_width ||
      info->block_height != l.block_height) [[unlikely]]
    return false;
  *out = requested;
  return true;
}

// Tiling, pitch, base address, alignment and sample count: the dwords every image surface shares.
bool common_fields(const SurfaceLayout& l, uint64_t address, Packet& p) {
  const TileMode t = l.desc.tiling;
  if (t == TileMode::W || t == TileMode::HiZ || l.desc.usage == SurfaceUsage::Stencil || l.desc.usage == SurfaceUsage::HiZ) [[unlikely]]
    return false;   // W-tiled stencil and HiZ cannot be bound to the sampler or as colour (11.11)
  const bool tiled = t == TileMode::X || t == TileMode::Y;
  if (address >= k4G || l.size > k4G - address || (tiled && (address & 0xFFFu) != 0)) [[unlikely]] return false;
  p.set(rss::kTiledSurface, tiled);
  p.set(rss::kTileWalk, t == TileMode::Y ? rss::kTileWalk_TilewalkYmajor : rss::kTileWalk_TilewalkXmajor);
  p.set(rss::kSurfacePitch, l.row_pitch - 1u);
  p.set_offset(rss::kSurfaceBaseAddress, address);
  p.set(rss::kSurfaceVerticalAlignment, l.vertical_alignment);
  p.set(rss::kNumberOfMultisamples, l.desc.samples == 4 ? rss::kNumberOfMultisamples_Multisamplecount4
                                                        : rss::kNumberOfMultisamples_Multisamplecount1);
  return true;
}

}  // namespace

// ---------------------------------------------------------------- surface states

MemStatus texture_surface(const TextureView& v, Packet* out) {
  if (v.layout == nullptr || out == nullptr) [[unlikely]] return MemStatus::BadArgument;
  const SurfaceLayout& l = *v.layout;
  uint16_t fmt = 0;
  const uint32_t levels = v.levels == 0 ? (v.base_level < l.levels ? l.levels - v.base_level : 0u) : v.levels;
  const uint32_t layers = v.layers == 0 ? (v.base_layer < l.desc.layers ? l.desc.layers - v.base_layer : 0u) : v.layers;
  const bool range_ok = levels >= 1 && v.base_level < l.levels && levels <= l.levels - v.base_level && layers >= 1 &&
                        v.base_layer < l.desc.layers && layers <= l.desc.layers - v.base_layer;
  if (!range_ok || !view_format(l, v.format, &fmt)) [[unlikely]] return MemStatus::BadArgument;
  const format::FormatInfo* info = format_info(fmt);
  if (info == nullptr || (info->caps & format::kSample) == 0) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::structure(kSurfaceStateDwords);
  if (!common_fields(l, v.address, p)) [[unlikely]] return MemStatus::BadArgument;
  p.set(rss::kSurfaceType, surface_type(l.desc.dim));
  p.set(rss::kSurfaceFormat, fmt);
  p.set(rss::kWidth, l.desc.width - 1u);
  p.set(rss::kHeight, l.desc.height - 1u);
  p.set(rss::kDepth, l.desc.dim == SurfaceDim::D3 ? l.desc.depth - 1u : layers - 1u);
  p.set(rss::kMipCountLod, v.base_level + levels - 1u - v.base_level);   // levels - 1 of the view
  p.set(rss::kSurfaceMinLod, v.base_level);
  p.set(rss::kMinimumArrayElement, v.base_layer);
  if (l.desc.dim == SurfaceDim::Cube) {
    p.set(rss::kCubeFaceEnablePositiveX, 1);
    p.set(rss::kCubeFaceEnableNegativeX, 1);
    p.set(rss::kCubeFaceEnablePositiveY, 1);
    p.set(rss::kCubeFaceEnableNegativeY, 1);
    p.set(rss::kCubeFaceEnablePositiveZ, 1);
    p.set(rss::kCubeFaceEnableNegativeZ, 1);
  }
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  *out = p;
  return MemStatus::Ok;
}

MemStatus render_target_surface(const RenderTargetView& v, Packet* out) {
  if (v.layout == nullptr || out == nullptr) [[unlikely]] return MemStatus::BadArgument;
  const SurfaceLayout& l = *v.layout;
  uint16_t fmt = 0;
  const uint32_t extent = l.desc.dim == SurfaceDim::D3 ? minify(l.desc.depth, v.level) : l.layers;
  const bool range_ok = v.level < l.levels && v.layers >= 1 && v.base_layer < extent && v.layers <= extent - v.base_layer;
  if (!range_ok || !view_format(l, v.format, &fmt)) [[unlikely]] return MemStatus::BadArgument;
  const format::FormatInfo* info = format_info(fmt);
  if (info == nullptr || (info->caps & format::kRenderTarget) == 0) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::structure(kSurfaceStateDwords);
  if (!common_fields(l, v.address, p)) [[unlikely]] return MemStatus::BadArgument;
  // A cube render target is bound as a 2D array of its faces.
  const SurfaceDim dim = l.desc.dim == SurfaceDim::Cube ? SurfaceDim::D2 : l.desc.dim;
  // Quirk (16): a multisampled render target whose height modulo 4 is 1 is programmed one row taller.
  const uint32_t height = l.desc.height + ((l.desc.samples > 1 && (l.desc.height & 3u) == 1u) ? 1u : 0u);
  p.set(rss::kSurfaceType, surface_type(dim));
  p.set(rss::kSurfaceFormat, fmt);
  p.set(rss::kWidth, l.desc.width - 1u);
  p.set(rss::kHeight, height - 1u);
  p.set(rss::kDepth, extent - 1u);
  p.set(rss::kMipCountLod, v.level);
  p.set(rss::kMinimumArrayElement, v.base_layer);
  p.set(rss::kRenderTargetViewExtent, v.layers - 1u);
  p.set(rss::kRenderCacheReadWriteMode, v.read_write ? rss::kRenderCacheReadWriteMode_ReadWrite : rss::kRenderCacheReadWriteMode_WriteOnly);
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  *out = p;
  return MemStatus::Ok;
}

MemStatus image_as_2d_surface(const SurfaceLayout& l, uint64_t address, uint32_t level, uint32_t layer, uint16_t format, Packet* out) {
  ImageAddress where;
  uint16_t fmt = 0;
  if (out == nullptr || l.desc.samples != 1 || !view_format(l, format, &fmt) || !image_address(l, level, layer, &where)) [[unlikely]]
    return MemStatus::BadArgument;
  // X offset in units of 4 elements (7 bits), Y offset in units of 2 rows (4 bits).
  const bool offsets_ok = (where.x_elements & 3u) == 0 && where.x_elements / 4u <= 127u && (where.y_rows & 1u) == 0 &&
                          where.y_rows / 2u <= 15u;
  if (!offsets_ok || where.offset > k4G || address > k4G - where.offset) [[unlikely]] return MemStatus::BadArgument;
  const format::FormatInfo* info = format_info(fmt);
  if (info == nullptr || (info->caps & format::kRenderTarget) == 0) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::structure(kSurfaceStateDwords);
  const TileMode t = l.desc.tiling;
  const bool tiled = t == TileMode::X || t == TileMode::Y;
  const uint64_t base = address + where.offset;
  if (t == TileMode::W || t == TileMode::HiZ || base >= k4G || (tiled && (base & 0xFFFu) != 0)) [[unlikely]] return MemStatus::BadArgument;
  p.set(rss::kSurfaceType, rss::kSurfaceType_Surftype2d);
  p.set(rss::kSurfaceFormat, fmt);
  p.set_offset(rss::kSurfaceBaseAddress, base);
  p.set(rss::kWidth, minify(l.desc.width, level) - 1u);
  p.set(rss::kHeight, minify(l.desc.dim == SurfaceDim::D1 ? 1u : l.desc.height, level) - 1u);
  p.set(rss::kTiledSurface, tiled);
  p.set(rss::kTileWalk, t == TileMode::Y ? rss::kTileWalk_TilewalkYmajor : rss::kTileWalk_TilewalkXmajor);
  p.set(rss::kSurfacePitch, l.row_pitch - 1u);
  p.set(rss::kSurfaceVerticalAlignment, l.vertical_alignment);
  p.set(rss::kXOffset, where.x_elements / 4u);
  p.set(rss::kYOffset, where.y_rows / 2u);
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  *out = p;
  return MemStatus::Ok;
}

MemStatus buffer_surface(const BufferView& v, Packet* out) {
  const format::FormatInfo* info = format_info(v.format);
  const bool ok = out != nullptr && info != nullptr && v.entries >= 1 && v.entries <= (1u << 27) && v.pitch >= 1 && v.pitch <= 2048 &&
                  (v.address & 3u) == 0 && v.address < k4G;
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t n = v.entries - 1u;
  Packet p = Packet::structure(kSurfaceStateDwords);
  p.set(rss::kSurfaceType, rss::kSurfaceType_SurftypeBuffer);
  p.set(rss::kSurfaceFormat, v.format);
  p.set(rss::kSurfaceBaseAddress, v.address);   // a buffer's base is byte-addressed: the whole dword is the address
  p.set(rss::kWidth, n & 0x7Fu);
  p.set(rss::kHeight, (n >> 7) & 0x1FFFu);
  p.set(rss::kDepth, (n >> 20) & 0x7Fu);
  p.set(rss::kSurfacePitch, v.pitch - 1u);
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  *out = p;
  return MemStatus::Ok;
}

MemStatus null_surface(uint32_t width, uint32_t height, Packet* out) {
  if (out == nullptr || width < 1 || width > PipelineLimits::kMax2dSize || height < 1 || height > PipelineLimits::kMax2dSize) [[unlikely]]
    return MemStatus::BadArgument;
  Packet p = Packet::structure(kSurfaceStateDwords);
  p.set(rss::kSurfaceType, rss::kSurfaceType_SurftypeNull);
  p.set(rss::kSurfaceFormat, kNullSurfaceFormat);
  p.set(rss::kTiledSurface, 1);
  p.set(rss::kTileWalk, rss::kTileWalk_TilewalkYmajor);
  p.set(rss::kWidth, width - 1u);
  p.set(rss::kHeight, height - 1u);
  *out = p;
  return MemStatus::Ok;
}

MemStatus write_surface(StateBuffer& state, const Packet& surface, uint32_t* offset) {
  if (offset == nullptr || !surface.ok() || surface.size() != kSurfaceStateDwords) [[unlikely]] return MemStatus::BadArgument;
  Optional<uint32_t> at = state.write(surface, align::kSurfaceState);
  if (!at) [[unlikely]] return MemStatus::NoSpace;
  *offset = *at;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- binding tables

MemStatus write_binding_table(StateBuffer& state, ArrayView<const uint32_t> surfaces, uint32_t* offset) {
  if (offset == nullptr || surfaces.empty() || surfaces.size() > kMaxBindingTableEntries) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t s : surfaces)
    if ((s & (align::kSurfaceState - 1u)) != 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t n = static_cast<uint32_t>(surfaces.size());
  Optional<uint32_t> at = state.allocate(n, align::kBindingTable);
  if (!at) [[unlikely]] return MemStatus::NoSpace;
  ArrayView<uint32_t> table = state.at(*at, n);
  uint32_t i = 0;
  for (uint32_t s : surfaces) table[i++] = state::binding_table_state::kSurfaceStatePointer.mask() & s;
  *offset = *at;
  return MemStatus::Ok;
}

bool ps_binding_layout(uint32_t render_targets, uint32_t textures, uint32_t constants, PsBindingLayout* out) {
  if (out == nullptr || render_targets > PipelineLimits::kRenderTargets || textures > kMaxBindingTableEntries ||
      constants > kMaxBindingTableEntries) [[unlikely]]
    return false;
  PsBindingLayout b;
  b.render_target_base = 0;
  b.render_targets = render_targets == 0 ? 1u : render_targets;
  b.texture_base = b.render_targets;
  b.textures = textures;
  b.constant_base = b.texture_base + textures;
  b.constants = constants;
  b.total = b.constant_base + constants;
  if (b.total > kMaxBindingTableEntries) [[unlikely]] return false;
  *out = b;
  return true;
}

// ---------------------------------------------------------------- samplers

namespace {

constexpr bool finite(float v) { return v == v && v - v == 0.0f; }
float clamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

}  // namespace

MemStatus border_color_state(const BorderColor& color, Packet* out) {
  namespace b = state::sampler_border_color_state;
  if (out == nullptr) [[unlikely]] return MemStatus::BadArgument;
  for (float v : color.rgba)
    if (!finite(v)) [[unlikely]] return MemStatus::BadArgument;
  const float r = color.rgba[0], g = color.rgba[1], bl = color.rgba[2], a = color.rgba[3];
  float c[4] = {r, g, bl, a};
  switch (color.swizzle) {
    case BorderSwizzle::Rgba: break;
    case BorderSwizzle::Rgb: c[3] = 1.0f; break;
    case BorderSwizzle::Alpha: c[0] = c[1] = c[2] = 0.0f; break;
    case BorderSwizzle::Luminance: c[1] = c[2] = r; c[3] = 1.0f; break;
    case BorderSwizzle::LuminanceAlpha: c[1] = c[2] = r; break;
    case BorderSwizzle::Intensity:
    case BorderSwizzle::Depth: c[1] = c[2] = c[3] = r; break;
  }
  const cmd::Field unorm8[4] = {b::kBorderColorUnormRed, b::kBorderColorUnormGreen, b::kBorderColorUnormBlue, b::kBorderColorUnormAlpha};
  const cmd::Field floats[4] = {b::kBorderColorFloatRed, b::kBorderColorFloatGreen, b::kBorderColorFloatBlue, b::kBorderColorFloatAlpha};
  const cmd::Field halves[4] = {b::kBorderColorFloat16Red, b::kBorderColorFloat16Green, b::kBorderColorFloat16Blue,
                                b::kBorderColorFloat16Alpha};
  const cmd::Field unorm16[4] = {b::kBorderColorUnorm16Red, b::kBorderColorUnorm16Green, b::kBorderColorUnorm16Blue,
                                 b::kBorderColorUnorm16Alpha};
  const cmd::Field snorm16[4] = {b::kBorderColorSnorm16Red, b::kBorderColorSnorm16Green, b::kBorderColorSnorm16Blue,
                                 b::kBorderColorSnorm16Alpha};
  const cmd::Field snorm8[4] = {b::kBorderColorSnorm8Red, b::kBorderColorSnorm8Green, b::kBorderColorSnorm8Blue, b::kBorderColorSnorm8Alpha};
  Packet p = Packet::structure(b::kDwords);
  for (uint32_t i = 0; i < 4; ++i) {
    const float v = c[i];
    const int32_t s16 = round_clamped(clamp(v, -1.0f, 1.0f) * 32767.0f, -32767.0f, 32767.0f);
    p.set(unorm8[i], static_cast<uint32_t>(round_clamped(clamp(v, 0.0f, 1.0f) * 255.0f, 0.0f, 255.0f)));
    p.set_float(floats[i], v);
    p.set(halves[i], half_bits(v));
    p.set(unorm16[i], static_cast<uint32_t>(round_clamped(clamp(v, 0.0f, 1.0f) * 65535.0f, 0.0f, 65535.0f)));
    p.set_signed(snorm16[i], s16);
    p.set_signed(snorm8[i], s16 >> 8);   // the snorm16 value shifted right by 8 (arithmetic)
  }
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  *out = p;
  return MemStatus::Ok;
}

MemStatus sampler_state(const SamplerDesc& d, uint32_t border_offset, Packet* out) {
  namespace s = state::sampler_state;
  namespace tcm = state::texture_coordinate_mode;
  const bool wraps_ok = d.wrap_s <= tcm::kMirrorOnce && d.wrap_t <= tcm::kMirrorOnce && d.wrap_r <= tcm::kMirrorOnce &&
                        d.wrap_s != tcm::kCube && d.wrap_t != tcm::kCube && d.wrap_r != tcm::kCube;
  const bool ok = out != nullptr && wraps_ok && d.max_anisotropy >= 1 && d.max_anisotropy <= PipelineLimits::kMaxAnisotropy &&
                  d.compare_function <= 7 && d.base_level < PipelineLimits::kMipLevels && finite(d.lod_bias) && finite(d.min_lod) &&
                  finite(d.max_lod) && (border_offset & 31u) == 0;
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  const bool aniso = d.max_anisotropy >= PipelineLimits::kMinAnisotropy;
  auto filter = [aniso](TexelFilter f) {
    return f == TexelFilter::Nearest ? s::kMagModeFilter_Nearest : (aniso ? s::kMagModeFilter_Anisotropic : s::kMagModeFilter_Linear);
  };
  const uint32_t min = filter(d.min), mag = filter(d.mag);
  constexpr uint32_t kMip[3] = {s::kMipModeFilter_None, s::kMipModeFilter_Nearest, s::kMipModeFilter_Linear};
  uint32_t ws = d.wrap_s, wt = d.wrap_t, wr = d.wrap_r;
  if (d.target == SamplerTarget::Cube) ws = wt = wr = d.seamless_cube ? tcm::kCube : tcm::kClamp;
  if (d.target == SamplerTarget::D1) wt = tcm::kWrap;
  const uint32_t ratio = aniso ? ((d.max_anisotropy - 2u) / 2u < 7u ? (d.max_anisotropy - 2u) / 2u : 7u) : 0u;
  const int32_t bias = round_clamped(clamp(d.lod_bias, -16.0f, 15.0f) * 64.0f, -1024.0f, 1023.0f);
  const uint32_t min_lod = static_cast<uint32_t>(round_clamped(clamp(d.min_lod, 0.0f, 13.0f) * 64.0f, 0.0f, 832.0f));
  const uint32_t max_lod = static_cast<uint32_t>(round_clamped(clamp(d.max_lod, 0.0f, 13.0f) * 64.0f, 0.0f, 832.0f));
  const bool min_round = d.min != TexelFilter::Nearest, mag_round = d.mag != TexelFilter::Nearest;
  Packet p = Packet::structure(s::kDwords);
  p.set(s::kMinModeFilter, min);
  p.set(s::kMagModeFilter, mag);
  p.set(s::kMipModeFilter, kMip[static_cast<uint32_t>(d.mip) % 3u]);
  p.set(s::kMaximumAnisotropy, ratio);
  p.set(s::kTcxAddressControlMode, ws);
  p.set(s::kTcyAddressControlMode, wt);
  p.set(s::kTczAddressControlMode, wr);
  p.set(s::kShadowFunction, d.compare ? d.compare_function : 0u);
  p.set_signed(s::kTextureLodBias, bias);
  p.set(s::kMinLod, min_lod);
  p.set(s::kMaxLod, max_lod);
  p.set(s::kBaseMipLevel, d.base_level * 2u);   // u4.1
  p.set(s::kLodPreclampEnable, s::kLodPreclampEnable_Ogl);
  p.set(s::kMinAndMagStateNotEqual, min != mag ? s::kMinAndMagStateNotEqual_MinMagNeq : s::kMinAndMagStateNotEqual_MinMagEq);
  p.set(s::kNonNormalizedCoordinateEnable, d.non_normalized);
  p.set(s::kUAddressMinFilterRoundingEnable, min_round);
  p.set(s::kVAddressMinFilterRoundingEnable, min_round);
  p.set(s::kRAddressMinFilterRoundingEnable, min_round);
  p.set(s::kUAddressMagFilterRoundingEnable, mag_round);
  p.set(s::kVAddressMagFilterRoundingEnable, mag_round);
  p.set(s::kRAddressMagFilterRoundingEnable, mag_round);
  p.set_offset(s::kBorderColorPointer, border_offset);
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  *out = p;
  return MemStatus::Ok;
}

MemStatus write_samplers(StateBuffer& state, ArrayView<const SamplerDesc> samplers, uint32_t* offset) {
  if (offset == nullptr || samplers.empty() || samplers.size() > kMaxSamplers) [[unlikely]] return MemStatus::BadArgument;
  // Check every description before anything is allocated.
  for (const SamplerDesc& d : samplers) {
    Packet probe = Packet::structure(1);
    if (sampler_state(d, 0, &probe) != MemStatus::Ok || border_color_state(d.border, &probe) != MemStatus::Ok) [[unlikely]]
      return MemStatus::BadArgument;
  }
  const uint32_t n = static_cast<uint32_t>(samplers.size());
  const uint32_t mark = state.mark();
  uint32_t borders[kMaxSamplers] = {};
  uint32_t i = 0;
  for (const SamplerDesc& d : samplers) {
    Packet color = Packet::structure(1);
    Optional<uint32_t> at;
    if (border_color_state(d.border, &color) == MemStatus::Ok) at = state.write(color, align::kBorderColor);
    if (!at) [[unlikely]] {
      state.rollback(mark);
      return MemStatus::NoSpace;
    }
    borders[i++] = *at;
  }
  Optional<uint32_t> array = state.allocate(n * state::sampler_state::kDwords, align::kSampler);
  if (!array) [[unlikely]] {
    state.rollback(mark);
    return MemStatus::NoSpace;
  }
  i = 0;
  for (const SamplerDesc& d : samplers) {
    Packet sampler = Packet::structure(1);
    if (sampler_state(d, borders[i], &sampler) != MemStatus::Ok ||
        !sampler.copy_to(state.at(*array + i * 16u, state::sampler_state::kDwords))) [[unlikely]] {
      state.rollback(mark);
      return MemStatus::BadArgument;
    }
    ++i;
  }
  *offset = *array;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen6

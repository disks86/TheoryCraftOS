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

#include "AgxDescriptors.hpp"
#include "Emulation/SoftFloat.hpp"

namespace hardware::agx {

namespace {

namespace sf = emulation::softfloat;

constexpr uint8_t kTypeUnorm = 0, kTypeSnorm = 1, kTypeUint = 2, kTypeSint = 3, kTypeFloat = 4;

cs::Layout layout_of(AgxLayout layout) {
  return layout == AgxLayout::Linear ? cs::Layout::kLinear : layout == AgxLayout::Twiddled ? cs::Layout::kTwiddled : cs::Layout::kGpu;
}

bool multisampled(cs::TextureDimension dimension) {
  return dimension == cs::TextureDimension::k2DMultisampled || dimension == cs::TextureDimension::k2DArrayMultisampled;
}

// Whether a view dimension fits the image kind.
bool dimension_fits(AgxImageKind kind, cs::TextureDimension d, uint32_t samples) {
  using D = cs::TextureDimension;
  if (multisampled(d) != (samples > 1)) return false;
  switch (kind) {
    case AgxImageKind::D1: return d == D::k1D || d == D::k1DArray;
    case AgxImageKind::D2: return d == D::k2D || d == D::k2DArray || d == D::k2DMultisampled || d == D::k2DArrayMultisampled;
    case AgxImageKind::D3: return d == D::k3D;
    case AgxImageKind::Cube: return d == D::kCube || d == D::kCubeArray || d == D::k2D || d == D::k2DArray;
  }
  return false;
}

// The swizzle the descriptor gets: the API swizzle applied on top of the format's.
uint8_t compose(const AgxFormatInfo& format, uint8_t api) { return api < 4 ? format.swizzle[api] : api; }

struct Checked {
  uint32_t layers = 1;            // layers the view covers (3D: depth)
  uint64_t base = 0;              // address of the view's first layer
};

Status check_view(const AgxImageDesc& desc, const AgxImagePlan& plan, uint64_t address, const AgxView& view, Checked* out) {
  if (!view.format || view.format->channels != desc.channels || !cs::is_defined(view.dimension) || view.level_count == 0 ||
      view.first_level >= desc.levels || view.level_count > desc.levels - view.first_level || view.layer_count == 0 ||
      !dimension_fits(desc.kind, view.dimension, desc.samples) || (address & 15) != 0 || address >= (1ull << 40)) [[unlikely]]
    return Status::Invalid;
  for (uint8_t s : view.swizzle)
    if (s > kAgxSwizzleZero) [[unlikely]] return Status::Invalid;
  const bool is_3d = desc.kind == AgxImageKind::D3;
  const uint32_t layers = is_3d ? desc.depth : desc.layers;
  if (is_3d ? (view.first_layer != 0 || view.layer_count != desc.depth)
            : (view.first_layer >= layers || view.layer_count > layers - view.first_layer)) [[unlikely]]
    return Status::Invalid;
  const bool cube = view.dimension == cs::TextureDimension::kCube || view.dimension == cs::TextureDimension::kCubeArray;
  if (cube && view.layer_count % 6 != 0) [[unlikely]] return Status::Invalid;
  if (view.sparse && plan.layout == AgxLayout::Linear) [[unlikely]] return Status::Invalid;
  out->layers = view.layer_count;
  out->base = view.sparse ? address : address + static_cast<uint64_t>(view.first_layer) * plan.layer_stride;
  return Status::Ok;
}

cs::SampleCount sample_code(uint32_t samples) { return samples == 4 ? cs::SampleCount::k4 : cs::SampleCount::k2; }

// The PBE's 2-bit swizzle of hardware channel `position`: which API component it stores (R when none, as for a padding channel).
cs::Channel pbe_swizzle(const AgxFormatInfo& format, uint32_t position) {
  for (uint32_t c = 0; c < 4; ++c)
    if (format.swizzle[c] == position) return static_cast<cs::Channel>(c);
  return cs::Channel::kR;
}


}  // namespace

Status agx_texture_descriptor(const AgxImageDesc& desc, const AgxImagePlan& plan, uint64_t address, const AgxView& view, ByteView out) {
  Checked checked;
  const Status status = check_view(desc, plan, address, view, &checked);
  if (status != Status::Ok) [[unlikely]] return status;
  const AgxFormatInfo& format = *view.format;
  cs::Texture t;
  t.dimension = view.dimension;
  t.layout = layout_of(plan.layout);
  t.channels = static_cast<cs::Channels>(format.channels);
  t.type = static_cast<cs::TextureType>(format.type);
  t.swizzle_r = static_cast<cs::Channel>(compose(format, view.swizzle[0]));
  t.swizzle_g = static_cast<cs::Channel>(compose(format, view.swizzle[1]));
  t.swizzle_b = static_cast<cs::Channel>(compose(format, view.swizzle[2]));
  t.swizzle_a = static_cast<cs::Channel>(compose(format, view.swizzle[3]));
  t.width = desc.width;
  t.height = desc.height;
  t.first_level = view.first_level;
  t.last_level = view.first_level + view.level_count - 1;
  if (desc.samples > 1) t.samples = sample_code(desc.samples);
  t.address = checked.base;
  t.unk_mipmapped = plan.levels > 1;
  t.compressed = plan.compressed;
  t.mode = view.sparse ? cs::ImageMode::kSparse : cs::ImageMode::kNormal;
  t.srgb = format.srgb;
  t.srgb_2_channel = format.srgb_two_channel;
  if (plan.page_aligned_layers) t.page_aligned_layers.set(true);
  const bool cube = view.dimension == cs::TextureDimension::kCube || view.dimension == cs::TextureDimension::kCubeArray;
  if (plan.layout == AgxLayout::Linear) {
    // (stride - 16) >> 4 in the depth bits; it must stay below bit 126 (Page-aligned layers) and bit 127 (Extended), which it covers.
    if (((plan.linear_stride - 16) >> 4) >= (1u << 16)) [[unlikely]] return Status::Invalid;
    t.stride.set(plan.linear_stride - 16);
    if (checked.layers > 1) {
      t.extended.set(true);
      t.depth_linear.set(checked.layers);
      t.layer_stride_linear.set(plan.layer_stride - 128);
    }
  } else {
    t.depth.set(desc.kind == AgxImageKind::D3 ? desc.depth : cube ? checked.layers / 6 : checked.layers);
  }
  if (plan.compressed) {
    t.extended.set(true);
    t.acceleration_buffer.set(address + plan.metadata_offset + static_cast<uint64_t>(view.first_layer) * plan.metadata_layer_stride);
  }
  if (out.size() < kAgxDescriptorBytes || !cs::pack(t, out)) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_pbe_descriptor(const AgxImageDesc& desc, const AgxImagePlan& plan, uint64_t address, const AgxView& view, ByteView out) {
  Checked checked;
  const Status status = check_view(desc, plan, address, view, &checked);
  if (status != Status::Ok) [[unlikely]] return status;
  const AgxFormatInfo& format = *view.format;
  if (format.render_format == kAgxNoRenderFormat) [[unlikely]] return Status::Invalid;   // the PBE writes render formats only
  cs::PBE p;
  p.dimension = view.dimension;
  p.layout = layout_of(plan.layout);
  p.channels = static_cast<cs::Channels>(format.channels);
  p.type = static_cast<cs::TextureType>(format.type);
  p.swizzle_r = pbe_swizzle(format, 0);
  p.swizzle_g = pbe_swizzle(format, 1);
  p.swizzle_b = pbe_swizzle(format, 2);
  p.swizzle_a = pbe_swizzle(format, 3);
  p.width = desc.width;
  p.height = desc.height;
  if (desc.samples > 1) p.samples = sample_code(desc.samples);
  p.compressed = plan.compressed;
  p.mode = view.sparse ? cs::ImageMode::kSparse : cs::ImageMode::kNormal;
  p.buffer = checked.base;
  p.level = view.first_level;
  p.unk_mipmapped = plan.levels > 1;
  p.srgb = format.srgb;
  if (plan.layout == AgxLayout::Linear) {
    // Row stride - 4 over the levels and layers bits (one level); it must stay below bit 124 (Page-aligned layers).
    if (plan.linear_stride - 4 >= (1u << 20)) [[unlikely]] return Status::Invalid;
    p.stride.set(plan.linear_stride - 4);
    if (checked.layers > 1) {
      p.extended = true;
      p.depth_linear.set(checked.layers);
      p.layer_stride_linear.set(plan.layer_stride - 128);
    }
  } else {
    p.levels.set(plan.levels);
    p.layers.set(desc.kind == AgxImageKind::D3 ? desc.depth : checked.layers);
    p.page_aligned_layers.set(plan.page_aligned_layers);
  }
  if (plan.compressed) {
    p.extended = true;
    p.acceleration_buffer.set(address + plan.metadata_offset + static_cast<uint64_t>(view.first_layer) * plan.metadata_layer_stride);
  } else if (!p.extended && desc.samples > 1) {
    // Software words for the shader-side address calculation of multisampled images (11.4, fields marked "sw"). The level offset shares
    // bits 128..154 with the aligned width and is for single-sampled images only (Mesa writes one or the other).
    const AgxLevelPlan& level = plan.level[view.first_level];
    p.aligned_width_msaa_sw.set(static_cast<uint64_t>(level.tiles_per_row) * level.tile_width);
    p.sample_count_log2_sw.set(desc.samples == 4 ? 2 : 1);
    p.tile_width_sw.set(level.tile_width);
    p.tile_height_sw.set(level.tile_height);
    p.layer_stride_sw.set(plan.layer_stride);
  }
  if (out.size() < kAgxDescriptorBytes || !cs::pack(p, out)) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_buffer_texture(const AgxFormatInfo& format, uint64_t address, uint32_t elements, ByteView out) {
  const AgxChannelGeometry* geometry = agx_channel_geometry(format.channels);
  if (!geometry || geometry->compressed || elements == 0 || (address & 15) != 0 || address >= (1ull << 40)) [[unlikely]]
    return Status::Invalid;
  const uint32_t rows = elements / kAgxBufferTextureWidth + (elements % kAgxBufferTextureWidth != 0);
  cs::Texture t;
  t.dimension = cs::TextureDimension::k2D;
  t.layout = cs::Layout::kLinear;
  t.channels = static_cast<cs::Channels>(format.channels);
  t.type = static_cast<cs::TextureType>(format.type);
  t.swizzle_r = static_cast<cs::Channel>(format.swizzle[0]);
  t.swizzle_g = static_cast<cs::Channel>(format.swizzle[1]);
  t.swizzle_b = static_cast<cs::Channel>(format.swizzle[2]);
  t.swizzle_a = static_cast<cs::Channel>(format.swizzle[3]);
  t.width = kAgxBufferTextureWidth;
  t.height = rows;
  t.address = address;
  t.srgb = format.srgb;
  t.srgb_2_channel = format.srgb_two_channel;
  t.stride.set(static_cast<uint64_t>(kAgxBufferTextureWidth) * geometry->bytes - 16);
  t.buffer_size_sw.set(elements);   // software words: the hardware ignores them (extended clear)
  t.buffer_offset_sw.set(0);
  if (rows > kAgxImageMaxDimension || out.size() < kAgxDescriptorBytes || !cs::pack(t, out)) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_buffer_pbe(const AgxFormatInfo& format, uint64_t address, uint32_t elements, ByteView out) {
  const AgxChannelGeometry* geometry = agx_channel_geometry(format.channels);
  if (!geometry || geometry->compressed || format.render_format == kAgxNoRenderFormat || elements == 0 || (address & 15) != 0 ||
      address >= (1ull << 40)) [[unlikely]]
    return Status::Invalid;
  const uint32_t rows = elements / kAgxBufferTextureWidth + (elements % kAgxBufferTextureWidth != 0);
  cs::PBE p;
  p.dimension = cs::TextureDimension::k2D;
  p.layout = cs::Layout::kLinear;
  p.channels = static_cast<cs::Channels>(format.channels);
  p.type = static_cast<cs::TextureType>(format.type);
  p.swizzle_r = pbe_swizzle(format, 0);
  p.swizzle_g = pbe_swizzle(format, 1);
  p.swizzle_b = pbe_swizzle(format, 2);
  p.swizzle_a = pbe_swizzle(format, 3);
  p.width = kAgxBufferTextureWidth;
  p.height = rows;
  p.buffer = address;
  p.srgb = format.srgb;
  p.stride.set(static_cast<uint64_t>(kAgxBufferTextureWidth) * geometry->bytes - 4);
  if (rows > kAgxImageMaxDimension || out.size() < kAgxDescriptorBytes || !cs::pack(p, out)) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_null_texture(uint64_t zero_page, ByteView out) {
  if ((zero_page & 15) != 0 || zero_page >= (1ull << 40)) [[unlikely]] return Status::Invalid;
  cs::Texture t;
  t.dimension = cs::TextureDimension::k2D;
  t.layout = cs::Layout::kTwiddled;
  t.channels = cs::Channels::kR8;
  t.type = cs::TextureType::kUnorm;
  t.swizzle_r = t.swizzle_g = t.swizzle_b = t.swizzle_a = cs::Channel::k0;
  t.address = zero_page;
  t.depth.set(1);
  if (out.size() < kAgxDescriptorBytes || !cs::pack(t, out)) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_null_pbe(uint64_t scratch_page, ByteView out) {
  if ((scratch_page & 15) != 0 || scratch_page >= (1ull << 40)) [[unlikely]] return Status::Invalid;
  cs::PBE p;
  p.dimension = cs::TextureDimension::k2D;
  p.layout = cs::Layout::kTwiddled;
  p.channels = cs::Channels::kR8;
  p.type = cs::TextureType::kUnorm;
  p.buffer = scratch_page;
  p.levels.set(1);
  p.layers.set(1);
  if (out.size() < kAgxDescriptorBytes || !cs::pack(p, out)) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_sampler(const AgxSamplerDesc& desc, ByteView out) {
  if (!cs::is_defined(desc.magnify) || !cs::is_defined(desc.minify) || !cs::is_defined(desc.mip) || !cs::is_defined(desc.wrap_s) ||
      !cs::is_defined(desc.wrap_t) || !cs::is_defined(desc.wrap_r) || !cs::is_defined(desc.compare_func) || !cs::is_defined(desc.border) ||
      desc.min_lod > kAgxLodMaxRaw || desc.max_lod > kAgxLodMaxRaw || desc.max_anisotropy == 0 || desc.max_anisotropy > 16 ||
      (desc.max_anisotropy & (desc.max_anisotropy - 1)) != 0) [[unlikely]]
    return Status::Invalid;
  cs::Sampler s;
  s.minimum_lod = desc.min_lod;
  s.maximum_lod = desc.max_lod;
  s.maximum_anisotropy = desc.max_anisotropy;
  s.magnify = desc.magnify;
  s.minify = desc.minify;
  s.mip_filter = desc.mip;
  s.wrap_s = desc.wrap_s;
  s.wrap_t = desc.wrap_t;
  s.wrap_r = desc.wrap_r;
  s.pixel_coordinates = desc.pixel_coordinates;
  s.compare_func = desc.compare_func;
  s.compare_enable = desc.compare;
  s.border_colour = desc.border;
  s.seamful_cube_maps = desc.seamful_cube_maps;
  if (out.size() < kAgxSamplerBytes || !cs::pack(s, out)) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_txf_sampler(ByteView out) {
  AgxSamplerDesc desc;
  desc.min_lod = 0;
  desc.max_lod = kAgxLodMaxRaw;
  desc.magnify = desc.minify = cs::Filter::kNearest;
  desc.mip = cs::MipFilter::kNearest;
  desc.wrap_s = desc.wrap_t = desc.wrap_r = cs::Wrap::kClampToBorder;
  desc.border = cs::BorderColour::kTransparentBlack;
  return agx_sampler(desc, out);
}

Status agx_border(const AgxFormatInfo& format, const uint32_t rgba[4], ByteView out) {
  const AgxChannelGeometry* geometry = agx_channel_geometry(format.channels);
  if (!geometry || out.size() < kAgxBorderBytes || format.type > kTypeFloat) [[unlikely]] return Status::Invalid;
  if (geometry->border_bits[0] == 0) [[unlikely]] return Status::Invalid;   // ASTC, PVRTC, 4:2:2: no conversion rule (11.4)
  sf::Env env;
  for (uint32_t position = 0; position < 4; ++position) {
    uint32_t bits = geometry->border_bits[position];
    uint32_t word = 0;
    if (bits != 0) {
      // The API component this stored channel holds (red for a constant position).
      uint32_t component = 0;
      bool found = false;
      for (uint32_t c = 0; c < 4 && !found; ++c) {
        if (format.swizzle[c] == position) {
          component = c;
          found = true;
        }
      }
      const uint32_t value = rgba[component];
      const bool alpha = component == 3;
      if (format.srgb && !alpha && bits == 8 && format.type == kTypeUnorm) bits = 12;   // sRGB colour channels: 12-bit unorm
      const uint64_t mask = bits >= 32 ? 0xffffffffull : (1ull << bits) - 1;
      switch (format.type) {
        case kTypeUnorm: {
          const uint64_t scale = sf::from_int(sf::Format::F32, static_cast<int64_t>(mask), env);
          const uint64_t scaled = sf::mul(sf::Format::F32, value, scale, env);
          word = static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, scaled, sf::Rounding::NearestEven, bits, true, 0, env));
          break;
        }
        case kTypeSnorm: {
          const int64_t limit = static_cast<int64_t>((1ull << (bits - 1)) - 1);
          const uint64_t scale = sf::from_int(sf::Format::F32, limit, env);
          const uint64_t scaled = sf::mul(sf::Format::F32, value, scale, env);
          int64_t integer = static_cast<int64_t>(sf::to_integer_saturating(sf::Format::F32, scaled, sf::Rounding::NearestEven, 64, false, 0, env));
          integer = integer < -limit ? -limit : integer > limit ? limit : integer;   // snorm clamps to [-1, 1]
          word = static_cast<uint32_t>(static_cast<uint64_t>(integer) & mask);
          break;
        }
        case kTypeUint:
        case kTypeSint:
          word = static_cast<uint32_t>(value & mask);   // pure integers: truncated to the channel width
          break;
        case kTypeFloat:
          word = bits == 32 ? value : static_cast<uint32_t>(sf::convert(sf::Format::F32, sf::Format::F16, value, env));
          break;
      }
    }
    for (uint32_t i = 0; i < 4; ++i) out[position * 4 + i] = static_cast<uint8_t>(word >> (8 * i));
  }
  return Status::Ok;
}

}  // namespace hardware::agx

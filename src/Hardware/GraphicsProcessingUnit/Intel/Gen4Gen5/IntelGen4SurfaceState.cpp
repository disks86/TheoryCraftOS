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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4SurfaceState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Formats.hpp"

namespace hardware::intel_gen4 {

namespace {

uint8_t capability_level(GenIndex gen) { return static_cast<uint8_t>(gen_slot(gen) + 1u); }

const FormatRow* find_format(uint16_t code) {
  for (const FormatRow& row : kFormatTable)
    if (row.code == code) return &row;
  return nullptr;
}

bool has(uint8_t first_generation, GenIndex gen) { return first_generation != 0 && first_generation <= capability_level(gen); }

template <uint32_t Max>
[[nodiscard]] MemStatus finish(const Packer& p, const uint32_t (&d)[Max], uint32_t dwords, ArrayView<uint32_t> out) {
  if (!p.ok() || out.size() != dwords || dwords > Max) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t i = 0; i < dwords; ++i) out[i] = d[i];
  return MemStatus::Ok;
}

bool size_ok(uint32_t v) { return v - 1u < kMaxSurfaceSize; }

float clampf(float v, float lo, float hi) {
  if (!(v >= lo)) return lo;   // NaN goes to the low end
  return v > hi ? hi : v;
}

uint32_t unorm(float v, uint32_t max) { return static_cast<uint32_t>(clampf(v, 0.0f, 1.0f) * static_cast<float>(max) + 0.5f); }

int32_t snorm(float v, int32_t max) {
  const float s = clampf(v, -1.0f, 1.0f) * static_cast<float>(max);
  return s >= 0.0f ? static_cast<int32_t>(s + 0.5f) : -static_cast<int32_t>(-s + 0.5f);
}

}  // namespace

uint32_t surface_state_dwords(GenIndex gen) { return state::RenderSurfaceState::kDwords[gen_slot(gen)]; }
uint32_t depth_buffer_dwords(GenIndex gen) { return cmd::StateDepthBuffer3d::kDwords[gen_slot(gen)]; }

MemStatus build_surface_state(GenIndex gen, const RenderSurfaceDesc& d, ArrayView<uint32_t> out) {
  const FormatRow* row = find_format(d.format);
  if (row == nullptr) [[unlikely]] return MemStatus::Unsupported;
  const bool rt = d.role == SurfaceRole::RenderTarget;
  if (rt ? !has(row->render_target, gen) : !has(row->sample, gen)) [[unlikely]] return MemStatus::Unsupported;
  if (rt && d.blend && !has(row->blend, gen)) [[unlikely]] return MemStatus::Unsupported;
  if (!rt && (d.blend || d.write_disables != 0)) [[unlikely]] return MemStatus::BadArgument;
  if (d.type != SurfaceType::Type1D && d.type != SurfaceType::Type2D && d.type != SurfaceType::Type3D && d.type != SurfaceType::Cube)
      [[unlikely]]
    return MemStatus::BadArgument;
  if (!size_ok(d.width) || !size_ok(d.height) || d.depth == 0 || d.pitch == 0) [[unlikely]] return MemStatus::BadArgument;
  if (d.type == SurfaceType::Type1D && d.height != 1) [[unlikely]] return MemStatus::BadArgument;
  uint32_t depth_field = d.depth - 1u;
  if (d.type == SurfaceType::Cube) {
    if (d.depth % 6u != 0 || d.width != d.height) [[unlikely]] return MemStatus::BadArgument;
    depth_field = d.depth / 6u - 1u;
  }
  if (d.tiling != Tiling::Linear && (d.address & 0xFFFu) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (gen == GenIndex::Gen4 && (d.x_offset != 0 || d.y_offset != 0)) [[unlikely]] return MemStatus::Unsupported;
  if ((d.x_offset & 3u) != 0 || (d.y_offset & 1u) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (rt ? (d.layer_count == 0 || d.first_layer + uint64_t{d.layer_count} > d.depth || d.level >= 14)
         : (d.levels == 0 || d.levels > 14 || d.base_level >= d.levels)) [[unlikely]]
    return MemStatus::BadArgument;

  namespace f = state::RenderSurfaceState;
  uint32_t dw[6] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  p.set(f::kSurfaceType, static_cast<uint32_t>(d.type))
      .set(f::kSurfaceFormat, d.format)
      .set(f::kDataReturnFormat, 0)   // float32
      .set(f::kMipMapLayoutMode, 0)   // below
      .address(f::kSurfaceBaseAddress, d.address)
      .set(f::kWidth, d.width - 1u)
      .set(f::kHeight, d.height - 1u)
      .set(f::kDepth, depth_field)
      .set(f::kSurfacePitch, d.pitch - 1u)
      .set(f::kTiledSurface, d.tiling != Tiling::Linear ? 1u : 0u)
      .set(f::kTileWalk, d.tiling == Tiling::Y ? 1u : 0u);
  if (rt) {
    p.set(f::kMipCountLod, d.level)
        .set(f::kMinimumArrayElement, d.first_layer)
        .set(f::kRenderTargetViewExtent, d.layer_count - 1u)
        .flag(f::kColorBlendEnable, d.blend)
        .set(f::kColorBufferComponentWriteDisables, d.write_disables);
  } else {
    p.set(f::kMipCountLod, d.levels - 1u).set(f::kSurfaceMinLod, d.base_level);
  }
  if (d.type == SurfaceType::Cube) {
    p.flag(f::kCubeFaceEnablePositiveX, true)
        .flag(f::kCubeFaceEnableNegativeX, true)
        .flag(f::kCubeFaceEnablePositiveY, true)
        .flag(f::kCubeFaceEnableNegativeY, true)
        .flag(f::kCubeFaceEnablePositiveZ, true)
        .flag(f::kCubeFaceEnableNegativeZ, true);
  }
  p.set(f::kXOffset, d.x_offset / 4u).set(f::kYOffset, d.y_offset / 2u);   // absent (only 0) on the 965
  return finish(p, dw, surface_state_dwords(gen), out);
}

MemStatus build_null_surface(GenIndex gen, uint32_t width, uint32_t height, uint32_t layers, ArrayView<uint32_t> out) {
  if (!size_ok(width) || !size_ok(height) || layers == 0) [[unlikely]] return MemStatus::BadArgument;
  namespace f = state::RenderSurfaceState;
  uint32_t dw[6] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  p.set(f::kSurfaceType, static_cast<uint32_t>(SurfaceType::Null))
      .set(f::kSurfaceFormat, format::kR32Uint)
      .set(f::kTiledSurface, 1)
      .set(f::kWidth, width - 1u)
      .set(f::kHeight, height - 1u)
      .set(f::kDepth, layers - 1u);
  return finish(p, dw, surface_state_dwords(gen), out);
}

MemStatus build_buffer_surface(GenIndex gen, uint16_t format_code, uint32_t address, uint32_t elements, uint32_t element_bytes,
                               ArrayView<uint32_t> out) {
  const FormatRow* row = find_format(format_code);
  if (row == nullptr || !has(row->sample, gen)) [[unlikely]] return MemStatus::Unsupported;
  if (elements == 0 || elements > kMaxBufferElements || element_bytes == 0 || element_bytes > 2048) [[unlikely]]
    return MemStatus::BadArgument;
  if (uint64_t{address} + uint64_t{elements} * element_bytes > 0x100000000ull) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t n = elements - 1u;
  namespace f = state::RenderSurfaceState;
  uint32_t dw[6] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  p.set(f::kSurfaceType, static_cast<uint32_t>(SurfaceType::Buffer))
      .set(f::kSurfaceFormat, format_code)
      .address(f::kSurfaceBaseAddress, address)
      .set(f::kWidth, n & 0x7Fu)                 // bits 6:0 of the count
      .set(f::kHeight, (n >> 7) & 0x1FFFu)       // bits 19:7
      .set(f::kDepth, (n >> 20) & 0x7Fu)         // bits 26:20
      .set(f::kSurfacePitch, element_bytes - 1u);
  return finish(p, dw, surface_state_dwords(gen), out);
}

MemStatus image_view(GenIndex gen, const SurfaceLayout& layout, Tiling tiling, uint32_t pitch, uint32_t base, uint32_t level,
                     uint32_t slice, uint32_t level0_width, uint32_t level0_height, ImageView* out) {
  *out = ImageView{};
  if (level >= layout.levels || level0_width == 0 || level0_height == 0) [[unlikely]] return MemStatus::BadArgument;
  uint32_t x = 0, y = 0;
  MemStatus st = slice_position(layout, level, slice, &x, &y);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  ImageView v;
  v.width = (level0_width >> level) == 0 ? 1u : level0_width >> level;
  v.height = (level0_height >> level) == 0 ? 1u : level0_height >> level;
  const TileShape tile = tile_shape(tiling);
  if (tile.width_bytes == 0) {
    uint64_t offset = 0;
    st = texel_offset(layout, tiling, pitch, x, y, &offset);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    if (uint64_t{base} + offset > 0xFFFFFFFFull) [[unlikely]] return MemStatus::BadArgument;
    v.address = base + static_cast<uint32_t>(offset);
    *out = v;
    return MemStatus::Ok;
  }
  if ((base & 0xFFFu) != 0 || layout.bytes_per_block == 0 || tile.width_bytes % layout.bytes_per_block != 0) [[unlikely]]
    return MemStatus::BadArgument;
  // The tile holding (x, y): its origin in texels, then the remaining offset inside it.
  const uint32_t texels_per_tile_row = tile.width_bytes / layout.bytes_per_block * layout.block_width;
  const uint32_t rows_per_tile = tile.rows * layout.block_height;
  const uint32_t ox = x - x % texels_per_tile_row, oy = y - y % rows_per_tile;
  uint64_t offset = 0;
  st = texel_offset(layout, tiling, pitch, ox, oy, &offset);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (uint64_t{base} + offset > 0xFFFFFFFFull) [[unlikely]] return MemStatus::BadArgument;
  v.address = base + static_cast<uint32_t>(offset);
  v.x_offset = x - ox;
  v.y_offset = y - oy;
  // 11.12: the 965 has no offset fields; G4X/ILK take X in 4-pixel units (7 bits) and Y in 2-row units (4 bits).
  if (gen == GenIndex::Gen4 && (v.x_offset != 0 || v.y_offset != 0)) return MemStatus::Unsupported;
  if ((v.x_offset & 3u) != 0 || (v.y_offset & 1u) != 0 || v.x_offset / 4u > 127u || v.y_offset / 2u > 15u) return MemStatus::Unsupported;
  *out = v;
  return MemStatus::Ok;
}

MemStatus build_binding_table(const StateBases& bases, ArrayView<const uint32_t> surface_states, ArrayView<uint32_t> out) {
  if (surface_states.empty() || surface_states.size() > kMaxBindingTableEntries || out.size() != surface_states.size()) [[unlikely]]
    return MemStatus::BadArgument;
  for (uint64_t i = 0; i < surface_states.size(); ++i) {
    uint32_t offset = 0;
    if (!surface_offset(bases, surface_states[i], &offset)) [[unlikely]] return MemStatus::BadArgument;
    out[i] = offset;
  }
  return MemStatus::Ok;
}

MemStatus pixel_binding_layout(uint32_t render_targets, uint32_t textures, uint32_t buffers, PixelBindingLayout* out) {
  if (render_targets > kMaxRenderTargets) [[unlikely]] return MemStatus::BadArgument;
  PixelBindingLayout l;
  l.render_targets = render_targets == 0 ? 1u : render_targets;   // a null surface in slot 0 without targets
  l.first_texture = l.render_targets;
  if (uint64_t{l.first_texture} + textures + buffers > kMaxBindingTableEntries) [[unlikely]] return MemStatus::BadArgument;
  l.first_buffer = l.first_texture + textures;
  l.entries = l.first_buffer + buffers;
  *out = l;
  return MemStatus::Ok;
}

// --- samplers

MemStatus fit_sampler_to_format(GenIndex gen, uint16_t format, SamplerDesc* d, bool* downgraded) {
  if (downgraded) *downgraded = false;
  const FormatRow* row = find_format(format);
  if (row == nullptr || !has(row->sample, gen)) [[unlikely]] return MemStatus::Unsupported;
  if (has(row->filter, gen)) return MemStatus::Ok;
  const bool filtering = d->min != TexFilter::Nearest || d->mag != TexFilter::Nearest || d->mip == MipFilter::Linear;
  if (!filtering) return MemStatus::Ok;
  d->min = TexFilter::Nearest;
  d->mag = TexFilter::Nearest;
  if (d->mip == MipFilter::Linear) d->mip = MipFilter::Nearest;
  if (downgraded) *downgraded = true;
  return MemStatus::Ok;
}

uint32_t prefilter_operation(uint32_t compare_function) {
  // The API returns 1 when "reference OP texel"; the sampler returns 0 when "texel OP' reference". OP' is OP with its operands swapped
  // and its result negated (11.11's "inverted sense"): LESS -> LEQUAL, LEQUAL -> LESS, GREATER -> GEQUAL, GEQUAL -> GREATER, EQUAL ->
  // NOTEQUAL, NOTEQUAL -> EQUAL, ALWAYS -> NEVER, NEVER -> ALWAYS.
  static constexpr uint8_t kTable[8] = {1, 0, 4, 6, 2, 7, 3, 5};
  return kTable[compare_function & 7u];
}

uint32_t anisotropy_code(float ratio) {
  if (!(ratio >= 2.0f)) return 0;
  const uint32_t r = ratio >= 16.0f ? 16u : static_cast<uint32_t>(ratio);
  const uint32_t code = (r - 2u) / 2u;
  return code > 7 ? 7u : code;
}

MemStatus build_sampler_state(GenIndex gen, const SamplerDesc& d, ArrayView<uint32_t> out) {
  if (d.shadow && d.shadow_function > 7) [[unlikely]] return MemStatus::BadArgument;
  if ((d.border_color & 31u) != 0) [[unlikely]] return MemStatus::BadArgument;
  TexFilter min = d.min;
  float min_lod = d.min_lod;
  // No mip filter with a minimum LOD above 0: LOD 0 and the mag filter for minification (11.13).
  if (d.mip == MipFilter::None && min_lod > 0.0f) {
    min_lod = 0.0f;
    min = d.mag;
  }
  const bool filtering = min != TexFilter::Nearest && d.mag != TexFilter::Nearest;
  auto mode = [&](TexWrap wrap) -> uint32_t {
    namespace tc = enums::TextureCoordinateMode;
    switch (wrap) {
      case TexWrap::Repeat: return tc::kWrap;
      case TexWrap::MirroredRepeat: return tc::kMirror;
      case TexWrap::ClampToEdge: return tc::kClamp;
      case TexWrap::ClampToBorder: return tc::kClampBorder;
      case TexWrap::MirrorOnce: return tc::kMirrorOnce;
      case TexWrap::LegacyClamp: return filtering ? tc::kClampBorder : tc::kClamp;   // border when filtering, edge with nearest
    }
    return tc::kWrap;
  };
  uint32_t s = mode(d.wrap_s), t = mode(d.wrap_t), r = mode(d.wrap_r);
  if (d.target == SurfaceType::Cube) {
    const uint32_t cube = d.seamless_cube ? enums::TextureCoordinateMode::kCube : enums::TextureCoordinateMode::kClamp;
    s = t = r = cube;
  }
  if (d.target == SurfaceType::Type1D) t = enums::TextureCoordinateMode::kWrap;   // 1D textures need T to wrap
  const float max_lod = clampf(d.max_lod, 0.0f, 13.0f);
  namespace f = state::SamplerState;
  uint32_t dw[4] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  p.set(f::kMinModeFilter, static_cast<uint32_t>(min))
      .set(f::kMagModeFilter, static_cast<uint32_t>(d.mag))
      .set(f::kMipModeFilter, static_cast<uint32_t>(d.mip))
      .set_signed(f::kTextureLodBias, to_sfixed(clampf(d.lod_bias, -16.0f, 15.0f), 6, -1024, 1023))
      .set(f::kMinLod, to_ufixed(clampf(min_lod, 0.0f, 13.0f), 6, 13u << 6))
      .set(f::kMaxLod, to_ufixed(max_lod, 6, 13u << 6))
      .flag(f::kLodPreclampEnable, true)
      .set(f::kShadowFunction, d.shadow ? prefilter_operation(d.shadow_function) : 0u)
      .set(f::kTcxAddressControlMode, s)
      .set(f::kTcyAddressControlMode, t)
      .set(f::kTczAddressControlMode, r)
      .address(f::kBorderColorPointer, d.border_color)
      .set(f::kMaximumAnisotropy, min == TexFilter::Anisotropic || d.mag == TexFilter::Anisotropic ? anisotropy_code(d.max_anisotropy) : 0u);
  const bool min_round = min != TexFilter::Nearest, mag_round = d.mag != TexFilter::Nearest;
  p.flag(f::kUAddressMinFilterRoundingEnable, min_round)
      .flag(f::kVAddressMinFilterRoundingEnable, min_round)
      .flag(f::kRAddressMinFilterRoundingEnable, min_round)
      .flag(f::kUAddressMagFilterRoundingEnable, mag_round)
      .flag(f::kVAddressMagFilterRoundingEnable, mag_round)
      .flag(f::kRAddressMagFilterRoundingEnable, mag_round);
  return finish(p, dw, state::SamplerState::kDwords[gen_slot(gen)], out);
}

MemStatus build_border_color(GenIndex gen, float r, float g, float b, float a, BorderKind kind, ArrayView<uint32_t> out) {
  if (out.size() != kBorderColorDwords) [[unlikely]] return MemStatus::BadArgument;
  if (kind == BorderKind::AlphaOnly) r = g = b = 0.0f;
  if (kind == BorderKind::LuminanceAlpha) g = b = r;
  out.fill(0);
  if (gen != GenIndex::Ironlake) {
    out[0] = float_bits(r);
    out[1] = float_bits(g);
    out[2] = float_bits(b);
    out[3] = float_bits(a);
    return MemStatus::Ok;
  }
  // Ironlake: every representation the sampler may read must be filled (11.13).
  namespace f = state::SamplerBorderColorState;
  uint32_t dw[kBorderColorDwords] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  const float c[4] = {r, g, b, a};
  int32_t s16[4];
  for (uint32_t i = 0; i < 4; ++i) s16[i] = snorm(c[i], 32767);
  p.set(f::kBorderColorUnormRed, unorm(r, 255))
      .set(f::kBorderColorUnormGreen, unorm(g, 255))
      .set(f::kBorderColorUnormBlue, unorm(b, 255))
      .set(f::kBorderColorUnormAlpha, unorm(a, 255))
      .raw(1, float_bits(r))
      .raw(2, float_bits(g))
      .raw(3, float_bits(b))
      .raw(4, float_bits(a))
      .set(f::kBorderColorFloat16Red, float_to_half(r))
      .set(f::kBorderColorFloat16Green, float_to_half(g))
      .set(f::kBorderColorFloat16Blue, float_to_half(b))
      .set(f::kBorderColorFloat16Alpha, float_to_half(a))
      .set(f::kBorderColorUnorm16Red, unorm(r, 65535))
      .set(f::kBorderColorUnorm16Green, unorm(g, 65535))
      .set(f::kBorderColorUnorm16Blue, unorm(b, 65535))
      .set(f::kBorderColorUnorm16Alpha, unorm(a, 65535))
      .set_signed(f::kBorderColorSnorm16Red, s16[0])
      .set_signed(f::kBorderColorSnorm16Green, s16[1])
      .set_signed(f::kBorderColorSnorm16Blue, s16[2])
      .set_signed(f::kBorderColorSnorm16Alpha, s16[3])
      // 8-bit SNORM: the 16-bit SNORM value shifted right by 8.
      .set_signed(f::kBorderColorSnorm8Red, s16[0] >> 8)
      .set_signed(f::kBorderColorSnorm8Green, s16[1] >> 8)
      .set_signed(f::kBorderColorSnorm8Blue, s16[2] >> 8)
      .set_signed(f::kBorderColorSnorm8Alpha, s16[3] >> 8);
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t i = 0; i < kBorderColorDwords; ++i) out[i] = dw[i];
  return MemStatus::Ok;
}

// --- depth

MemStatus emit_depth_buffer(GenIndex gen, const DepthBufferDesc& d, IntelMemCommandWriter& w) {
  namespace f = cmd::StateDepthBuffer3d;
  uint32_t dw[6] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  p.raw(0, f::kHeader[gen_slot(gen)]);
  if (!d.present) {
    p.set(f::kSurfaceType, static_cast<uint32_t>(SurfaceType::Null)).set(f::kSurfaceFormat, static_cast<uint32_t>(DepthFormat::D32Float));
    return emit_packed(p, dw, depth_buffer_dwords(gen), w);
  }
  const uint32_t fmt = static_cast<uint32_t>(d.format);
  if (fmt > 5 || fmt == 4) [[unlikely]] return MemStatus::BadArgument;
  if (d.type != SurfaceType::Type1D && d.type != SurfaceType::Type2D && d.type != SurfaceType::Type3D && d.type != SurfaceType::Cube)
      [[unlikely]]
    return MemStatus::BadArgument;
  if (d.tiling != Tiling::Y || check_tiling(SurfaceUse::Depth, d.tiling, d.pitch, 4) != MemStatus::Ok) [[unlikely]]
    return MemStatus::BadArgument;
  if (d.address == 0 || (d.address & 0xFFFu) != 0 || !size_ok(d.width) || !size_ok(d.height) || d.depth == 0 || d.level >= 14) [[unlikely]]
    return MemStatus::BadArgument;
  if (d.layer_count == 0 || d.first_layer + uint64_t{d.layer_count} > d.depth) [[unlikely]] return MemStatus::BadArgument;
  p.set(f::kSurfaceType, static_cast<uint32_t>(d.type))
      .set(f::kSurfaceFormat, fmt)
      .flag(f::kTiledSurface, true)
      .set(f::kTileWalk, 1)   // Y-major
      .set(f::kSurfacePitch, d.pitch - 1u)
      .address(f::kSurfaceBaseAddress, d.address)
      .set(f::kMipMapLayoutMode, 0)
      .set(f::kLod, d.level)
      .set(f::kWidth, d.width - 1u)
      .set(f::kHeight, d.height - 1u)
      .set(f::kDepth, d.depth - 1u)
      .set(f::kMinimumArrayElement, d.first_layer)
      .set(f::kRenderTargetViewExtent, d.layer_count - 1u);
  // Depth coordinate offsets (G4X/ILK), hierarchical depth and separate stencil (ILK) stay 0, as in the reference (11.14).
  return emit_packed(p, dw, depth_buffer_dwords(gen), w);
}

}  // namespace hardware::intel_gen4

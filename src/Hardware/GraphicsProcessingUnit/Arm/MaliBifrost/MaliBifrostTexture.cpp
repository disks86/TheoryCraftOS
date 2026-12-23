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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostTexture.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::mali_bifrost {

namespace {

namespace tx = desc::common::texture;
namespace sw = desc::common::surface_with_stride;
namespace sm = desc::common::sampler;
namespace dim = desc::common::texture_dimension;
namespace flag = desc::v7::afbc_surface_flag;   // (the v6 flags have the same values; TILED_HEADER and CHECK_PAYLOAD_RANGE are v7 only)

constexpr uint32_t kTexelOrdering[3] = {desc::common::texture_layout::kLinear, desc::common::texture_layout::kTiled, desc::common::texture_layout::kAFBC};
constexpr uint32_t kWrap[5] = {desc::common::wrap_mode::kRepeat, desc::common::wrap_mode::kClampToEdge, desc::common::wrap_mode::kMirroredRepeat,
                               desc::common::wrap_mode::kClampToBorder, desc::common::wrap_mode::kMirroredClampToEdge};
constexpr uint32_t kMipmapMode[3] = {desc::common::mipmap_mode::kNone, desc::common::mipmap_mode::kNearest, desc::common::mipmap_mode::kTrilinear};
// The flipped comparison of each graphics::CompareOp (Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always).
constexpr uint32_t kFlippedFunc[8] = {0, 4, 2, 6, 1, 5, 3, 7};
constexpr uint32_t kUlodMax = 8191;                  // 13 bits
constexpr int32_t kSlodMin = -32768, kSlodMax = 32767;   // 16 bits signed

bool is_cube(uint32_t dimension) { return dimension == dim::kCube; }

// A binary32 bit pattern times 256, truncated toward zero, saturated to [lo, hi]. NaN: 0.
int64_t fixed_8_8(uint32_t bits, int64_t lo, int64_t hi) {
  const uint32_t exponent = (bits >> 23) & 0xFF;
  const uint32_t fraction = bits & 0x7FFFFF;
  if (exponent == 0xFF && fraction != 0) return 0;
  const bool negative = (bits >> 31) != 0;
  int64_t magnitude = 0;
  if (exponent == 0xFF) {
    magnitude = INT64_MAX / 2;
  } else if (exponent != 0) {
    const uint64_t mantissa = uint64_t{fraction} | 0x800000;
    // value * 256 = mantissa * 2^(exponent - 127 - 23 + 8)
    const int32_t shift = static_cast<int32_t>(exponent) - 142;
    if (shift >= 30) magnitude = INT64_MAX / 2;
    else if (shift >= 0) magnitude = static_cast<int64_t>(mantissa << shift);
    else if (shift > -64) magnitude = static_cast<int64_t>(mantissa >> -shift);
  }
  const int64_t value = negative ? -magnitude : magnitude;
  return value < lo ? lo : value > hi ? hi : value;
}

}  // namespace

const char* texture_error_name(TextureError error) {
  switch (error) {
    case TextureError::None: return "none";
    case TextureError::BadRequest: return "bad request";
    case TextureError::BadFormat: return "bad format";
    case TextureError::NotAligned: return "not aligned";
    case TextureError::TooLarge: return "too large";
    case TextureError::ShortOutput: return "short output";
  }
  return "?";
}

uint32_t texture_surface_count(const TextureRequest& r) {
  if (r.dimension == dim::k3D) return r.level_count;
  return r.layer_count * r.samples * r.level_count;   // (v6 cube: layers / 6 cubes x levels x 6 faces x samples, the same count)
}

uint32_t afbc_surface_flags(uint32_t arch, const AfbcMode& mode, uint32_t dimension) {
  uint32_t flags = flag::kPrefetch;
  if (mode.ytr) flags |= flag::kYTR;
  if (mode.split) flags |= flag::kSplitBlock;
  if (mode.wide) flags |= flag::kWideBlock;
  if (arch == 7) {
    if (mode.tiled_headers) flags |= flag::kTiledHeader;
    if (dimension != dim::k3D) flags |= flag::kCheckPayloadRange;
  }
  return flags;
}

bool texture_format_and_swizzle(const TextureRequest& r, uint32_t* format_word, Swizzle* swizzle) {
  if (!r.format) [[unlikely]] return false;
  const FormatInfo& info = *r.format;
  Swizzle format_swizzle = format_view_swizzle(r.arch, info);
  uint32_t word = 0;
  if (r.arch == 7 && r.kind == ImageLayout::Afbc && info.kind != FormatKind::Depth) {
    // v7 AFBC takes only some component orders: store in an allowed pre order and put the channels back through the view.
    AfbcOrderSplit split;
    if (info.index_v7 == 0 || !v7_afbc_split(info.memory, &split)) [[unlikely]] return false;
    word = pack_format_word_v7(info.index_v7, split.pre_order, info.srgb);
    format_swizzle = split.post;
  } else if (!texture_format_word(r.arch, info, &word)) [[unlikely]] {
    return false;
  }
  *format_word = word;
  *swizzle = compose(r.swizzle, format_swizzle);
  return true;
}

TextureError write_texture(ByteView descriptor, ByteView surfaces, uint64_t surfaces_va, const TextureRequest& r) {
  if (!r.format || !r.layout || (r.arch != 6 && r.arch != 7)) [[unlikely]] return TextureError::BadRequest;
  const ImageLayoutResult& layout = *r.layout;
  const bool volume = r.dimension == dim::k3D;
  const bool cube = is_cube(r.dimension);
  if (r.dimension > dim::k3D || r.level_count == 0 || r.first_level >= layout.level_count || r.level_count > layout.level_count - r.first_level ||
      r.layer_count == 0 || r.samples == 0) [[unlikely]]
    return TextureError::BadRequest;
  if (cube && (r.layer_count % kCubeFaces != 0 || r.first_layer % kCubeFaces != 0)) [[unlikely]] return TextureError::BadRequest;
  if (volume && (r.first_layer != 0 || r.layer_count != 1 || r.samples != 1)) [[unlikely]] return TextureError::BadRequest;
  if (r.layout->size != 0 && layout.array_stride != 0 &&
      (uint64_t{r.first_layer} + r.layer_count) * layout.array_stride > layout.size) [[unlikely]]
    return TextureError::BadRequest;
  if (r.kind == ImageLayout::Afbc && r.samples != 1) [[unlikely]] return TextureError::BadRequest;
  if ((r.base_va & 63) != 0 || (surfaces_va & 15) != 0) [[unlikely]] return TextureError::NotAligned;
  if (r.min_lod > kUlodMax) [[unlikely]] return TextureError::BadRequest;

  uint32_t format_word = 0;
  Swizzle swizzle;
  if (!texture_format_and_swizzle(r, &format_word, &swizzle)) [[unlikely]] return TextureError::BadFormat;
  uint32_t swizzle_value = 0;
  if (!swizzle_bits(swizzle, &swizzle_value)) [[unlikely]] return TextureError::BadFormat;

  const uint64_t count = texture_surface_count(r);
  if (descriptor.size() < tx::kSize || surfaces.size() < count * kSurfaceEntryBytes) [[unlikely]] return TextureError::ShortOutput;
  const uint32_t afbc_flags = r.kind == ImageLayout::Afbc ? afbc_surface_flags(r.arch, r.afbc, r.dimension) : 0;
  // Every stride fits its signed 32-bit field (checked before anything is written).
  for (uint32_t l = r.first_level; l < r.first_level + r.level_count; ++l) {
    if (layout.levels[l].row_stride > INT32_MAX || layout.levels[l].surface_stride > INT32_MAX) [[unlikely]] return TextureError::TooLarge;
  }

  auto entry = [&](uint32_t index, uint32_t level, uint32_t layer, uint32_t sample) -> bool {
    const LevelLayout& lv = layout.levels[level];
    const uint64_t pointer = r.base_va + lv.offset + uint64_t{layer} * layout.array_stride + uint64_t{sample} * lv.surface_stride;
    ByteView out = surfaces.subview(uint64_t{index} * kSurfaceEntryBytes, kSurfaceEntryBytes);
    return desc::pack(out, sw::kPointer, pointer | afbc_flags) && desc::pack(out, sw::kRowStride, lv.row_stride) &&
           desc::pack(out, sw::kSurfaceStride, static_cast<uint32_t>(lv.surface_stride));
  };
  surfaces.first(count * kSurfaceEntryBytes).fill(0);
  uint32_t index = 0;
  bool ok = true;
  if (volume) {
    for (uint32_t l = 0; l < r.level_count; ++l) ok = ok && entry(index++, r.first_level + l, 0, 0);
  } else if (r.arch == 7) {
    for (uint32_t layer = 0; layer < r.layer_count; ++layer)
      for (uint32_t s = 0; s < r.samples; ++s)
        for (uint32_t l = 0; l < r.level_count; ++l) ok = ok && entry(index++, r.first_level + l, r.first_layer + layer, s);
  } else {
    const uint32_t faces = cube ? kCubeFaces : 1;
    for (uint32_t group = 0; group < r.layer_count / faces; ++group)
      for (uint32_t l = 0; l < r.level_count; ++l)
        for (uint32_t f = 0; f < faces; ++f)
          for (uint32_t s = 0; s < r.samples; ++s) ok = ok && entry(index++, r.first_level + l, r.first_layer + group * faces + f, s);
  }
  if (!ok) [[unlikely]] return TextureError::ShortOutput;

  const LevelLayout& base = layout.levels[r.first_level];
  const uint32_t array_size = volume ? 1 : r.arch == 6 && cube ? r.layer_count / kCubeFaces : r.layer_count;
  if (array_size > 65536 || base.width > 65536 || base.height > 65536 || base.depth > 65536) [[unlikely]] return TextureError::TooLarge;
  uint8_t staging[tx::kSize] = {};
  ByteView d(staging, sizeof(staging));
  ok = desc::pack(d, tx::kType, 2) && desc::pack(d, tx::kDimension, r.dimension) && desc::pack(d, tx::kFormat, format_word) &&
       desc::pack(d, tx::kWidth, base.width) && desc::pack(d, tx::kHeight, base.height) && desc::pack(d, tx::kSwizzle, swizzle_value) &&
       desc::pack(d, tx::kTexelOrdering, kTexelOrdering[static_cast<uint32_t>(r.kind)]) && desc::pack(d, tx::kLevels, r.level_count) &&
       desc::pack(d, tx::kMinimumLevel, 0) && desc::pack(d, tx::kMinimumLOD, r.min_lod) && desc::pack(d, tx::kSampleCount, r.samples) &&
       desc::pack(d, tx::kMaximumLOD, uint64_t{r.level_count - 1} << 8) && desc::pack(d, tx::kSurfaces, surfaces_va) &&
       desc::pack(d, tx::kArraySize, array_size) && desc::pack(d, tx::kDepth, volume ? base.depth : 1);
  if (!ok) [[unlikely]] return TextureError::BadRequest;   // (a sample count that is not a power of two up to 128)
  if (!descriptor.first(tx::kSize).copy_from(ConstByteView(staging, sizeof(staging)))) [[unlikely]] return TextureError::ShortOutput;
  return TextureError::None;
}

namespace {
Optional<uint32_t> astc_2d_code(uint32_t size) {
  switch (size) {
    case 4: return desc::common::astc_2d_dimension::k4;
    case 5: return desc::common::astc_2d_dimension::k5;
    case 6: return desc::common::astc_2d_dimension::k6;
    case 8: return desc::common::astc_2d_dimension::k8;
    case 10: return desc::common::astc_2d_dimension::k10;
    case 12: return desc::common::astc_2d_dimension::k12;
    default: return Optional<uint32_t>();
  }
}
Optional<uint32_t> astc_3d_code(uint32_t size) {
  switch (size) {
    case 3: return desc::common::astc_3d_dimension::k3;
    case 4: return desc::common::astc_3d_dimension::k4;
    case 5: return desc::common::astc_3d_dimension::k5;
    case 6: return desc::common::astc_3d_dimension::k6;
    default: return Optional<uint32_t>();
  }
}
}  // namespace

Optional<uint32_t> astc_2d_surface_tag(uint32_t block_width, uint32_t block_height) {
  const Optional<uint32_t> w = astc_2d_code(block_width), h = astc_2d_code(block_height);
  if (!w || !h) [[unlikely]] return Optional<uint32_t>();
  return Optional<uint32_t>(*h << 3 | *w);
}

Optional<uint32_t> astc_3d_surface_tag(uint32_t block_width, uint32_t block_height, uint32_t block_depth) {
  const Optional<uint32_t> w = astc_3d_code(block_width), h = astc_3d_code(block_height), d = astc_3d_code(block_depth);
  if (!w || !h || !d) [[unlikely]] return Optional<uint32_t>();
  return Optional<uint32_t>(*d << 4 | *h << 2 | *w);
}

uint32_t sampler_compare_function(bool compare, uint32_t compare_op) {
  if (!compare || compare_op > 7) return desc::common::func::kNever;
  return kFlippedFunc[compare_op];
}

uint32_t ulod_from_float_bits(uint32_t bits) { return static_cast<uint32_t>(fixed_8_8(bits, 0, kUlodMax)); }
uint32_t slod_from_float_bits(uint32_t bits) { return static_cast<uint32_t>(static_cast<int32_t>(fixed_8_8(bits, kSlodMin, kSlodMax))) & 0xFFFF; }

bool write_sampler(ByteView descriptor, const SamplerState& s, bool anisotropic_filtering) {
  if (descriptor.size() < sm::kSize) [[unlikely]] return false;
  if (s.max_anisotropy == 0 || s.max_anisotropy > 16 || (s.max_anisotropy > 1 && !anisotropic_filtering)) [[unlikely]] return false;
  if (s.compare_op > 7 || static_cast<uint32_t>(s.mip) > 2 || static_cast<uint32_t>(s.wrap_s) > 4 || static_cast<uint32_t>(s.wrap_t) > 4 ||
      static_cast<uint32_t>(s.wrap_r) > 4) [[unlikely]]
    return false;
  uint8_t staging[sm::kSize] = {};
  ByteView d(staging, sizeof(staging));
  const bool nearest = !s.min_linear || !s.mag_linear;
  const bool anisotropic = s.max_anisotropy > 1;
  const bool ok =
      desc::pack(d, sm::kType, 1) && desc::pack(d, sm::kWrapModeS, kWrap[static_cast<uint32_t>(s.wrap_s)]) &&
      desc::pack(d, sm::kWrapModeT, kWrap[static_cast<uint32_t>(s.wrap_t)]) && desc::pack(d, sm::kWrapModeR, kWrap[static_cast<uint32_t>(s.wrap_r)]) &&
      // Nearest filtering needs round-to-nearest-even cleared to get floor() texel selection.
      desc::pack(d, sm::kRoundToNearestEven, nearest ? 0 : 1) && desc::pack(d, sm::kSeamlessCubeMap, s.seamless_cube ? 1 : 0) &&
      desc::pack(d, sm::kNormalizedCoordinates, s.normalized ? 1 : 0) && desc::pack(d, sm::kClampIntegerArrayIndices, 1) &&
      desc::pack(d, sm::kMinifyNearest, s.min_linear ? 0 : 1) && desc::pack(d, sm::kMagnifyNearest, s.mag_linear ? 0 : 1) &&
      desc::pack(d, sm::kMipmapMode, kMipmapMode[static_cast<uint32_t>(s.mip)]) && desc::pack(d, sm::kMinimumLOD, ulod_from_float_bits(s.min_lod_bits)) &&
      desc::pack(d, sm::kCompareFunction, sampler_compare_function(s.compare, s.compare_op)) &&
      desc::pack(d, sm::kMaximumLOD, ulod_from_float_bits(s.max_lod_bits)) && desc::pack(d, sm::kLODBias, slod_from_float_bits(s.lod_bias_bits)) &&
      desc::pack(d, sm::kMaximumAnisotropy, s.max_anisotropy) &&
      desc::pack(d, sm::kLODAlgorithm, anisotropic ? desc::common::lod_algorithm::kAnisotropic : desc::common::lod_algorithm::kIsotropic) &&
      desc::pack(d, sm::kBorderColorR, s.border[0]) && desc::pack(d, sm::kBorderColorG, s.border[1]) && desc::pack(d, sm::kBorderColorB, s.border[2]) &&
      desc::pack(d, sm::kBorderColorA, s.border[3]);
  if (!ok) [[unlikely]] return false;
  return descriptor.first(sm::kSize).copy_from(ConstByteView(staging, sizeof(staging)));
}

void preswizzle_border(Swizzle post, const uint32_t colour[4], uint32_t out[4]) {
  uint32_t result[4] = {colour[0], colour[1], colour[2], colour[3]};
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t c = post.at(i);
    if (c < 4) result[c] = colour[i];
  }
  for (uint32_t i = 0; i < 4; ++i) out[i] = result[i];
}

}  // namespace hardware::mali_bifrost

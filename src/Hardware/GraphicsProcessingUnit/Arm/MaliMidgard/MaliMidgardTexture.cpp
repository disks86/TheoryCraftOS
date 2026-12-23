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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardTexture.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardMath.hpp"

namespace hardware::mali_midgard::texture {

namespace TX = desc::Texture;
namespace SA = desc::Sampler;
namespace SW = desc::SurfaceWithStride;
namespace F = desc::enums::Func;
namespace W = desc::enums::WrapMode;

namespace {

constexpr uint64_t kVaLimit = uint64_t{1} << 48;
constexpr uint32_t kMaxLod = 0xFFFF;

uint32_t faces(const TextureDesc& t) { return t.dimension == Dimension::kCube ? 6 : 1; }

bool starts_with(const char* text, const char* prefix) {
  if (text == nullptr) return false;
  for (uint32_t i = 0; prefix[i] != '\0'; ++i) {
    if (text[i] != prefix[i]) return false;
  }
  return true;
}

uint32_t name_length(const char* text) {
  uint32_t n = 0;
  while (text != nullptr && text[n] != '\0' && n < 64) ++n;
  return n;
}

bool is_astc(const formats::FormatInfo& f) { return starts_with(f.mali, "ASTC_"); }
bool is_astc_3d(const formats::FormatInfo& f) { return starts_with(f.mali, "ASTC_3D"); }

Optional<uint32_t> astc_2d_code(uint32_t size) {
  namespace A = desc::enums::v5::Astc2dDimension;
  switch (size) {
    case 4: return A::k4;
    case 5: return A::k5;
    case 6: return A::k6;
    case 8: return A::k8;
    case 10: return A::k10;
    case 12: return A::k12;
    default: return {};
  }
}

Optional<uint32_t> astc_3d_code(uint32_t size) {
  namespace A = desc::enums::v5::Astc3dDimension;
  switch (size) {
    case 3: return A::k3;
    case 4: return A::k4;
    case 5: return A::k5;
    case 6: return A::k6;
    default: return {};
  }
}

uint32_t texel_ordering(surface::Layout layout) {
  namespace L = desc::enums::TextureLayout;
  return layout == surface::Layout::kLinear ? L::kLinear : layout == surface::Layout::kUInterleaved ? L::kTiled : L::kAfbc;
}

uint32_t dimension_value(Dimension d) {
  namespace D = desc::enums::TextureDimension;
  return d == Dimension::k1d ? D::k1d : d == Dimension::k2d ? D::k2d : d == Dimension::k3d ? D::k3d : D::kCube;
}

}  // namespace

uint32_t surface_count(const TextureDesc& t) {
  if (t.dimension == Dimension::k3d) return t.levels;
  const uint64_t n = uint64_t{t.array_size} * faces(t) * t.levels * t.samples;
  return n > 0xFFFF'FFFFu ? 0 : static_cast<uint32_t>(n);
}

Optional<uint32_t> pointer_tag(const TextureDesc& t) {
  if (t.format == nullptr) [[unlikely]] return {};
  if (t.layout == surface::Layout::kAfbc) return t.afbc_ytr ? desc::enums::AfbcSurfaceFlag::kYtr : 0u;
  if (!is_astc(*t.format)) return 0u;
  if (is_astc_3d(*t.format)) {
    const Optional<uint32_t> w = astc_3d_code(t.astc_block[0]), h = astc_3d_code(t.astc_block[1]), d = astc_3d_code(t.astc_block[2]);
    if (!w.has_value() || !h.has_value() || !d.has_value()) [[unlikely]] return {};
    return w.value() | h.value() << 2 | d.value() << 4;
  }
  const Optional<uint32_t> w = astc_2d_code(t.astc_block[0]), h = astc_2d_code(t.astc_block[1]);
  if (!w.has_value() || !h.has_value() || t.astc_block[2] != 1) [[unlikely]] return {};
  return w.value() | h.value() << 3;
}

bool encode_texture(Words words, uint8_t architecture, const Features* features, const TextureDesc& t, const surface::Plan& plan) {
  if ((architecture != 4 && architecture != 5) || t.format == nullptr) [[unlikely]] return false;
  if (!formats::usable(*t.format, formats::Use::kTexture, architecture, features)) [[unlikely]] return false;
  if (t.width == 0 || t.height == 0 || t.depth == 0 || t.samples == 0 || t.array_size == 0 || t.levels == 0) [[unlikely]] return false;
  if (t.width > 65536 || t.height > 65536 || t.depth > 65536 || t.array_size > 65536 || t.levels > 256 || t.samples > 16) [[unlikely]]
    return false;
  if (t.dimension != Dimension::k3d && t.depth != 1) [[unlikely]] return false;
  if (t.dimension == Dimension::k3d && (t.array_size != 1 || t.samples != 1)) [[unlikely]] return false;
  if (t.samples > 1 && (t.dimension != Dimension::k2d || t.levels != 1)) [[unlikely]] return false;
  if (t.dimension == Dimension::k1d && t.height != 1) [[unlikely]] return false;
  if (t.dimension == Dimension::kCube && t.width != t.height) [[unlikely]] return false;
  if (t.swizzle > 0xFFF) [[unlikely]] return false;
  if (t.layout == surface::Layout::kAfbc) {
    const surface::AfbcMode mode = surface::afbc_mode(t.format->api, name_length(t.format->api));
    if (architecture != 5 || mode == surface::AfbcMode::kNone || (t.afbc_ytr && !surface::afbc_ytr_allowed(mode))) [[unlikely]] return false;
  } else if (t.afbc_ytr) [[unlikely]] {
    return false;
  }
  const Optional<uint32_t> tag = pointer_tag(t);
  if (!tag.has_value() || (architecture == 4 && tag.value() != 0)) [[unlikely]] return false;
  if (t.base == 0 || (t.base & 63) != 0 || t.base >= kVaLimit) [[unlikely]] return false;
  // The plan must be the texture's.
  if (plan.level_count != t.levels || plan.levels[0].width != t.width || plan.levels[0].height != t.height) [[unlikely]] return false;
  if (t.dimension == Dimension::k3d && plan.levels[0].depth != t.depth) [[unlikely]] return false;
  const uint32_t count = surface_count(t);
  if (count == 0 || words.size() < kHeaderWords || (words.size() - kHeaderWords) / kSurfaceWords < count) [[unlikely]] return false;

  uint32_t header[kHeaderWords] = {};
  Words h(header, kHeaderWords);
  bool ok = pack(h, TX::kWidth, t.width - 1);
  ok &= pack(h, TX::kHeight, t.height - 1);
  if (t.dimension == Dimension::k3d) ok &= pack(h, TX::kDepth, t.depth - 1);
  else ok &= pack(h, TX::kSampleCount, t.samples - 1);
  ok &= pack(h, TX::kArraySize, t.array_size - 1);
  ok &= pack(h, TX::kFormat, formats::format_word(*t.format));
  ok &= pack(h, TX::kDimension, dimension_value(t.dimension));
  ok &= pack(h, TX::kTexelOrdering, texel_ordering(t.layout));
  ok &= pack(h, TX::kSurfaceType, desc::enums::SurfaceType::k64WithStrides);
  ok &= pack(h, TX::kLevels, t.levels - 1);
  ok &= pack(h, TX::kSwizzle, t.swizzle);
  if (!ok) [[unlikely]] return false;

  // Validate every surface address before writing anything.
  const uint32_t layers = t.dimension == Dimension::k3d ? 1 : t.array_size;
  const uint32_t face_count = t.dimension == Dimension::k3d ? 1 : faces(t);
  const uint32_t samples = t.dimension == Dimension::k3d ? 1 : t.samples;
  const uint64_t last_layer = uint64_t{layers} * face_count - 1;
  if (last_layer > 0 && plan.array_stride == 0) [[unlikely]] return false;
  const uint64_t top = t.base + last_layer * plan.array_stride + plan.levels[t.levels - 1].offset + uint64_t{samples} * plan.levels[t.levels - 1].surface_stride;
  if (top > kVaLimit) [[unlikely]] return false;
  for (uint32_t l = 0; l < t.levels; ++l) {
    if (plan.levels[l].surface_stride > 0x7FFF'FFFFu || plan.levels[l].row_stride > 0x7FFF'FFFFu) [[unlikely]] return false;   // int fields
  }
  if (!words.first(kHeaderWords).copy_from(ConstWords(header, kHeaderWords))) [[unlikely]] return false;
  uint32_t n = 0;
  for (uint32_t layer = 0; layer < layers; ++layer) {
    for (uint32_t l = 0; l < t.levels; ++l) {
      const surface::Level& level = plan.levels[l];
      for (uint32_t face = 0; face < face_count; ++face) {
        for (uint32_t s = 0; s < samples; ++s) {
          const uint64_t address = t.base + (uint64_t{layer} * face_count + face) * plan.array_stride + level.offset + uint64_t{s} * level.surface_stride;
          uint32_t e[kSurfaceWords] = {};
          Words entry(e, kSurfaceWords);
          ok = pack(entry, SW::kPointer, address | tag.value());
          ok &= pack_signed(entry, SW::kRowStride, static_cast<int64_t>(level.row_stride));
          ok &= pack_signed(entry, SW::kSurfaceStride, static_cast<int64_t>(level.surface_stride));
          if (!ok || !words.subview(kHeaderWords + n * kSurfaceWords, kSurfaceWords).copy_from(ConstWords(e, kSurfaceWords))) [[unlikely]]
            return false;
          ++n;
        }
      }
    }
  }
  return true;
}

uint32_t compare_func(Compare c) {
  switch (c) {
    case Compare::kNever: return F::kNever;
    case Compare::kLess: return F::kGreater;
    case Compare::kEqual: return F::kEqual;
    case Compare::kLessEqual: return F::kGequal;
    case Compare::kGreater: return F::kLess;
    case Compare::kNotEqual: return F::kNotEqual;
    case Compare::kGreaterEqual: return F::kLequal;
    default: return F::kAlways;
  }
}

uint32_t wrap_mode(Wrap wrap, bool linear) {
  switch (wrap) {
    case Wrap::kRepeat: return W::kRepeat;
    case Wrap::kClampToEdge: return W::kClampToEdge;
    case Wrap::kClamp: return linear ? W::kClamp : W::kClampToEdge;
    case Wrap::kClampToBorder: return W::kClampToBorder;
    case Wrap::kMirroredRepeat: return W::kMirroredRepeat;
    case Wrap::kMirroredClampToEdge: return W::kMirroredClampToEdge;
    case Wrap::kMirroredClamp: return linear ? W::kMirroredClamp : W::kMirroredClampToEdge;
    default: return W::kMirroredClampToBorder;
  }
}

bool encode_sampler(Words words, const SamplerDesc& s) {
  if (words.size() < kSamplerWords) [[unlikely]] return false;
  if (s.min_lod_256 > kMaxLod || s.max_lod_256 > kMaxLod || s.min_lod_256 > s.max_lod_256) [[unlikely]] return false;
  if (s.lod_bias_256 < -32768 || s.lod_bias_256 > 32767) [[unlikely]] return false;
  if (static_cast<uint32_t>(s.mip) > static_cast<uint32_t>(Mip::kLinearPerformance)) [[unlikely]] return false;
  const bool linear = s.magnify_linear || s.minify_linear;
  uint32_t mipmap = desc::enums::MipmapMode::kNearest;
  if (s.mip == Mip::kLinear) mipmap = desc::enums::MipmapMode::kTrilinear;
  else if (s.mip == Mip::kLinearPerformance) mipmap = desc::enums::MipmapMode::kPerformanceTrilinear;
  uint32_t w[kSamplerWords] = {};
  Words v(w, kSamplerWords);
  bool ok = pack(v, SA::kMagnifyNearest, !s.magnify_linear);
  ok &= pack(v, SA::kMinifyNearest, !s.minify_linear);
  ok &= pack(v, SA::kMipmapMode, mipmap);
  ok &= pack(v, SA::kNormalizedCoordinates, s.normalized);
  ok &= pack_signed(v, SA::kLodBias, s.lod_bias_256);
  ok &= pack(v, SA::kMinimumLod, s.min_lod_256);
  ok &= pack(v, SA::kMaximumLod, s.mip == Mip::kNone ? s.min_lod_256 : s.max_lod_256);   // no "none" mode on Midgard (11.5)
  ok &= pack(v, SA::kWrapModeS, wrap_mode(s.wrap[0], linear));
  ok &= pack(v, SA::kWrapModeT, wrap_mode(s.wrap[1], linear));
  ok &= pack(v, SA::kWrapModeR, wrap_mode(s.wrap[2], linear));
  ok &= pack(v, SA::kCompareFunction, s.compare ? compare_func(s.compare_function) : F::kNever);
  ok &= pack(v, SA::kSeamlessCubeMap, s.seamless_cube);
  ok &= pack(v, SA::kBorderColorR, s.border[0]);
  ok &= pack(v, SA::kBorderColorG, s.border[1]);
  ok &= pack(v, SA::kBorderColorB, s.border[2]);
  ok &= pack(v, SA::kBorderColorA, s.border[3]);
  if (!ok) [[unlikely]] return false;
  return words.first(kSamplerWords).copy_from(ConstWords(w, kSamplerWords));
}

}  // namespace hardware::mali_midgard::texture

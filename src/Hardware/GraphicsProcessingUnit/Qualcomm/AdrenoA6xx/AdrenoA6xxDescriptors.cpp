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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxDescriptorFields.hpp"

namespace hardware::adreno_a6xx {

namespace {

using desc::DescField;

// A descriptor under construction: every field write is range checked; one failure spoils the whole descriptor.
template <uint32_t N>
struct Builder {
  uint32_t dw[N] = {};
  bool ok = true;

  void put(const DescField& f, uint64_t value) {
    if (f.dword >= N || value > f.max()) [[unlikely]] {
      ok = false;
      return;
    }
    dw[f.dword] |= static_cast<uint32_t>(value) << f.shift;
  }
  void flag(const DescField& f, bool on) { put(f, on ? 1 : 0); }
  // A field that holds address bits [31:5] in place (BASE_LO, FLAG_LO, BASE_U_LO, BASE_V_LO).
  void put_low_address(const DescField& f, uint64_t address) {
    if (f.dword >= N || (address & 0x1f) != 0) [[unlikely]] {
      ok = false;
      return;
    }
    dw[f.dword] |= static_cast<uint32_t>(address) & f.mask();
  }
  DescriptorError finish(ArrayView<uint32_t> out) const {
    if (out.size() < N) [[unlikely]] return DescriptorError::ShortBuffer;
    if (!ok) [[unlikely]] return DescriptorError::TooLarge;
    for (uint32_t i = 0; i < N; ++i) out[i] = dw[i];
    return DescriptorError::None;
  }
};

bool swizzle_valid(const uint8_t (&s)[4]) { return s[0] <= kSwizOne && s[1] <= kSwizOne && s[2] <= kSwizOne && s[3] <= kSwizOne; }

template <uint32_t N>
void put_swizzle(Builder<N>& b, const uint8_t (&s)[4]) {
  b.put(desc::memobj::kSwizX, s[0]);
  b.put(desc::memobj::kSwizY, s[1]);
  b.put(desc::memobj::kSwizZ, s[2]);
  b.put(desc::memobj::kSwizW, s[3]);
}

constexpr uint32_t log2_floor(uint32_t v) { return 31u - static_cast<uint32_t>(__builtin_clz(v)); }
// ceil(log2(v)) for v >= 1.
constexpr uint32_t log2_ceil(uint32_t v) { return v <= 1 ? 0 : log2_floor(v - 1) + 1; }
constexpr uint32_t div_up(uint32_t v, uint32_t d) { return v / d + (v % d != 0); }

bool address_ok(uint64_t address, uint64_t alignment) { return address < kGpuAddressLimit && (address & (alignment - 1)) == 0; }

uint16_t relative_lod_clamp(uint16_t clamp, uint32_t base_level) {
  const uint32_t base = base_level << 8;
  return clamp > base ? static_cast<uint16_t>(clamp - base) : 0;
}

}  // namespace

DescriptorError texture_descriptor(const tables::DeviceProperties& device, const TextureView& view, ArrayView<uint32_t> out) {
  if (view.layout == nullptr || !swizzle_valid(view.swizzle)) [[unlikely]] return DescriptorError::BadView;
  if (static_cast<uint16_t>(view.format) >= static_cast<uint16_t>(ApiFormat::Count)) [[unlikely]] return DescriptorError::BadView;
  const SurfaceLayout& l = *view.layout;
  if (view.level_count == 0 || view.base_level >= l.levels || view.level_count > l.levels - view.base_level) [[unlikely]] {
    return DescriptorError::BadView;
  }
  if (view.layer_count == 0 || view.base_layer >= l.layers || view.layer_count > l.layers - view.base_layer) [[unlikely]] {
    return DescriptorError::BadView;
  }
  const bool is_3d = view.type == TextureType::Tex3D;
  if (view.type == TextureType::Buffer || is_3d != l.is_3d) [[unlikely]] return DescriptorError::BadView;
  if (view.type == TextureType::Cube && view.layer_count % 6 != 0) [[unlikely]] return DescriptorError::BadView;
  const formats::FormatRow& row = format_row(view.format);
  const formats::FormatRow& surface_row = format_row(l.format);
  if (row.planes != 1 || row.block_bytes * l.samples != l.cpp || row.block_w != l.block_w || row.block_h != l.block_h ||
      surface_row.planes != 1) [[unlikely]] {
    return DescriptorError::BadView;
  }

  const LevelLayout& lv = l.level[view.base_level];
  const bool level_ubwc = l.ubwc && lv.tile_mode != kTile6Linear;
  FormatContext context;
  context.tile_mode = l.tiled ? kTile6_3 : kTile6Linear;   // the image's tiling decides the swap, the level's the tile mode
  context.ubwc = level_ubwc;
  context.mutable_format = view.mutable_format;
  context.depth_as_color = view.depth_as_color;
  const Optional<FormatChoice> choice = choose_format(device, view.format, FormatUse::Texture, context);
  if (!choice) return DescriptorError::Unsupported;

  uint64_t base = 0;
  if (!slice_offset(l, view.base_level, view.base_layer, 0, &base)) [[unlikely]] return DescriptorError::BadView;
  base += view.iova;
  if (!address_ok(base, 64)) [[unlikely]] return DescriptorError::Misaligned;

  Builder<kTextureDescriptorDwords> b;
  using namespace desc::memobj;
  b.put(kTileMode, lv.tile_mode);
  b.flag(kSrgb, (row.flags & formats::kFlagSrgb) != 0);
  put_swizzle(b, view.swizzle);
  b.put(kMiplvls, view.level_count - 1);
  b.put(kSamples, log2_floor(l.samples));
  b.put(kFmt, choice->format);
  b.put(kSwap, choice->swap);
  b.put(kWidth, lv.width);
  b.put(kHeight, lv.height);
  b.flag(kMutableen, view.mutable_format && lv.tile_mode == kTile6_3);
  b.put(kPitchalign, l.pitchalign);
  b.put(kPitch, lv.pitch);
  b.put(kType, static_cast<uint8_t>(view.type));
  const uint64_t layer_stride = is_3d ? lv.slice_size : l.layer_size;
  if (layer_stride % 4096 != 0) [[unlikely]] return DescriptorError::Misaligned;
  b.put(kArrayPitch, layer_stride >> 12);
  b.flag(kTileAll, l.tile_all);
  b.flag(kFlag, level_ubwc);
  if (is_3d) {
    // MIN_LAYERSZ: the slice size of the last level, where the hardware's minification stops. A size beyond the 4-bit field only works for
    // a view of one level (nothing is minified); it is written masked, as Mesa does.
    const uint64_t last = l.level[l.levels - 1].slice_size;
    if (last % 4096 != 0) [[unlikely]] return DescriptorError::Misaligned;
    if ((last >> 12) > kMinLayersz.max() && view.level_count > 1) [[unlikely]] return DescriptorError::TooLarge;
    b.put(kMinLayersz, (last >> 12) & kMinLayersz.max());
  }
  b.put_low_address(kBaseLo, base);
  b.put(kBaseHi, base >> 32);
  const uint32_t depth = is_3d ? lv.depth : view.type == TextureType::Cube ? view.layer_count / 6 : view.layer_count;
  b.put(kDepth, depth);
  b.put(kMinLodClamp, relative_lod_clamp(view.min_lod_clamp, view.base_level));
  if (level_ubwc) {
    uint64_t meta = 0;
    if (!ubwc_slice_offset(l, view.base_level, view.base_layer, &meta)) [[unlikely]] return DescriptorError::BadView;
    meta += view.iova;
    if (!address_ok(meta, 32)) [[unlikely]] return DescriptorError::Misaligned;
    b.put_low_address(kFlagLo, meta);
    b.put(kFlagHi, meta >> 32);
    // 11.11: the array pitch is stored in 64-byte units, the pitch in 64-byte units, LOGW / LOGH from the base level's size in blocks.
    if (l.ubwc_layer_size % 64 != 0 || lv.ubwc_pitch % 64 != 0) [[unlikely]] return DescriptorError::Misaligned;
    b.put(kFlagBufferArrayPitch, l.ubwc_layer_size >> 6);
    b.put(kFlagBufferPitch, lv.ubwc_pitch >> 6);
    b.put(kFlagBufferLogw, log2_ceil(div_up(lv.width, l.ubwc_block_w)));
    b.put(kFlagBufferLogh, log2_ceil(div_up(lv.height, l.ubwc_block_h)));
  }
  return b.finish(out);
}

DescriptorError planar_texture_descriptor(const tables::DeviceProperties& device, const PlanarTextureView& view, ArrayView<uint32_t> out) {
  if (view.layout == nullptr || !swizzle_valid(view.swizzle)) [[unlikely]] return DescriptorError::BadView;
  if (static_cast<uint16_t>(view.format) >= static_cast<uint16_t>(ApiFormat::Count)) [[unlikely]] return DescriptorError::BadView;
  const PlanarLayout& p = *view.layout;
  const formats::FormatRow& row = format_row(view.format);
  if (p.planes < 2 || p.planes > 3 || row.planes != p.planes || p.plane[0].format != view.format) [[unlikely]] return DescriptorError::BadView;
  const SurfaceLayout& y = p.plane[0];
  // MIPLVLS is not a multi-plane field (DESC_SINGLE_PLANE, DESC_BUFFER, DESC_WEIGHT): a planar view has its base level only.
  if (view.level_count != 1 || view.base_level >= y.levels) [[unlikely]] return DescriptorError::BadView;
  for (uint8_t i = 0; i < p.planes; ++i) {
    // The descriptor has no metadata address per plane.
    if (p.plane[i].ubwc) return DescriptorError::Unsupported;
  }
  FormatContext context;
  context.tile_mode = y.tiled ? kTile6_3 : kTile6Linear;
  const Optional<FormatChoice> choice = choose_format(device, view.format, FormatUse::Texture, context);
  if (!choice) return DescriptorError::Unsupported;

  uint64_t address[3] = {};
  for (uint8_t i = 0; i < p.planes; ++i) {
    uint64_t offset = 0;
    if (!slice_offset(p.plane[i], view.base_level, 0, 0, &offset)) [[unlikely]] return DescriptorError::BadView;
    address[i] = view.iova + p.plane_offset[i] + offset;
    if (!address_ok(address[i], 64)) [[unlikely]] return DescriptorError::Misaligned;
  }
  const LevelLayout& lv = y.level[view.base_level];
  Builder<kTextureDescriptorDwords> b;
  using namespace desc::memobj;
  b.put(kTileMode, lv.tile_mode);
  put_swizzle(b, view.swizzle);
  b.flag(kChromaMidpointX, view.chroma_midpoint_x);
  b.flag(kChromaMidpointY, view.chroma_midpoint_y);
  b.put(kFmt, choice->format);
  b.put(kSwap, choice->swap);
  b.put(kWidth, lv.width);
  b.put(kHeight, lv.height);
  b.put(kPitchalign, y.pitchalign);
  b.put(kPitch, lv.pitch);
  b.put(kType, static_cast<uint8_t>(TextureType::Tex2D));
  b.flag(kTileAll, y.tile_all);
  b.put_low_address(kBaseLo, address[0]);
  b.put(kBaseHi, address[0] >> 32);
  b.put(kDepth, 1);
  b.put(kMinLodClamp, relative_lod_clamp(view.min_lod_clamp, view.base_level));
  b.put(kPlanePitch, p.plane[1].level[view.base_level].pitch);
  b.put_low_address(kBaseULo, address[1]);
  b.put(kBaseUHi, address[1] >> 32);
  if (p.planes == 3) {
    b.put_low_address(kBaseVLo, address[2]);
    b.put(kBaseVHi, address[2] >> 32);
  }
  return b.finish(out);
}

DescriptorError buffer_descriptor(const tables::DeviceProperties& device, const BufferView& view, ArrayView<uint32_t> out) {
  if (!swizzle_valid(view.swizzle)) [[unlikely]] return DescriptorError::BadView;
  if (static_cast<uint16_t>(view.format) >= static_cast<uint16_t>(ApiFormat::Count)) [[unlikely]] return DescriptorError::BadView;
  const formats::FormatRow& row = format_row(view.format);
  if (row.planes != 1 || row.block_w != 1 || row.block_h != 1) [[unlikely]] return DescriptorError::BadView;
  const Optional<FormatChoice> choice = choose_format(device, view.format, FormatUse::Texture, FormatContext{});
  if (!choice) return DescriptorError::Unsupported;
  const uint32_t element = row.block_bytes;
  const uint64_t elements = view.size_bytes / element;
  if (elements > device.max_texel_buffer_range_elements || elements > desc::memobj::kNumElements.max()) [[unlikely]] {
    return DescriptorError::TooLarge;
  }
  if (view.iova >= kGpuAddressLimit || view.size_bytes > kGpuAddressLimit - view.iova) [[unlikely]] return DescriptorError::Misaligned;
  // Base aligned down to 64 bytes; an element size that does not divide the misalignment moves it down by 64 at most twice.
  uint64_t base = view.iova & ~uint64_t{63};
  uint64_t misalignment = view.iova - base;
  for (uint32_t step = 0; step < 2 && misalignment % element != 0; ++step) {
    if (base < 64) [[unlikely]] return DescriptorError::Misaligned;
    base -= 64;
    misalignment += 64;
  }
  if (misalignment % element != 0) [[unlikely]] return DescriptorError::Misaligned;
  const uint64_t texel_offset = misalignment / element;

  Builder<kTextureDescriptorDwords> b;
  using namespace desc::memobj;
  b.put(kTileMode, kTile6Linear);
  b.flag(kSrgb, (row.flags & formats::kFlagSrgb) != 0);
  put_swizzle(b, view.swizzle);
  b.put(kFmt, choice->format);
  b.put(kSwap, choice->swap);
  uint64_t count = elements;
  if (view.range == BufferRange::SizeEmulation && count == 0) count = 1;   // RESBASE returns 0 for an element count of 0
  b.put(kNumElements, count);
  b.put(kStructsizetexels, view.struct_size_texels);
  b.put(kStartoffsettexels, texel_offset);
  b.put(kType, static_cast<uint8_t>(TextureType::Buffer));
  b.put_low_address(kBaseLo, base);   // 64-byte aligned
  b.put(kBaseHi, base >> 32);
  if (view.range != BufferRange::None) {
    const uint64_t value = view.range == BufferRange::SizeEmulation ? view.size_bytes : (elements | (texel_offset << 30));
    const uint64_t encoded = value << 6;
    b.dw[kFlagLo.dword] = static_cast<uint32_t>(encoded) & 0x07ffffe0u;
    b.put(kFlagHi, (encoded >> 26) & kFlagHi.max());
    if (view.range == BufferRange::SizeEmulation) {
      b.dw[11] = static_cast<uint32_t>(view.iova);
      b.dw[12] = static_cast<uint32_t>(view.iova >> 32);
    }
  }
  return b.finish(out);
}

DescriptorError sampler_descriptor(const Sampler& s, ArrayView<uint32_t> out) {
  if (s.mag_filter > kFilterCubic || s.min_filter > kFilterCubic || s.wrap_s > kWrapMirrorClamp || s.wrap_t > kWrapMirrorClamp ||
      s.wrap_r > kWrapMirrorClamp) [[unlikely]] {
    return DescriptorError::BadView;
  }
  const uint32_t aniso = s.max_anisotropy;
  if (aniso == 0 || aniso > 16 || (aniso & (aniso - 1)) != 0) [[unlikely]] return DescriptorError::BadView;
  if (s.lod_bias < -4096 || s.lod_bias > 4095) [[unlikely]] return DescriptorError::TooLarge;
  Builder<kSamplerDescriptorDwords> b;
  using namespace desc::samp;
  b.flag(kMipfilterLinearNear, s.mip_linear_near);
  b.put(kXyMag, s.mag_filter);
  b.put(kXyMin, s.min_filter);
  b.put(kWrapS, s.wrap_s);
  b.put(kWrapT, s.wrap_t);
  b.put(kWrapR, s.wrap_r);
  b.put(kAniso, log2_floor(aniso));
  b.put(kLodBias, static_cast<uint32_t>(static_cast<int32_t>(s.lod_bias)) & kLodBias.max());   // two's complement in 13 bits
  b.flag(kClampenable, s.clamp_enable);
  b.put(kCompareFunc, s.compare_func);
  b.flag(kCubemapseamlessfiltoff, s.cube_seamless_off);
  b.flag(kUnnormCoords, s.unnormalized);
  b.flag(kMipfilterLinearFar, s.mip_linear_far);
  b.put(kMaxLod, s.max_lod);
  b.put(kMinLod, s.min_lod);
  b.put(kReductionMode, s.reduction);
  b.put(kFastbordercolor, s.fast_border);
  b.flag(kFastbordercoloren, s.fast_border_enable);
  b.flag(kChromaLinear, s.chroma_linear);
  b.put(kBcolor, s.border_color);
  return b.finish(out);
}

DescriptorError ubo_descriptor(uint64_t iova, uint64_t size_bytes, ArrayView<uint32_t> out) {
  if (iova >= kGpuAddressLimit) [[unlikely]] return DescriptorError::Misaligned;
  const uint64_t vec4s = size_bytes / 16 + (size_bytes % 16 != 0);
  Builder<kUboDescriptorDwords> b;
  using namespace desc::ubo;
  b.put(kBaseLo, iova & 0xffffffffu);
  b.put(kBaseHi, iova >> 32);
  b.put(kSize, vec4s);
  return b.finish(out);
}

}  // namespace hardware::adreno_a6xx

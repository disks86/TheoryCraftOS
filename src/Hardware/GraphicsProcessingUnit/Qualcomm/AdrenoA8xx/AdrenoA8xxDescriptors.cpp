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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxDescriptors.hpp"

namespace hardware::adreno_a8xx {

namespace m = desc::memobj;
namespace s = desc::samp;

const char* desc_status_name(DescStatus status) {
  switch (status) {
    case DescStatus::Ok: return "ok";
    case DescStatus::Short: return "descriptor too short";
    case DescStatus::NotInFlavour: return "field not in this descriptor flavour";
    case DescStatus::Misaligned: return "value not aligned to the field's shift";
    case DescStatus::OutOfRange: return "value does not fit the field";
  }
  return "?";
}

DescStatus set_field(ArrayView<uint32_t> words, const desc::DescField& field, uint64_t value, uint8_t flavour) {
  const uint32_t last = field.dword + (field.bits == 64 ? 1u : 0u);
  if (last >= words.size()) [[unlikely]] return DescStatus::Short;
  if (flavour != 0 && (field.flavours & flavour) != flavour) [[unlikely]] return DescStatus::NotInFlavour;
  const uint64_t low_mask = (uint64_t{1} << field.shr) - 1;
  if ((value & low_mask) != 0) [[unlikely]] return DescStatus::Misaligned;
  const uint64_t stored = value >> field.shr;
  if (field.bits == 64) {
    words[field.dword] = static_cast<uint32_t>(stored);
    words[field.dword + 1] = static_cast<uint32_t>(stored >> 32);
    return DescStatus::Ok;
  }
  if ((stored >> field.bits) != 0) [[unlikely]] return DescStatus::OutOfRange;
  const uint32_t mask = static_cast<uint32_t>(((uint64_t{1} << field.bits) - 1) << field.shift);
  words[field.dword] = (words[field.dword] & ~mask) | (static_cast<uint32_t>(stored << field.shift) & mask);
  return DescStatus::Ok;
}

uint64_t get_field(ArrayView<const uint32_t> words, const desc::DescField& field) {
  const uint32_t last = field.dword + (field.bits == 64 ? 1u : 0u);
  if (last >= words.size()) [[unlikely]] return 0;
  if (field.bits == 64) return (uint64_t{words[field.dword + 1]} << 32 | words[field.dword]) << field.shr;
  const uint64_t value = (words[field.dword] >> field.shift) & ((uint64_t{1} << field.bits) - 1);
  return value << field.shr;
}

namespace {

// Writes fields in order and keeps the first failure.
class Packer {
 public:
  Packer(ArrayView<uint32_t> words, uint8_t flavour) : words_(words), flavour_(flavour) {
    for (uint32_t& w : words_) w = 0;
  }
  void set(const desc::DescField& field, uint64_t value) {
    if (status_ != DescStatus::Ok) return;
    status_ = set_field(words_, field, value, flavour_);
  }
  // A 64-byte aligned address over a "_LO (shr 6)" and a "_HI" field.
  void address(const desc::DescField& lo, const desc::DescField& hi, uint64_t address) {
    set(lo, address & 0xffffffffu);
    set(hi, address >> 32);
  }
  void swizzle(const Swizzle& swizzle) {
    set(m::kSwizX, static_cast<uint32_t>(swizzle.x));
    set(m::kSwizY, static_cast<uint32_t>(swizzle.y));
    set(m::kSwizZ, static_cast<uint32_t>(swizzle.z));
    set(m::kSwizW, static_cast<uint32_t>(swizzle.w));
  }
  void fail(DescStatus status) {
    if (status_ == DescStatus::Ok) status_ = status;
  }
  DescStatus status() const { return status_; }

 private:
  ArrayView<uint32_t> words_;
  uint8_t flavour_;
  DescStatus status_ = DescStatus::Ok;
};

template <uint32_t N>
ArrayView<uint32_t> view_of(uint32_t (&words)[N]) {
  return ArrayView<uint32_t>(words, N);
}

// MIN_LINE_OFFSET = pitchalign - 6 (section 11): a pitch alignment below 64 bytes cannot be expressed.
void line_offsets(Packer& p, uint32_t pitch, uint32_t pitch_align_log2) {
  if (pitch_align_log2 < 6) [[unlikely]] return p.fail(DescStatus::OutOfRange);
  p.set(m::kTexLineOffset, uint64_t{pitch} * 8);
  p.set(m::kMinLineOffset, pitch_align_log2 - 6);
}

}  // namespace

DescStatus build_sampler(const SamplerDesc& in, uint32_t (&out)[s::kDwords]) {
  Packer p(view_of(out), desc::kAllFlavours);
  p.set(s::kMipfilterLinearNear, in.mip_filter_linear_near);
  p.set(s::kMipmapingDis, in.mipmapping_disabled);
  p.set(s::kXyMag, in.mag);
  p.set(s::kXyMin, in.min);
  p.set(s::kWrapS, in.wrap_s);
  p.set(s::kWrapT, in.wrap_t);
  p.set(s::kWrapR, in.wrap_r);
  p.set(s::kMsaaBoxFiltering, in.msaa_box_filtering);
  // LOD_BIAS: 13-bit two's complement.
  if (in.lod_bias < -4096 || in.lod_bias > 4095) [[unlikely]] p.fail(DescStatus::OutOfRange);
  p.set(s::kLodBias, static_cast<uint32_t>(in.lod_bias) & 0x1fffu);
  p.set(s::kAniso, in.aniso);
  p.set(s::kMaxLod, in.max_lod);
  p.set(s::kMinLod, in.min_lod);
  p.set(s::kReductionMode, in.reduction);
  p.set(s::kCompareFunc, in.compare);
  p.set(s::kChromaLinear, in.chroma_linear);
  p.set(s::kCubemapseamlessfiltoff, in.cube_seamless_off);
  p.set(s::kUnnormCoords, in.unnormalized);
  p.set(s::kFastbordercoloren, in.fast_border);
  p.set(s::kFastbordercolor, in.fast_border_color);
  p.set(s::kBcolor, in.border_color_offset);
  return p.status();
}

DescStatus build_texture(const TextureDesc& in, uint32_t (&out)[m::kDwords]) {
  Packer p(view_of(out), desc::kSinglePlane);
  p.address(m::kBaseLo, m::kBaseHi, in.base);
  p.set(m::kType, in.type);
  p.set(m::kDepth, in.depth);
  p.set(m::kWidth, in.width);
  p.set(m::kHeight, in.height);
  p.set(m::kSamples, in.samples);
  p.set(m::kFmt, in.format);
  p.set(m::kSwap, in.swap);
  p.swizzle(in.swizzle);
  p.set(m::kTileMode, in.tile_mode);
  p.set(m::kTileAll, in.tile_all);
  p.set(m::kSrgb, in.srgb);
  if (in.flag_base != 0) {
    p.set(m::kFlag, 1);
    p.address(m::kFlagLo, m::kFlagHi, in.flag_base);
    p.set(m::kFlagBufferPitch, in.flag_pitch);
    p.set(m::kFlagArrayPitch, in.flag_array_pitch);
    p.set(m::kFlagBufferLogw, in.flag_logw);
    p.set(m::kFlagBufferLogh, in.flag_logh);
  }
  p.set(m::kAllSamplesCenter, in.all_samples_center);
  p.set(m::kMutableen, in.mutable_format);
  line_offsets(p, in.pitch, in.pitch_align_log2);
  p.set(m::kMiplvls, in.mip_levels);
  p.set(m::kArraySliceOffset, in.array_slice_offset);
  p.set(m::kMinArraySlizeOffset, in.min_array_slice_offset);
  p.set(m::kMinLodClamp, in.min_lod_clamp);
  return p.status();
}

DescStatus build_multi_plane(const MultiPlaneDesc& in, uint32_t (&out)[m::kDwords]) {
  Packer p(view_of(out), desc::kMultiPlane);
  p.address(m::kBaseLo, m::kBaseHi, in.base_y);
  p.set(m::kType, in.type);
  p.set(m::kWidth, in.width);
  p.set(m::kHeight, in.height);
  p.set(m::kFmt, in.format);
  p.set(m::kSwap, in.swap);
  p.swizzle(in.swizzle);
  p.set(m::kTileMode, in.tile_mode);
  p.set(m::kSrgb, in.srgb);
  p.address(m::kBaseULo, m::kBaseUHi, in.base_u);
  line_offsets(p, in.pitch, in.pitch_align_log2);
  p.set(m::kUvOffsetH, in.uv_offset_h);
  p.set(m::kUvOffsetV, in.uv_offset_v);
  p.address(m::kBaseVLo, m::kBaseVHi, in.base_v);
  p.set(m::kUvPitch, in.uv_pitch);
  return p.status();
}

DescStatus build_buffer(const BufferDesc& in, uint32_t (&out)[m::kDwords]) {
  Packer p(view_of(out), desc::kBuffer);
  p.set(m::kInstanceDescBaseLo, in.address & 0xffffffffu);
  p.set(m::kInstanceDescBaseHi, in.address >> 32);
  p.set(m::kType, in.type);
  p.set(m::kStructsizetexels, in.struct_size_texels);
  p.set(m::kNumElements, in.elements);
  p.set(m::kFmt, in.format);
  p.set(m::kSwap, in.swap);
  p.swizzle(in.swizzle);
  return p.status();
}

DescStatus storage_from_texture(const uint32_t (&texture)[m::kDwords], uint32_t type, uint32_t depth, uint32_t format, uint32_t (&out)[m::kDwords]) {
  uint32_t words[m::kDwords];
  for (uint32_t i = 0; i < m::kDwords; ++i) words[i] = texture[i];
  const ArrayView<uint32_t> view = view_of(words);
  const uint64_t base_hi = get_field(ArrayView<const uint32_t>(texture, m::kDwords), m::kBaseHi);
  words[1] = 0;
  words[3] = 0;
  DescStatus status = set_field(view, m::kBaseHi, base_hi, desc::kSinglePlane);
  if (status == DescStatus::Ok) status = set_field(view, m::kType, type, desc::kSinglePlane);
  if (status == DescStatus::Ok) status = set_field(view, m::kDepth, depth, desc::kSinglePlane);
  if (status == DescStatus::Ok) status = set_field(view, m::kFmt, format, desc::kSinglePlane);
  if (status != DescStatus::Ok) [[unlikely]] return status;
  for (uint32_t i = 0; i < m::kDwords; ++i) out[i] = words[i];
  return DescStatus::Ok;
}

DescStatus build_ubo(uint64_t address, uint32_t size, uint32_t (&out)[desc::ubo::kDwords]) {
  Packer p(view_of(out), desc::kAllFlavours);
  p.set(desc::ubo::kBaseLo, address & 0xffffffffu);
  p.set(desc::ubo::kBaseHi, address >> 32);
  p.set(desc::ubo::kSize, size);
  return p.status();
}

}  // namespace hardware::adreno_a8xx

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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcSampler.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

namespace {

using namespace reg;

constexpr uint32_t kTeSlots = 12, kTeVertexBase = 8;
constexpr uint32_t kNteSlots = 32, kNteVertexBase = 16;
constexpr uint32_t kDescriptorSlots = 128;
constexpr uint32_t kTsSamplerSlots = 8;
constexpr uint32_t kSwizzleMax = 5;
constexpr uint32_t kAstcUnknown = 0xC;          // ASTC0 UNK8 = UNK16 = UNK24
constexpr uint32_t kConfig2Base = 0x00030000;   // descriptor CONFIG2 (UNK16 | UNK17)
constexpr uint32_t kVsSamplerBaseSplit = 0x20;
constexpr uint32_t kLodLimit88Low = 0xC1800000;   // -16.0: the descriptor LOD clamp
constexpr uint32_t kLodLimit88High = 0x417FF000;  // 15.99609375
constexpr uint32_t kFixp55Max = 0x417F4000;       // 15.953125: the largest 5.5 value

bool refuse(VivGcCommandWriter& w) {
  w.fail();
  return false;
}

bool is_power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

bool is_block_compressed(const FormatCode& t) {
  if (t.kind == FormatCodeKind::Astc) return true;
  if (t.kind == FormatCodeKind::Base) return (t.code >= 0x13 && t.code <= 0x15) || t.code == 0x1E;
  return t.code <= 0x5 || t.code == 0xD;   // ETC2 / EAC
}
bool is_packed_yuv(const FormatCode& t) { return t.kind == FormatCodeKind::Base && (t.code == 0xE || t.code == 0xF); }

uint32_t filter_code(TexFilter f) { return uint32_t(f); }
uint32_t wrap_code(TexWrap w) { return uint32_t(w); }

// float bits in [lo, hi] (both non-NaN).
uint32_t clamp_float(uint32_t f, uint32_t lo, uint32_t hi) {
  if (f32::is_nan(f)) return f32::kZero;
  if (f32::less(f, lo)) return lo;
  if (f32::less(hi, f)) return hi;
  return f;
}

// round(f x 2^frac) with the saturation of `high` (at or above `max_value`) and `low` (below `min_value`).
uint32_t float_to_fixed(uint32_t f, uint32_t frac, uint32_t max_value, uint32_t high, uint32_t min_value, uint32_t low, uint32_t mask) {
  if (f32::is_nan(f)) return 0;
  if (!f32::less(f, max_value)) return high;
  if (f32::less(f, min_value)) return low;
  const int32_t v = f32::to_fixed16(f32::scale(f, int32_t(frac) - 16));
  return static_cast<uint32_t>(v) & mask;
}

uint32_t texture_type(TexTarget target, bool descriptor) {
  switch (target) {
    case TexTarget::Tex1D: return descriptor ? kTextureType1d : kTextureType2d;   // the legacy path samples 1D as 2D
    case TexTarget::Tex2D:
    case TexTarget::Tex1DArray: return kTextureType2d;
    case TexTarget::Cube: return kTextureTypeCubeMap;
    case TexTarget::Tex3D:
    case TexTarget::Tex2DArray: return kTextureType3d;
  }
  return kTextureType2d;
}

struct ViewCheck {
  SamplerStatus status = SamplerStatus::Done;
  const FormatCode* code = nullptr;
  bool compressed = false;
  bool astc = false;
  uint32_t base_height = 1, base_depth = 1;
  bool array = false;
  uint32_t last = 0;   // the last level the view reaches
};

ViewCheck check_view(const VivGc3dCaps& caps, const VivGcTextureView& v, uint32_t level_limit) {
  ViewCheck c;
  if (v.format >= kFormatCount) [[unlikely]] {
    c.status = SamplerStatus::BadFormat;
    return c;
  }
  const FormatCode& code = kFormats[v.format].texture;
  if (!code.present || (code.needs != kNoFeature && !caps.has(code.needs))) [[unlikely]] {
    c.status = SamplerStatus::BadFormat;
    return c;
  }
  c.code = &code;
  c.astc = code.kind == FormatCodeKind::Astc;
  if (c.astc && (!caps.has(MesaFeature::TextureAstc) || caps.has(MesaFeature::NoAstc))) [[unlikely]] {
    c.status = SamplerStatus::BadFormat;
    return c;
  }
  c.compressed = is_block_compressed(code);
  if (!sampler_reads_layout(caps, v.format, v.tiling, v.halign)) [[unlikely]] {
    c.status = SamplerStatus::BadLayout;
    return c;
  }
  if (v.width == 0 || v.height == 0 || v.depth == 0 || v.width > 0xFFFF || v.height > 0xFFFF || v.depth > 0x3FFF) [[unlikely]] {
    c.status = SamplerStatus::BadSize;
    return c;
  }
  if (v.level_count == 0 || v.level_count > level_limit || v.first_level > v.last_level || v.first_level >= v.level_count) [[unlikely]] {
    c.status = SamplerStatus::BadLevels;
    return c;
  }
  if (v.samples != 1 && v.samples != 2 && v.samples != 4) [[unlikely]] {
    c.status = SamplerStatus::BadArgument;
    return c;
  }
  for (uint8_t s : v.swizzle) {
    if (s > kSwizzleMax) [[unlikely]] {
      c.status = SamplerStatus::BadArgument;
      return c;
    }
  }
  c.last = v.last_level < v.level_count - 1 ? v.last_level : v.level_count - 1;
  c.base_height = v.height;
  c.base_depth = v.target == TexTarget::Tex3D ? v.depth : 1;
  if (v.target == TexTarget::Tex1DArray) {
    c.array = true;
    c.base_height = v.depth;   // the layer count in SIZE.HEIGHT
    if (c.base_height > 0xFFFF) [[unlikely]] c.status = SamplerStatus::BadSize;
  } else if (v.target == TexTarget::Tex2DArray) {
    c.array = true;
    c.base_depth = v.depth;    // the layer count in 3D_CONFIG.DEPTH
  } else if (v.target != TexTarget::Tex3D && v.depth != 1) [[unlikely]] {
    c.status = SamplerStatus::BadSize;
  }
  return c;
}

bool sampler_valid(const VivGcSamplerState& s) {
  if (s.max_anisotropy == 0 || s.max_anisotropy > 16) return false;
  if (s.compare_func > kTextureCompareFuncNever) return false;
  if (uint32_t(s.wrap_s) > 3 || uint32_t(s.wrap_t) > 3 || uint32_t(s.wrap_r) > 3) return false;
  if (uint32_t(s.min) > 3 || uint32_t(s.mag) > 3 || uint32_t(s.mip) > 3) return false;
  return true;
}

uint32_t swizzle_bits(const uint8_t swizzle[4]) {
  return kTeSamplerConfig1_SwizzleR.place(swizzle[0]) | kTeSamplerConfig1_SwizzleG.place(swizzle[1]) |
         kTeSamplerConfig1_SwizzleB.place(swizzle[2]) | kTeSamplerConfig1_SwizzleA.place(swizzle[3]);
}

// The CONFIG1 bits a view gives (format extension, array, HALIGN, swizzle).
uint32_t view_config1(const ViewCheck& c, const VivGcTextureView& v) {
  uint32_t config1 = swizzle_bits(v.swizzle) | kTeSamplerConfig1_Halign.place(uint32_t(v.halign)) |
                     (c.array ? kTeSamplerConfig1_TextureArray.mask() : 0);
  if (c.astc) config1 |= kTeSamplerConfig1_FormatExt.place(kTextureFormatExtAstc);
  else if (c.code->kind == FormatCodeKind::Extended) config1 |= kTeSamplerConfig1_FormatExt.place(c.code->code);
  return config1;
}

uint32_t view_astc0(const ViewCheck& c, const VivGcTextureView& v) {
  return (c.astc ? kTeSamplerAstc0_AstcFormat.place(c.code->code) : 0) | (c.astc && v.srgb ? kTeSamplerAstc0_AstcSrgb.mask() : 0) |
         kTeSamplerAstc0_Unk8.place(kAstcUnknown) | kTeSamplerAstc0_Unk16.place(kAstcUnknown) | kTeSamplerAstc0_Unk24.place(kAstcUnknown);
}

// Saturating float -> 0..255 (round to nearest).
uint32_t unorm8(uint32_t f) {
  const uint32_t c = clamp_float(f, f32::kZero, f32::kOne);
  const int32_t v = f32::to_fixed16(f32::mul(c, 0x437F0000));   // x 255.0
  return static_cast<uint32_t>((v + 0x8000) >> 16);
}
// Saturating float -> 0..max (round to nearest).
uint32_t unorm_bits(uint32_t f, uint32_t bits) {
  const uint32_t c = clamp_float(f, f32::kZero, f32::kOne);
  const uint32_t max = (1u << bits) - 1;
  const uint32_t scaled = f32::mul(c, f32::from_uint(max));
  // to_fixed16(x / 2^16) = round(x): 24-bit values would not fit 16.16 themselves.
  return static_cast<uint32_t>(f32::to_fixed16(f32::scale(scaled, -16))) & max;
}

}  // namespace

const char* sampler_status_name(SamplerStatus status) {
  switch (status) {
    case SamplerStatus::Done: return "done";
    case SamplerStatus::BadFormat: return "format not sampled by this core";
    case SamplerStatus::BadLayout: return "layout not readable by this core's sampler";
    case SamplerStatus::BadSize: return "bad size";
    case SamplerStatus::BadLevels: return "bad level range";
    case SamplerStatus::BadSlot: return "bad sampler slot";
    case SamplerStatus::BadArgument: return "bad argument";
  }
  return "unknown";
}

uint32_t log2_fixed(uint32_t value, uint32_t frac_bits) {
  if (value <= 1 || frac_bits > 8) return 0;
  const uint32_t n = 31u - static_cast<uint32_t>(__builtin_clz(value));   // value >= 2: clz is defined
  // The mantissa value / 2^n in [1, 2) as Q1.31; each squaring gives one more bit of the fraction.
  uint64_t x = (uint64_t{value} << 31) >> n;
  constexpr uint32_t kGuard = 12;
  const uint32_t bits = frac_bits + kGuard;
  uint64_t fraction = 0;
  for (uint32_t i = 0; i < bits; ++i) {
    x = (x * x) >> 31;
    const uint64_t carry = x >> 32;   // 1 when the square reached 2
    fraction = (fraction << 1) | carry;
    x >>= carry;
  }
  const uint64_t total = (uint64_t{n} << bits) | fraction;
  return static_cast<uint32_t>((total + (uint64_t{1} << (kGuard - 1))) >> kGuard);
}

uint32_t float_to_fixp55(uint32_t f) {
  return float_to_fixed(f, 5, kFixp55Max, 511, 0xC1800000, 512, 0x3FF);
}

uint32_t float_to_fixp88(uint32_t f) { return float_to_fixed(f, 8, 0x42FFFE00, 32767, 0xC3000000, 32768, 0xFFFF); }

bool sampler_reads_layout(const VivGc3dCaps& caps, uint32_t format, Tiling tiling, Halign halign) {
  if (format >= kFormatCount) return false;
  const FormatCode& code = kFormats[format].texture;
  if (!code.present) return false;
  const bool compressed = is_block_compressed(code);
  if (compressed) return tiling == Tiling::Linear;
  if (is_packed_yuv(code) && tiling == Tiling::Linear) return false;   // YUV comes through the YUV tiler
  switch (tiling) {
    case Tiling::Linear: return caps.has(MesaFeature::LinearTextureSupport);
    case Tiling::Tiled: return halign == Halign::Four || caps.has(MesaFeature::TextureHalign);
    case Tiling::SuperTiled: return caps.has(MesaFeature::SupertiledTexture);
    case Tiling::SplitTiled:
    case Tiling::SplitSuperTiled: return caps.has(MesaFeature::TextureHalign);
  }
  return false;
}

SamplerStatus compile_sampler_slot(const VivGc3dCaps& caps, const VivGcSamplerState& s, const VivGcTextureView& v, VivGcSamplerWords* out) {
  if (!sampler_valid(s)) [[unlikely]] return SamplerStatus::BadArgument;
  const ViewCheck c = check_view(caps, v, kTeMaxLevels);
  if (c.status != SamplerStatus::Done) [[unlikely]] return c.status;
  if (v.ts && (!caps.has(MesaFeature::TextureTiledRead) || v.first_level != 0)) [[unlikely]] return SamplerStatus::BadArgument;
  if (v.ts && v.ts_compressed && (!caps.has(MesaFeature::V4Compression) || v.ts_compression_format >= kCompressionFormatNone)) [[unlikely]] {
    return SamplerStatus::BadArgument;
  }
  VivGcSamplerWords o;
  const bool mipmap = s.mip != TexFilter::None;
  const bool npot_clamp = !caps.has(MesaFeature::NonPowerOfTwo) && (!is_power_of_two(v.width) || !is_power_of_two(v.height));
  TexWrap wrap_s = s.wrap_s, wrap_t = s.wrap_t;
  if (v.target == TexTarget::Tex1D) wrap_t = TexWrap::Repeat;   // 1D sampled as 2D, repeating in T
  if (npot_clamp) wrap_s = wrap_t = TexWrap::ClampToEdge;
  TexFilter min = s.min, mag = s.mag;
  if (!caps.halti_at_least(2) && s.compare) min = mag = TexFilter::Nearest;   // depth compare is done in the shader there
  const bool aniso = s.max_anisotropy > 1;
  const bool linear_addressing = v.tiling == Tiling::Linear && !c.compressed;

  o.config0 = kTeSamplerConfig0_Type.place(texture_type(v.target, false)) | kTeSamplerConfig0_Uwrap.place(wrap_code(wrap_s)) |
              kTeSamplerConfig0_Vwrap.place(wrap_code(wrap_t)) | kTeSamplerConfig0_Min.place(filter_code(min)) |
              kTeSamplerConfig0_Mip.place(filter_code(npot_clamp ? TexFilter::None : s.mip)) | kTeSamplerConfig0_Mag.place(filter_code(mag)) |
              (c.code->kind == FormatCodeKind::Base ? kTeSamplerConfig0_Format.place(c.code->code) : 0) |
              (min != TexFilter::Nearest && mag != TexFilter::Nearest ? kTeSamplerConfig0_RoundUv.mask() : 0) |
              kTeSamplerConfig0_AddressingMode.place(linear_addressing ? kTextureAddressingModeLinear : kTextureAddressingModeTiled) |
              kTeSamplerConfig0_Anisotropy.place(aniso ? log2_fixed(s.max_anisotropy, 5) : 0);
  o.size = kTeSamplerSize_Width.place(v.width) | kTeSamplerSize_Height.place(c.base_height);
  o.log_size = kTeSamplerLogSize_Width.place(log2_fixed(v.width, 5)) | kTeSamplerLogSize_Height.place(log2_fixed(c.base_height, 5)) |
               (v.srgb && !c.astc ? kTeSamplerLogSize_Srgb.mask() : 0) | (c.astc ? kTeSamplerLogSize_Astc.mask() : 0) |
               (v.pure_integer ? kTeSamplerLogSize_IntFilter.mask() : 0);
  // The LOD range in 5.5: the sampler's range shifted to the view's first level and clamped to the view; MAX >= 1 when the filters
  // differ (so that the hardware computes a LOD and the min filter is used: GC3000).
  const uint32_t view_min = v.first_level << 5, view_max = c.last << 5;
  const uint32_t ss_min = mipmap && !npot_clamp ? float_to_fixp55(clamp_float(s.min_lod, f32::kZero, kFixp55Max)) : 0;
  const uint32_t ss_max = mipmap && !npot_clamp ? float_to_fixp55(clamp_float(s.max_lod, f32::kZero, kFixp55Max)) : 0;
  const uint32_t max_floor = min != mag ? 1 : 0;
  uint32_t max_lod = ss_max + view_min < view_max ? ss_max + view_min : view_max;
  max_lod = max_lod > max_floor ? max_lod : max_floor;
  uint32_t min_lod = ss_min + view_min > view_min ? ss_min + view_min : view_min;
  min_lod = min_lod < max_lod ? min_lod : max_lod;
  const bool bias = !f32::is_zero(s.lod_bias) && mipmap;
  o.lod_config = (bias ? kTeSamplerLodConfig_BiasEnable.mask() : 0) | kTeSamplerLodConfig_Bias.place(float_to_fixp55(s.lod_bias)) |
                 kTeSamplerLodConfig_Max.place(max_lod) | kTeSamplerLodConfig_Min.place(min_lod);
  o.config_3d = kTeSampler3dConfig_Depth.place(c.base_depth) | kTeSampler3dConfig_LogDepth.place(log2_fixed(c.base_depth, 5)) |
                kTeSampler3dConfig_Wrap.place(wrap_code(s.wrap_r));
  o.config1 = view_config1(c, v) | (s.seamless_cube_map ? kTeSamplerConfig1_SeamlessCubeMap.mask() : 0);
  o.astc0 = view_astc0(c, v);
  o.baselod = (s.compare ? kNteSamplerBaselod_CompareEnable.mask() : 0) | kNteSamplerBaselod_CompareFunc.place(s.compare_func);
  o.linear_stride = linear_addressing ? v.stride : 0;
  o.lod_count = v.level_count;
  for (uint32_t i = 0; i < v.level_count; ++i) o.lod_address[i] = v.level_address[i];
  if (v.ts) {
    o.ts = true;
    o.config1 |= kTeSamplerConfig1_UseTs.mask() | kTeSamplerConfig1_TsMode.place(uint32_t(v.ts_mode));
    o.ts_config = kTsSamplerConfig_Enable.mask() | (v.ts_bpp64 ? kTsSamplerConfig_64bppFormat.mask() : 0) |
                  (v.ts_compressed ? kTsSamplerConfig_Compression.mask() | kTsSamplerConfig_CompressionFormat.place(v.ts_compression_format)
                                   : 0);
    o.ts_status_base = v.ts_address;
    o.ts_clear_value = static_cast<uint32_t>(v.ts_clear_value);
    o.ts_clear_value2 = static_cast<uint32_t>(v.ts_clear_value >> 32);
    o.ts_surface_base = v.level_address[0];
  }
  *out = o;
  return SamplerStatus::Done;
}

uint32_t sampler_slot_count(const VivGc3dCaps& caps) { return caps.halti_at_least(1) ? kNteSlots : kTeSlots; }
uint32_t vertex_sampler_base(const VivGc3dCaps& caps) { return caps.halti_at_least(1) ? kNteVertexBase : kTeVertexBase; }

bool emit_sampler_slots(VivGcCommandWriter& w, const VivGc3dCaps& caps, ArrayView<const VivGcSamplerSlot> slots) {
  if (caps.halti_at_least(5)) [[unlikely]] return refuse(w);
  const bool nte = caps.halti_at_least(1);
  const uint32_t count = sampler_slot_count(caps);
  for (const VivGcSamplerSlot& s : slots) {
    if (s.slot >= count) [[unlikely]] return refuse(w);
    if (!nte && caps.model == kModelGc400 && s.slot >= kTeVertexBase) [[unlikely]] return refuse(w);   // GC400: no vertex samplers
    if (s.active && s.words.ts && s.slot >= kTsSamplerSlots) [[unlikely]] return refuse(w);
    if (s.active && s.words.lod_count > kTeMaxLevels) [[unlikely]] return refuse(w);
  }
  const bool astc = caps.has(MesaFeature::TextureAstc);
  for (const VivGcSamplerSlot& s : slots) {
    const uint32_t i = s.slot;
    if (!s.active) {
      w.load_state(nte ? kNteSamplerConfig0.at(i) : kTeSamplerConfig0.at(i), 0);
      continue;
    }
    const VivGcSamplerWords& o = s.words;
    if (nte) {
      w.load_state(kNteSamplerConfig0.at(i), o.config0);
      w.load_state(kNteSamplerSize.at(i), o.size);
      w.load_state(kNteSamplerLogSize.at(i), o.log_size);
      w.load_state(kNteSamplerLodConfig.at(i), o.lod_config);
      w.load_state(kNteSampler3dConfig.at(i), o.config_3d);
      w.load_state(kNteSamplerConfig1.at(i), o.config1);
      if (astc) w.load_state(kNteSamplerAstc0.at(i), o.astc0);
      w.load_state(kNteSamplerBaselod.at(i), o.baselod);
      w.load_state(kNteSamplerLinearStride.at(i, 0), o.linear_stride);
      if (o.lod_count != 0) w.load_states(kNteSamplerAddrLod.at(i, 0), ArrayView<const uint32_t>(o.lod_address, o.lod_count));
    } else {
      w.load_state(kTeSamplerConfig0.at(i), o.config0);
      w.load_state(kTeSamplerSize.at(i), o.size);
      w.load_state(kTeSamplerLogSize.at(i), o.log_size);
      w.load_state(kTeSamplerLodConfig.at(i), o.lod_config);
      w.load_state(kTeSampler3dConfig.at(i), o.config_3d);
      w.load_state(kTeSamplerConfig1.at(i), o.config1);
      if (astc) w.load_state(kTeSamplerAstc0.at(i), o.astc0);
      w.load_state(kTeSamplerLinearStride.at(i, 0), o.linear_stride);
      // TE LOD addresses are 0x40 apart per level: one state each.
      for (uint32_t lod = 0; lod < o.lod_count; ++lod) w.load_state(kTeSamplerLodAddr.at(i, lod), o.lod_address[lod]);
    }
    if (o.ts) {
      w.load_state(kTsSamplerConfig.at(i), o.ts_config);
      w.load_state(kTsSamplerStatusBase.at(i), o.ts_status_base);
      w.load_state(kTsSamplerClearValue.at(i), o.ts_clear_value);
      w.load_state(kTsSamplerClearValue2.at(i), o.ts_clear_value2);
      w.load_state(kTsSamplerSurfaceBase.at(i), o.ts_surface_base);
    } else if (i < kTsSamplerSlots && caps.has(MesaFeature::TextureTiledRead)) {
      w.load_state(kTsSamplerConfig.at(i), 0);
    }
  }
  return w.ok();
}

SamplerStatus build_descriptor(const VivGc3dCaps& caps, const VivGcSamplerState& s, const VivGcTextureView& v, ArrayView<uint32_t> d) {
  if (d.size() < kDescriptorWords) [[unlikely]] return SamplerStatus::BadArgument;
  if (!caps.halti_at_least(5)) [[unlikely]] return SamplerStatus::BadArgument;
  if (!sampler_valid(s)) [[unlikely]] return SamplerStatus::BadArgument;
  const ViewCheck c = check_view(caps, v, kDescriptorLevels);
  if (c.status != SamplerStatus::Done) [[unlikely]] return c.status;
  const uint32_t msaa_x = v.samples > 1 ? 2 : 1, msaa_y = v.samples > 2 ? 2 : 1;
  const uint64_t width = uint64_t{v.width} * msaa_x, height = uint64_t{c.base_height} * msaa_y;
  if (width > 0xFFFF || height > 0xFFFF) [[unlikely]] return SamplerStatus::BadSize;
  (void)d.fill(0);
  auto set = [&d](uint32_t byte_offset, uint32_t value) { d[byte_offset / 4] = value; };
  const bool linear_addressing = v.tiling == Tiling::Linear && !c.compressed;
  for (uint32_t i = 0; i < v.level_count; ++i) set(texdesc::kLodAddr.at(i), v.level_address[i]);
  set(texdesc::kConfig0, (c.code->kind == FormatCodeKind::Base ? kTeSamplerConfig0_Format.place(c.code->code) : 0) |
                             kTeSamplerConfig0_Type.place(texture_type(v.target, true)) |
                             (linear_addressing ? kTeSamplerConfig0_AddressingMode.place(kTextureAddressingModeLinear) : 0));
  set(texdesc::kConfig1, view_config1(c, v) | (s.seamless_cube_map ? kTeSamplerConfig1_SeamlessCubeMap.mask() : 0));
  set(texdesc::kConfig2, kConfig2Base | (v.signed_int_bits == 8 ? kTeSamplerConfig2SignedInt8 : 0) |
                             (v.signed_int_bits == 16 ? kTeSamplerConfig2SignedInt16 : 0));
  set(texdesc::kLinearStride, v.stride);
  set(texdesc::kVolume, log2_fixed(c.base_depth, 8));
  set(texdesc::kSlice, v.layer_stride);
  set(texdesc::kConfig3, v.samples > 1 ? kTeSamplerConfig3Msaa : 0);
  set(texdesc::k3dConfig, kTeSampler3dConfig_Depth.place(c.base_depth));
  set(texdesc::kAstc0, view_astc0(c, v));
  set(texdesc::kBaselod, kNteSamplerBaselod_Baselod.place(v.first_level) | kNteSamplerBaselod_Maxlod.place(c.last));
  set(texdesc::kLogSizeExt, uint32_t{log2_fixed(static_cast<uint32_t>(width), 8)} | (log2_fixed(static_cast<uint32_t>(height), 8) << 16));
  set(texdesc::kSize, kTeSamplerSize_Width.place(static_cast<uint32_t>(width)) | kTeSamplerSize_Height.place(static_cast<uint32_t>(height)));
  set(texdesc::kLogSize, kTeSamplerLogSize_Width.place(log2_fixed(static_cast<uint32_t>(width), 5)) |
                             kTeSamplerLogSize_Height.place(log2_fixed(static_cast<uint32_t>(height), 5)) |
                             (v.srgb && !c.astc ? kTeSamplerLogSize_Srgb.mask() : 0) | (c.astc ? kTeSamplerLogSize_Astc.mask() : 0));
  // Border colour: a depth view keeps the depth, quantised to its storage precision, in red; colour views a packed A8R8G8B8 word and the
  // four floats.
  if (v.depth_format) {
    set(texdesc::kBorderColor, 0x01000000);
    set(texdesc::kBorderColorR, unorm_bits(s.border[0], v.depth16 ? 16 : 24));
  } else {
    set(texdesc::kBorderColor, unorm8(s.border[3]) << 24 | unorm8(s.border[0]) << 16 | unorm8(s.border[1]) << 8 | unorm8(s.border[2]));
    set(texdesc::kBorderColorR, s.border[0]);
    set(texdesc::kBorderColorG, s.border[1]);
    set(texdesc::kBorderColorB, s.border[2]);
    set(texdesc::kBorderColorA, s.border[3]);
  }
  return SamplerStatus::Done;
}

SamplerStatus compile_descriptor_slot(const VivGc3dCaps& caps, const VivGcDescriptorSlot& slot, VivGcDescriptorSampWords* out) {
  const VivGcSamplerState& s = slot.sampler;
  const VivGcTextureView& v = slot.view;
  if (slot.slot >= kDescriptorSlots || (slot.descriptor_address % kDescriptorAlign) != 0) [[unlikely]] return SamplerStatus::BadSlot;
  if (!sampler_valid(s)) [[unlikely]] return SamplerStatus::BadArgument;
  if (v.ts_mode == TsMode::Mode256B && !caps.has(MesaFeature::Cache128b256bperline)) [[unlikely]] return SamplerStatus::BadArgument;
  VivGcDescriptorSampWords o;
  const TexWrap wrap_t = v.target == TexTarget::Tex1D ? TexWrap::Repeat : s.wrap_t;
  // Depth and stencil views do not filter between levels: a LINEAR mip filter becomes NEAREST.
  const TexFilter mip = s.mip == TexFilter::Linear && (v.depth_format || v.stencil) ? TexFilter::Nearest : s.mip;
  o.ctrl0 = kNteDescriptorSampCtrl0_Uwrap.place(wrap_code(s.wrap_s)) | kNteDescriptorSampCtrl0_Vwrap.place(wrap_code(wrap_t)) |
            kNteDescriptorSampCtrl0_Wwrap.place(wrap_code(s.wrap_r)) | kNteDescriptorSampCtrl0_Min.place(filter_code(s.min)) |
            kNteDescriptorSampCtrl0_Mip.place(filter_code(mip)) | kNteDescriptorSampCtrl0_Mag.place(filter_code(s.mag)) |
            (s.compare ? kNteDescriptorSampCtrl0_CompareEnable.mask() : 0) | kNteDescriptorSampCtrl0_CompareFunc.place(s.compare_func) |
            kNteDescriptorSampCtrl0_Unk21.mask() | (v.pure_integer ? kNteDescriptorSampCtrl0_IntFilter.mask() : 0) |
            kNteDescriptorSampCtrl0_DepthStencilMode.place(v.stencil ? kNteDescriptorSampCtrl0_DepthStencilMode_Stencil
                                                                      : kNteDescriptorSampCtrl0_DepthStencilMode_Depth);
  o.ctrl1 = kNteDescriptorSampCtrl1_Unk1.mask() | (v.srgb ? kNteDescriptorSampCtrl1_Srgb.mask() : 0);
  const uint32_t min_lod = float_to_fixp88(clamp_float(s.min_lod, kLodLimit88Low, kLodLimit88High));
  const uint32_t max_lod = float_to_fixp88(clamp_float(s.max_lod, kLodLimit88Low, kLodLimit88High));
  // MAX at least 4 (1/64 of a level in 8.8) when the filters differ; comparisons in signed 8.8.
  const int32_t max_signed = static_cast<int16_t>(max_lod);
  const uint32_t max_final = s.min != s.mag && max_signed < 4 ? 4 : max_lod;
  o.lod_minmax = kNteDescriptorSampLodMinmax_Max.place(max_final) | kNteDescriptorSampLodMinmax_Min.place(min_lod);
  o.lod_bias = kNteDescriptorSampLodBias_Bias.place(float_to_fixp88(s.lod_bias)) |
               (!f32::is_zero(s.lod_bias) ? kNteDescriptorSampLodBias_Enable.mask() : 0);
  o.anisotropy = s.max_anisotropy > 1 ? log2_fixed(s.max_anisotropy, 8) : 0;
  o.tx_ctrl = (v.ts ? kNteDescriptorTxCtrl_TsEnable.mask() : 0) | kNteDescriptorTxCtrl_TsMode.place(uint32_t(v.ts_mode)) |
              kNteDescriptorTxCtrl_TsIndex.place(slot.slot) | (v.ts && v.ts_compressed ? kNteDescriptorTxCtrl_Compression.mask() : 0) |
              (v.ts_mode == TsMode::Mode128B ? kNteDescriptorTxCtrl_128bTile.mask() : 0);
  *out = o;
  return SamplerStatus::Done;
}

bool emit_descriptor_slots(VivGcCommandWriter& w, const VivGc3dCaps& caps, ArrayView<const VivGcDescriptorSlot> slots) {
  if (!caps.halti_at_least(5)) [[unlikely]] return refuse(w);
  for (const VivGcDescriptorSlot& s : slots) {
    VivGcDescriptorSampWords o;
    if (compile_descriptor_slot(caps, s, &o) != SamplerStatus::Done) [[unlikely]] return refuse(w);
  }
  for (const VivGcDescriptorSlot& s : slots) {
    VivGcDescriptorSampWords o;
    (void)compile_descriptor_slot(caps, s, &o);   // checked above
    const uint32_t i = s.slot;
    w.load_state(kNteDescriptorAddr.at(i), s.descriptor_address);
    w.load_state(kNteDescriptorTxCtrl.at(i), o.tx_ctrl);
    w.load_state(kNteDescriptorSampCtrl0.at(i), o.ctrl0);
    w.load_state(kNteDescriptorSampCtrl1.at(i), o.ctrl1);
    w.load_state(kNteDescriptorSampLodMinmax.at(i), o.lod_minmax);
    w.load_state(kNteDescriptorSampLodBias.at(i), o.lod_bias);
    w.load_state(kNteDescriptorSampAnisotropy.at(i), o.anisotropy);
  }
  for (const VivGcDescriptorSlot& s : slots) {
    w.load_state(kNteDescriptorInvalidate, kNteDescriptorInvalidate_Unk29.mask() | kNteDescriptorInvalidate_Idx.place(s.slot));
  }
  return w.ok();
}

bool emit_sampler_bases(VivGcCommandWriter& w, const VivGc3dCaps& caps, uint32_t pixel_samplers) {
  const bool unified = caps.unified_samplers || caps.has(MesaFeature::UnifiedSamplers);
  if (unified && pixel_samplers > kNteSlots) [[unlikely]] return refuse(w);
  w.load_state(kPsSamplerBase, 0);
  w.load_state(kVsSamplerBase, unified ? pixel_samplers : kVsSamplerBaseSplit);
  return w.ok();
}

}  // namespace hardware::viv_gc

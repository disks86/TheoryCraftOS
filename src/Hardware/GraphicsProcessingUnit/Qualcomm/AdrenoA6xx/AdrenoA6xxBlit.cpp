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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxBlit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

namespace hardware::adreno_a6xx {

using adreno_cs::WriterError;
using formats::ChannelKind;
using formats::HwChannels;
namespace fmt6 = formats::fmt6;

namespace {

constexpr uint8_t kPixelOpBlending = 1;            // a6xx_a2d_pixel_op
constexpr uint8_t kFactorZero = 0, kFactorOne = 1;  // adreno_rb_blend_factor
constexpr uint32_t kCoordMax = 0x3fff;             // 14-bit destination coordinates
constexpr uint32_t kSrcSizeMax = 0x7fff;           // 15-bit source width / height
constexpr uint8_t kBlitOpScale = 3;                // cp_blit_cmd

uint32_t max_width(const HwChannels& c) {
  uint32_t m = 0;
  for (uint8_t b : c.bits) m = b > m ? b : m;
  return m;
}

bool is_z24s8(uint8_t code) { return code == fmt6::kZ24_UNORM_S8_UINT || code == fmt6::kZ24_UNORM_S8_UINT_AS_R8G8B8A8; }

// The IFMT by the widest channel (see the header).
Optional<Ifmt2d> plain_ifmt(const HwChannels& c, bool srgb) {
  const uint32_t w = max_width(c);
  const bool integer = c.kind == ChannelKind::Uint || c.kind == ChannelKind::Sint;
  const bool normalized = c.kind == ChannelKind::Unorm || c.kind == ChannelKind::Snorm;
  if (srgb) {
    if (c.kind != ChannelKind::Unorm || w != 8) [[unlikely]] return {};
    return Ifmt2d::Unorm8Srgb;
  }
  if (w <= 8 && (integer || normalized)) return integer ? Ifmt2d::Int8 : Ifmt2d::Unorm8;
  if (w <= 11) {
    if (integer) return Ifmt2d::Int16;
    if (normalized || c.kind == ChannelKind::Float) return Ifmt2d::Float16;
    return {};
  }
  if (w == 16) {
    if (c.kind == ChannelKind::Float) return Ifmt2d::Float16;
    if (integer) return Ifmt2d::Int16;
    if (normalized) return Ifmt2d::Float32;
    return {};
  }
  if (w == 32) {
    if (integer) return Ifmt2d::Int32;
    if (normalized || c.kind == ChannelKind::Float) return Ifmt2d::Float32;
  }
  return {};
}

OutputType2d output_type(const HwChannels& c) {
  return c.kind == ChannelKind::Uint ? OutputType2d::Uint : c.kind == ChannelKind::Sint ? OutputType2d::Sint : OutputType2d::Float;
}

bool half_precision_source(const HwChannels* c) {
  if (c == nullptr) return false;
  return c->kind == ChannelKind::Float && max_width(*c) <= 16;   // 16-bit floats and 11_11_10
}

constexpr bool fits_bits(uint32_t v, uint32_t bits) { return bits >= 32 || v < (uint32_t{1} << bits); }

// Sign-extends a `bits`-wide two's complement code.
constexpr int64_t sign_extend(uint32_t v, uint32_t bits) {
  const uint64_t m = uint64_t{1} << (bits - 1);
  return static_cast<int64_t>((uint64_t{v} ^ m)) - static_cast<int64_t>(m);
}

bool rect_ok(const BlitRect& r) {
  return r.w != 0 && r.h != 0 && r.x <= kCoordMax && r.y <= kCoordMax && r.w - 1 <= kCoordMax - r.x && r.h - 1 <= kCoordMax - r.y;
}

constexpr uint32_t xy(uint32_t x, uint32_t y) { return (x & 0x3fff) | ((y & 0x3fff) << 16); }

bool surface_ok(const BlitSurface& s, bool destination) {
  using namespace reg::gpu;
  const uint32_t pitch_field = destination ? kRbA2dDestBufferPitch_Value.bits : kTpl1A2dSrcTexturePitch_Pitch.bits;
  bool ok = s.base != 0 && (s.base & 63) == 0 && s.pitch != 0 && (s.pitch & 63) == 0 && fits_bits(s.pitch >> 6, pitch_field);
  ok &= s.samples_log2 <= 3 && s.swap <= 3 && (s.tile_mode == kTile6Linear || s.tile_mode == kTile6_2 || s.tile_mode == kTile6_3);
  if (s.flag_base != 0) {
    ok &= (s.flag_base & 63) == 0 && (s.flag_pitch & 63) == 0;
    ok &= destination ? fits_bits(s.flag_pitch >> 6, kRbA2dDestFlagBufferPitch_Pitch.bits) &&
                            (s.flag_array_pitch & 127) == 0 && fits_bits(s.flag_array_pitch >> 7, kRbA2dDestFlagBufferPitch_ArrayPitch.bits)
                      : fits_bits(s.flag_pitch >> 6, kTpl1A2dSrcTextureFlagPitch_Value.bits);
  }
  return ok;
}

struct PixelSetup {
  uint32_t blt_cntl = 0;
  uint32_t output_info = 0;
  uint32_t pixel_cntl = 0;
};

// Steps 2-4 for a destination format.
bool pixel_setup(const BlitSurface& dst, bool fill, const HwChannels* source, Aspect aspect, PixelSetup* out) {
  using namespace reg::gpu;
  const HwChannels* c = hw_channels(dst.format);
  if (c == nullptr) [[unlikely]] return false;
  const Optional<Ifmt2d> ifmt = fill ? blit_ifmt(dst.format, dst.srgb) : blit_ifmt_for_copy(dst.format, dst.srgb);
  if (!ifmt) [[unlikely]] return false;
  if (aspect != Aspect::All && !is_z24s8(dst.format)) [[unlikely]] return false;
  const bool src_yuv = !fill && dst.format == fmt6::kZ24_UNORM_S8_UINT_AS_R8G8B8A8;
  const uint32_t cntl = kRbA2dBltCntl_SolidColor.place(fill) | kRbA2dBltCntl_ColorFormat.place(dst.format) | kRbA2dBltCntl_IsSrcYuv.place(src_yuv) |
                        kRbA2dBltCntl_Mask.place(0xf) | kRbA2dBltCntl_Ifmt.place(static_cast<uint32_t>(*ifmt));
  // 11.9 step 3: 10_10_10_2_UNORM_DEST is written as 16_16_16_16_FLOAT.
  const uint8_t out_format = dst.format == fmt6::k10_10_10_2_UNORM_DEST ? fmt6::k16_16_16_16_FLOAT : dst.format;
  const OutputType2d type = is_z24s8(dst.format) ? OutputType2d::Float : output_type(*c);
  const uint32_t info = kSpA2dOutputInfo_HalfPrecision.place(half_precision_source(fill ? c : source)) |
                        kSpA2dOutputInfo_IfmtType.place(static_cast<uint32_t>(type)) | kSpA2dOutputInfo_ColorFormat.place(out_format) |
                        kSpA2dOutputInfo_Srgb.place(dst.srgb) | kSpA2dOutputInfo_Mask.place(0xf);
  uint32_t pixel = 0;
  // Z24S8 keeps the other aspect by blending: depth lives in the colour channels, stencil in alpha.
  if (aspect == Aspect::DepthOnly) {
    pixel = kRbA2dPixelCntl_PixelOp.place(kPixelOpBlending) | kRbA2dPixelCntl_ColorSrcFactor.place(kFactorOne) |
            kRbA2dPixelCntl_ColorDstFactor.place(kFactorZero) | kRbA2dPixelCntl_AlphaSrcFactor.place(kFactorZero) |
            kRbA2dPixelCntl_AlphaDstFactor.place(kFactorOne);
  } else if (aspect == Aspect::StencilOnly) {
    pixel = kRbA2dPixelCntl_PixelOp.place(kPixelOpBlending) | kRbA2dPixelCntl_ColorSrcFactor.place(kFactorZero) |
            kRbA2dPixelCntl_ColorDstFactor.place(kFactorOne) | kRbA2dPixelCntl_AlphaSrcFactor.place(kFactorOne) |
            kRbA2dPixelCntl_AlphaDstFactor.place(kFactorZero);
  }
  out->blt_cntl = cntl;
  out->output_info = info;
  out->pixel_cntl = pixel;
  return true;
}

void write_setup(StreamWriter& out, const PixelSetup& s) {
  using namespace reg::gpu;
  out.write_register(kRbA2dBltCntl, s.blt_cntl);
  out.write_register(kGrasA2dBltCntl, s.blt_cntl);
  out.write_register(kSpA2dOutputInfo, s.output_info);
  out.write_register(kRbA2dPixelCntl, s.pixel_cntl);
}

void write_destination(StreamWriter& out, const BlitSurface& d) {
  using namespace reg::gpu;
  out.write_register(kRbA2dDestBufferInfo, kRbA2dDestBufferInfo_ColorFormat.place(d.format) | kRbA2dDestBufferInfo_TileMode.place(d.tile_mode) |
                                               kRbA2dDestBufferInfo_ColorSwap.place(d.swap) | kRbA2dDestBufferInfo_Flags.place(d.flag_base != 0) |
                                               kRbA2dDestBufferInfo_Srgb.place(d.srgb) | kRbA2dDestBufferInfo_Samples.place(d.samples_log2));
  out.write_register64(kRbA2dDestBufferBase, d.base);
  out.write_register(kRbA2dDestBufferPitch, kRbA2dDestBufferPitch_Value.place(d.pitch >> kRbA2dDestBufferPitch_ValueShr));
  out.write_register64(kRbA2dDestFlagBufferBase, d.flag_base);
  out.write_register(kRbA2dDestFlagBufferPitch, kRbA2dDestFlagBufferPitch_Pitch.place(d.flag_pitch >> kRbA2dDestFlagBufferPitch_PitchShr) |
                                                    kRbA2dDestFlagBufferPitch_ArrayPitch.place(d.flag_array_pitch >> kRbA2dDestFlagBufferPitch_ArrayPitchShr));
}

void write_source(StreamWriter& out, const BlitSurface& s, bool filter, bool average) {
  using namespace reg::gpu;
  out.write_register(kTpl1A2dSrcTextureInfo, kTpl1A2dSrcTextureInfo_ColorFormat.place(s.format) | kTpl1A2dSrcTextureInfo_TileMode.place(s.tile_mode) |
                                                 kTpl1A2dSrcTextureInfo_ColorSwap.place(s.swap) | kTpl1A2dSrcTextureInfo_Flags.place(s.flag_base != 0) |
                                                 kTpl1A2dSrcTextureInfo_Srgb.place(s.srgb) | kTpl1A2dSrcTextureInfo_Samples.place(s.samples_log2) |
                                                 kTpl1A2dSrcTextureInfo_Filter.place(filter) | kTpl1A2dSrcTextureInfo_SamplesAverage.place(average));
  out.write_register(kTpl1A2dSrcTextureSize, kTpl1A2dSrcTextureSize_Width.place(s.width) | kTpl1A2dSrcTextureSize_Height.place(s.height));
  out.write_register64(kTpl1A2dSrcTextureBase, s.base);
  out.write_register(kTpl1A2dSrcTexturePitch, kTpl1A2dSrcTexturePitch_Pitch.place(s.pitch >> kTpl1A2dSrcTexturePitch_PitchShr));
  out.write_register64(kTpl1A2dSrcTextureFlagBase, s.flag_base);
  out.write_register(kTpl1A2dSrcTextureFlagPitch, kTpl1A2dSrcTextureFlagPitch_Value.place(s.flag_pitch >> kTpl1A2dSrcTextureFlagPitch_ValueShr));
}

void write_destination_rect(StreamWriter& out, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  using namespace reg::gpu;
  out.write_register(kGrasA2dDestTl, xy(x, y));
  out.write_register(kGrasA2dDestBr, xy(x + w - 1, y + h - 1));
}

void write_source_rect(StreamWriter& out, const BlitRect& r) {
  using namespace reg::gpu;
  const uint32_t rect[4] = {kGrasA2dSrcXmin_Value.place(r.x), kGrasA2dSrcXmax_Value.place(r.x + r.w - 1), kGrasA2dSrcYmin_Value.place(r.y),
                            kGrasA2dSrcYmax_Value.place(r.y + r.h - 1)};
  out.write_registers(kGrasA2dSrcXmin, ArrayView<const uint32_t>(rect, 4));
}

// Step 8.
void run_blit(StreamWriter& out, const tables::DeviceProperties& properties) {
  emit_event(out, Event::DebugLabel);
  emit_blit_begin_quirks(out, properties);
  out.packet(adreno_cs::op::kCpBlit, {kBlitOpScale});
  emit_blit_end_quirks(out, properties);
}

}  // namespace

const HwChannels* hw_channels(uint8_t fmt6_code) {
  for (const HwChannels& c : formats::kHwChannels) {
    if (c.code == fmt6_code) return &c;
  }
  return nullptr;
}

Optional<Ifmt2d> blit_ifmt(uint8_t code, bool srgb) {
  if (is_z24s8(code)) return srgb ? Optional<Ifmt2d>{} : Optional<Ifmt2d>{Ifmt2d::Unorm8};
  const HwChannels* c = hw_channels(code);
  if (c == nullptr || c->kind == ChannelKind::Other || c->kind == ChannelKind::Fixed) [[unlikely]] return {};
  return plain_ifmt(*c, srgb);
}

Optional<Ifmt2d> blit_ifmt_for_copy(uint8_t code, bool srgb) {
  if (code == fmt6::k9_9_9_E5_FLOAT) return srgb ? Optional<Ifmt2d>{} : Optional<Ifmt2d>{Ifmt2d::Float16};
  return blit_ifmt(code, srgb);
}

uint32_t ratio_to_f32_bits(int64_t numerator, uint64_t denominator) {
  if (numerator == 0 || denominator == 0) return 0;
  const uint32_t sign = numerator < 0 ? 0x80000000u : 0;
  const uint64_t m = numerator < 0 ? uint64_t{0} - static_cast<uint64_t>(numerator) : static_cast<uint64_t>(numerator);
  // 25 significant bits of m / d (24 kept, one for rounding) and a sticky bit, by long division. The remainder stays below d, so doubling it
  // fits in 64 bits for every d below 2^63.
  uint64_t q = m / denominator, r = m % denominator;
  int32_t exponent;
  bool sticky = false;
  if (q != 0) {
    exponent = 63 - __builtin_clzll(q);
    if (exponent > 24) {
      const uint32_t drop = static_cast<uint32_t>(exponent - 24);
      sticky = (q & ((uint64_t{1} << drop) - 1)) != 0;
      q >>= drop;
    } else {
      for (int32_t i = exponent; i < 24; ++i) {
        r <<= 1;
        const bool bit = r >= denominator;
        r -= bit ? denominator : 0;
        q = (q << 1) | bit;
      }
    }
  } else {
    exponent = 0;
    do {   // find the first set fraction bit
      --exponent;
      r <<= 1;
    } while (r < denominator);
    r -= denominator;
    q = 1;
    for (int32_t i = 0; i < 24; ++i) {
      r <<= 1;
      const bool bit = r >= denominator;
      r -= bit ? denominator : 0;
      q = (q << 1) | bit;
    }
  }
  sticky |= r != 0;
  // q holds 25 bits: 24 of mantissa and the round bit. Round to nearest, ties to even.
  uint64_t mantissa = q >> 1;
  const bool round = (q & 1) != 0;
  mantissa += round & (sticky | ((mantissa & 1) != 0));
  if (mantissa == (uint64_t{1} << 24)) {
    mantissa >>= 1;
    ++exponent;
  }
  // m <= 2^63 and d >= 1 keep the exponent inside the normal range of a float (|exponent| <= 63).
  return sign | (static_cast<uint32_t>(exponent + 127) << 23) | static_cast<uint32_t>(mantissa & 0x7fffff);
}

uint16_t ratio_to_f16_bits_rtz(int64_t numerator, uint64_t denominator) {
  if (numerator == 0 || denominator == 0) return 0;
  const uint16_t sign = numerator < 0 ? 0x8000 : 0;
  const uint64_t m = numerator < 0 ? uint64_t{0} - static_cast<uint64_t>(numerator) : static_cast<uint64_t>(numerator);
  // Below 2^-14 the value is subnormal: units of 2^-24, truncated.
  if (m < (denominator >> 14) || (m << 14) / denominator == 0) {
    if (m > (UINT64_MAX >> 24)) return static_cast<uint16_t>(sign | 0x03ff);
    return static_cast<uint16_t>(sign | static_cast<uint16_t>((m << 24) / denominator));
  }
  uint64_t q = m / denominator, r = m % denominator;
  int32_t exponent;
  if (q != 0) {
    exponent = 63 - __builtin_clzll(q);
    if (exponent > 15) return static_cast<uint16_t>(sign | 0x7bff);   // the largest finite value (toward zero)
    for (int32_t i = exponent; i < 10; ++i) {
      r <<= 1;
      const bool bit = r >= denominator;
      r -= bit ? denominator : 0;
      q = (q << 1) | bit;
    }
    if (exponent > 10) q >>= exponent - 10;
  } else {
    exponent = 0;
    do {
      --exponent;
      r <<= 1;
    } while (r < denominator);
    r -= denominator;
    q = 1;
    for (int32_t i = 0; i < 10; ++i) {
      r <<= 1;
      const bool bit = r >= denominator;
      r -= bit ? denominator : 0;
      q = (q << 1) | bit;
    }
  }
  return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exponent + 15) << 10) | static_cast<uint32_t>(q & 0x3ff));
}

Optional<ChannelValues> blit_clear_value(uint8_t code, bool srgb, const ChannelValues& codes) {
  ChannelValues out;
  if (is_z24s8(code)) {
    if (srgb || !fits_bits(codes.value[0], 24) || !fits_bits(codes.value[1], 8)) [[unlikely]] return {};
    // Cleared as R8G8B8A8 through UNORM8: the depth code's bytes, then the stencil.
    out.value[0] = codes.value[0];
    out.value[1] = codes.value[0] >> 8;
    out.value[2] = codes.value[0] >> 16;
    out.value[3] = codes.value[1];
    return out;
  }
  const HwChannels* c = hw_channels(code);
  const Optional<Ifmt2d> ifmt = blit_ifmt(code, srgb);
  if (c == nullptr || !ifmt) [[unlikely]] return {};
  for (uint32_t i = 0; i < c->channels; ++i) {
    const uint32_t bits = c->bits[i];
    const uint32_t v = codes.value[i];
    const bool float_channel = c->kind == ChannelKind::Float;
    if (!fits_bits(v, float_channel && bits < 32 ? 16 : bits)) [[unlikely]] return {};
    const uint64_t max = (uint64_t{1} << bits) - 1;
    switch (*ifmt) {
      case Ifmt2d::Unorm8:
      case Ifmt2d::Unorm8Srgb:
        if (c->kind == ChannelKind::Snorm) {
          out.value[i] = static_cast<uint32_t>(sign_extend(v, bits));   // an 8-bit SNORM code, sign-extended
        } else {
          out.value[i] = static_cast<uint32_t>((uint64_t{v} * 255 * 2 + max) / (2 * max));   // the code widened to 8 bits, rounded
        }
        break;
      case Ifmt2d::Float16:
        if (float_channel) {
          out.value[i] = v;
        } else if (c->kind == ChannelKind::Snorm) {
          int64_t s = sign_extend(v, bits);
          const int64_t limit = static_cast<int64_t>((uint64_t{1} << (bits - 1)) - 1);
          s = s < -limit ? -limit : s;
          out.value[i] = ratio_to_f16_bits_rtz(s, static_cast<uint64_t>(limit));
        } else {
          out.value[i] = ratio_to_f16_bits_rtz(v, max);
        }
        break;
      case Ifmt2d::Float32:
        if (float_channel) {
          out.value[i] = v;
        } else if (c->kind == ChannelKind::Snorm) {
          int64_t s = sign_extend(v, bits);
          const int64_t limit = static_cast<int64_t>((uint64_t{1} << (bits - 1)) - 1);
          s = s < -limit ? -limit : s;
          out.value[i] = ratio_to_f32_bits(s, static_cast<uint64_t>(limit));
        } else {
          out.value[i] = ratio_to_f32_bits(v, max);
        }
        break;
      case Ifmt2d::Snorm8:
      case Ifmt2d::Int8:
      case Ifmt2d::Int16:
      case Ifmt2d::Int32:
        out.value[i] = c->kind == ChannelKind::Sint && bits < 32 ? static_cast<uint32_t>(sign_extend(v, bits)) : v;
        break;
    }
  }
  return out;
}

void emit_blit_prologue(StreamWriter& out, const StreamDevice& device, const EventTarget& target) {
  if (!out.ok()) [[unlikely]] return;
  Barrier b;
  b.ccu_color_clean = b.ccu_depth_clean = b.ccu_color_invalidate = b.ccu_depth_invalidate = true;
  emit_barrier(out, b, target);
  adreno_cs::set_render_mode(out, adreno_cs::enums::a6xx_marker::kRm6Blit2dscale, false);
  emit_ccu_placement(out, device.gmem, CcuMode::Sysmem, false);
}

void emit_blit_fill(StreamWriter& out, const StreamDevice& device, const BlitSurface& dst, const BlitRect& rect, const ChannelValues& codes,
                    Aspect aspect) {
  using namespace reg::gpu;
  if (!out.ok()) [[unlikely]] return;
  PixelSetup setup;
  const Optional<ChannelValues> clear = blit_clear_value(dst.format, dst.srgb, codes);
  if (!clear || !surface_ok(dst, true) || !rect_ok(rect) || !pixel_setup(dst, true, nullptr, aspect, &setup)) [[unlikely]] {
    return out.reject(WriterError::BadArgument);
  }
  write_setup(out, setup);
  out.write_registers(kRbA2dClearColorDw0, ArrayView<const uint32_t>(clear->value, 4));
  write_destination(out, dst);
  write_destination_rect(out, rect.x, rect.y, rect.w, rect.h);
  run_blit(out, *device.properties);
}

void emit_blit_copy(StreamWriter& out, const StreamDevice& device, const BlitSurface& src, const BlitSurface& dst, const BlitCopy& copy,
                    Aspect aspect) {
  if (!out.ok()) [[unlikely]] return;
  const uint32_t dst_w = copy.dst_w != 0 ? copy.dst_w : copy.src.w;
  const uint32_t dst_h = copy.dst_h != 0 ? copy.dst_h : copy.src.h;
  const BlitRect dst_rect{copy.dst_x, copy.dst_y, dst_w, dst_h};
  const HwChannels* source = hw_channels(src.format);
  PixelSetup setup;
  // The source must be a format the 2D engine reads as colour: not compressed, not YUV (planar YUV sources are an open gap, status file).
  bool ok = source != nullptr && blit_ifmt_for_copy(src.format, src.srgb).has_value() && surface_ok(src, false) && surface_ok(dst, true) && rect_ok(copy.src) && rect_ok(dst_rect);
  ok &= src.width != 0 && src.height != 0 && src.width <= kSrcSizeMax && src.height <= kSrcSizeMax;
  ok &= copy.src.x < src.width && copy.src.w <= src.width - copy.src.x && copy.src.y < src.height && copy.src.h <= src.height - copy.src.y;
  ok &= !copy.average_samples || src.samples_log2 != 0;
  if (!ok || !pixel_setup(dst, false, source, aspect, &setup)) [[unlikely]] return out.reject(WriterError::BadArgument);
  write_setup(out, setup);
  write_source(out, src, copy.linear_filter, copy.average_samples);
  write_destination(out, dst);
  write_source_rect(out, copy.src);
  write_destination_rect(out, dst_rect.x, dst_rect.y, dst_rect.w, dst_rect.h);
  run_blit(out, *device.properties);
}

void emit_buffer_copy(StreamWriter& out, const StreamDevice& device, uint64_t src, uint64_t dst, uint64_t bytes) {
  if (!out.ok()) [[unlikely]] return;
  if (bytes == 0 || src == 0 || dst == 0 || src > UINT64_MAX - bytes || dst > UINT64_MAX - bytes) [[unlikely]] {
    return out.reject(WriterError::BadArgument);
  }
  BlitSurface s, d;
  s.format = d.format = fmt6::k8_UNORM;
  PixelSetup setup;
  if (!pixel_setup(d, false, hw_channels(fmt6::k8_UNORM), Aspect::All, &setup)) [[unlikely]] return out.reject(WriterError::BadArgument);
  write_setup(out, setup);
  while (bytes != 0 && out.ok()) {
    const uint32_t sx = static_cast<uint32_t>(src & 63), dx = static_cast<uint32_t>(dst & 63);
    const uint32_t w = bytes < kBufferCopyChunk ? static_cast<uint32_t>(bytes) : kBufferCopyChunk;
    s.base = src - sx;
    s.width = sx + w;
    s.height = 1;
    s.pitch = (s.width + 63) & ~63u;
    d.base = dst - dx;
    d.pitch = (dx + w + 63) & ~63u;
    write_source(out, s, false, false);
    write_destination(out, d);
    write_source_rect(out, BlitRect{sx, 0, w, 1});
    write_destination_rect(out, dx, 0, w, 1);
    run_blit(out, *device.properties);
    src += w;
    dst += w;
    bytes -= w;
  }
}

}  // namespace hardware::adreno_a6xx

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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostBlend.hpp"

namespace hardware::mali_bifrost {

namespace {

namespace opa = desc::common::blend_operand_a;
namespace opb = desc::common::blend_operand_b;
namespace opc = desc::common::blend_operand_c;
namespace bl = desc::common::blend;
namespace ib = desc::common::internal_blend;
namespace ff = desc::common::blend_fixed_function;
namespace mode = desc::common::blend_mode;
namespace rf = desc::common::register_file_format;

// A factor as (operand C, inverted): 1 is "zero, inverted".
struct Factor {
  uint32_t base = opc::kZero;
  bool inverted = false;
  bool operator==(const Factor&) const = default;
};

// The factor in the C-operand form, for the colour or the alpha equation. False for factors the fixed-function unit has no operand for.
bool factor_of(BlendFactor f, bool alpha, Factor* out) {
  switch (f) {
    case BlendFactor::Zero: *out = {opc::kZero, false}; return true;
    case BlendFactor::One: *out = {opc::kZero, true}; return true;
    case BlendFactor::SrcColor: *out = {alpha ? opc::kSrcAlpha : opc::kSrc, false}; return true;
    case BlendFactor::InvSrcColor: *out = {alpha ? opc::kSrcAlpha : opc::kSrc, true}; return true;
    case BlendFactor::SrcAlpha: *out = {opc::kSrcAlpha, false}; return true;
    case BlendFactor::InvSrcAlpha: *out = {opc::kSrcAlpha, true}; return true;
    case BlendFactor::DstColor: *out = {alpha ? opc::kDestAlpha : opc::kDest, false}; return true;
    case BlendFactor::InvDstColor: *out = {alpha ? opc::kDestAlpha : opc::kDest, true}; return true;
    case BlendFactor::DstAlpha: *out = {opc::kDestAlpha, false}; return true;
    case BlendFactor::InvDstAlpha: *out = {opc::kDestAlpha, true}; return true;
    // min(As, 1 - Ad) for the colour; 1 for the alpha.
    case BlendFactor::SrcAlphaSaturate:
      if (!alpha) return false;
      *out = {opc::kZero, true};
      return true;
    case BlendFactor::ConstantColor: case BlendFactor::ConstantAlpha: *out = {opc::kConstant, false}; return true;
    case BlendFactor::InvConstantColor: case BlendFactor::InvConstantAlpha: *out = {opc::kConstant, true}; return true;
    default: return false;   // the dual-source factors
  }
}

constexpr Factor kZeroFactor{opc::kZero, false}, kOneFactor{opc::kZero, true};

BlendFunction make(uint32_t a, bool na, uint32_t b, bool nb, Factor c) { return BlendFunction{a, na, b, nb, c.base, c.inverted}; }

// The channels a format has (bit 0 red .. bit 3 alpha).
uint32_t format_channels(const FormatInfo& info) {
  uint32_t mask = 0;
  for (uint32_t i = 0; i < 4; ++i) mask |= (info.memory.at(i) < 4 ? 1u : 0u) << i;
  return mask;
}
bool has_alpha(const FormatInfo& info) { return (format_channels(info) & 8) != 0; }

// A target without alpha reads its destination alpha as 1.
BlendFactor without_destination_alpha(BlendFactor f) {
  if (f == BlendFactor::DstAlpha) return BlendFactor::One;
  if (f == BlendFactor::InvDstAlpha) return BlendFactor::Zero;
  return f;
}

struct Plan {
  BlendMode mode = BlendMode::Invalid;
  BlendFunction rgb = kBlendReplace, alpha = kBlendReplace;
  bool constant = false;
  uint32_t constant_bits = 0;
  uint32_t mask = 0xF;
  bool reads_destination = false;
};

bool reads_dest(const BlendFunction& f) {
  return f.a == opa::kDest || f.b != opb::kSrc || f.c == opc::kDest || f.c == opc::kDestAlpha;
}

Plan plan_of(uint32_t arch, const BlendTarget& t) {
  Plan plan;
  if ((arch != 6 && arch != 7) || t.rt_index > 7) [[unlikely]] return plan;
  if (!t.format) {
    plan.mode = BlendMode::Off;
    return plan;
  }
  const FormatInfo& info = *t.format;
  if (!info.renderable || info.kind == FormatKind::Compressed || info.kind == FormatKind::Depth) [[unlikely]] return plan;
  const uint32_t channels = format_channels(info);
  plan.mask = t.state.write_mask & 0xF;
  if ((plan.mask & channels) == 0) {
    plan.mode = BlendMode::Off;
    return plan;
  }
  const bool full_mask = ((plan.mask | ~channels) & 0xF) == 0xF;
  const BlendEquationState& s = t.state;
  BlendFactor sc = s.src_color, dc = s.dst_color, sa = s.src_alpha, da = s.dst_alpha;
  if (!has_alpha(info)) {
    sc = without_destination_alpha(sc), dc = without_destination_alpha(dc), sa = without_destination_alpha(sa), da = without_destination_alpha(da);
  }
  const bool replace = !s.enable || (sc == BlendFactor::One && dc == BlendFactor::Zero && sa == BlendFactor::One && da == BlendFactor::Zero &&
                                     (s.color_op == BlendOperation::Add || s.color_op == BlendOperation::Subtract) &&
                                     (s.alpha_op == BlendOperation::Add || s.alpha_op == BlendOperation::Subtract));
  if (replace && full_mask) {
    plan.mode = BlendMode::Opaque;
    return plan;
  }
  if (!replace) {
    // Blending needs the fixed-function tile-buffer conversion.
    if (!info.blendable) {
      plan.mode = BlendMode::NeedsShader;
      return plan;
    }
    bool constant_rgb = false, constant_alpha = false;
    if (!blend_function_for(sc, dc, s.color_op, false, &plan.rgb, &constant_rgb) ||
        !blend_function_for(sa, da, s.alpha_op, true, &plan.alpha, &constant_alpha)) {
      plan.mode = BlendMode::NeedsShader;
      return plan;
    }
    // One constant for both equations: the channels the constant factors reference (written ones only) must agree.
    bool have = false, conflict = false;
    uint32_t value = 0;
    auto use = [&](uint32_t channel) {
      if (!(plan.mask & (1u << channel))) return;
      if (have && value != s.constant_bits[channel]) conflict = true;
      value = s.constant_bits[channel];
      have = true;
    };
    auto is_constant_color = [](BlendFactor f) { return f == BlendFactor::ConstantColor || f == BlendFactor::InvConstantColor; };
    auto is_constant_alpha = [](BlendFactor f) { return f == BlendFactor::ConstantAlpha || f == BlendFactor::InvConstantAlpha; };
    if (constant_rgb) {
      const BlendFactor colour_factors[2] = {sc, dc};
      for (BlendFactor f : colour_factors) {
        if (is_constant_color(f)) use(0), use(1), use(2);
        if (is_constant_alpha(f) && (plan.mask & 7)) {
          if (have && value != s.constant_bits[3]) conflict = true;
          value = s.constant_bits[3];
          have = true;
        }
      }
    }
    if (constant_alpha) use(3);
    if (conflict) {
      plan.mode = BlendMode::NeedsShader;
      return plan;
    }
    plan.constant = have;
    plan.constant_bits = value;
  }
  // A partial write mask (or real blending) goes through the fixed-function unit, which reads the destination.
  if (!info.blendable) {
    plan.mode = BlendMode::NeedsShader;   // a masked write of a raw tile-buffer format needs the destination merged by a shader
    return plan;
  }
  plan.mode = BlendMode::FixedFunction;
  plan.reads_destination = !full_mask || reads_dest(plan.rgb) || reads_dest(plan.alpha);
  return plan;
}

uint32_t default_register_format(const FormatInfo& info) {
  if (info.kind == FormatKind::Uint) return rf::kU32;
  if (info.kind == FormatKind::Sint) return rf::kI32;
  return rf::kF32;
}

}  // namespace

bool blend_function_for(BlendFactor src, BlendFactor dst, BlendOperation op, bool alpha, BlendFunction* out, bool* constant_used) {
  if (op == BlendOperation::Min || op == BlendOperation::Max) return false;
  Factor s, d;
  if (!factor_of(src, alpha, &s) || !factor_of(dst, alpha, &d)) return false;
  const bool sub = op == BlendOperation::Subtract, rev = op == BlendOperation::ReverseSubtract;
  BlendFunction f;
  Factor c;
  if (s == kZeroFactor) {          // +- dst * D
    f = make(opa::kZero, false, opb::kDest, sub, d), c = d;
  } else if (d == kZeroFactor) {   // +- src * S
    f = make(opa::kZero, false, opb::kSrc, rev, s), c = s;
  } else if (s == kOneFactor) {    // src +- dst * D
    f = make(opa::kSrc, rev, opb::kDest, sub, d), c = d;
  } else if (d == kOneFactor) {    // dst +- src * S
    f = make(opa::kDest, sub, opb::kSrc, rev, s), c = s;
  } else if (s.base == d.base && s.inverted != d.inverted) {
    // D = 1 - S: dst + (src - dst) * S; Subtract: (src + dst) * S - dst; ReverseSubtract: dst - (src + dst) * S.
    if (!sub && !rev) f = make(opa::kDest, false, opb::kSrcMinusDest, false, s);
    else if (sub) f = make(opa::kDest, true, opb::kSrcPlusDest, false, s);
    else f = make(opa::kDest, false, opb::kSrcPlusDest, true, s);
    c = s;
  } else if (s == d) {             // (src +- dst) * S
    if (!sub && !rev) f = make(opa::kZero, false, opb::kSrcPlusDest, false, s);
    else f = make(opa::kZero, false, opb::kSrcMinusDest, rev, s);
    c = s;
  } else if (!s.inverted && !d.inverted && ((!alpha && s.base == opc::kDest && d.base == opc::kSrc) ||
                                            (alpha && s.base == opc::kDestAlpha && d.base == opc::kSrcAlpha))) {
    // src * dst + dst * src = dst * (2 x src); the differences are zero.
    if (!sub && !rev) f = make(opa::kZero, false, opb::kDest, false, Factor{opc::kSrcX2, false});
    else f = make(opa::kZero, false, opb::kSrc, false, kZeroFactor);
    c = Factor{f.c, f.invert_c};
  } else {
    return false;
  }
  *out = f;
  *constant_used = c.base == opc::kConstant;
  return true;
}

uint32_t blend_constant(uint32_t bits, uint32_t channel_bits) {
  if (channel_bits == 0 || channel_bits > 16) return 0;
  const uint32_t max = (1u << channel_bits) - 1;
  const uint32_t exponent = (bits >> 23) & 0xFF;
  uint32_t unorm = 0;
  if ((bits >> 31) != 0 || (exponent == 0xFF && (bits & 0x7FFFFF) != 0)) {
    unorm = 0;   // negative and NaN clamp to 0
  } else if (exponent >= 127) {
    unorm = max;   // 1.0 and above (and +infinity)
  } else if (exponent != 0) {
    // c = mantissa x 2^(exponent - 150), below 1: trunc(c x max).
    const uint64_t mantissa = uint64_t{bits & 0x7FFFFF} | 0x800000;
    const uint32_t shift = 150 - exponent;   // 24 .. 149
    unorm = shift >= 64 ? 0 : static_cast<uint32_t>((mantissa * max) >> shift);
  }
  return unorm << (16 - channel_bits);
}

BlendMode choose_blend_mode(uint32_t arch, const BlendTarget& target) { return plan_of(arch, target).mode; }

bool blend_reads_destination(const BlendTarget& target) { return plan_of(7, target).reads_destination; }

BlendMode write_blend(uint32_t arch, ByteView descriptor, const BlendTarget& t) {
  const Plan plan = plan_of(arch, t);
  if (plan.mode == BlendMode::Invalid || plan.mode == BlendMode::NeedsShader) return plan.mode;
  if (descriptor.size() < bl::kSize) [[unlikely]] return BlendMode::Invalid;
  uint8_t staging[bl::kSize] = {};
  ByteView d(staging, sizeof(staging));
  if (plan.mode == BlendMode::Off) {
    if (!desc::pack(d, bl::kEnable, 0) || !desc::pack(d.subview(bl::kInternal.bit / 8, 8), ib::kMode, mode::kOff)) [[unlikely]] return BlendMode::Invalid;
  } else {
    const FormatInfo& info = *t.format;
    uint32_t memory = 0;
    if (!blend_memory_format(arch, info, t.dithered, &memory)) [[unlikely]] return BlendMode::Invalid;
    // In fixed-function mode v7 needs the conversion in RGBA order, never RGB1.
    if (arch == 7 && plan.mode == BlendMode::FixedFunction && (memory & 0xFFF) == desc::v7::rgb_component_order::kRGB1)
      memory = (memory & ~0xFFFu) | desc::v7::rgb_component_order::kRGBA;
    const uint32_t register_format = t.register_format_given ? t.register_format : default_register_format(info);
    const uint32_t conversion = memory | register_format << 24;   // Raw (bit 22) stays 0: the conversion converts
    const uint32_t equation = plan.rgb.bits() | plan.alpha.bits() << 12 | plan.mask << 28;
    const bool ok = desc::pack(d, bl::kEnable, 1) && desc::pack(d, bl::kLoadDestination, plan.reads_destination ? 1 : 0) &&
                    desc::pack(d, bl::kAlphaToOne, t.alpha_to_one ? 1 : 0) && desc::pack(d, bl::kSRGB, info.srgb ? 1 : 0) &&
                    desc::pack(d, bl::kRoundToFBPrecision, t.dithered ? 0 : 1) &&
                    desc::pack(d, bl::kBlendConstant, plan.constant ? blend_constant(plan.constant_bits, info.max_channel_bits) : 0) &&
                    desc::pack(d, bl::kEquation, equation);
    // The Internal Blend sits at byte 8 (bl::kInternal); its mode and fixed-function fields are written relative to it.
    ByteView internal = d.subview(bl::kInternal.bit / 8, 8);
    const bool ok2 = desc::pack(internal, ib::kMode, plan.mode == BlendMode::Opaque ? mode::kOpaque : mode::kFixedFunction) &&
                     desc::pack(internal, ff::kNumComps, info.components) && desc::pack(internal, ff::kRT, t.rt_index) &&
                     desc::pack(internal, ff::kConversion, conversion);
    if (!ok || !ok2) [[unlikely]] return BlendMode::Invalid;
  }
  if (!descriptor.first(bl::kSize).copy_from(ConstByteView(staging, sizeof(staging)))) [[unlikely]] return BlendMode::Invalid;
  return plan.mode;
}

}  // namespace hardware::mali_bifrost

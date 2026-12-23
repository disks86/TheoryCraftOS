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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmBlend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmScratch.hpp"

namespace hardware::mali_valhall_jm::state {

namespace {

constexpr uint64_t kFourGiBMask = ~uint64_t{0xFFFFFFFF};
constexpr uint32_t kMaxRenderTarget = 7;

// A factor as the C operand: the operand and whether it is inverted (1 - C). One is "zero, inverted".
struct OperandC {
  uint32_t c;
  bool invert;
  bool constant;   // reads the blend constant
  bool ok;
};
OperandC operand_c(BlendFactor factor) {
  switch (factor) {
    case BlendFactor::Zero: return {desc::BlendOperandC::kZero, false, false, true};
    case BlendFactor::One: return {desc::BlendOperandC::kZero, true, false, true};
    case BlendFactor::SrcColor: return {desc::BlendOperandC::kSrc, false, false, true};
    case BlendFactor::OneMinusSrcColor: return {desc::BlendOperandC::kSrc, true, false, true};
    case BlendFactor::DstColor: return {desc::BlendOperandC::kDest, false, false, true};
    case BlendFactor::OneMinusDstColor: return {desc::BlendOperandC::kDest, true, false, true};
    case BlendFactor::SrcAlpha: return {desc::BlendOperandC::kSrcAlpha, false, false, true};
    case BlendFactor::OneMinusSrcAlpha: return {desc::BlendOperandC::kSrcAlpha, true, false, true};
    case BlendFactor::DstAlpha: return {desc::BlendOperandC::kDestAlpha, false, false, true};
    case BlendFactor::OneMinusDstAlpha: return {desc::BlendOperandC::kDestAlpha, true, false, true};
    case BlendFactor::ConstantColor:
    case BlendFactor::ConstantAlpha: return {desc::BlendOperandC::kConstant, false, true, true};
    case BlendFactor::OneMinusConstantColor:
    case BlendFactor::OneMinusConstantAlpha: return {desc::BlendOperandC::kConstant, true, true, true};
    default: return {0, false, false, false};
  }
}

// In the alpha channel a colour factor means its alpha: normalise so that equal factors compare equal. SRC_ALPHA_SATURATE is min(As, 1 - Ad) for
// the colour channels and one for alpha.
BlendFactor alpha_factor(BlendFactor factor) {
  switch (factor) {
    case BlendFactor::SrcColor: return BlendFactor::SrcAlpha;
    case BlendFactor::OneMinusSrcColor: return BlendFactor::OneMinusSrcAlpha;
    case BlendFactor::DstColor: return BlendFactor::DstAlpha;
    case BlendFactor::OneMinusDstColor: return BlendFactor::OneMinusDstAlpha;
    case BlendFactor::ConstantColor: return BlendFactor::ConstantAlpha;
    case BlendFactor::OneMinusConstantColor: return BlendFactor::OneMinusConstantAlpha;
    case BlendFactor::SrcAlphaSaturate: return BlendFactor::One;
    default: return factor;
  }
}

// The factors fixed function supports on a float target (Mesa's reduced set), plus two special cases of ADD with a zero source factor.
bool float_channel_ok(const BlendChannel& channel) {
  const auto plain = [](BlendFactor f) {
    return f == BlendFactor::Zero || f == BlendFactor::One || f == BlendFactor::SrcAlpha || f == BlendFactor::OneMinusSrcAlpha;
  };
  if (channel.op == BlendOp::Add && channel.src == BlendFactor::Zero &&
      (channel.dst == BlendFactor::OneMinusSrcColor || channel.dst == BlendFactor::DstAlpha)) {
    return true;
  }
  return plain(channel.src) && plain(channel.dst);
}

constexpr uint32_t encode_function(uint32_t a, bool negate_a, uint32_t b, bool negate_b, uint32_t c, bool invert_c) {
  return a | (uint32_t{negate_a} << 3) | (b << 4) | (uint32_t{negate_b} << 7) | (c << 8) | (uint32_t{invert_c} << 11);
}

// src x Fs (op) dst x Fd as A + B x C: with a, b the signs of the source and destination terms (ADD +,+; SUBTRACT +,-; REVERSE_SUBTRACT -,+).
// Empty when it does not fit.
Optional<uint32_t> map_channel(BlendChannel channel, bool is_alpha, uint32_t* constant_mask) {
  if (channel.op == BlendOp::Min || channel.op == BlendOp::Max) return {};
  if (is_alpha) {
    channel.src = alpha_factor(channel.src);
    channel.dst = alpha_factor(channel.dst);
  }
  const OperandC fs = operand_c(channel.src), fd = operand_c(channel.dst);
  if (!fs.ok || !fd.ok) return {};   // dual source, or SRC_ALPHA_SATURATE in the colour channels
  const bool neg_src = channel.op == BlendOp::ReverseSubtract;
  const bool neg_dst = channel.op == BlendOp::Subtract;
  namespace A = desc::BlendOperandA;
  namespace B = desc::BlendOperandB;
  Optional<uint32_t> function;
  bool uses_fs = false, uses_fd = false;
  if (channel.dst == BlendFactor::Zero) {
    function = encode_function(A::kZero, false, B::kSrc, neg_src, fs.c, fs.invert);
    uses_fs = true;
  } else if (channel.src == BlendFactor::Zero) {
    function = encode_function(A::kZero, false, B::kDest, neg_dst, fd.c, fd.invert);
    uses_fd = true;
  } else if (channel.src == BlendFactor::One) {
    function = encode_function(A::kSrc, neg_src, B::kDest, neg_dst, fd.c, fd.invert);
    uses_fd = true;
  } else if (channel.dst == BlendFactor::One) {
    function = encode_function(A::kDest, neg_dst, B::kSrc, neg_src, fs.c, fs.invert);
    uses_fs = true;
  } else if (fs.c == fd.c && fs.invert == fd.invert) {
    // (a src + b dst) x F.
    const bool same_sign = neg_src == neg_dst;
    function = encode_function(A::kZero, false, same_sign ? B::kSrcPlusDest : B::kSrcMinusDest, neg_src, fs.c, fs.invert);
    uses_fs = true;
  } else if (fs.c == fd.c && fs.invert != fd.invert) {
    // a src F + b dst (1 - F) = b dst + (a src - b dst) F.
    const uint32_t b = (neg_src == neg_dst) ? B::kSrcMinusDest : B::kSrcPlusDest;
    function = encode_function(A::kDest, neg_dst, b, neg_src, fs.c, fs.invert);
    uses_fs = true;
  } else if (channel.op == BlendOp::Add &&
             ((channel.src == BlendFactor::DstColor && channel.dst == BlendFactor::SrcColor) ||
              (is_alpha && channel.src == BlendFactor::DstAlpha && channel.dst == BlendFactor::SrcAlpha))) {
    // src x dst + dst x src = 0 + dst x (2 x src).
    function = encode_function(A::kZero, false, B::kDest, false, desc::BlendOperandC::kSrcX2, false);
  } else {
    return {};
  }
  // The constant channels the function reads: the colour channels for CONSTANT_COLOR in RGB, alpha for CONSTANT_ALPHA or any constant in alpha.
  const auto note_constant = [&](BlendFactor factor, const OperandC& operand) {
    if (!operand.constant) return;
    const bool alpha_only = is_alpha || factor == BlendFactor::ConstantAlpha || factor == BlendFactor::OneMinusConstantAlpha;
    *constant_mask |= alpha_only ? 0x8u : 0x7u;
  };
  if (uses_fs) note_constant(channel.src, fs);
  if (uses_fd) note_constant(channel.dst, fd);
  return function;
}

// The constant fixed function uses, when the channels the equation reads agree.
Optional<uint16_t> homogenous_constant(const BlendState& state, uint32_t mask) {
  bool seen = false;
  uint16_t value = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    if (((mask >> i) & 1u) == 0) continue;
    if (seen && value != state.constant[i]) return {};
    value = state.constant[i];
    seen = true;
  }
  return value;   // (0 when no channel reads the constant)
}

struct Mapped {
  uint32_t equation = 0;
  uint32_t constant_mask = 0;
};
Optional<Mapped> map_state(const BlendState& state, bool float_target) {
  BlendChannel rgb = state.rgb, alpha = state.alpha;
  if (!state.enable) {
    rgb = BlendChannel{};
    alpha = BlendChannel{};
  }
  if (float_target && (!float_channel_ok(rgb) || !float_channel_ok(alpha))) return {};
  Mapped mapped;
  const Optional<uint32_t> rgb_function = map_channel(rgb, false, &mapped.constant_mask);
  const Optional<uint32_t> alpha_function = map_channel(alpha, true, &mapped.constant_mask);
  if (!rgb_function || !alpha_function) return {};
  if (mapped.constant_mask != 0 && (float_target || !homogenous_constant(state, mapped.constant_mask))) return {};
  mapped.equation = *rgb_function | (*alpha_function << 12) | ((state.write_mask & 0xFu) << 28);
  return mapped;
}

bool reads_destination_factor(BlendFactor factor) {
  return factor == BlendFactor::DstColor || factor == BlendFactor::OneMinusDstColor || factor == BlendFactor::DstAlpha ||
         factor == BlendFactor::OneMinusDstAlpha || factor == BlendFactor::SrcAlphaSaturate;
}
bool channel_reads_destination(const BlendChannel& channel) {
  return channel.op == BlendOp::Min || channel.op == BlendOp::Max || channel.dst != BlendFactor::Zero || reads_destination_factor(channel.src);
}

// Channel bits of the blendable fixed-point internal formats (the constant is scaled to them).
Optional<uint32_t> channel_bits(formats::PixelFormat format) {
  const Optional<formats::RenderTargetFormat> rt = formats::render_target_format(format);
  if (!rt || !rt->blendable || rt->float_writeback) return {};
  switch (rt->internal) {
    case desc::ColorBufferInternalFormat::kR8g8b8a8:
    case desc::ColorBufferInternalFormat::kR8g8b8a2: return uint32_t{8};
    case desc::ColorBufferInternalFormat::kR10g10b10a2: return uint32_t{10};
    case desc::ColorBufferInternalFormat::kR4g4b4a4: return uint32_t{4};
    case desc::ColorBufferInternalFormat::kR5g6b5a0:
    case desc::ColorBufferInternalFormat::kR5g5b5a1: return uint32_t{5};
    default: return {};
  }
}

}  // namespace

Optional<uint32_t> blend_equation(const BlendState& state, bool float_target) {
  const Optional<Mapped> mapped = map_state(state, float_target);
  if (!mapped) return {};
  return mapped->equation;
}

bool blend_reads_destination(const BlendState& state) {
  if ((state.write_mask & 0xFu) != 0xFu) return true;
  if (!state.enable) return false;
  return channel_reads_destination(state.rgb) || channel_reads_destination(state.alpha);
}

bool blend_is_opaque(const BlendState& state) {
  if ((state.write_mask & 0xFu) != 0xFu) return false;
  if (!state.enable) return true;
  const auto replace = [](const BlendChannel& c) {
    return (c.op == BlendOp::Add || c.op == BlendOp::Subtract) && c.src == BlendFactor::One && c.dst == BlendFactor::Zero;
  };
  return replace(state.rgb) && replace(state.alpha);
}

Optional<uint32_t> blend_constant_field(formats::PixelFormat format, uint16_t constant) {
  const Optional<uint32_t> bits = channel_bits(format);
  if (!bits) return {};
  const uint64_t factor = ((uint64_t{1} << *bits) - 1) << (16 - *bits);
  return static_cast<uint32_t>(uint64_t{constant} * factor / 0xFFFF);
}

StateError write_blend(ByteView out, const BlendTarget& target) {
  if (out.size() < kBlendBytes) [[unlikely]] return StateError::NoSpace;
  detail::Scratch<kBlendBytes> s;
  constexpr uint32_t kInternal = desc::Blend::kInternal.bit / 8;
  if (!target.enabled) {
    bool ok = s.put(desc::Blend::kEnable, 0);
    ok &= s.put_at(kInternal, desc::InternalBlend::kMode, desc::BlendMode::kOff);
    if (!ok) [[unlikely]] return StateError::BadArguments;
    return s.commit(out) ? StateError::None : StateError::NoSpace;
  }
  const Optional<formats::RenderTargetFormat> rt = formats::render_target_format(target.format);
  if (!rt || target.render_target > kMaxRenderTarget || target.state.write_mask > 0xF) [[unlikely]] return StateError::BadArguments;
  const BlendState& state = target.state;
  bool ok = s.put(desc::Blend::kLoadDestination, blend_reads_destination(state) ? 1 : 0);
  ok &= s.put(desc::Blend::kAlphaToOne, target.alpha_to_one ? 1 : 0);
  ok &= s.put(desc::Blend::kEnable, 1);
  ok &= s.put(desc::Blend::kSRGB, rt->srgb ? 1 : 0);
  ok &= s.put(desc::Blend::kRoundToFbPrecision, target.dithered ? 0 : 1);
  if (target.shader != 0) {
    // Only the low 32 bits of the blend shader are stored: the upper half is the calling fragment shader's.
    if ((target.shader & 15) != 0 || target.fragment_shader == 0 || (target.shader & kFourGiBMask) != (target.fragment_shader & kFourGiBMask))
        [[unlikely]] {
      return StateError::Misaligned;
    }
    ok &= s.put_at(kInternal, desc::InternalBlend::kMode, desc::BlendMode::kShader);
    ok &= s.put_at(kInternal, desc::BlendShader::kPc, target.shader & 0xFFFFFFFFull);
    if (!ok) [[unlikely]] return StateError::BadArguments;
    return s.commit(out) ? StateError::None : StateError::NoSpace;
  }
  const Optional<Mapped> mapped = map_state(state, rt->float_writeback);
  if (!mapped || !rt->blendable) [[unlikely]] return StateError::Unsupported;   // a blend shader is needed (RAW targets cannot blend)
  if (mapped->constant_mask != 0) {
    const Optional<uint16_t> constant = homogenous_constant(state, mapped->constant_mask);
    const Optional<uint32_t> field = constant ? blend_constant_field(target.format, *constant) : Optional<uint32_t>();
    if (!field) [[unlikely]] return StateError::Unsupported;
    ok &= s.put(desc::Blend::kBlendConstant, *field);
  }
  ok &= s.put(desc::Blend::kEquation, mapped->equation);
  const Optional<uint32_t> conversion = formats::blend_conversion_word(target.format);
  if (!conversion) [[unlikely]] return StateError::BadArguments;
  ok &= s.put_at(kInternal, desc::InternalBlend::kMode, blend_is_opaque(state) ? desc::BlendMode::kOpaque : desc::BlendMode::kFixedFunction);
  ok &= s.put_at(kInternal, desc::BlendFixedFunction::kNumComps, 4);
  ok &= s.put_at(kInternal, desc::BlendFixedFunction::kRt, target.render_target);
  ok &= s.put_at(kInternal + desc::BlendFixedFunction::kConversion.bit / 8, desc::InternalConversion::kMemoryFormat, *conversion);
  if (!ok) [[unlikely]] return StateError::BadArguments;
  return s.commit(out) ? StateError::None : StateError::NoSpace;
}

}  // namespace hardware::mali_valhall_jm::state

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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardBlend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardDescriptors.hpp"

namespace hardware::mali_midgard::blend {

namespace OA = desc::enums::BlendOperandA;
namespace OB = desc::enums::BlendOperandB;
namespace OC = desc::enums::BlendOperandC;
namespace BF = desc::BlendFunction;

namespace {

// Factor -> operand C and inversion, and the factor it inverts (for "the same factor up to inversion").
struct FactorInfo {
  uint8_t c;
  bool inverted;
  Factor base;      // the non-inverted member of the pair
  bool supported;   // has a C operand at all
};
constexpr FactorInfo kFactors[] = {
    {OC::kZero, false, Factor::kZero, true},             // zero
    {OC::kZero, true, Factor::kZero, true},              // one = zero inverted
    {OC::kSrc, false, Factor::kSrcColor, true},
    {OC::kSrc, true, Factor::kSrcColor, true},
    {OC::kDest, false, Factor::kDstColor, true},
    {OC::kDest, true, Factor::kDstColor, true},
    {OC::kSrcAlpha, false, Factor::kSrcAlpha, true},
    {OC::kSrcAlpha, true, Factor::kSrcAlpha, true},
    {OC::kDestAlpha, false, Factor::kDstAlpha, true},
    {OC::kDestAlpha, true, Factor::kDstAlpha, true},
    {OC::kConstant, false, Factor::kConstantColor, true},
    {OC::kConstant, true, Factor::kConstantColor, true},
    {OC::kConstant, false, Factor::kConstantAlpha, true},
    {OC::kConstant, true, Factor::kConstantAlpha, true},
    {0, false, Factor::kSrcAlphaSaturate, false},        // source alpha saturate: not available
    {0, false, Factor::kSrc1Color, false},               // dual source: not available
    {0, false, Factor::kSrc1Color, false},
    {0, false, Factor::kSrc1Alpha, false},
    {0, false, Factor::kSrc1Alpha, false},
};
static_assert(sizeof(kFactors) / sizeof(kFactors[0]) == static_cast<uint32_t>(Factor::kOneMinusSrc1Alpha) + 1);

constexpr const FactorInfo& info(Factor f) { return kFactors[static_cast<uint32_t>(f) < 19 ? static_cast<uint32_t>(f) : 14]; }

Factor substitute_dst_alpha(Factor f) {
  if (f == Factor::kDstAlpha) return Factor::kOne;
  if (f == Factor::kOneMinusDstAlpha) return Factor::kZero;
  return f;
}

bool float_target_ok(const Equation& e) {
  auto simple = [](Factor f) {
    return f == Factor::kZero || f == Factor::kOne || f == Factor::kSrcAlpha || f == Factor::kOneMinusSrcAlpha;
  };
  if (simple(e.src) && simple(e.dst)) return true;
  // "0 + dest * (1 - src colour)" and "0 + dest * dest alpha".
  return e.op == Op::kAdd && e.src == Factor::kZero && (e.dst == Factor::kOneMinusSrcColor || e.dst == Factor::kDstAlpha);
}

bool uses_constant_color(Factor f) { return f == Factor::kConstantColor || f == Factor::kOneMinusConstantColor; }
bool uses_constant_alpha(Factor f) { return f == Factor::kConstantAlpha || f == Factor::kOneMinusConstantAlpha; }

bool opaque_equation(const Equation& e) {
  return (e.op == Op::kAdd || e.op == Op::kSubtract) && e.src == Factor::kOne && e.dst == Factor::kZero;
}

}  // namespace

uint32_t Function::word() const {
  return (a & 3) << BF::kA.shift | uint32_t{negate_a} << BF::kNegateA.shift | (b & 3) << BF::kB.shift |
         uint32_t{negate_b} << BF::kNegateB.shift | (c & 7) << BF::kC.shift | uint32_t{invert_c} << BF::kInvertC.shift;
}

bool translate(const Equation& e, Function* out) {
  if (e.op == Op::kMin || e.op == Op::kMax) [[unlikely]] return false;
  if (static_cast<uint32_t>(e.src) > static_cast<uint32_t>(Factor::kOneMinusSrc1Alpha) ||
      static_cast<uint32_t>(e.dst) > static_cast<uint32_t>(Factor::kOneMinusSrc1Alpha)) [[unlikely]] return false;
  const FactorInfo& fs = info(e.src);
  const FactorInfo& fd = info(e.dst);
  if (!fs.supported || !fd.supported) return false;
  if (e.src == Factor::kDstAlpha || e.src == Factor::kOneMinusDstAlpha) return false;   // not as the source factor (11.7)
  const bool sub = e.op == Op::kSubtract;
  const bool rev = e.op == Op::kReverseSubtract;
  Function f;
  if (e.src == Factor::kZero) {
    f.a = OA::kZero;
    f.b = OB::kDest;
    f.negate_b = sub;
    f.c = fd.c;
    f.invert_c = fd.inverted;
  } else if (e.dst == Factor::kZero) {
    // (Before Fs = 1, so that the opaque write src x 1 + dst x 0 names no destination operand.)
    f.a = OA::kZero;
    f.b = OB::kSrc;
    f.negate_b = rev;
    f.c = fs.c;
    f.invert_c = fs.inverted;
  } else if (e.src == Factor::kOne) {
    f.a = OA::kSrc;
    f.negate_a = rev;
    f.b = OB::kDest;
    f.negate_b = sub;
    f.c = fd.c;
    f.invert_c = fd.inverted;
  } else if (e.dst == Factor::kOne) {
    f.a = OA::kDest;
    f.negate_a = sub;
    f.b = OB::kSrc;
    f.negate_b = rev;
    f.c = fs.c;
    f.invert_c = fs.inverted;
  } else if (e.src == e.dst) {
    f.a = OA::kZero;
    f.b = e.op == Op::kAdd ? OB::kSrcPlusDest : OB::kSrcMinusDest;
    f.negate_b = rev;
    f.c = fs.c;
    f.invert_c = fs.inverted;
  } else if (fs.base == fd.base && fs.inverted != fd.inverted) {
    // Fs = 1 - Fd: dst + (src - dst) Fs, dst - (src + dst) Fs, -dst + (src + dst) Fs.
    f.a = OA::kDest;
    f.negate_a = sub;
    f.b = e.op == Op::kAdd ? OB::kSrcMinusDest : OB::kSrcPlusDest;
    f.negate_b = rev;
    f.c = fs.c;
    f.invert_c = fs.inverted;
  } else {
    return false;   // apart from 0 and 1 the factors must be one factor up to inversion
  }
  *out = f;
  return true;
}

Result translate_target(const TargetState& state, const TargetFormat& format) {
  Result r;
  Equation rgb = state.rgb, alpha = state.alpha;
  if (!state.enable) {
    rgb = Equation{};
    alpha = Equation{};
  }
  if (!format.has_alpha) {
    rgb.src = substitute_dst_alpha(rgb.src);
    rgb.dst = substitute_dst_alpha(rgb.dst);
    alpha.src = substitute_dst_alpha(alpha.src);
    alpha.dst = substitute_dst_alpha(alpha.dst);
  }
  const uint32_t mask = state.write_mask & 0xF;
  const uint32_t needed = format.has_alpha ? 0xF : 0x7;
  r.opaque = opaque_equation(rgb) && opaque_equation(alpha) && (mask & needed) == needed;
  r.reads_destination = !r.opaque;

  // The one constant: every channel a function reads it in must hold the same value.
  bool constant_ok = true;
  bool have = false;
  uint32_t value = 0;
  auto use = [&](uint32_t bits) {
    if (have && bits != value) constant_ok = false;
    value = bits;
    have = true;
  };
  const Factor rgb_factors[2] = {rgb.src, rgb.dst};
  for (Factor f : rgb_factors) {
    if (uses_constant_color(f)) {
      use(state.constant[0]);
      use(state.constant[1]);
      use(state.constant[2]);
    } else if (uses_constant_alpha(f)) {
      use(state.constant[3]);
    }
  }
  const Factor alpha_factors[2] = {alpha.src, alpha.dst};
  for (Factor f : alpha_factors) {
    if (uses_constant_color(f) || uses_constant_alpha(f)) use(state.constant[3]);
  }

  Function rgb_function, alpha_function;
  const bool translated = translate(rgb, &rgb_function) && translate(alpha, &alpha_function);
  const bool float_ok = !format.is_float || (float_target_ok(rgb) && float_target_ok(alpha));
  if (!translated || !float_ok || !constant_ok || !format.blendable || state.logic_op) {
    r.needs_shader = true;
    return r;
  }
  r.equation = rgb_function.word() | (alpha_function.word() << desc::v4::BlendEquation::kAlpha.shift) |
               (mask << desc::v4::BlendEquation::kColorMask.shift);
  r.uses_constant = have;
  r.constant_bits = have ? value : 0;
  return r;
}

}  // namespace hardware::mali_midgard::blend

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

// Blending (docs/Hardware/Arm/MaliBifrost.md section 11 "Blending", MaliBifrostBlend): every factor pair and operation the solver accepts is
// checked numerically against src * S <op> dst * D by evaluating the fixed-function unit's A + B * C on random values (colour and alpha equations);
// the common equations must be accepted and Min/Max, dual source and colour source-alpha-saturate refused. Then the Blend descriptor: OFF, OPAQUE
// and FIXED_FUNCTION choices (masks, targets without alpha, the document's DST_ALPHA rule), the equation word, load destination, rounding, sRGB,
// the Internal Blend with the conversion (AU/PU, the v7 RGBA rule) and register format, the 16-bit constant, the cases that need a blend shader,
// and short views.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostBlend.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;
using graphics::Format;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace opa = desc::common::blend_operand_a;
namespace opb = desc::common::blend_operand_b;
namespace opc = desc::common::blend_operand_c;

uint64_t field(ConstByteView d, const desc::DescField& f) {
  uint64_t v = 0;
  if (!desc::unpack(d, f, &v)) return ~uint64_t{0};
  return v;
}
uint32_t float_bits(float f) {
  uint32_t u = 0;
  memcpy(&u, &f, 4);
  return u;
}

struct Values {
  double s, sa, d, da, k;
};

double factor_value(BlendFactor f, const Values& v, bool alpha) {
  const double s = alpha ? v.sa : v.s, d = alpha ? v.da : v.d;
  switch (f) {
    case BlendFactor::Zero: return 0;
    case BlendFactor::One: return 1;
    case BlendFactor::SrcColor: return s;
    case BlendFactor::InvSrcColor: return 1 - s;
    case BlendFactor::SrcAlpha: return v.sa;
    case BlendFactor::InvSrcAlpha: return 1 - v.sa;
    case BlendFactor::DstColor: return d;
    case BlendFactor::InvDstColor: return 1 - d;
    case BlendFactor::DstAlpha: return v.da;
    case BlendFactor::InvDstAlpha: return 1 - v.da;
    case BlendFactor::SrcAlphaSaturate: return alpha ? 1 : (v.sa < 1 - v.da ? v.sa : 1 - v.da);
    case BlendFactor::ConstantColor: case BlendFactor::ConstantAlpha: return v.k;
    case BlendFactor::InvConstantColor: case BlendFactor::InvConstantAlpha: return 1 - v.k;
    default: return -1000;
  }
}

double reference(BlendFactor sf, BlendFactor df, BlendOperation op, const Values& v, bool alpha) {
  const double s = alpha ? v.sa : v.s, d = alpha ? v.da : v.d;
  const double a = s * factor_value(sf, v, alpha), b = d * factor_value(df, v, alpha);
  switch (op) {
    case BlendOperation::Add: return a + b;
    case BlendOperation::Subtract: return a - b;
    case BlendOperation::ReverseSubtract: return b - a;
    default: return -1000;
  }
}

double hardware(const BlendFunction& f, const Values& v, bool alpha) {
  const double s = alpha ? v.sa : v.s, d = alpha ? v.da : v.d;
  double a = f.a == opa::kZero ? 0 : f.a == opa::kSrc ? s : d;
  double b = f.b == opb::kSrcMinusDest ? s - d : f.b == opb::kSrcPlusDest ? s + d : f.b == opb::kSrc ? s : d;
  double c = 0;
  switch (f.c) {
    case opc::kZero: c = 0; break;
    case opc::kSrc: c = s; break;
    case opc::kDest: c = d; break;
    case opc::kSrcX2: c = 2 * s; break;
    case opc::kSrcAlpha: c = v.sa; break;
    case opc::kDestAlpha: c = v.da; break;
    case opc::kConstant: c = v.k; break;
    default: c = -1000;
  }
  if (f.negate_a) a = -a;
  if (f.negate_b) b = -b;
  if (f.invert_c) c = 1 - c;
  return a + b * c;
}

void test_solver() {
  uint32_t accepted = 0;
  srand(7);
  for (uint32_t alpha = 0; alpha < 2; ++alpha)
    for (uint32_t sf = 0; sf < 19; ++sf)
      for (uint32_t df = 0; df < 19; ++df)
        for (uint32_t op = 0; op < 5; ++op) {
          BlendFunction f;
          bool constant = false;
          const BlendFactor s = static_cast<BlendFactor>(sf), d = static_cast<BlendFactor>(df);
          const BlendOperation o = static_cast<BlendOperation>(op);
          if (!blend_function_for(s, d, o, alpha != 0, &f, &constant)) continue;
          ++accepted;
          CHECK(o != BlendOperation::Min && o != BlendOperation::Max && sf < 15 && df < 15);
          const bool uses_constant = (sf >= 11 && sf <= 14) || (df >= 11 && df <= 14);
          // (a constant factor may cancel out, e.g. K and 1 - K of the same operands)
          if (constant) CHECK(uses_constant);
          for (uint32_t trial = 0; trial < 64; ++trial) {
            Values v{rand() / double(RAND_MAX), rand() / double(RAND_MAX), rand() / double(RAND_MAX), rand() / double(RAND_MAX), rand() / double(RAND_MAX)};
            const double want = reference(s, d, o, v, alpha != 0), got = hardware(f, v, alpha != 0);
            const double diff = want > got ? want - got : got - want;
            if (diff > 1e-9) {
              printf("  mismatch alpha=%u sf=%u df=%u op=%u: %f vs %f\n", alpha, sf, df, op, want, got);
              CHECK(false);
              break;
            }
          }
        }
  CHECK(accepted > 400);
  BlendFunction f;
  bool constant = false;
  // The common equations.
  CHECK(blend_function_for(BlendFactor::SrcAlpha, BlendFactor::InvSrcAlpha, BlendOperation::Add, false, &f, &constant) && f.a == opa::kDest &&
        f.b == opb::kSrcMinusDest && f.c == opc::kSrcAlpha && !f.invert_c && !constant);
  CHECK(blend_function_for(BlendFactor::One, BlendFactor::One, BlendOperation::Add, false, &f, &constant));
  CHECK(blend_function_for(BlendFactor::One, BlendFactor::InvSrcAlpha, BlendOperation::Add, false, &f, &constant));
  CHECK(blend_function_for(BlendFactor::DstColor, BlendFactor::Zero, BlendOperation::Add, false, &f, &constant));
  CHECK(blend_function_for(BlendFactor::DstColor, BlendFactor::SrcColor, BlendOperation::Add, false, &f, &constant) && f.c == opc::kSrcX2);
  CHECK(blend_function_for(BlendFactor::ConstantColor, BlendFactor::InvConstantColor, BlendOperation::Add, false, &f, &constant) && constant);
  CHECK(blend_function_for(BlendFactor::SrcAlpha, BlendFactor::One, BlendOperation::ReverseSubtract, false, &f, &constant));
  CHECK(blend_function_for(BlendFactor::SrcAlphaSaturate, BlendFactor::One, BlendOperation::Add, true, &f, &constant));
  // Refused.
  CHECK(!blend_function_for(BlendFactor::One, BlendFactor::One, BlendOperation::Min, false, &f, &constant));
  CHECK(!blend_function_for(BlendFactor::One, BlendFactor::One, BlendOperation::Max, true, &f, &constant));
  CHECK(!blend_function_for(BlendFactor::Src1Color, BlendFactor::InvSrc1Color, BlendOperation::Add, false, &f, &constant));
  CHECK(!blend_function_for(BlendFactor::SrcAlphaSaturate, BlendFactor::One, BlendOperation::Add, false, &f, &constant));
  CHECK(!blend_function_for(BlendFactor::SrcColor, BlendFactor::DstAlpha, BlendOperation::Add, false, &f, &constant));
  // The replace function bits.
  CHECK(kBlendReplace.bits() == (2u | 2u << 4 | 1u << 8));
}

void test_constant() {
  CHECK(blend_constant(float_bits(1.0f), 8) == 0xFF00 && blend_constant(float_bits(0.5f), 8) == 0x7F00 && blend_constant(float_bits(0.0f), 8) == 0);
  CHECK(blend_constant(float_bits(2.0f), 10) == (1023u << 6) && blend_constant(float_bits(-1.0f), 8) == 0 && blend_constant(0x7FC00000u, 8) == 0);
  CHECK(blend_constant(float_bits(0.25f), 4) == (3u << 12) && blend_constant(float_bits(0.999f), 5) == (30u << 11));
  for (float c = 0.0f; c <= 1.0f; c += 0.013f) {
    const uint32_t want = static_cast<uint32_t>(c * 255.0f) << 8;
    CHECK(blend_constant(float_bits(c), 8) == want);
  }
}

BlendTarget target(Format f) {
  BlendTarget t;
  t.format = find_format(f);
  return t;
}

void test_descriptors() {
  namespace bl = desc::common::blend;
  namespace ib = desc::common::internal_blend;
  namespace ff = desc::common::blend_fixed_function;
  uint8_t raw[16];
  ConstByteView d(raw, 16);
  ConstByteView internal(raw + 8, 8);
  // No target, or nothing written: OFF.
  BlendTarget none;
  CHECK(write_blend(7, ByteView(raw, 16), none) == BlendMode::Off && field(d, bl::kEnable) == 0 && field(internal, ib::kMode) == 3);
  BlendTarget masked = target(Format::R8G8B8A8Unorm);
  masked.state.write_mask = 0;
  CHECK(write_blend(7, ByteView(raw, 16), masked) == BlendMode::Off);
  // Blending off, full mask: OPAQUE with the conversion.
  BlendTarget opaque = target(Format::B8G8R8A8Unorm);
  opaque.rt_index = 3;
  CHECK(write_blend(7, ByteView(raw, 16), opaque) == BlendMode::Opaque);
  CHECK(field(d, bl::kEnable) == 1 && field(d, bl::kLoadDestination) == 0 && field(d, bl::kRoundToFBPrecision) == 1 && field(internal, ib::kMode) == 1);
  CHECK(field(internal, ff::kNumComps) == 4 && field(internal, ff::kRT) == 3 && field(internal, ff::kConversion) == ((237u << 12) | 1u << 24));
  CHECK(field(d, bl::kEquation) == (kBlendReplace.bits() | kBlendReplace.bits() << 12 | 0xFu << 28));
  // A target without alpha: mask 0x7 is full; RGB565 opaque keeps RGB1.
  BlendTarget rgb = target(Format::B5G6R5Unorm);
  rgb.state.write_mask = 0x7;
  CHECK(write_blend(7, ByteView(raw, 16), rgb) == BlendMode::Opaque && field(internal, ff::kConversion) == ((16u | 227u << 12) | 1u << 24) &&
        field(internal, ff::kNumComps) == 3);
  // The document's rule: DST_ALPHA / 1 - DST_ALPHA into a target without alpha is opaque.
  rgb.state.enable = true, rgb.state.src_color = BlendFactor::DstAlpha, rgb.state.dst_color = BlendFactor::InvDstAlpha;
  rgb.state.src_alpha = BlendFactor::DstAlpha, rgb.state.dst_alpha = BlendFactor::InvDstAlpha;
  CHECK(write_blend(7, ByteView(raw, 16), rgb) == BlendMode::Opaque);
  // Real blending into RGB565 on v7: fixed function with the conversion in RGBA order; dithered takes AU and no rounding.
  rgb.state.src_color = BlendFactor::SrcAlpha, rgb.state.dst_color = BlendFactor::InvSrcAlpha, rgb.dithered = true;
  CHECK(write_blend(7, ByteView(raw, 16), rgb) == BlendMode::FixedFunction && field(internal, ff::kConversion) == ((0u | 226u << 12) | 1u << 24) &&
        field(d, bl::kRoundToFBPrecision) == 0 && field(d, bl::kLoadDestination) == 1);
  CHECK(write_blend(6, ByteView(raw, 16), rgb) == BlendMode::FixedFunction && field(internal, ff::kConversion) == ((0xA88u | 226u << 12) | 1u << 24));
  // Alpha blending into sRGB BGRA8: the equation word, sRGB.
  BlendTarget over = target(Format::B8G8R8A8Srgb);
  over.state.enable = true, over.state.src_color = BlendFactor::SrcAlpha, over.state.dst_color = BlendFactor::InvSrcAlpha;
  over.state.src_alpha = BlendFactor::One, over.state.dst_alpha = BlendFactor::InvSrcAlpha;
  CHECK(write_blend(7, ByteView(raw, 16), over) == BlendMode::FixedFunction);
  BlendFunction rgbf, af;
  bool constant = false;
  CHECK(blend_function_for(BlendFactor::SrcAlpha, BlendFactor::InvSrcAlpha, BlendOperation::Add, false, &rgbf, &constant));
  CHECK(blend_function_for(BlendFactor::One, BlendFactor::InvSrcAlpha, BlendOperation::Add, true, &af, &constant));
  CHECK(field(d, bl::kEquation) == (rgbf.bits() | af.bits() << 12 | 0xFu << 28) && field(d, bl::kSRGB) == 1 && field(d, bl::kLoadDestination) == 1);
  CHECK(field(d, bl::kBlendConstant) == 0 && blend_reads_destination(over));
  // A partial mask with blending off: fixed function passing the source through, reading the destination.
  BlendTarget partial = target(Format::R8G8B8A8Unorm);
  partial.state.write_mask = 0x3;
  CHECK(write_blend(7, ByteView(raw, 16), partial) == BlendMode::FixedFunction && field(d, bl::kLoadDestination) == 1 &&
        field(d, bl::kEquation) == (kBlendReplace.bits() | kBlendReplace.bits() << 12 | 0x3u << 28));
  // Constants: one value programmed; two different ones need a shader; a masked-out channel does not count.
  BlendTarget k = target(Format::R8G8B8A8Unorm);
  k.state.enable = true, k.state.src_color = BlendFactor::ConstantColor, k.state.dst_color = BlendFactor::InvConstantColor;
  for (uint32_t i = 0; i < 4; ++i) k.state.constant_bits[i] = float_bits(0.5f);
  CHECK(write_blend(7, ByteView(raw, 16), k) == BlendMode::FixedFunction && field(d, bl::kBlendConstant) == 0x7F00);
  k.state.constant_bits[1] = float_bits(0.25f);
  CHECK(write_blend(7, ByteView(raw, 16), k) == BlendMode::NeedsShader);
  k.state.write_mask = 0xD;   // green not written
  CHECK(write_blend(7, ByteView(raw, 16), k) == BlendMode::FixedFunction);
  k.state.write_mask = 0xF, k.state.constant_bits[1] = float_bits(0.5f), k.state.src_alpha = BlendFactor::ConstantAlpha;
  k.state.constant_bits[3] = float_bits(1.0f);
  CHECK(write_blend(7, ByteView(raw, 16), k) == BlendMode::NeedsShader);
  // A format that is not blendable: opaque is fine, blending or a partial mask needs a shader; integers get U32.
  BlendTarget f32 = target(Format::R32G32B32A32Float);
  CHECK(write_blend(7, ByteView(raw, 16), f32) == BlendMode::Opaque && field(internal, ff::kConversion) == ((0u | 191u << 12) | 1u << 24));
  f32.state.enable = true, f32.state.src_color = BlendFactor::One, f32.state.dst_color = BlendFactor::One;
  CHECK(write_blend(7, ByteView(raw, 16), f32) == BlendMode::NeedsShader);
  BlendTarget u = target(Format::R32Uint);
  CHECK(write_blend(7, ByteView(raw, 16), u) == BlendMode::Opaque && field(internal, ff::kConversion) == ((16u | 133u << 12) | 3u << 24) &&
        field(internal, ff::kNumComps) == 1);
  u.state.write_mask = 0x2;   // only a channel it does not have: nothing written
  CHECK(write_blend(7, ByteView(raw, 16), u) == BlendMode::Off);
  BlendTarget i16 = target(Format::R16G16Sint);
  i16.state.write_mask = 0x1;
  CHECK(write_blend(7, ByteView(raw, 16), i16) == BlendMode::NeedsShader);
  // Min / Max need a shader.
  BlendTarget mx = target(Format::R8G8B8A8Unorm);
  mx.state.enable = true, mx.state.color_op = BlendOperation::Max;
  CHECK(write_blend(7, ByteView(raw, 16), mx) == BlendMode::NeedsShader && choose_blend_mode(7, mx) == BlendMode::NeedsShader);
  // Invalid: depth or compressed formats, an RT index above 7, a bad architecture, short views (nothing written).
  CHECK(write_blend(7, ByteView(raw, 16), target(Format::D32Float)) == BlendMode::Invalid);
  CHECK(write_blend(7, ByteView(raw, 16), target(Format::Bc1Unorm)) == BlendMode::Invalid);
  BlendTarget high = target(Format::R8G8B8A8Unorm);
  high.rt_index = 8;
  CHECK(write_blend(7, ByteView(raw, 16), high) == BlendMode::Invalid);
  CHECK(write_blend(5, ByteView(raw, 16), opaque) == BlendMode::Invalid);
  for (uint32_t n = 0; n < 16; ++n) {
    uint8_t small[16];
    memset(small, 0xAB, sizeof(small));
    CHECK(write_blend(7, ByteView(small, n), opaque) == BlendMode::Invalid);
    bool untouched = true;
    for (uint8_t b : small) untouched = untouched && b == 0xAB;
    CHECK(untouched);
  }
}

}  // namespace

int main() {
  test_solver();
  test_constant();
  test_descriptors();
  if (g_failed) {
    printf("MaliBifrostBlendTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("MaliBifrostBlendTest: all passed\n");
  return 0;
}

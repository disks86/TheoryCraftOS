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

// The NV50 (Tesla) shader compiler: legalisation, register allocation, emission through Nv50ProgramBuilder, validation, metadata.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Backend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaInterface.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Decoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPlacement.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaProgramHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaShaderInfo.hpp"

namespace hardware::nv_isa {

using gpu::ShaderBackendStage;
using gpu::ShaderError;

namespace {

constexpr uint32_t kFloatSign = 0x80000000u;
constexpr uint8_t kLutAnd = 0xc0, kLutOr = 0xfc, kLutAndNotB = 0x30;
constexpr uint32_t kMaxLayer = 511;   // codegen's clamp of the array layer (NV50 handleTEX)
constexpr uint16_t kNoAddress = 0xffff;

bool is_value(const IrOperand& o) { return o.kind == IrOperand::Kind::Value; }
bool has_modifiers(const IrOperand& o) { return o.neg || o.abs; }

// The LOP3 table bit of inputs (a, b, c): s0 = 0xf0, s1 = 0xcc, s2 = 0xaa.
constexpr uint32_t lut_index(uint32_t a, uint32_t b, uint32_t c) { return a << 2 | b << 1 | c; }
uint8_t swap_lut(uint8_t lut) {
  uint8_t out = 0;
  for (uint32_t a = 0; a < 2; ++a)
    for (uint32_t b = 0; b < 2; ++b)
      for (uint32_t c = 0; c < 2; ++c) out |= static_cast<uint8_t>(((lut >> lut_index(b, a, c)) & 1u) << lut_index(a, b, c));
  return out;
}
uint8_t lut_at_c(uint8_t lut, uint32_t c) {
  const uint8_t half = static_cast<uint8_t>((lut >> c) & 0x55);
  return static_cast<uint8_t>(half | half << 1);
}
bool lut_ignores_c(uint8_t lut) { return (lut & 0x55) == ((lut >> 1) & 0x55); }
// The two-input function of a table that ignores source 2, as 4 bits: bit (a << 1 | b).
uint32_t lut2(uint8_t lut) {
  uint32_t t = 0;
  for (uint32_t a = 0; a < 2; ++a)
    for (uint32_t b = 0; b < 2; ++b) t |= ((lut >> lut_index(a, b, 0)) & 1u) << (a << 1 | b);
  return t;
}
constexpr uint32_t kT2NotB = 0x5;   // ~b

// --- 1. legalisation ------------------------------------------------------------------------------------------------------------------------

class Legalizer {
 public:
  Legalizer(bool vertex, IrProgram& out) : vertex_(vertex), out_(out), b_(out) {}

  bool run(const IrProgram& in) {
    out_.fragment = in.fragment;
    if (!out_.values.append(in.values.view())) [[unlikely]] return false;
    for (const IrInst& x : in.code) {
      b_.line = x.line;
      if (!inst(x)) [[unlikely]] return false;
    }
    return true;
  }

 private:
  // The zero register becomes the immediate 0; immediates take their modifiers into the bits (float sign, or the integer negate of IAdd).
  static IrOperand fold(IrOperand o, bool integer) {
    if (o.kind == IrOperand::Kind::Zero) {
      const bool neg = o.neg, abs = o.abs;
      o = IrOperand::immediate(0);
      o.neg = neg;
      o.abs = abs;
    }
    if (o.kind != IrOperand::Kind::Imm || !has_modifiers(o)) return o;
    if (integer) {
      o.imm = o.neg ? 0u - o.imm : o.imm;
    } else {
      if (o.abs) o.imm &= 0x7fffffffu;
      if (o.neg) o.imm ^= kFloatSign;
    }
    o.neg = o.abs = false;
    return o;
  }

  bool emit_to(IrInst x, uint32_t dst, uint8_t comp) {
    x.dst = dst;
    x.dst_comp = comp;
    x.line = b_.line;
    return b_.emit(x);
  }
  bool emit_new(IrInst x, uint32_t* out) {
    if (!b_.new_value(IrFile::Gpr, 1, out)) [[unlikely]] return false;
    return emit_to(x, *out, 0);
  }
  bool mov_to(IrOperand o, uint32_t dst, uint8_t comp) {
    IrInst m;
    m.op = IrOp::Mov;
    m.src[0] = fold(o, false);
    if (m.src[0].kind == IrOperand::Kind::Const && has_modifiers(m.src[0])) {
      // CVT reads a register: load the word first, then apply the modifiers.
      IrOperand plain = m.src[0];
      plain.neg = plain.abs = false;
      uint32_t v = kIrNoValue;
      if (!mov_new(plain, &v)) [[unlikely]] return false;
      m.src[0].kind = IrOperand::Kind::Value;
      m.src[0].value = v;
      m.src[0].comp = 0;
    }
    return emit_to(m, dst, comp);
  }
  bool mov_new(IrOperand o, uint32_t* out) {
    if (!b_.new_value(IrFile::Gpr, 1, out)) [[unlikely]] return false;
    return mov_to(o, *out, 0);
  }
  // A value carrying the operand's float modifiers (immediates and constants are loaded first).
  bool value(IrOperand o, IrOperand* out) {
    o = fold(o, false);
    if (is_value(o)) return *out = o, true;
    const bool neg = o.neg, abs = o.abs;
    o.neg = o.abs = false;
    uint32_t v = kIrNoValue;
    if (!mov_new(o, &v)) [[unlikely]] return false;
    *out = IrOperand::of(v);
    out->neg = neg;
    out->abs = abs;
    return true;
  }
  // A value without modifiers.
  bool plain_value(IrOperand o, IrOperand* out) {
    o = fold(o, false);
    if (is_value(o) && !has_modifiers(o)) return *out = o, true;
    uint32_t v = kIrNoValue;
    if (!mov_new(o, &v)) [[unlikely]] return false;
    *out = IrOperand::of(v);
    return true;
  }
  // Without the absolute value (FADD / FMUL / FMAD have none), the negate kept.
  bool no_abs(IrOperand o, IrOperand* out) {
    o = fold(o, false);
    if (!o.abs) return *out = o, true;
    const bool neg = o.neg;
    o.neg = false;
    uint32_t v = kIrNoValue;
    if (!mov_new(o, &v)) [[unlikely]] return false;
    *out = IrOperand::of(v);
    out->neg = neg;
    return true;
  }
  // A value or a constant (no immediate).
  bool value_or_const(IrOperand o, IrOperand* out) {
    o = fold(o, false);
    if (o.kind == IrOperand::Kind::Imm) return value(o, out);
    return *out = o, true;
  }
  static void swap01(IrInst& x) {
    const IrOperand t = x.src[0];
    x.src[0] = x.src[1];
    x.src[1] = t;
  }
  static void commute_value_first(IrInst& x) {
    if (!is_value(x.src[0]) && is_value(x.src[1])) swap01(x);
  }

  // dst = a + b (integer), at most one negated.
  bool iadd2(IrOperand a, IrOperand b, uint32_t dst, uint8_t comp, bool fresh, uint32_t* made) {
    a = fold(a, true);
    b = fold(b, true);
    if (!is_value(a) && is_value(b)) {
      const IrOperand t = a;
      a = b;
      b = t;
    }
    if (!is_value(a)) {
      const bool neg = a.neg;
      a.neg = false;
      if (!plain_value(a, &a)) [[unlikely]] return false;
      a.neg = neg;
    }
    if (a.neg && b.neg) {
      uint32_t nb = kIrNoValue;
      if (!iadd2(b, IrOperand::immediate(0), kIrNoValue, 0, true, &nb)) return false;
      b = IrOperand::of(nb);
    }
    IrInst x;
    x.op = IrOp::IAdd;
    x.src[0] = a;
    x.src[1] = b;
    if (fresh) return emit_new(x, made);
    return emit_to(x, dst, comp);
  }

  // dst = lut(a, b) for a table that ignores source 2: a a plain value, b a plain value, constant or immediate (a value when the result
  // is ~b, which needs NOT).
  bool lop2(IrOperand a, IrOperand b, uint8_t lut, uint32_t dst, uint8_t comp, bool fresh, uint32_t* made) {
    a = fold(a, true);
    b = fold(b, true);
    if (!is_value(a) && is_value(b)) {
      const IrOperand t = a;
      a = b;
      b = t;
      lut = swap_lut(lut);
    }
    if (!plain_value(a, &a)) [[unlikely]] return false;
    if (lut2(lut) == kT2NotB && !is_value(b) && !plain_value(b, &b)) [[unlikely]] return false;
    IrInst x;
    x.op = IrOp::Lop3;
    x.sub = lut;
    x.src[0] = a;
    x.src[1] = b;
    x.src[2] = IrOperand::zero();
    if (fresh) return emit_new(x, made);
    return emit_to(x, dst, comp);
  }
  bool lop3(const IrInst& x) {
    const uint8_t lut = x.sub;
    if (x.src[2].kind == IrOperand::Kind::None || x.src[2].kind == IrOperand::Kind::Zero || lut_ignores_c(lut)) {
      return lop2(x.src[0], x.src[1], lut_at_c(lut, 0), x.dst, x.dst_comp, false, nullptr);
    }
    // f(a, b, c) = (f(a, b, 1) & c) | (f(a, b, 0) & ~c).
    uint32_t t0 = kIrNoValue, t1 = kIrNoValue, u = kIrNoValue, v = kIrNoValue;
    IrOperand c;
    if (!plain_value(x.src[2], &c)) [[unlikely]] return false;
    return lop2(x.src[0], x.src[1], lut_at_c(lut, 0), kIrNoValue, 0, true, &t0) &&
           lop2(x.src[0], x.src[1], lut_at_c(lut, 1), kIrNoValue, 0, true, &t1) &&
           lop2(IrOperand::of(t1), c, kLutAnd, kIrNoValue, 0, true, &u) && lop2(IrOperand::of(t0), c, kLutAndNotB, kIrNoValue, 0, true, &v) &&
           lop2(IrOperand::of(u), IrOperand::of(v), kLutOr, x.dst, x.dst_comp, false, nullptr);
  }

  // 16 x 16 multiplies of halves (kNv50Mul16), optionally adding a 32-bit c.
  static IrInst mul16_inst(IrOperand a, bool a_high, IrOperand b, bool b_high, const IrOperand* add) {
    IrInst x;
    x.op = add != nullptr ? IrOp::IMad : IrOp::IMul;
    x.sub = static_cast<uint8_t>(kNv50Mul16 | (a_high ? kNv50MulHigh0 : 0) | (b_high ? kNv50MulHigh1 : 0));
    x.src[0] = a;
    x.src[1] = b;
    if (add != nullptr) x.src[2] = *add;
    return x;
  }
  bool mul16(IrOperand a, bool a_high, IrOperand b, bool b_high, const IrOperand* add, uint32_t* out) {
    return emit_new(mul16_inst(a, a_high, b, b_high, add), out);
  }
  bool shift_imm(IrOp op, IrOperand a, uint32_t count, uint32_t* out) {
    IrInst x;
    x.op = op;
    x.src[0] = a;
    x.src[1] = IrOperand::immediate(count);
    return emit_new(x, out);
  }
  // The low 32 bits of a * b: a.lo * b.hi + a.hi * b.lo, shifted up 16, plus a.lo * b.lo.
  bool imul32(IrOperand a, IrOperand b, uint32_t dst, uint8_t comp) {
    if (!plain_value(a, &a) || !plain_value(b, &b)) [[unlikely]] return false;
    uint32_t t = kIrNoValue, u = kIrNoValue, s = kIrNoValue;
    if (!mul16(a, false, b, true, nullptr, &t)) return false;
    const IrOperand tv = IrOperand::of(t);
    if (!mul16(a, true, b, false, &tv, &u) || !shift_imm(IrOp::Shl, IrOperand::of(u), 16, &s)) return false;
    const IrOperand sv = IrOperand::of(s);
    return emit_to(mul16_inst(a, false, b, false, &sv), dst, comp);
  }
  // The 64-bit product a * b into the two registers of `dst`, from four 16 x 16 products whose partial sums never pass 32 bits:
  //   p0 = al bl; t1 = al bh + (p0 >> 16); t2 = ah bl + (t1 & 0xffff)
  //   low = (p0 & 0xffff) | (t2 << 16); high = ah bh + (t1 >> 16) + (t2 >> 16).
  bool imul_wide(IrOperand a, IrOperand b, uint32_t dst) {
    if (!plain_value(a, &a) || !plain_value(b, &b)) [[unlikely]] return false;
    uint32_t p0 = kIrNoValue, p0h = kIrNoValue, t1 = kIrNoValue, t1l = kIrNoValue, t2 = kIrNoValue, p0l = kIrNoValue, t2s = kIrNoValue;
    uint32_t t1h = kIrNoValue, t2h = kIrNoValue, h = kIrNoValue;
    if (!mul16(a, false, b, false, nullptr, &p0) || !shift_imm(IrOp::Shr, IrOperand::of(p0), 16, &p0h)) return false;
    const IrOperand p0hv = IrOperand::of(p0h);
    if (!mul16(a, false, b, true, &p0hv, &t1)) return false;
    if (!lop2(IrOperand::of(t1), IrOperand::immediate(0xffff), kLutAnd, kIrNoValue, 0, true, &t1l)) return false;
    const IrOperand t1lv = IrOperand::of(t1l);
    if (!mul16(a, true, b, false, &t1lv, &t2)) return false;
    if (!lop2(IrOperand::of(p0), IrOperand::immediate(0xffff), kLutAnd, kIrNoValue, 0, true, &p0l) ||
        !shift_imm(IrOp::Shl, IrOperand::of(t2), 16, &t2s) ||
        !lop2(IrOperand::of(p0l), IrOperand::of(t2s), kLutOr, dst, 0, false, nullptr)) {
      return false;
    }
    if (!shift_imm(IrOp::Shr, IrOperand::of(t1), 16, &t1h) || !shift_imm(IrOp::Shr, IrOperand::of(t2), 16, &t2h)) return false;
    const IrOperand t1hv = IrOperand::of(t1h);
    if (!mul16(a, true, b, true, &t1hv, &h)) return false;
    return iadd2(IrOperand::of(h), IrOperand::of(t2h), dst, 1, false, nullptr);
  }

  bool shift(IrInst x) {
    if (!plain_value(x.src[0], &x.src[0])) [[unlikely]] return false;
    IrOperand n = fold(x.src[1], true);
    if (n.kind == IrOperand::Kind::Imm) {
      n.imm &= 31;
    } else {
      uint32_t masked = kIrNoValue;
      if (!lop2(n, IrOperand::immediate(31), kLutAnd, kIrNoValue, 0, true, &masked)) return false;
      n = IrOperand::of(masked);
    }
    x.src[1] = n;
    return emit_to(x, x.dst, x.dst_comp);
  }

  // w: the reciprocal of the linearly interpolated position w, loaded once.
  bool load_w() {
    if (w_ != kIrNoValue) return true;
    IrInst ipa;
    ipa.op = IrOp::Interp;
    ipa.sub = static_cast<uint8_t>(IrInterp::ScreenLinear);
    ipa.addr = static_cast<uint16_t>(attr::kPosition + 12);
    uint32_t inv_w = kIrNoValue;
    if (!emit_new(ipa, &inv_w)) [[unlikely]] return false;
    return b_.op(IrOp::MuFu, IrOperand::of(inv_w), IrOperand::none(), IrOperand::none(), &w_, static_cast<uint8_t>(IrMuFu::Rcp));
  }

  bool texture(IrInst x) {
    const IrTexTarget target = static_cast<IrTexTarget>(x.tex_target);
    const bool array = target == IrTexTarget::Array1D || target == IrTexTarget::Array2D || target == IrTexTarget::ArrayCube;
    const bool cube = target == IrTexTarget::Cube || target == IrTexTarget::ArrayCube;
    const uint32_t coords = x.tex_coords;
    bool has_lod = x.tex_lod != static_cast<uint8_t>(IrLod::Auto);
    if (coords == 0 || coords > 4 || coords + (has_lod ? 1u : 0u) > 4) [[unlikely]] return false;
    // The destination vector (a fresh value of the lowering) is filled with the coordinates first; TEX reads and overwrites it.
    const uint32_t v = x.dst;
    const uint32_t plain = coords - (array ? 1u : 0u);
    if (cube) {
      // The hardware takes the direction with its largest magnitude 1 (codegen's NV50 handleTEX): scale by 1 / max(|x|, |y|, |z|).
      IrOperand c[3];
      for (uint32_t k = 0; k < 3; ++k)
        if (!value(x.src[k], &c[k])) [[unlikely]] return false;
      uint32_t m = kIrNoValue, m2 = kIrNoValue, r = kIrNoValue;
      if (!b_.op(IrOp::FMax, c[0].absolute(), c[1].absolute(), IrOperand::none(), &m) ||
          !b_.op(IrOp::FMax, c[2].absolute(), IrOperand::of(m), IrOperand::none(), &m2) ||
          !b_.op(IrOp::MuFu, IrOperand::of(m2), IrOperand::none(), IrOperand::none(), &r, static_cast<uint8_t>(IrMuFu::Rcp))) {
        return false;
      }
      for (uint32_t k = 0; k < 3; ++k) {
        IrOperand ck;
        if (!no_abs(c[k], &ck)) [[unlikely]] return false;
        IrInst mul;
        mul.op = IrOp::FMul;
        mul.src[0] = ck;
        mul.src[1] = IrOperand::of(r);
        if (!emit_to(mul, v, static_cast<uint8_t>(k))) [[unlikely]] return false;
      }
    } else {
      for (uint32_t k = 0; k < plain; ++k)
        if (!mov_to(x.src[k], v, static_cast<uint8_t>(k))) [[unlikely]] return false;
    }
    if (array) {
      // The layer as an unsigned integer, rounded to nearest and clamped to 511 (codegen: CVT U32 then MIN 511).
      uint32_t rounded = kIrNoValue, layer = kIrNoValue, limit = kIrNoValue;
      IrOperand l;
      if (!value(x.src[coords - 1], &l) ||
          !b_.op(IrOp::FRnd, l, IrOperand::none(), IrOperand::none(), &rounded, static_cast<uint8_t>(IrRound::Nearest)) ||
          !b_.op(IrOp::F2I, IrOperand::of(rounded), IrOperand::none(), IrOperand::none(), &layer, 0, false) ||
          !mov_new(IrOperand::immediate(kMaxLayer), &limit)) {
        return false;
      }
      IrInst mn;
      mn.op = IrOp::IMin;
      mn.is_signed = false;
      mn.src[0] = IrOperand::of(layer);
      mn.src[1] = IrOperand::of(limit);
      if (!emit_to(mn, v, static_cast<uint8_t>(coords - 1))) [[unlikely]] return false;
    }
    if (has_lod) {
      if (!mov_to(x.src[4], v, static_cast<uint8_t>(coords))) [[unlikely]] return false;
    } else if (vertex_) {
      // No derivatives in a vertex program: an implicit-lod lookup reads level 0.
      if (!mov_to(IrOperand::immediate(0), v, static_cast<uint8_t>(coords))) [[unlikely]] return false;
      x.tex_lod = static_cast<uint8_t>(IrLod::Level);
      has_lod = true;
    }
    for (IrOperand& o : x.src) o = IrOperand::none();
    const uint32_t count = coords + (has_lod ? 1u : 0u);
    for (uint32_t k = 0; k < count; ++k) x.src[k] = IrOperand::of(v, static_cast<uint8_t>(k));
    x.sub = kNv50TexInPlace;
    x.dst = v;
    x.dst_comp = 0;
    x.line = b_.line;
    return b_.emit(x);
  }

  bool inst(const IrInst& in) {
    IrInst x = in;
    switch (x.op) {
      case IrOp::Mov:
        return mov_to(x.src[0], x.dst, x.dst_comp);
      case IrOp::FAdd:
      case IrOp::FMul:
        commute_value_first(x);
        if (!no_abs(x.src[0], &x.src[0]) || !value(x.src[0], &x.src[0]) || !no_abs(x.src[1], &x.src[1])) return false;
        break;
      case IrOp::FFma:
        commute_value_first(x);
        if (!no_abs(x.src[0], &x.src[0]) || !value(x.src[0], &x.src[0]) || !no_abs(x.src[1], &x.src[1]) || !no_abs(x.src[2], &x.src[2]) ||
            !value_or_const(x.src[1], &x.src[1]) || !value_or_const(x.src[2], &x.src[2])) {
          return false;
        }
        if (x.src[1].kind == IrOperand::Kind::Const && x.src[2].kind == IrOperand::Kind::Const && !value(x.src[2], &x.src[2])) return false;
        break;
      case IrOp::FMin:
      case IrOp::FMax:
        commute_value_first(x);
        if (!value(x.src[0], &x.src[0]) || !value_or_const(x.src[1], &x.src[1])) return false;
        break;
      case IrOp::FSetP:
        if (!value(x.src[0], &x.src[0]) || !value_or_const(x.src[1], &x.src[1])) return false;
        break;
      case IrOp::MuFu:
        if (!value(x.src[0], &x.src[0])) return false;
        if (x.sub == static_cast<uint8_t>(IrMuFu::Sqrt)) {
          // sqrt(x) = 1 / rsq(x) (+0 -> rsq +inf -> +0, +inf -> 0 -> +inf).
          IrInst rsq = x;
          rsq.sub = static_cast<uint8_t>(IrMuFu::Rsq);
          rsq.saturate = false;
          uint32_t r = kIrNoValue;
          if (!emit_new(rsq, &r)) [[unlikely]] return false;
          x.sub = static_cast<uint8_t>(IrMuFu::Rcp);
          x.src[0] = IrOperand::of(r);
        }
        break;
      case IrOp::FRnd:
      case IrOp::F2I:
        if (!value(x.src[0], &x.src[0])) return false;
        break;
      case IrOp::I2F:
      case IrOp::IAbs:
        if (!plain_value(x.src[0], &x.src[0])) return false;
        break;
      case IrOp::ISetP:
        if (!plain_value(x.src[0], &x.src[0]) || !value_or_const(x.src[1], &x.src[1])) return false;
        if (x.src[1].kind == IrOperand::Kind::Value && !plain_value(x.src[1], &x.src[1])) return false;
        break;
      case IrOp::IMin:
      case IrOp::IMax:
        commute_value_first(x);
        if (!plain_value(x.src[0], &x.src[0]) || !value_or_const(x.src[1], &x.src[1])) return false;
        break;
      case IrOp::Sel:
        if (!plain_value(x.src[0], &x.src[0]) || !plain_value(x.src[1], &x.src[1])) return false;
        break;
      case IrOp::IAdd: {
        const IrOperand c = fold(x.src[2], true);
        if (x.src[2].kind == IrOperand::Kind::None || (c.kind == IrOperand::Kind::Imm && c.imm == 0)) {
          return iadd2(x.src[0], x.src[1], x.dst, x.dst_comp, false, nullptr);
        }
        uint32_t t = kIrNoValue;
        return iadd2(x.src[0], x.src[1], kIrNoValue, 0, true, &t) && iadd2(IrOperand::of(t), x.src[2], x.dst, x.dst_comp, false, nullptr);
      }
      case IrOp::IMul:
        return imul32(x.src[0], x.src[1], x.dst, x.dst_comp);
      case IrOp::IMad: {
        uint32_t r = kIrNoValue;
        if (!b_.new_value(IrFile::Gpr, 1, &r)) [[unlikely]] return false;
        return imul32(x.src[0], x.src[1], r, 0) && iadd2(IrOperand::of(r), x.src[2], x.dst, x.dst_comp, false, nullptr);
      }
      case IrOp::IMulWide:
        return imul_wide(x.src[0], x.src[1], x.dst);
      case IrOp::Lop3:
        return lop3(x);
      case IrOp::Shl:
      case IrOp::Shr:
        return shift(x);
      case IrOp::StoreAttr:
        if (!plain_value(x.src[0], &x.src[0])) return false;
        break;
      case IrOp::PixelOut:
        // A plain value, immediate or constant (the final move into the output register takes any of them).
        x.src[0] = fold(x.src[0], false);
        if (has_modifiers(x.src[0]) && !plain_value(x.src[0], &x.src[0])) return false;
        break;
      case IrOp::Interp:
        if (x.sub == static_cast<uint8_t>(IrInterp::Perspective)) {
          if (!load_w()) return false;
          x.src[0] = IrOperand::of(w_);
        }
        break;
      case IrOp::Tex:
        return texture(x);
      default:
        break;
    }
    x.line = b_.line;
    return b_.emit(x);
  }

  bool vertex_;
  IrProgram& out_;
  IrBuilder b_;
  uint32_t w_ = kIrNoValue;
};

// --- 2. the interface -------------------------------------------------------------------------------------------------------------------------

bool is_system_value(gcn::TgsiSemantic s) { return s == gcn::TgsiSemantic::VertexId || s == gcn::TgsiSemantic::Instance; }

// The NV50 address of IR address `addr` in a link list: the link whose base it lies in (a component the link reads or writes).
bool find_link(ArrayView<const IrLink> links, ArrayView<const uint16_t> base, uint32_t addr, uint32_t* out) {
  for (uint64_t i = 0; i < links.size() && i < base.size(); ++i) {
    const IrLink& l = links[i];
    if (l.mask == 0 || base[i] == kNoAddress || l.address == 0xffff || addr < l.address) continue;
    const uint32_t delta = addr - l.address;
    if (delta >= 16 || (delta & 3) != 0 || ((l.mask >> (delta / 4)) & 1) == 0) continue;
    if (is_system_value(l.semantic) && delta != 0) continue;
    *out = base[i] + delta;
    return true;
  }
  return false;
}

// --- 3. emission ------------------------------------------------------------------------------------------------------------------------------

struct Frame {
  uint32_t else_label = 0, merge_label = 0;
  bool has_else = false;
};

class Emitter {
 public:
  Emitter(allocators::IAllocator& allocator, const Generation& gen, bool fragment, const IrProgram& program, const IrAllocation& allocation,
          const IrProgram& lowered, const Nv50Interface& io, ArrayView<const uint8_t> out_regs)
      : builder(allocator, gen, fragment ? Nv50ProgramType::Fragment : Nv50ProgramType::Vertex), p_(program), a_(allocation),
        lowered_(lowered), io_(io), out_regs_(out_regs), frames_(allocator) {}

  ShaderError run() {
    for (const IrInst& x : p_.code) {
      line = x.line;
      const ShaderError e = inst(x);
      if (e != ShaderError::None) [[unlikely]] return e;
    }
    line = 0;
    if (frames_.count() != 0) [[unlikely]] return fail(ShaderError::BadArgument, "IF without ENDIF");
    return ShaderError::None;
  }

  Nv50ProgramBuilder builder;
  const char* message = "";
  uint32_t line = 0;

 private:
  ShaderError fail(ShaderError e, const char* why) {
    message = why;
    return e;
  }
  // An encode failure is an internal error (the legaliser and allocator keep every operand encodable), or memory running out.
  ShaderError put_status(Nv50Status s) {
    if (s == Nv50Status::Ok) return ShaderError::None;
    if (builder.out_of_memory()) return fail(ShaderError::OutOfMemory, "out of memory");
    return fail(ShaderError::BadArgument, "an instruction the NV50 encoder refused");
  }
  ShaderError put(const Nv50Instr& i) { return put_status(builder.add(i)); }

  uint8_t reg(uint32_t value, uint32_t comp) const { return static_cast<uint8_t>(a_.location[value] + comp); }
  uint8_t pred(uint32_t value) const { return static_cast<uint8_t>(a_.location[value]); }
  Nv50Operand gpr(const IrOperand& o) const { return Nv50Operand::gpr(reg(o.value, o.comp)); }
  Nv50Operand half(const IrOperand& o, bool high) const { return Nv50Operand::gpr(static_cast<uint8_t>(2 * reg(o.value, o.comp) + (high ? 1 : 0))); }
  Nv50Operand operand(const IrOperand& o) const {
    Nv50Operand r;
    switch (o.kind) {
      case IrOperand::Kind::Value: r = gpr(o); break;
      case IrOperand::Kind::Imm: r = Nv50Operand::immediate(o.imm); break;
      case IrOperand::Kind::Const: r = Nv50Operand::cbuf(o.cb, o.offset); break;
      case IrOperand::Kind::Zero: r = Nv50Operand::immediate(0); break;
      case IrOperand::Kind::None: break;
    }
    r.neg = o.neg;
    r.abs = o.abs;
    return r;
  }
  Nv50Operand dst(const IrInst& x) const { return Nv50Operand::gpr(reg(x.dst, x.dst_comp)); }
  Nv50Guard guard(uint32_t p, bool invert) const { return Nv50Guard::when(invert ? Nv50Condition::Eq : Nv50Condition::Ne, pred(p)); }

  static Nv50Instr typed(Nv50Op op, Nv50Type t) {
    Nv50Instr i;
    i.op = op;
    i.dtype = i.stype = t;
    return i;
  }

  // A copy of `o` (a plain value, immediate or constant) into register `d`, guarded.
  ShaderError move(uint8_t d, const IrOperand& o, Nv50Guard g = Nv50Guard::always()) {
    Nv50Instr i = typed(Nv50Op::Mov, Nv50Type::U32);
    i.dst = Nv50Operand::gpr(d);
    i.guard = g;
    switch (o.kind) {
      case IrOperand::Kind::Value:
        if (has_modifiers(o)) {
          i = typed(Nv50Op::Cvt, Nv50Type::F32);
          i.dst = Nv50Operand::gpr(d);
          i.guard = g;
        }
        i.src[0] = operand(o);
        break;
      case IrOperand::Kind::Imm:
      case IrOperand::Kind::Zero:
        i.src[0] = Nv50Operand::immediate(o.kind == IrOperand::Kind::Imm ? o.imm : 0);
        break;
      case IrOperand::Kind::Const:
        i.op = Nv50Op::Ld;
        i.src[0] = Nv50Operand::cbuf(o.cb, o.offset);
        break;
      case IrOperand::Kind::None: return fail(ShaderError::BadArgument, "a move without a source");
    }
    return put(i);
  }

  // The two-input logic function (a plain value, b a value, constant or immediate) of table `lut`.
  ShaderError logic(const IrInst& x) {
    const uint32_t t = lut2(x.sub);
    const uint8_t d = reg(x.dst, x.dst_comp);
    const IrOperand& a = x.src[0];
    const IrOperand& b = x.src[1];
    switch (t) {
      case 0x0: return move(d, IrOperand::immediate(0));
      case 0xf: return move(d, IrOperand::immediate(0xffffffffu));
      case 0xc: return move(d, a);
      case 0xa: return move(d, b);
      case 0x3:
      case 0x5: {
        const IrOperand& s = t == 0x3 ? a : b;
        if (s.kind == IrOperand::Kind::Imm) return move(d, IrOperand::immediate(~s.imm));
        Nv50Instr i = typed(Nv50Op::Not, Nv50Type::U32);
        i.dst = Nv50Operand::gpr(d);
        i.src[0] = gpr(s);
        return put(i);
      }
      default: break;
    }
    static constexpr Nv50Op kOps[] = {Nv50Op::And, Nv50Op::Or, Nv50Op::Xor};
    for (const Nv50Op op : kOps) {
      for (uint32_t inv = 0; inv < 4; ++inv) {
        const uint32_t i0 = inv & 1, i1 = (inv >> 1) & 1;
        uint32_t table = 0;
        for (uint32_t va = 0; va < 2; ++va) {
          for (uint32_t vb = 0; vb < 2; ++vb) {
            const uint32_t p = va ^ i0, q = vb ^ i1;
            const uint32_t r = op == Nv50Op::And ? (p & q) : op == Nv50Op::Or ? (p | q) : (p ^ q);
            table |= r << (va << 1 | vb);
          }
        }
        if (table != t) continue;
        Nv50Instr i = typed(op, Nv50Type::U32);
        i.dst = Nv50Operand::gpr(d);
        i.src[0] = gpr(a);
        i.src[0].invert = i0 != 0;
        i.src[1] = operand(b);
        i.src[1].invert = i1 != 0;
        return put(i);
      }
    }
    return fail(ShaderError::BadArgument, "a logic table without a two-input form");
  }

  static Nv50Condition condition(IrCmp c, bool float_compare) {
    switch (c) {
      case IrCmp::Lt: return Nv50Condition::Lt;
      case IrCmp::Eq: return Nv50Condition::Eq;
      case IrCmp::Le: return Nv50Condition::Le;
      case IrCmp::Gt: return Nv50Condition::Gt;
      case IrCmp::Ne: return float_compare ? Nv50Condition::Neu : Nv50Condition::Ne;   // the IR's float Ne is unordered
      case IrCmp::Ge: return Nv50Condition::Ge;
    }
    return Nv50Condition::Fl;
  }

  ShaderError inst(const IrInst& x) {
    switch (x.op) {
      case IrOp::Mov: return move(reg(x.dst, x.dst_comp), x.src[0]);
      case IrOp::FAdd:
      case IrOp::FMul:
      case IrOp::FFma: {
        Nv50Instr i = typed(x.op == IrOp::FAdd ? Nv50Op::Add : x.op == IrOp::FMul ? Nv50Op::Mul : Nv50Op::Mad, Nv50Type::F32);
        i.sat = x.saturate;
        i.dst = dst(x);
        i.src[0] = operand(x.src[0]);
        i.src[1] = operand(x.src[1]);
        if (x.op == IrOp::FFma) i.src[2] = operand(x.src[2]);
        return put(i);
      }
      case IrOp::FMin:
      case IrOp::FMax:
      case IrOp::IMin:
      case IrOp::IMax: {
        const bool f = x.op == IrOp::FMin || x.op == IrOp::FMax;
        const bool min = x.op == IrOp::FMin || x.op == IrOp::IMin;
        Nv50Instr i = typed(min ? Nv50Op::Min : Nv50Op::Max, f ? Nv50Type::F32 : x.is_signed ? Nv50Type::S32 : Nv50Type::U32);
        i.dst = dst(x);
        i.src[0] = operand(x.src[0]);
        i.src[1] = operand(x.src[1]);
        return put(i);
      }
      case IrOp::MuFu: {
        const IrMuFu f = static_cast<IrMuFu>(x.sub);
        if (x.saturate || f == IrMuFu::Sqrt) [[unlikely]] return fail(ShaderError::BadArgument, "a special function the legaliser should have split");
        Nv50Instr s = typed(Nv50Op::Sfn, Nv50Type::F32);
        s.dst = dst(x);
        s.src[0] = operand(x.src[0]);
        if (f == IrMuFu::Sin || f == IrMuFu::Cos || f == IrMuFu::Ex2) {
          // The range reduction first (PRESIN / PREEX2 into the destination), then the function of it.
          Nv50Instr pre = typed(f == IrMuFu::Ex2 ? Nv50Op::PreEx2 : Nv50Op::PreSin, Nv50Type::F32);
          pre.dst = dst(x);
          pre.src[0] = operand(x.src[0]);
          if (const ShaderError e = put(pre); e != ShaderError::None) [[unlikely]] return e;
          s.src[0] = dst(x);
        }
        static constexpr Nv50Sfn kSfn[] = {Nv50Sfn::Rcp, Nv50Sfn::Rsq, Nv50Sfn::Rcp, Nv50Sfn::Ex2, Nv50Sfn::Lg2, Nv50Sfn::Sin, Nv50Sfn::Cos};
        s.sfn = kSfn[x.sub < 7 ? x.sub : 0];
        return put(s);
      }
      case IrOp::FRnd: {
        static constexpr Nv50Round kRound[] = {Nv50Round::NI, Nv50Round::MI, Nv50Round::PI, Nv50Round::ZI};
        Nv50Instr i = typed(Nv50Op::Cvt, Nv50Type::F32);
        i.rnd = kRound[x.sub & 3];
        i.dst = dst(x);
        i.src[0] = operand(x.src[0]);
        return put(i);
      }
      case IrOp::F2I: {
        Nv50Instr i = typed(Nv50Op::Cvt, x.is_signed ? Nv50Type::S32 : Nv50Type::U32);
        i.stype = Nv50Type::F32;
        i.rnd = Nv50Round::Z;
        i.dst = dst(x);
        i.src[0] = operand(x.src[0]);
        return put(i);
      }
      case IrOp::I2F: {
        Nv50Instr i = typed(Nv50Op::Cvt, Nv50Type::F32);
        i.stype = x.is_signed ? Nv50Type::S32 : Nv50Type::U32;
        i.dst = dst(x);
        i.src[0] = operand(x.src[0]);
        return put(i);
      }
      case IrOp::IAbs: {
        Nv50Instr i = typed(Nv50Op::Cvt, Nv50Type::S32);
        i.dst = dst(x);
        i.src[0] = gpr(x.src[0]).absolute();
        return put(i);
      }
      case IrOp::FSetP:
      case IrOp::ISetP: {
        const bool f = x.op == IrOp::FSetP;
        Nv50Instr i = typed(Nv50Op::Set, f ? Nv50Type::F32 : x.is_signed ? Nv50Type::S32 : Nv50Type::U32);
        i.dtype = Nv50Type::U32;
        i.cond = condition(static_cast<IrCmp>(x.sub), f);
        i.dst = Nv50Operand::none();
        i.flags_write = true;
        i.flags_reg = pred(x.dst);
        i.src[0] = operand(x.src[0]);
        i.src[1] = operand(x.src[1]);
        return put(i);
      }
      case IrOp::Sel: {
        // d = p ? a : b as two moves; when d already holds one side, only the other is moved under the opposite guard.
        const uint8_t d = reg(x.dst, x.dst_comp), ra = reg(x.src[0].value, x.src[0].comp), rb = reg(x.src[1].value, x.src[1].comp);
        if (d == ra && d == rb) return ShaderError::None;
        if (d == ra) return move(d, x.src[1], guard(x.pred, !x.pred_invert));
        if (d != rb) {
          if (const ShaderError e = move(d, x.src[1]); e != ShaderError::None) [[unlikely]] return e;
        }
        return move(d, x.src[0], guard(x.pred, x.pred_invert));
      }
      case IrOp::IAdd: {
        Nv50Instr i = typed(Nv50Op::Add, Nv50Type::U32);
        i.dst = dst(x);
        i.src[0] = operand(x.src[0]);
        i.src[1] = operand(x.src[1]);
        return put(i);
      }
      case IrOp::IMul:
      case IrOp::IMad: {
        if ((x.sub & kNv50Mul16) == 0) [[unlikely]] return fail(ShaderError::BadArgument, "a 32-bit multiply the legaliser should have split");
        Nv50Instr i = typed(x.op == IrOp::IMul ? Nv50Op::Mul : Nv50Op::Mad, Nv50Type::U32);
        i.stype = Nv50Type::U16;
        i.dst = dst(x);
        i.src[0] = half(x.src[0], (x.sub & kNv50MulHigh0) != 0);
        i.src[1] = half(x.src[1], (x.sub & kNv50MulHigh1) != 0);
        if (x.op == IrOp::IMad) i.src[2] = gpr(x.src[2]);
        return put(i);
      }
      case IrOp::Lop3: return logic(x);
      case IrOp::IMulWide: return fail(ShaderError::BadArgument, "a wide multiply the legaliser should have split");
      case IrOp::Shl:
      case IrOp::Shr: {
        Nv50Instr i = typed(x.op == IrOp::Shl ? Nv50Op::Shl : Nv50Op::Shr, x.is_signed && x.op == IrOp::Shr ? Nv50Type::S32 : Nv50Type::U32);
        i.dst = dst(x);
        i.src[0] = gpr(x.src[0]);
        i.src[1] = operand(x.src[1]);
        return put(i);
      }
      case IrOp::LoadAttr: {
        uint32_t address = 0;
        if (!nv50_input_address(lowered_, io_, x.addr, &address)) [[unlikely]] return fail(ShaderError::Unsupported, "an input outside the NV50 interface");
        Nv50Instr i = typed(Nv50Op::Ld, Nv50Type::U32);
        i.dst = dst(x);
        i.src[0] = Nv50Operand::input(static_cast<int32_t>(address));
        return put(i);
      }
      case IrOp::Interp: {
        uint32_t address = 0;
        if (!nv50_input_address(lowered_, io_, x.addr, &address)) [[unlikely]] return fail(ShaderError::Unsupported, "an input outside the NV50 interface");
        Nv50Instr i = typed(Nv50Op::Interp, Nv50Type::F32);
        i.dst = dst(x);
        i.src[0] = Nv50Operand::input(static_cast<int32_t>(address));
        switch (static_cast<IrInterp>(x.sub)) {
          case IrInterp::Perspective:
            i.interp = Nv50InterpMode::Perspective;
            i.src[1] = gpr(x.src[0]);
            break;
          case IrInterp::Flat: i.interp = Nv50InterpMode::Flat; break;
          case IrInterp::ScreenLinear: i.interp = Nv50InterpMode::Linear; break;
        }
        return put(i);
      }
      case IrOp::StoreAttr: {
        uint32_t address = 0;
        if (!nv50_output_address(lowered_, io_, x.addr, &address)) [[unlikely]] return fail(ShaderError::Unsupported, "an output outside the NV50 interface");
        Nv50Instr i = typed(Nv50Op::Mov, Nv50Type::U32);
        i.dst = Nv50Operand::output(static_cast<int32_t>(address));
        i.src[0] = gpr(x.src[0]);
        return put(i);
      }
      case IrOp::PixelOut: {
        const uint32_t slot = x.addr / 4;
        if ((x.addr & 3) != 0 || slot >= out_regs_.size() || out_regs_[slot] == 0xff) [[unlikely]] return fail(ShaderError::Unsupported, "a pixel output NV50 has no register for");
        return move(out_regs_[slot], x.src[0]);
      }
      case IrOp::Tex: {
        if (x.sub != kNv50TexInPlace) [[unlikely]] return fail(ShaderError::BadArgument, "a texture lookup the legaliser did not pack");
        const IrTexTarget t = static_cast<IrTexTarget>(x.tex_target);
        Nv50Instr i = typed(Nv50Op::Tex, Nv50Type::F32);
        i.dst = Nv50Operand::gpr(reg(x.dst, 0));
        const bool lod = x.tex_lod != static_cast<uint8_t>(IrLod::Auto);
        i.coordinates = static_cast<uint8_t>(x.tex_coords + (lod ? 1 : 0));
        i.tex_op = x.tex_lod == static_cast<uint8_t>(IrLod::Bias) ? Nv50TexOp::Txb : lod ? Nv50TexOp::Txl : Nv50TexOp::Tex;
        i.cube = t == IrTexTarget::Cube || t == IrTexTarget::ArrayCube;
        i.texture = i.sampler = x.sampler;
        i.tex_mask = 0xf;
        return put(i);
      }
      case IrOp::Kill: {
        Nv50Instr i;
        i.op = Nv50Op::Discard;
        if (x.pred != kIrNoValue) i.guard = guard(x.pred, x.pred_invert);
        return put(i);
      }
      case IrOp::If: {
        if (frames_.count() >= kNv50MaxIfDepth) [[unlikely]] return fail(ShaderError::Unsupported, "IF nested deeper than the compiler follows");
        Frame f;
        if (!builder.new_label(&f.else_label) || !builder.new_label(&f.merge_label) || !frames_.push_back(f)) [[unlikely]] {
          return fail(ShaderError::OutOfMemory, "out of memory");
        }
        Nv50Instr join;
        join.op = Nv50Op::JoinAt;
        if (const ShaderError e = put_status(builder.branch(join, f.merge_label)); e != ShaderError::None) [[unlikely]] return e;
        Nv50Instr bra;
        bra.op = Nv50Op::Bra;
        bra.guard = guard(x.pred, !x.pred_invert);
        return put_status(builder.branch(bra, f.else_label));
      }
      case IrOp::Else: {
        if (frames_.count() == 0 || frames_[frames_.count() - 1].has_else) [[unlikely]] return fail(ShaderError::BadArgument, "ELSE without IF");
        Frame& f = frames_[frames_.count() - 1];
        f.has_else = true;
        Nv50Instr bra;
        bra.op = Nv50Op::Bra;
        if (const ShaderError e = put_status(builder.branch(bra, f.merge_label)); e != ShaderError::None) [[unlikely]] return e;
        return put_status(builder.bind(f.else_label));
      }
      case IrOp::EndIf: {
        if (frames_.count() == 0) [[unlikely]] return fail(ShaderError::BadArgument, "ENDIF without IF");
        const Frame f = frames_[frames_.count() - 1];
        (void)frames_.remove_at(frames_.count() - 1);
        if (!f.has_else) {
          if (const ShaderError e = put_status(builder.bind(f.else_label)); e != ShaderError::None) [[unlikely]] return e;
        }
        if (const ShaderError e = put_status(builder.bind(f.merge_label)); e != ShaderError::None) [[unlikely]] return e;
        Nv50Instr nop;
        nop.op = Nv50Op::Nop;
        nop.join = true;
        return put(nop);
      }
    }
    return fail(ShaderError::BadArgument, "an IR operation the NV50 compiler does not know");
  }

  const IrProgram& p_;
  const IrAllocation& a_;
  const IrProgram& lowered_;
  const Nv50Interface& io_;
  ArrayView<const uint8_t> out_regs_;
  List<Frame> frames_;
};

ShaderError fail(gpu::ShaderBinary& out, ShaderError e, const char* message, uint32_t line = 0) {
  out.message = message;
  out.line = line;
  return e;
}

}  // namespace

bool legalize_nv50(bool vertex, const IrProgram& in, IrProgram& out) {
  Legalizer legalizer(vertex, out);
  if (!legalizer.run(in)) [[unlikely]] return false;
  out.input_count = in.input_count;
  out.output_count = in.output_count;
  for (uint32_t i = 0; i < gcn::TgsiShader::kMaxInputs; ++i) out.inputs[i] = in.inputs[i];
  for (uint32_t i = 0; i < gcn::TgsiShader::kMaxOutputs; ++i) out.outputs[i] = in.outputs[i];
  out.samplers_used = in.samplers_used;
  out.constant_rows = in.constant_rows;
  out.color_targets = in.color_targets;
  out.writes_depth = in.writes_depth;
  out.kills = in.kills;
  out.max_if_depth = in.max_if_depth;
  return true;
}

bool nv50_interface(const IrProgram& p, Nv50Interface* out) {
  Nv50Interface io;
  io.fragment = p.fragment;
  for (uint16_t& b : io.input_base) b = kNoAddress;
  for (uint16_t& b : io.output_base) b = kNoAddress;
  if (p.input_count > gcn::TgsiShader::kMaxInputs || p.output_count > gcn::TgsiShader::kMaxOutputs) [[unlikely]] return false;
  if (!p.fragment) {
    uint32_t words = 0;
    for (uint32_t i = 0; i < p.input_count; ++i) {
      const IrLink& l = p.inputs[i];
      if (l.mask == 0 || is_system_value(l.semantic)) continue;
      io.attr_enable[i / 8] |= 0xfu << (4 * (i % 8));
      io.input_base[i] = static_cast<uint16_t>(4 * words);
      words += 4;
    }
    // VERTEXID before INSTANCEID, after the attributes.
    static constexpr gcn::TgsiSemantic kSystemValues[] = {gcn::TgsiSemantic::VertexId, gcn::TgsiSemantic::Instance};
    for (const gcn::TgsiSemantic s : kSystemValues) {
      for (uint32_t i = 0; i < p.input_count; ++i) {
        if (p.inputs[i].mask == 0 || p.inputs[i].semantic != s) continue;
        io.input_base[i] = static_cast<uint16_t>(4 * words);
        (s == gcn::TgsiSemantic::VertexId ? io.vertex_id : io.instance_id) = static_cast<uint16_t>(4 * words);
        io.system_values |= s == gcn::TgsiSemantic::VertexId ? 1u : 2u;
        ++words;
        break;
      }
    }
    if (words > 128) [[unlikely]] return false;   // a[] is addressed in 7 bits of words
    uint32_t outs = 0;
    for (uint32_t i = 0; i < p.output_count; ++i) {
      if (p.outputs[i].mask == 0) continue;
      io.output_base[i] = static_cast<uint16_t>(4 * outs);
      outs += 4;
    }
    io.outputs = outs;
    if (outs > 128) [[unlikely]] return false;
  } else {
    uint32_t position = 0x8;   // w is always there (perspective interpolation needs it)
    for (uint32_t i = 0; i < p.input_count; ++i)
      if (p.inputs[i].semantic == gcn::TgsiSemantic::Position) position |= p.inputs[i].mask;
    io.position_mask = position;
    uint32_t words = static_cast<uint32_t>(__builtin_popcount(position));
    for (uint32_t pass = 0; pass < 2; ++pass) {   // non-flat inputs first, then flat ones
      for (uint32_t i = 0; i < p.input_count; ++i) {
        const IrLink& l = p.inputs[i];
        if (l.mask == 0 || l.semantic == gcn::TgsiSemantic::Position || l.flat != (pass == 1)) continue;
        io.input_base[i] = static_cast<uint16_t>(4 * words);
        words += 4;
        io.interpolants += 4;
        io.non_flat += pass == 0 ? 4u : 0u;
      }
    }
    if (4 * words > 0x200) [[unlikely]] return false;   // INTERP addresses words up to 0x1fc
  }
  *out = io;
  return true;
}

bool nv50_input_address(const IrProgram& p, const Nv50Interface& io, uint32_t addr, uint32_t* out) {
  if (io.fragment && addr >= attr::kPosition && addr < attr::kPosition + 16 && (addr & 3) == 0) {
    const uint32_t c = (addr - attr::kPosition) / 4;
    if (((io.position_mask >> c) & 1) == 0) [[unlikely]] return false;
    *out = 4u * static_cast<uint32_t>(__builtin_popcount(io.position_mask & ((1u << c) - 1)));
    return true;
  }
  return find_link(ArrayView<const IrLink>(p.inputs, p.input_count < gcn::TgsiShader::kMaxInputs ? p.input_count : gcn::TgsiShader::kMaxInputs), ArrayView<const uint16_t>(io.input_base, gcn::TgsiShader::kMaxInputs), addr, out);
}

bool nv50_output_address(const IrProgram& p, const Nv50Interface& io, uint32_t addr, uint32_t* out) {
  if (io.fragment) [[unlikely]] return false;
  return find_link(ArrayView<const IrLink>(p.outputs, p.output_count < gcn::TgsiShader::kMaxOutputs ? p.output_count : gcn::TgsiShader::kMaxOutputs), ArrayView<const uint16_t>(io.output_base, gcn::TgsiShader::kMaxOutputs), addr, out);
}

ShaderError nv50_compile(allocators::IAllocator& allocator, const Generation& generation, const gpu::ShaderSource& source,
                         const gpu::ShaderOptions& options, gpu::ShaderBinary& out, List<Nv50Listed>* listing) {
  out.message = "";
  out.line = 0;
  out.metadata = gpu::ShaderMetadata{};
  if (listing != nullptr) listing->clear();
  if (generation.encoder != Encoder::Nv50) [[unlikely]] return fail(out, ShaderError::BadArgument, "not an NV50 generation");
  if (source.stage != ShaderBackendStage::Vertex && source.stage != ShaderBackendStage::Fragment) [[unlikely]] {
    return fail(out, ShaderError::BadArgument, "a stage this backend does not compile");
  }
  gcn::TgsiShader storage(allocator);
  ShaderError error = ShaderError::None;
  const gcn::TgsiShader* shader = gpu::shader_parsed_source(allocator, source, storage, out, &error);
  if (shader == nullptr) [[unlikely]] return error;
  const bool fragment = source.stage == ShaderBackendStage::Fragment;

  IrProgram lowered(allocator);
  IrLowerOptions lower_options;
  lower_options.color_targets = options.color_targets;
  IrError ir_error;
  if (!lower_tgsi(*shader, lower_options, lowered, &ir_error)) [[unlikely]] return fail(out, ir_error.error, ir_error.message, ir_error.line);
  for (const IrInst& x : lowered.code) {
    // A cube array needs TEXPREP (GT21x) to turn the layer and direction into a 2D array lookup; its result layout is not in the document.
    if (x.op == IrOp::Tex && x.tex_target == static_cast<uint8_t>(IrTexTarget::ArrayCube)) [[unlikely]] {
      return fail(out, ShaderError::Unsupported, "a cube-array texture (NV50 needs TEXPREP)", x.line);
    }
    if (x.op == IrOp::PixelOut && x.addr == kPixelOutputSampleMask) [[unlikely]] {
      return fail(out, ShaderError::Unsupported, "a sample-mask output", x.line);
    }
  }
  if (lowered.max_if_depth > kNv50MaxIfDepth) [[unlikely]] return fail(out, ShaderError::Unsupported, "IF nested deeper than the compiler follows");
  Nv50Interface io;
  if (!nv50_interface(lowered, &io)) [[unlikely]] return fail(out, ShaderError::Unsupported, "more inputs or outputs than the NV50 attribute space holds");

  IrProgram program(allocator);
  if (!legalize_nv50(!fragment, lowered, program)) [[unlikely]] return fail(out, ShaderError::OutOfMemory, "out of memory");

  // Pixel outputs: colour target n in R(4 n + c), the depth after the last colour target.
  uint8_t out_regs[34];
  for (uint8_t& r : out_regs) r = 0xff;
  uint32_t color_mask = 0, results = 0, targets = 0;
  if (fragment) {
    for (const IrInst& x : program.code)
      if (x.op == IrOp::PixelOut && x.addr < kPixelOutputSampleMask) color_mask |= 1u << (x.addr / 4u);
    for (uint32_t t = 0; t < kColorTargets; ++t) {
      if (((color_mask >> (4 * t)) & 0xf) == 0) continue;
      targets = t + 1;
    }
    for (uint32_t s = 0; s < 4 * targets; ++s) out_regs[s] = static_cast<uint8_t>(s);
    results = 4 * targets;
    if (lowered.writes_depth) out_regs[kPixelOutputDepth / 4] = static_cast<uint8_t>(results++);
  }

  IrRegisterLimits limits;
  limits.gprs = kNv50MaxGprs;
  limits.predicates = register_files(generation).condition_codes;
  limits.reserved_low = results;
  IrAllocation allocation(allocator);
  if (!allocate_registers(program, limits, allocator, allocation, &ir_error)) [[unlikely]] return fail(out, ir_error.error, ir_error.message, ir_error.line);

  Emitter emitter(allocator, generation, fragment, program, allocation, lowered, io, ArrayView<const uint8_t>(out_regs, 34));
  if (const ShaderError e = emitter.run(); e != ShaderError::None) [[unlikely]] return fail(out, e, emitter.message, emitter.line);
  List<uint32_t> words(allocator);
  Nv50ProgramStats stats;
  bool oom = false;
  const Nv50Status fs = emitter.builder.finish(options.standalone, words, listing, &stats, &oom);
  if (fs != Nv50Status::Ok) [[unlikely]] {
    if (oom) return fail(out, ShaderError::OutOfMemory, "out of memory");
    return fail(out, fs == Nv50Status::OutOfRange ? ShaderError::TooLarge : ShaderError::BadArgument, "the program could not be laid out");
  }
  // Every word must decode with the envydis tables and leave no bit unread before it leaves the unit.
  uint32_t bad_offset = 0;
  bool unused = false;
  const Nv50DecodeStatus ds = nv50_validate(words.view(), generation, fragment ? Nv50ProgramType::Fragment : Nv50ProgramType::Vertex, &bad_offset, &unused);
  if (ds != Nv50DecodeStatus::Ok || unused) [[unlikely]] return fail(out, ShaderError::BadArgument, "the emitted code does not decode (an encoder defect)");

  out.code.clear();
  if (!gpu::shader_append_words(out.code, words.view())) [[unlikely]] return fail(out, ShaderError::OutOfMemory, "out of memory");
  if (options.max_code_bytes != 0 && out.code.size() > options.max_code_bytes) [[unlikely]] return fail(out, ShaderError::TooLarge, "the code is larger than allowed");

  gpu::ShaderMetadata& m = out.metadata;
  m.stage = source.stage;
  m.code_bytes = static_cast<uint32_t>(out.code.size());
  m.code_alignment = program_placement(generation, fragment ? ShaderStage::Fragment : ShaderStage::Vertex).code_alignment;
  m.input_count = lowered.input_count;
  m.output_count = lowered.output_count;
  for (uint32_t i = 0; i < lowered.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const IrLink& l = lowered.inputs[i];
    const bool placed = l.mask != 0 && io.input_base[i] != kNoAddress;
    m.inputs[i] = gpu::ShaderLink{l.semantic, l.semantic_index, l.flat, placed ? io.input_base[i] : gpu::ShaderLink::kNoLocation};
    m.attributes_used |= !fragment && placed && !is_system_value(l.semantic) ? 1u << i : 0u;
  }
  for (uint32_t i = 0; i < lowered.output_count && i < gpu::ShaderMetadata::kMaxOutputs; ++i) {
    const IrLink& l = lowered.outputs[i];
    const bool placed = !fragment && l.mask != 0 && io.output_base[i] != kNoAddress;
    m.outputs[i] = gpu::ShaderLink{l.semantic, l.semantic_index, l.flat, placed ? io.output_base[i] : gpu::ShaderLink::kNoLocation};
  }
  uint32_t target_mask = 0;
  for (uint32_t t = 0; t < kColorTargets; ++t) target_mask |= ((color_mask >> (4 * t)) & 0xf) != 0 ? 1u << t : 0u;
  m.samplers_used = lowered.samplers_used;
  m.color_outputs = fragment ? target_mask : 0;
  m.constant_rows = lowered.constant_rows;
  m.discards = lowered.kills;
  m.writes_depth = lowered.writes_depth;
  ShaderInfo info;
  if (!hardware_register_count(generation, allocation.gprs_used, &info.gpr_count)) [[unlikely]] return fail(out, ShaderError::TooLarge, "too many registers");
  m.vector_registers = info.gpr_count;
  info.writes_depth = lowered.writes_depth;
  info.uses_kill = lowered.kills;
  if (!pack_shader_info(info, ArrayView<uint32_t>(m.target, gpu::ShaderMetadata::kTargetWords))) [[unlikely]]
    return fail(out, ShaderError::BadArgument, "the shader information does not fit its words");
  m.target[target::kConstantBuffer] = kTgsiConstantBuffer;
  m.target[target::kInstructions] = stats.instructions;
  m.target[target::kPixelOutputRegisters] = results;
  m.target[target::kColorOutputMasks] = color_mask;
  if (fragment) {
    m.target[target::kNv50PositionMask] = io.position_mask;
    m.target[target::kNv50Interpolants] = (io.interpolants & 0xffffu) | (io.non_flat << 16);
    // codegen's FP_RESULT_COUNT is at least 4 (nv50_program.c).
    m.target[target::kNv50Results] = results == 0 ? 4 : results;
  } else {
    m.target[target::kNv50AttrEnable0] = io.attr_enable[0];
    m.target[target::kNv50AttrEnable1] = io.attr_enable[1];
    m.target[target::kNv50SystemValues] = io.system_values;
    m.target[target::kNv50Results] = io.outputs;
  }
  m.target[target::kNv50Flags] = (targets > 1 ? kNv50FlagMultipleResults : 0) | (lowered.writes_depth ? kNv50FlagDepth : 0) |
                                 (lowered.kills ? kNv50FlagKill : 0) | (lowered.max_if_depth << 8);
  m.target[target::kNv50CodeTargets] = stats.targets;
  return ShaderError::None;
}

const char* NvIsaNv50Backend::name() const {
  if (generation_.encoder != Encoder::Nv50) return "NVIDIA NV50 encoder (unusable generation)";
  switch (generation_.sm) {
    case 10: return "NVIDIA SM 1.0 (G80)";
    case 11: return "NVIDIA SM 1.1 (G84-G98)";
    case 12: return "NVIDIA SM 1.2 (GT21x, MCP7x)";
    case 13: return "NVIDIA SM 1.3 (GT200)";
    default: return "NVIDIA NV50 encoder (unusable generation)";
  }
}

bool NvIsaNv50Backend::supports(ShaderBackendStage stage) const {
  return generation_.encoder == Encoder::Nv50 && (stage == ShaderBackendStage::Vertex || stage == ShaderBackendStage::Fragment);
}

ShaderError NvIsaNv50Backend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  return nv50_compile(allocator_, generation_, source, options, out, nullptr);
}

}  // namespace hardware::nv_isa

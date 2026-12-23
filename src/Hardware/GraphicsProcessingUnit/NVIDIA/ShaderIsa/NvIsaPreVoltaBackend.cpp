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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPreVoltaBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaFraming.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaInterface.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPlacement.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaProgramHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaShaderInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm20Encoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm32Encoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm50Encoder.hpp"

namespace hardware::nv_isa {

using gpu::ShaderBackendStage;
using gpu::ShaderError;

namespace {

constexpr uint32_t kNoLabel = 0xffffffffu;
constexpr uint32_t kFloatNegZero = 0x80000000u;
constexpr uint32_t kFloatSign = 0x80000000u;
constexpr uint8_t kLutAnd = 0xc0, kLutOr = 0xfc, kLutAndNotB = 0x30;
constexpr uint32_t kMaxIfDepth = 64;      // the emitter's frame stack; the CRS spill area covers any depth (crs_bytes_for_depth)

bool is_register(const IrOperand& o) { return o.kind == IrOperand::Kind::Value || o.kind == IrOperand::Kind::Zero; }
bool is_zero(const IrOperand& o) { return o.kind == IrOperand::Kind::None || (o.kind == IrOperand::Kind::Zero && !o.neg); }
bool has_modifiers(const IrOperand& o) { return o.neg || o.abs; }

// What source 1 (the variable slot, 6.2-6.4) may hold as an immediate for an operation.
enum class ImmForm : uint8_t {
  Float20,   // a float whose low 12 bits are zero
  Int20,     // an integer that sign-extends from 20 bits
  Any,       // any 32-bit value (the operation has a 32-bit immediate form)
};

bool imm_fits(uint32_t value, ImmForm form) {
  switch (form) {
    case ImmForm::Float20: return sm50_float_imm_fits(value);
    case ImmForm::Int20: return sm50_int_imm_fits(value);
    case ImmForm::Any: return true;
  }
  return false;
}

// The LOP3 table bit of inputs (a, b, c): s0 = 0xf0, s1 = 0xcc, s2 = 0xaa.
constexpr uint32_t lut_index(uint32_t a, uint32_t b, uint32_t c) { return a << 2 | b << 1 | c; }

// The table with sources 0 and 1 exchanged.
uint8_t swap_lut(uint8_t lut) {
  uint8_t out = 0;
  for (uint32_t a = 0; a < 2; ++a)
    for (uint32_t b = 0; b < 2; ++b)
      for (uint32_t c = 0; c < 2; ++c) out |= static_cast<uint8_t>(((lut >> lut_index(b, a, c)) & 1u) << lut_index(a, b, c));
  return out;
}
// The table restricted to source 2 = `c`, made independent of source 2.
uint8_t lut_at_c(uint8_t lut, uint32_t c) {
  const uint8_t half = static_cast<uint8_t>((lut >> c) & 0x55);
  return static_cast<uint8_t>(half | half << 1);
}
bool lut_ignores_c(uint8_t lut) { return (lut & 0x55) == ((lut >> 1) & 0x55); }

// --- 1. legalisation ----------------------------------------------------------------------------------------------------------------------------

class Legalizer {
 public:
  Legalizer(const Generation& generation, bool vertex, IrProgram& out) : gen_(generation), vertex_(vertex), out_(out), b_(out) {}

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
  // Immediates take no modifiers: they are folded into the bits (float sign, or integer negate for IAdd).
  static IrOperand fold(IrOperand o, bool integer) {
    if (o.kind != IrOperand::Kind::Imm || (!o.neg && !o.abs)) return o;
    if (integer) {
      o.imm = o.neg ? 0u - o.imm : o.imm;
    } else {
      if (o.abs) o.imm &= 0x7fffffffu;
      if (o.neg) o.imm ^= kFloatSign;
    }
    o.neg = o.abs = false;
    return o;
  }
  // A move of `o` into register `comp` of `dst`: MOV for a plain operand, FADD for one with float modifiers (x + -0 for a register, -RZ + c
  // for a constant). -0 + x and x + -0 are x for every x, signed zeros included.
  static void move_inst(IrInst& m, uint32_t dst, uint8_t comp, IrOperand o) {
    m = IrInst{};
    m.dst = dst;
    m.dst_comp = comp;
    o = fold(o, false);
    if (o.kind == IrOperand::Kind::Imm || !has_modifiers(o)) {
      m.op = IrOp::Mov;
      m.src[0] = o;
    } else if (is_register(o)) {
      m.op = IrOp::FAdd;
      m.src[0] = o;
      m.src[1] = IrOperand::immediate(kFloatNegZero);
    } else {
      m.op = IrOp::FAdd;
      m.src[0] = IrOperand::zero().negated();
      m.src[1] = o;
    }
  }
  bool materialize(IrOperand o, IrOperand* out) {
    uint32_t v = kIrNoValue;
    IrInst m;
    if (!b_.new_value(IrFile::Gpr, 1, &v)) [[unlikely]] return false;
    move_inst(m, v, 0, o);
    m.line = b_.line;
    if (!b_.emit(m)) [[unlikely]] return false;
    *out = IrOperand::of(v);
    return true;
  }
  // A register operand, its modifiers kept.
  bool reg(IrOperand o, IrOperand* out) {
    if (is_register(o)) {
      *out = o;
      return true;
    }
    return materialize(o, out);
  }
  // A register operand without modifiers.
  bool plain_reg(IrOperand o, IrOperand* out) {
    if (is_register(o) && !has_modifiers(o)) {
      *out = o;
      return true;
    }
    return materialize(o, out);
  }
  // Any operand without modifiers (immediates are already folded).
  bool plain(IrOperand o, IrOperand* out) {
    if (!has_modifiers(o) || o.kind == IrOperand::Kind::Imm) {
      *out = o;
      return true;
    }
    return materialize(o, out);
  }
  // Without the absolute value (FMUL / FFMA cannot carry it), the negate kept.
  bool no_abs(IrOperand o, IrOperand* out) {
    if (!o.abs) {
      *out = o;
      return true;
    }
    const bool neg = o.neg;
    o.neg = false;
    if (!materialize(o, out)) [[unlikely]] return false;
    out->neg = neg;
    return true;
  }
  // Source 1: an immediate that the form cannot hold goes into a register.
  bool slot1(IrOperand o, ImmForm form, IrOperand* out) {
    if (o.kind == IrOperand::Kind::Imm && !imm_fits(o.imm, form)) return materialize(o, out);
    *out = o;
    return true;
  }
  bool commutative_first_register(IrInst& x) {
    if (!is_register(x.src[0]) && is_register(x.src[1])) {
      const IrOperand t = x.src[0];
      x.src[0] = x.src[1];
      x.src[1] = t;
    }
    return reg(x.src[0], &x.src[0]);
  }
  // FFMA / IMAD: source 0 a register, source 1 an immediate of `form` or a constant, source 2 a register or a constant (never an immediate),
  // and at most one of sources 1 and 2 not a register.
  bool three_source(IrInst& x, ImmForm form) {
    if (!commutative_first_register(x)) return false;
    if (!slot1(x.src[1], form, &x.src[1])) return false;
    if (x.src[2].kind == IrOperand::Kind::Imm && !reg(x.src[2], &x.src[2])) return false;
    if (!is_register(x.src[1]) && !is_register(x.src[2])) return reg(x.src[2], &x.src[2]);
    return true;
  }
  // The product sign of FMUL / FFMA with an immediate source 1 goes into the immediate (the 32-bit forms have no product negate).
  static void fold_product_sign(IrInst& x) {
    if (x.src[1].kind == IrOperand::Kind::Imm && x.src[0].neg) {
      x.src[0].neg = false;
      x.src[1].imm ^= kFloatSign;
    }
  }

  bool emit_new(IrInst x, uint32_t* out) {
    if (!b_.new_value(IrFile::Gpr, 1, out)) [[unlikely]] return false;
    x.dst = *out;
    x.dst_comp = 0;
    x.line = b_.line;
    return b_.emit(x);
  }

  // dst = a + b with at most one source negated.
  bool iadd2(IrOperand a, IrOperand b, uint32_t dst, uint8_t comp, bool fresh, uint32_t* made) {
    if (!is_register(a) && is_register(b)) {
      const IrOperand t = a;
      a = b;
      b = t;
    }
    if (!reg(a, &a)) return false;
    if (a.neg && b.neg) {
      // -a + -b: negate b on its own first.
      uint32_t nb = kIrNoValue;
      if (!iadd2(IrOperand::zero(), b, kIrNoValue, 0, true, &nb)) return false;
      b = IrOperand::of(nb);
    }
    if (!slot1(b, ImmForm::Any, &b)) return false;
    IrInst x;
    x.op = IrOp::IAdd;
    x.src[0] = a;
    x.src[1] = b;
    if (fresh) return emit_new(x, made);
    x.dst = dst;
    x.dst_comp = comp;
    x.line = b_.line;
    return b_.emit(x);
  }

  // dst = lut(a, b) for a table that ignores source 2.
  bool lop2(IrOperand a, IrOperand b, uint8_t lut, uint32_t dst, uint8_t comp, bool fresh, uint32_t* made) {
    if (!is_register(a) && is_register(b)) {
      const IrOperand t = a;
      a = b;
      b = t;
      lut = swap_lut(lut);
    }
    if (!plain_reg(a, &a) || !plain(b, &b)) return false;
    IrInst x;
    x.op = IrOp::Lop3;
    x.sub = lut;
    x.src[0] = a;
    x.src[1] = b;
    x.src[2] = IrOperand::zero();
    if (fresh) return emit_new(x, made);
    x.dst = dst;
    x.dst_comp = comp;
    x.line = b_.line;
    return b_.emit(x);
  }

  bool lop3(const IrInst& x) {
    const uint8_t lut = x.sub;
    if (is_zero(x.src[2]) || lut_ignores_c(lut)) return lop2(x.src[0], x.src[1], lut_at_c(lut, 0), x.dst, x.dst_comp, false, nullptr);
    // f(a, b, c) = (f(a, b, 1) & c) | (f(a, b, 0) & ~c).
    uint32_t t0 = kIrNoValue, t1 = kIrNoValue, u = kIrNoValue, v = kIrNoValue;
    IrOperand c = x.src[2];
    if (!plain_reg(c, &c)) return false;
    return lop2(x.src[0], x.src[1], lut_at_c(lut, 0), kIrNoValue, 0, true, &t0) &&
           lop2(x.src[0], x.src[1], lut_at_c(lut, 1), kIrNoValue, 0, true, &t1) &&
           lop2(IrOperand::of(t1), c, kLutAnd, kIrNoValue, 0, true, &u) && lop2(IrOperand::of(t0), c, kLutAndNotB, kIrNoValue, 0, true, &v) &&
           lop2(IrOperand::of(u), IrOperand::of(v), kLutOr, x.dst, x.dst_comp, false, nullptr);
  }

  // The shifts clamp counts of 32 and more; the IR's count is modulo 32.
  bool shift(IrInst x) {
    if (!plain_reg(x.src[0], &x.src[0])) return false;
    IrOperand& n = x.src[1];
    if (n.kind == IrOperand::Kind::Imm) {
      n.imm &= 31;
    } else if (n.kind != IrOperand::Kind::Zero) {
      uint32_t masked = kIrNoValue;
      if (!lop2(n, IrOperand::immediate(31), kLutAnd, kIrNoValue, 0, true, &masked)) return false;
      n = IrOperand::of(masked);
    }
    return b_.emit(x);
  }

  bool inst(const IrInst& in) {
    IrInst x = in;
    const bool integer = x.op == IrOp::IAdd;
    for (IrOperand& o : x.src) o = fold(o, integer);
    switch (x.op) {
      case IrOp::Mov:
        if (x.sub == 0) {
          const IrInst original = x;
          move_inst(x, original.dst, original.dst_comp, original.src[0]);
          x.line = original.line;
          // A modifier-carrying move became FADD x, -0 (or -RZ + c): legal as it stands.
        }
        break;
      case IrOp::FAdd:
        if (!commutative_first_register(x) || !slot1(x.src[1], x.saturate ? ImmForm::Float20 : ImmForm::Any, &x.src[1])) return false;
        break;
      case IrOp::FMul:
        if (!no_abs(x.src[0], &x.src[0]) || !no_abs(x.src[1], &x.src[1]) || !commutative_first_register(x)) return false;
        fold_product_sign(x);
        if (!slot1(x.src[1], x.saturate ? ImmForm::Float20 : ImmForm::Any, &x.src[1])) return false;
        break;
      case IrOp::FFma:
        if (!no_abs(x.src[0], &x.src[0]) || !no_abs(x.src[1], &x.src[1]) || !no_abs(x.src[2], &x.src[2])) return false;
        if (!commutative_first_register(x)) return false;
        fold_product_sign(x);
        if (!three_source(x, ImmForm::Float20)) return false;
        break;
      case IrOp::FMin:
      case IrOp::FMax:
        if (!commutative_first_register(x) || !slot1(x.src[1], ImmForm::Float20, &x.src[1])) return false;
        break;
      case IrOp::FSetP:
        if (!reg(x.src[0], &x.src[0]) || !slot1(x.src[1], ImmForm::Float20, &x.src[1])) return false;
        break;
      case IrOp::MuFu:
        if (!reg(x.src[0], &x.src[0])) return false;
        if (x.sub == static_cast<uint8_t>(IrMuFu::Sqrt) && gen_.sm < 52) {
          // MUFU.SQRT exists from SM 5.2: sqrt(x) = 1 / rsq(x) (+0 -> rsq +inf -> +0, +inf -> 0 -> +inf).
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
        if (!reg(x.src[0], &x.src[0])) return false;
        break;
      case IrOp::I2F:
      case IrOp::IAbs:
        if (!plain_reg(x.src[0], &x.src[0])) return false;
        break;
      case IrOp::ISetP:
        if (!plain_reg(x.src[0], &x.src[0]) || !plain(x.src[1], &x.src[1]) || !slot1(x.src[1], ImmForm::Int20, &x.src[1])) return false;
        break;
      case IrOp::IMin:
      case IrOp::IMax:
      case IrOp::IMulWide:
        if (!commutative_first_register(x) || !slot1(x.src[1], ImmForm::Int20, &x.src[1])) return false;
        break;
      case IrOp::IMul:
        if (!commutative_first_register(x) || !slot1(x.src[1], ImmForm::Any, &x.src[1])) return false;
        break;
      case IrOp::IMad:
        if (!three_source(x, ImmForm::Int20)) return false;
        break;
      case IrOp::IAdd: {
        if (is_zero(x.src[2])) return iadd2(x.src[0], x.src[1], x.dst, x.dst_comp, false, nullptr);
        uint32_t t = kIrNoValue;
        return iadd2(x.src[0], x.src[1], kIrNoValue, 0, true, &t) && iadd2(IrOperand::of(t), x.src[2], x.dst, x.dst_comp, false, nullptr);
      }
      case IrOp::Lop3:
        return lop3(x);
      case IrOp::Shl:
      case IrOp::Shr:
        return shift(x);
      case IrOp::Sel:
        if (!plain(x.src[0], &x.src[0]) || !plain(x.src[1], &x.src[1])) return false;
        if (!is_register(x.src[0])) {
          if (is_register(x.src[1])) {
            const IrOperand t = x.src[0];
            x.src[0] = x.src[1];
            x.src[1] = t;
            x.pred_invert = !x.pred_invert;
          } else if (!reg(x.src[0], &x.src[0])) {
            return false;
          }
        }
        if (!slot1(x.src[1], ImmForm::Int20, &x.src[1])) return false;
        break;
      case IrOp::StoreAttr:
        if (!plain_reg(x.src[0], &x.src[0])) return false;
        break;
      case IrOp::PixelOut:
        if (!plain(x.src[0], &x.src[0])) return false;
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
    return b_.emit(x);
  }

  // w, the reciprocal of the interpolated a[0x7c] (1/w), loaded once at the first perspective input.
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

  bool put(uint32_t vec, uint8_t comp, IrOperand o, uint8_t sub = 0) {
    IrInst m;
    move_inst(m, vec, comp, o);
    m.sub = m.op == IrOp::Mov ? sub : 0;
    m.line = b_.line;
    return b_.emit(m);
  }

  static uint8_t width_for(uint32_t registers) { return registers <= 1 ? 1 : registers == 2 ? 2 : 4; }

  // The array layer as an unsigned integer, rounded to nearest (negative layers become 0).
  bool layer(IrOperand coordinate, uint32_t* out) {
    uint32_t rounded = kIrNoValue;
    return b_.op(IrOp::FRnd, coordinate, IrOperand::none(), IrOperand::none(), &rounded, static_cast<uint8_t>(IrRound::Nearest)) &&
           b_.op(IrOp::F2I, IrOperand::of(rounded), IrOperand::none(), IrOperand::none(), out, 0, false);
  }

  bool texture(IrInst x) {
    const IrTexTarget target = static_cast<IrTexTarget>(x.tex_target);
    const bool array = target == IrTexTarget::Array1D || target == IrTexTarget::Array2D || target == IrTexTarget::ArrayCube;
    const uint32_t coords = x.tex_coords;
    if (coords == 0 || coords > 4) [[unlikely]] return false;
    const bool has_lod = x.tex_lod != static_cast<uint8_t>(IrLod::Auto);
    const IrOperand handle = IrOperand::constant(kTgsiTextureHandleBuffer, static_cast<uint16_t>(x.sampler * 4u));
    uint32_t layer_value = kIrNoValue;
    if (array && !layer(x.src[coords - 1], &layer_value)) return false;
    const uint32_t plain_coords = coords - (array ? 1 : 0);
    // A vertex program has no derivatives: implicit-lod lookups read level 0.
    if (vertex_ && !has_lod) x.tex_lod = static_cast<uint8_t>(IrLod::Level) | kSm70TexLodZero;

    uint32_t v0 = kIrNoValue, v1 = kIrNoValue;
    if (gen_.encoder == Encoder::Sm50) {
      // NAK's SM 5.0 packing: (layer, coordinates) and (handle, bias or level).
      if (!b_.new_value(IrFile::Gpr, width_for(coords), &v0) || !b_.new_value(IrFile::Gpr, width_for(has_lod ? 2 : 1), &v1)) [[unlikely]] return false;
      uint8_t k = 0;
      if (array && !put(v0, k++, IrOperand::of(layer_value))) return false;
      for (uint32_t c = 0; c < plain_coords; ++c)
        if (!put(v0, k++, x.src[c])) return false;
      if (!put(v1, 0, handle, kSm70MovTextureHandle)) return false;
      if (has_lod && !put(v1, 1, x.src[4])) return false;
      x.sub = kPreVoltaTexMaxwell;
    } else {
      // SM 3.x: one stream (handle, layer, coordinates, level); SM 2.x the same without the handle. The first four registers are source 0.
      const bool kepler = gen_.encoder == Encoder::Sm32 || gen_.family == Family::KeplerA;
      IrOperand stream[8];
      uint8_t n = 0;
      if (kepler) stream[n++] = handle;
      if (array) stream[n++] = IrOperand::of(layer_value);
      for (uint32_t c = 0; c < plain_coords; ++c) stream[n++] = x.src[c];
      if (has_lod) stream[n++] = x.src[4];
      if (!b_.new_value(IrFile::Gpr, width_for(n < 4 ? n : 4), &v0)) [[unlikely]] return false;
      if (n > 4 && !b_.new_value(IrFile::Gpr, width_for(n - 4u), &v1)) [[unlikely]] return false;
      for (uint8_t k = 0; k < n; ++k) {
        const uint8_t sub = kepler && k == 0 ? kSm70MovTextureHandle : 0;
        if (!put(k < 4 ? v0 : v1, static_cast<uint8_t>(k & 3), stream[k], sub)) return false;
      }
      x.sub = kepler ? kPreVoltaTexKepler : kPreVoltaTexFermi;
    }
    for (IrOperand& o : x.src) o = IrOperand::none();
    x.src[0] = IrOperand::of(v0);
    if (v1 != kIrNoValue) x.src[1] = IrOperand::of(v1);
    return b_.emit(x);
  }

  const Generation& gen_;
  bool vertex_;
  IrProgram& out_;
  IrBuilder b_;
  uint32_t w_ = kIrNoValue;
};

// --- 2. emission ------------------------------------------------------------------------------------------------------------------------------

struct HwInst {
  InstructionBits bits;
  SchedInstr sched;
  bool branch = false;            // BRA or SSY: its offset is written after layout
  bool jumps = false;             // BRA or SYNC: control may continue at `label`
  bool ends_block = false;        // BRA, SYNC or EXIT
  bool falls_through = true;      // a guarded BRA, a SYNC (the other path of the region follows), or anything else
  uint32_t label = kNoLabel;
};

struct IfFrame {
  uint32_t else_label = kNoLabel, merge_label = kNoLabel;
  bool has_else = false;
};

Sm70FloatCmp float_cmp(IrCmp c) {
  switch (c) {
    case IrCmp::Lt: return Sm70FloatCmp::OrdLt;
    case IrCmp::Eq: return Sm70FloatCmp::OrdEq;
    case IrCmp::Le: return Sm70FloatCmp::OrdLe;
    case IrCmp::Gt: return Sm70FloatCmp::OrdGt;
    case IrCmp::Ne: return Sm70FloatCmp::UnordNe;
    case IrCmp::Ge: return Sm70FloatCmp::OrdGe;
  }
  return Sm70FloatCmp::OrdEq;
}

Sm70IntCmp int_cmp(IrCmp c) {
  switch (c) {
    case IrCmp::Lt: return Sm70IntCmp::Lt;
    case IrCmp::Eq: return Sm70IntCmp::Eq;
    case IrCmp::Le: return Sm70IntCmp::Le;
    case IrCmp::Gt: return Sm70IntCmp::Gt;
    case IrCmp::Ne: return Sm70IntCmp::Ne;
    case IrCmp::Ge: return Sm70IntCmp::Ge;
  }
  return Sm70IntCmp::Eq;
}

Sm50TexDim tex_dim(IrTexTarget t) {
  switch (t) {
    case IrTexTarget::T1D: return Sm50TexDim::D1;
    case IrTexTarget::T2D: return Sm50TexDim::D2;
    case IrTexTarget::T3D: return Sm50TexDim::D3;
    case IrTexTarget::Cube: return Sm50TexDim::Cube;
    case IrTexTarget::Array1D: return Sm50TexDim::Array1D;
    case IrTexTarget::Array2D: return Sm50TexDim::Array2D;
    case IrTexTarget::ArrayCube: return Sm50TexDim::ArrayCube;
  }
  return Sm50TexDim::D2;
}

// Whether the encoder has a TEXDEPBAR (SM 3.0 through the SM 2.x encoder, SM 3.2).
template <typename Enc>
concept HasTexDepBar = requires(const Enc& e, InstructionBits* bits) { e.encode(Sm32TexDepBar{}, bits); };

template <typename Enc>
class Emitter {
 public:
  Emitter(allocators::IAllocator& allocator, const Generation& generation, const IrProgram& program, const IrAllocation& allocation,
          const PixelOutputLayout& outputs)
      : enc_(generation), p_(program), a_(allocation), outputs_(outputs), hw_(allocator), labels_(allocator), frames_(allocator) {}

  ShaderError run(bool standalone);
  const char* message = "";
  uint32_t line = 0;
  List<HwInst>& instructions() { return hw_; }
  List<uint32_t>& labels() { return labels_; }

 private:
  ShaderError fail(ShaderError e, const char* m) {
    message = m;
    return e;
  }
  uint8_t reg(uint32_t value, uint8_t comp = 0) const { return static_cast<uint8_t>(a_.location[value] + comp); }
  uint8_t pred(uint32_t value) const { return static_cast<uint8_t>(a_.location[value]); }
  Sm70Src src(const IrOperand& o) const {
    Sm70Src s;
    switch (o.kind) {
      case IrOperand::Kind::Value: s = Sm70Src::r(reg(o.value, o.comp)); break;
      case IrOperand::Kind::Zero: s = Sm70Src::zero(); break;
      case IrOperand::Kind::Imm: return Sm70Src::immediate(o.imm);
      case IrOperand::Kind::Const: s = Sm70Src::cbuf(o.cb, o.offset); break;
      default: return Sm70Src::zero();
    }
    return s.negated(o.neg).absolute(o.abs);
  }
  SchedReg sreg(const IrOperand& o, uint8_t count = 1) const {
    if (o.kind != IrOperand::Kind::Value) return SchedReg{};
    return SchedReg::gpr(reg(o.value, o.comp), count);
  }
  Sm70Dst dst(const IrInst& x) const { return Sm70Dst::r(reg(x.dst, x.dst_comp)); }
  SchedReg sdst(const IrInst& x, uint8_t count = 1) const { return SchedReg::gpr(reg(x.dst, x.dst_comp), count); }
  bool new_label(uint32_t* out) {
    if (!labels_.push_back(kNoLabel)) [[unlikely]] return false;
    *out = static_cast<uint32_t>(labels_.count() - 1);
    return true;
  }
  void place(uint32_t label) { labels_[label] = static_cast<uint32_t>(hw_.count()); }

  template <typename Op>
  ShaderError put(const Op& op, const SchedInstr& sched, const HwInst* extra = nullptr) {
    HwInst h;
    if (extra) h = *extra;
    const Sm70Status status = enc_.encode(op, &h.bits);
    if (status != Sm70Status::Ok) [[unlikely]] return fail(ShaderError::Unsupported, sm70_status_name(status));
    h.sched = sched;
    if (!hw_.push_back(h)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
    return ShaderError::None;
  }
  static SchedInstr sched(SchedOp op, SchedReg d = {}, SchedReg s0 = {}, SchedReg s1 = {}, SchedReg s2 = {}) {
    SchedInstr i;
    i.op = op;
    i.dst[0] = d;
    i.src[0] = s0;
    i.src[1] = s1;
    i.src[2] = s2;
    return i;
  }
  ShaderError inst(const IrInst& x);
  ShaderError lop(const IrInst& x);
  ShaderError sync(uint32_t merge_label);

  Enc enc_;
  const IrProgram& p_;
  const IrAllocation& a_;
  const PixelOutputLayout& outputs_;
  List<HwInst> hw_;
  List<uint32_t> labels_;   // per label: the instruction index it is placed before
  List<IfFrame> frames_;
};

template <typename Enc>
ShaderError Emitter<Enc>::lop(const IrInst& x) {
  PreVoltaLop l;
  if (!pre_volta_lop(x.sub, &l)) [[unlikely]] return fail(ShaderError::BadArgument, "a LOP3 table that was not legalised");
  const IrOperand* const operands[3] = {&x.src[0], &x.src[1], nullptr};
  auto operand = [&](uint8_t which, bool invert) {
    Sm70Src s = which == 2 ? Sm70Src::zero() : src(*operands[which]);
    if (!invert) return s;
    // A bitwise not: the source's not bit, or the immediate's bits (RZ inverted is the immediate 0xffffffff).
    if (s.kind == Sm70Src::Kind::Zero) return Sm70Src::immediate(0xffffffffu);
    if (s.kind == Sm70Src::Kind::Imm32) return Sm70Src::immediate(~s.imm);
    return s.negated();
  };
  Sm50Lop2 o;
  o.dst = dst(x);
  o.src0 = operand(l.src0, l.invert0);
  o.src1 = operand(l.src1, l.invert1);
  o.op = static_cast<Sm50LogicOp>(l.op);
  if (o.src0.kind == Sm70Src::Kind::Imm32) [[unlikely]] return fail(ShaderError::BadArgument, "a LOP with an immediate source 0");
  return put(o, sched(SchedOp::Lop2, sdst(x), sreg(l.src0 < 2 ? *operands[l.src0] : IrOperand{}), sreg(l.src1 < 2 ? *operands[l.src1] : IrOperand{})));
}

template <typename Enc>
ShaderError Emitter<Enc>::sync(uint32_t merge_label) {
  Sm50Flow s;
  s.op = Sm50FlowOp::Sync;
  HwInst h;
  h.jumps = true;
  h.ends_block = true;
  h.falls_through = true;
  h.label = merge_label;
  return put(s, sched(SchedOp::Sync), &h);
}

template <typename Enc>
ShaderError Emitter<Enc>::inst(const IrInst& x) {
  const Sm70Src s0 = src(x.src[0]), s1 = src(x.src[1]), s2 = src(x.src[2]);
  const SchedReg r0 = sreg(x.src[0]), r1 = sreg(x.src[1]), r2 = sreg(x.src[2]);
  switch (x.op) {
    case IrOp::Mov: {
      Sm50Mov m;
      m.dst = dst(x);
      m.src = s0;
      return put(m, sched(SchedOp::Mov, sdst(x), r0));
    }
    case IrOp::FAdd: {
      Sm50FAdd o;
      o.dst = dst(x);
      o.src0 = s0;
      o.src1 = s1;
      o.saturate = x.saturate;
      return put(o, sched(SchedOp::FAdd, sdst(x), r0, r1));
    }
    case IrOp::FMul: {
      Sm50FMul o;
      o.dst = dst(x);
      o.src0 = s0;
      o.src1 = s1;
      o.saturate = x.saturate;
      return put(o, sched(SchedOp::FMul, sdst(x), r0, r1));
    }
    case IrOp::FFma: {
      Sm50FFma o;
      o.dst = dst(x);
      o.src0 = s0;
      o.src1 = s1;
      o.src2 = s2;
      o.saturate = x.saturate;
      return put(o, sched(SchedOp::FFma, sdst(x), r0, r1, r2));
    }
    case IrOp::FMin:
    case IrOp::FMax: {
      Sm50FMnMx o;
      o.dst = dst(x);
      o.src0 = s0;
      o.src1 = s1;
      o.min = x.op == IrOp::FMin ? Sm70Pred::always() : Sm70Pred::never();
      return put(o, sched(SchedOp::FMnMx, sdst(x), r0, r1));
    }
    case IrOp::MuFu: {
      static constexpr Sm70MuFuOp kOps[] = {Sm70MuFuOp::Rcp, Sm70MuFuOp::Rsq, Sm70MuFuOp::Sqrt, Sm70MuFuOp::Exp2, Sm70MuFuOp::Log2,
                                            Sm70MuFuOp::Sin, Sm70MuFuOp::Cos};
      if (x.sub >= sizeof(kOps)) [[unlikely]] return fail(ShaderError::BadArgument, "a MUFU function the IR does not have");
      Sm50MuFu o;
      o.dst = dst(x);
      o.op = kOps[x.sub];
      o.src = s0;
      SchedReg in = r0;
      if (o.op == Sm70MuFuOp::Sin || o.op == Sm70MuFuOp::Cos || o.op == Sm70MuFuOp::Exp2) {
        // The range reduction first (6.4: RRO.SINCOS before MUFU.SIN / COS, RRO.EX2 before MUFU.EX2), into the destination; the source's
        // modifiers apply to the RRO.
        Sm50Rro rro;
        rro.dst = dst(x);
        rro.src = s0;
        rro.op = o.op == Sm70MuFuOp::Exp2 ? Sm50RroOp::Exp2 : Sm50RroOp::SinCos;
        if (const ShaderError e = put(rro, sched(SchedOp::MuFu, sdst(x), r0)); e != ShaderError::None) return e;
        o.src = Sm70Src::r(reg(x.dst, x.dst_comp));
        in = sdst(x);
      }
      return put(o, sched(SchedOp::MuFu, sdst(x), in));
    }
    case IrOp::FRnd: {
      static constexpr Sm70Rounding kRnd[] = {Sm70Rounding::Rn, Sm70Rounding::Rm, Sm70Rounding::Rp, Sm70Rounding::Rz};
      if (x.sub >= sizeof(kRnd)) [[unlikely]] return fail(ShaderError::BadArgument, "a rounding the IR does not have");
      Sm50F2F o;
      o.dst = dst(x);
      o.src = s0;
      o.rnd = kRnd[x.sub];
      o.integer_rnd = true;
      return put(o, sched(SchedOp::F2F, sdst(x), r0));
    }
    case IrOp::F2I: {
      Sm50F2I o;
      o.dst = dst(x);
      o.src = s0;
      o.dst_type = x.is_signed ? Sm50IntType::S32 : Sm50IntType::U32;
      o.rnd = Sm70Rounding::Rz;
      return put(o, sched(SchedOp::F2I, sdst(x), r0));
    }
    case IrOp::I2F: {
      Sm50I2F o;
      o.dst = dst(x);
      o.src = s0;
      o.src_type = x.is_signed ? Sm50IntType::S32 : Sm50IntType::U32;
      return put(o, sched(SchedOp::I2F, sdst(x), r0));
    }
    case IrOp::FSetP: {
      Sm50FSetP o;
      o.dst = pred(x.dst);
      o.src0 = s0;
      o.src1 = s1;
      o.cmp = float_cmp(static_cast<IrCmp>(x.sub));
      return put(o, sched(SchedOp::FSetP, SchedReg::pred(pred(x.dst)), r0, r1));
    }
    case IrOp::ISetP: {
      Sm50ISetP o;
      o.dst = pred(x.dst);
      o.src0 = s0;
      o.src1 = s1;
      o.cmp = int_cmp(static_cast<IrCmp>(x.sub));
      o.is_signed = x.is_signed;
      return put(o, sched(SchedOp::ISetP, SchedReg::pred(pred(x.dst)), r0, r1));
    }
    case IrOp::Sel: {
      Sm50Sel o;
      o.dst = dst(x);
      o.src0 = s0;
      o.src1 = s1;
      o.cond = Sm70Pred::p(pred(x.pred), x.pred_invert);
      return put(o, sched(SchedOp::Sel, sdst(x), SchedReg::pred(pred(x.pred)), r0, r1));
    }
    case IrOp::IAdd: {
      Sm50IAdd2 o;
      o.dst = dst(x);
      o.src0 = s0;
      o.src1 = s1;
      return put(o, sched(SchedOp::IAdd2, sdst(x), r0, r1));
    }
    case IrOp::IMul: {
      Sm50IMul o;
      o.dst = dst(x);
      o.src0 = s0;
      o.src1 = s1;
      return put(o, sched(SchedOp::IMul, sdst(x), r0, r1));
    }
    case IrOp::IMulWide: {
      // The low word, then the high word of the unsigned product (IMUL.HI): two registers of the destination.
      Sm50IMul o;
      o.dst = Sm70Dst::r(reg(x.dst));
      o.src0 = s0;
      o.src1 = s1;
      if (const ShaderError e = put(o, sched(SchedOp::IMul, SchedReg::gpr(reg(x.dst)), r0, r1)); e != ShaderError::None) return e;
      o.dst = Sm70Dst::r(reg(x.dst, 1));
      o.high = true;
      return put(o, sched(SchedOp::IMul, SchedReg::gpr(reg(x.dst, 1)), r0, r1));
    }
    case IrOp::IMad: {
      Sm50IMad o;
      o.dst = dst(x);
      o.src0 = s0;
      o.src1 = s1;
      o.src2 = s2;
      return put(o, sched(SchedOp::IMad, sdst(x), r0, r1, r2));
    }
    case IrOp::IMin:
    case IrOp::IMax: {
      Sm50IMnMx o;
      o.dst = dst(x);
      o.src0 = s0;
      o.src1 = s1;
      o.min = x.op == IrOp::IMin ? Sm70Pred::always() : Sm70Pred::never();
      o.is_signed = x.is_signed;
      return put(o, sched(SchedOp::IMnMx, sdst(x), r0, r1));
    }
    case IrOp::IAbs: {
      Sm50I2I o;
      o.dst = dst(x);
      o.src = s0;
      o.dst_type = Sm50IntType::S32;
      o.src_type = Sm50IntType::S32;
      o.abs = true;
      return put(o, sched(SchedOp::I2I, sdst(x), r0));
    }
    case IrOp::Lop3:
      return lop(x);
    case IrOp::Shl: {
      Sm50Shl o;
      o.dst = dst(x);
      o.src = s0;
      o.shift = s1;
      return put(o, sched(SchedOp::Shl, sdst(x), r0, r1));
    }
    case IrOp::Shr: {
      Sm50Shr o;
      o.dst = dst(x);
      o.src = s0;
      o.shift = s1;
      o.is_signed = x.is_signed;
      return put(o, sched(SchedOp::Shr, sdst(x), r0, r1));
    }
    case IrOp::LoadAttr: {
      Sm50ALd o;
      o.dst = dst(x);
      o.addr = x.addr;
      return put(o, sched(SchedOp::ALd, sdst(x)));
    }
    case IrOp::Interp: {
      Sm50Ipa o;
      o.dst = dst(x);
      o.addr = x.addr;
      SchedReg w;
      switch (static_cast<IrInterp>(x.sub)) {
        case IrInterp::Flat: o.freq = Sm50IpaFreq::Constant; break;
        case IrInterp::ScreenLinear: o.freq = Sm50IpaFreq::Pass; break;
        case IrInterp::Perspective:
          if (!x.src[0].is_value()) [[unlikely]] return fail(ShaderError::BadArgument, "a perspective input without w");
          o.freq = Sm50IpaFreq::PassMulW;
          o.inv_w = s0;
          w = r0;
          break;
      }
      return put(o, sched(SchedOp::Ipa, sdst(x), w));
    }
    case IrOp::StoreAttr: {
      Sm50ASt o;
      o.data = s0;
      o.addr = x.addr;
      return put(o, sched(SchedOp::ASt, SchedReg{}, r0));
    }
    case IrOp::PixelOut: {
      uint8_t out_reg = 0;
      if (!pixel_output_register(outputs_, x.addr, &out_reg)) [[unlikely]] return fail(ShaderError::BadArgument, "a pixel output outside the layout");
      Sm50Mov m;
      m.dst = Sm70Dst::r(out_reg);
      m.src = s0;
      return put(m, sched(SchedOp::Mov, SchedReg::gpr(out_reg), r0));
    }
    case IrOp::Tex: {
      if (x.sub != kPreVoltaTexMaxwell && x.sub != kPreVoltaTexKepler && x.sub != kPreVoltaTexFermi) [[unlikely]]
        return fail(ShaderError::BadArgument, "a texture lookup that was not legalised");
      Sm50Tex o;
      o.tex = x.sub == kPreVoltaTexFermi ? Sm50TexRef::bound(x.sampler) : Sm50TexRef::handle_in_register();
      o.dst = Sm70Dst::r(reg(x.dst));
      o.src0 = s0;
      o.src1 = x.src[1].is_value() ? s1 : Sm70Src::zero();
      o.dim = tex_dim(static_cast<IrTexTarget>(x.tex_target));
      o.channel_mask = 0xf;
      const uint8_t lod = x.tex_lod & static_cast<uint8_t>(~kSm70TexLodZero);
      o.lod = (x.tex_lod & kSm70TexLodZero) != 0 ? Sm50LodMode::Zero
              : lod == static_cast<uint8_t>(IrLod::Bias) ? Sm50LodMode::Bias
              : lod == static_cast<uint8_t>(IrLod::Level) ? Sm50LodMode::Lod
                                                           : Sm50LodMode::Auto;
      const uint8_t w0 = static_cast<uint8_t>(p_.values[x.src[0].value].width);
      const uint8_t w1 = x.src[1].is_value() ? static_cast<uint8_t>(p_.values[x.src[1].value].width) : 0;
      return put(o, sched(SchedOp::Tex, SchedReg::gpr(reg(x.dst), 4), sreg(x.src[0], w0), w1 != 0 ? sreg(x.src[1], w1) : SchedReg{}));
    }
    case IrOp::Kill: {
      Sm50Flow o;
      o.op = Sm50FlowOp::Kill;
      if (x.pred != kIrNoValue) o.guard = Sm70Pred::p(pred(x.pred), x.pred_invert);
      SchedInstr si = sched(SchedOp::Kill);
      if (x.pred != kIrNoValue) si.guard = pred(x.pred);
      return put(o, si);
    }
    case IrOp::If: {
      if (frames_.count() >= kMaxIfDepth) [[unlikely]] return fail(ShaderError::Unsupported, "IF nested deeper than 64 levels");
      IfFrame f;
      if (!new_label(&f.else_label) || !new_label(&f.merge_label) || !frames_.push_back(f)) [[unlikely]]
        return fail(ShaderError::OutOfMemory, "out of memory");
      // SSY merge: the reconvergence point pushed on the CRS stack (6.2-6.4).
      Sm50Branch ssy;
      ssy.op = Sm50BranchOp::Ssy;
      HwInst h;
      h.branch = true;
      h.label = f.merge_label;
      if (const ShaderError e = put(ssy, sched(SchedOp::Ssy), &h); e != ShaderError::None) return e;
      // @!P BRA else: the threads where the condition fails skip the THEN part.
      Sm50Branch bra;
      bra.guard = Sm70Pred::p(pred(x.pred), !x.pred_invert);
      HwInst hb;
      hb.branch = true;
      hb.jumps = true;
      hb.ends_block = true;
      hb.falls_through = true;
      hb.label = f.else_label;
      SchedInstr si = sched(SchedOp::Bra);
      si.guard = pred(x.pred);
      return put(bra, si, &hb);
    }
    case IrOp::Else: {
      if (frames_.count() == 0) [[unlikely]] return fail(ShaderError::BadArgument, "ELSE without IF");
      IfFrame& f = frames_[frames_.count() - 1];
      if (f.has_else) [[unlikely]] return fail(ShaderError::BadArgument, "two ELSE in one IF");
      // The THEN threads wait at the end of their part; the ELSE threads run, then everyone continues at the merge point.
      if (const ShaderError e = sync(f.merge_label); e != ShaderError::None) return e;
      place(f.else_label);
      f.has_else = true;
      return ShaderError::None;
    }
    case IrOp::EndIf: {
      if (frames_.count() == 0) [[unlikely]] return fail(ShaderError::BadArgument, "ENDIF without IF");
      const IfFrame f = frames_[frames_.count() - 1];
      if (!frames_.remove_at(frames_.count() - 1)) [[unlikely]] return fail(ShaderError::BadArgument, "ENDIF without IF");
      if (!f.has_else) {
        if (const ShaderError e = sync(f.merge_label); e != ShaderError::None) return e;
        place(f.else_label);
      }
      if (const ShaderError e = sync(f.merge_label); e != ShaderError::None) return e;
      place(f.merge_label);
      return ShaderError::None;
    }
  }
  return ShaderError::None;
}

template <typename Enc>
ShaderError Emitter<Enc>::run(bool standalone) {
  for (const IrInst& x : p_.code) {
    line = x.line;
    if (const ShaderError e = inst(x); e != ShaderError::None) return e;
  }
  line = 0;
  if (frames_.count() != 0) [[unlikely]] return fail(ShaderError::BadArgument, "IF without ENDIF");
  if (standalone) {
    Sm50Flow exit;
    exit.op = Sm50FlowOp::Exit;
    HwInst h;
    h.ends_block = true;
    h.falls_through = false;
    return put(exit, sched(SchedOp::Exit), &h);
  }
  // A label after the last instruction (an ENDIF at the very end) needs an instruction to name.
  bool label_at_end = hw_.count() == 0;
  for (const uint32_t at : labels_) label_at_end |= at == hw_.count();
  if (label_at_end) return put(Sm50Nop{}, sched(SchedOp::Nop));
  return ShaderError::None;
}

// --- 3. blocks, scheduling and layout ---------------------------------------------------------------------------------------------------------

// Splits the instructions into basic blocks (a block starts at the entry, at every label and after every BRA, SYNC or EXIT) and gives each its
// successors: where it jumps, and the next block when control can continue there.
bool build_blocks(const List<HwInst>& hw, const List<uint32_t>& labels, List<SchedInstr>& program, List<SchedBlock>& blocks, List<uint32_t>& block_at) {
  const uint64_t n = hw.count();
  if (n == 0 || n > 0xfffffff0u) [[unlikely]] return false;
  if (!program.resize(n) || !block_at.resize(n)) [[unlikely]] return false;
  for (uint64_t i = 0; i < n; ++i) {
    program[i] = hw[i].sched;
    block_at[i] = kNoBlock;
  }
  constexpr uint32_t kStart = kNoBlock - 1;
  block_at[0] = kStart;
  for (const uint32_t at : labels) {
    if (at >= n) [[unlikely]] return false;
    block_at[at] = kStart;
  }
  for (uint64_t i = 0; i + 1 < n; ++i)
    if (hw[i].ends_block) block_at[i + 1] = kStart;
  uint32_t count = 0;
  for (uint64_t i = 0; i < n; ++i) {
    if (block_at[i] != kStart) continue;
    SchedBlock block;
    block.first = static_cast<uint32_t>(i);
    if (!blocks.push_back(block)) [[unlikely]] return false;
    block_at[i] = count++;
  }
  // Every instruction gets the number of its block.
  uint32_t current = 0;
  for (uint64_t i = 0; i < n; ++i) {
    if (block_at[i] != kNoBlock) current = block_at[i];
    block_at[i] = current;
  }
  for (uint32_t b = 0; b < count; ++b) blocks[b].count = (b + 1 < count ? blocks[b + 1].first : static_cast<uint32_t>(n)) - blocks[b].first;
  for (uint32_t b = 0; b < count; ++b) {
    const HwInst& last = hw[blocks[b].first + blocks[b].count - 1];
    uint32_t k = 0;
    if (last.jumps) {
      if (last.label >= labels.count()) [[unlikely]] return false;
      blocks[b].successors[k++] = block_at[labels[last.label]];
    }
    if (last.falls_through && b + 1 < count && (k == 0 || blocks[b].successors[0] != b + 1)) blocks[b].successors[k++] = b + 1;
  }
  return true;
}

// One instruction of the laid-out code with its scheduling information.
struct Slot {
  uint64_t word = 0;
  ControlFields control;   // Maxwell, Pascal
  uint8_t byte = 0;        // Kepler
  uint32_t hw = kNoLabel;  // the emitted instruction, or kNoLabel for an inserted NOP / TEXDEPBAR
};

uint64_t slot_address(Framing framing, uint64_t position) {
  switch (framing) {
    case Framing::Maxwell: return maxwell_instruction_offset(position);
    case Framing::KeplerSm30:
    case Framing::KeplerSm32: return kepler_instruction_offset(position);
    default: return position * 8;
  }
}

template <typename Enc>
ShaderError encode_word(const Enc& enc, uint32_t entry, uint8_t texdepbar, uint64_t* out, const char** message) {
  InstructionBits bits;
  Sm70Status status = Sm70Status::Ok;
  if (entry == ScheduledInstr::kTexDepBar) {
    if constexpr (HasTexDepBar<Enc>) {
      Sm32TexDepBar t;
      t.textures_left = texdepbar;
      status = enc.encode(t, &bits);
    } else {
      status = Sm70Status::WrongGeneration;
    }
  } else {
    status = enc.encode(Sm50Nop{}, &bits);
  }
  if (status != Sm70Status::Ok) [[unlikely]] return *message = "an inserted NOP or TEXDEPBAR is not encodable", ShaderError::BadArgument;
  *out = bits.low();
  return ShaderError::None;
}

// Schedules (Kepler on), lays out (Maxwell blocks start bundles), writes the branch offsets and frames the code after the header.
template <typename Enc>
ShaderError place_code(const Generation& gen, allocators::IAllocator& allocator, List<HwInst>& hw, const List<uint32_t>& labels, ByteBuffer& code,
                       uint32_t* instructions, const char** message) {
  List<SchedInstr> program(allocator);
  List<SchedBlock> blocks(allocator);
  List<uint32_t> block_at(allocator);
  if (!build_blocks(hw, labels, program, blocks, block_at)) [[unlikely]] return *message = "out of memory", ShaderError::OutOfMemory;
  const Enc enc(gen);
  List<Slot> slots(allocator);
  List<uint32_t> block_pos(allocator);
  if (!block_pos.resize(blocks.count())) [[unlikely]] return *message = "out of memory", ShaderError::OutOfMemory;
  const bool maxwell = gen.framing == Framing::Maxwell;
  if (gen.framing == Framing::None) {
    // Fermi: the hardware interlocks; the instructions in order.
    for (uint64_t i = 0; i < hw.count(); ++i) {
      Slot s;
      s.word = hw[i].bits.low();
      s.hw = static_cast<uint32_t>(i);
      if (!slots.push_back(s)) [[unlikely]] return *message = "out of memory", ShaderError::OutOfMemory;
    }
    for (uint64_t b = 0; b < blocks.count(); ++b) block_pos[b] = blocks[b].first;
  } else {
    List<ScheduledInstr> scheduled(allocator);
    List<uint32_t> block_starts(allocator);
    const ScheduleError se = schedule_program(gen, program.view(), blocks.view(), ScheduleMode::Normal, allocator, scheduled, block_starts);
    if (se != ScheduleError::None) [[unlikely]]
      return *message = "the program could not be scheduled", se == ScheduleError::OutOfMemory ? ShaderError::OutOfMemory : ShaderError::BadArgument;
    if (block_starts.count() != blocks.count()) [[unlikely]] return *message = "the scheduler lost a block", ShaderError::BadArgument;
    uint64_t next_block = 0;
    for (uint64_t k = 0; k < scheduled.count(); ++k) {
      while (next_block < block_starts.count() && block_starts[next_block] == k) {
        // 6.4: every block starts a bundle (NAK), so no branch target is a control word; the padding NOPs have the default fields.
        while (maxwell && slots.count() % kMaxwellBundleInstructions != 0) {
          Slot pad;
          if (const ShaderError e = encode_word(enc, ScheduledInstr::kNop, 0, &pad.word, message); e != ShaderError::None) return e;
          if (!slots.push_back(pad)) [[unlikely]] return *message = "out of memory", ShaderError::OutOfMemory;
        }
        block_pos[next_block++] = static_cast<uint32_t>(slots.count());
      }
      const ScheduledInstr& e = scheduled[k];
      Slot s;
      s.control = e.control;
      if (e.instruction == ScheduledInstr::kNop || e.instruction == ScheduledInstr::kTexDepBar) {
        if (const ShaderError err = encode_word(enc, e.instruction, e.texdepbar, &s.word, message); err != ShaderError::None) return err;
      } else {
        if (e.instruction >= hw.count()) [[unlikely]] return *message = "the scheduler returned an unknown instruction", ShaderError::BadArgument;
        s.word = hw[e.instruction].bits.low();
        s.hw = e.instruction;
      }
      if (!maxwell && !kepler_schedule_byte(e, program.view(), &s.byte)) [[unlikely]]
        return *message = "a stall the scheduling byte cannot hold", ShaderError::BadArgument;
      if (!slots.push_back(s)) [[unlikely]] return *message = "out of memory", ShaderError::OutOfMemory;
    }
    if (next_block != block_starts.count()) [[unlikely]] return *message = "a block without instructions", ShaderError::BadArgument;
  }

  // Branch offsets: target block start minus (branch + 8), the scheduling words counted (6.2-6.4).
  for (uint64_t k = 0; k < slots.count(); ++k) {
    if (slots[k].hw == kNoLabel || !hw[slots[k].hw].branch) continue;
    const HwInst& h = hw[slots[k].hw];
    if (h.label >= labels.count()) [[unlikely]] return *message = "a branch to an unknown label", ShaderError::BadArgument;
    const uint32_t block = block_at[labels[h.label]];
    if (block >= block_pos.count()) [[unlikely]] return *message = "a branch to an unknown block", ShaderError::BadArgument;
    uint64_t target = slot_address(gen.framing, block_pos[block]);
    if (maxwell) target = maxwell_branch_target(target);
    InstructionBits bits = h.bits;
    if (!set_branch_offset(bits, gen, BranchKind::Bra, slot_address(gen.framing, k), target)) [[unlikely]]
      return *message = "a branch offset out of range", ShaderError::TooLarge;
    slots[k].word = bits.low();
  }

  // Framing.
  if (slots.count() > 0xfffffff0u) [[unlikely]] return *message = "the program is too large", ShaderError::TooLarge;
  *instructions = static_cast<uint32_t>(slots.count());
  List<uint64_t> words(allocator);
  if (!words.resize(slots.count())) [[unlikely]] return *message = "out of memory", ShaderError::OutOfMemory;
  for (uint64_t k = 0; k < slots.count(); ++k) words[k] = slots[k].word;
  // E12: every instruction must decode, through the decoder built from the document's tables (SM 2.x/3.0, SM 3.2-3.7 or SM 5.x/6.x), with
  // every bit it sets read.
  for (const uint64_t word : words) {
    const uint32_t check[2] = {static_cast<uint32_t>(word), static_cast<uint32_t>(word >> 32)};
    Decoded decoded;
    if (decode_instruction(ArrayView<const uint32_t>(check, 2), gen, &decoded) != DecodeStatus::Ok || decoded.unused[0] != 0) [[unlikely]] {
      return *message = "an instruction the decoder does not accept", ShaderError::BadArgument;
    }
  }
  if (gen.framing == Framing::None) {
    if (!gpu::shader_append_words(code, words.view())) [[unlikely]] return *message = "out of memory", ShaderError::OutOfMemory;
    return ShaderError::None;
  }
  uint64_t nop = 0;
  if (const ShaderError e = encode_word(enc, ScheduledInstr::kNop, 0, &nop, message); e != ShaderError::None) return e;
  List<uint64_t> framed(allocator);
  const uint64_t framed_words = maxwell ? maxwell_framed_words(slots.count()) : kepler_framed_words(slots.count());
  if (!framed.resize(framed_words)) [[unlikely]] return *message = "out of memory", ShaderError::OutOfMemory;
  uint64_t written = 0;
  bool ok = false;
  if (maxwell) {
    List<ControlFields> fields(allocator);
    if (!fields.resize(slots.count())) [[unlikely]] return *message = "out of memory", ShaderError::OutOfMemory;
    for (uint64_t k = 0; k < slots.count(); ++k) fields[k] = slots[k].control;
    ok = maxwell_frame(words.view(), fields.view(), nop, framed.view(), &written);
  } else {
    List<uint8_t> bytes(allocator);
    if (!bytes.resize(slots.count())) [[unlikely]] return *message = "out of memory", ShaderError::OutOfMemory;
    for (uint64_t k = 0; k < slots.count(); ++k) bytes[k] = slots[k].byte;
    ok = kepler_frame(gen.framing, words.view(), bytes.view(), nop, framed.view(), &written);
  }
  if (!ok || written != framed_words) [[unlikely]] return *message = "the scheduling information does not fit its fields", ShaderError::BadArgument;
  // The framed program as a whole: the scheduling and control words (fixed bits, documented values) and the instructions between them.
  List<uint32_t> halves(allocator);
  if (!halves.resize(written * 2)) [[unlikely]] return *message = "out of memory", ShaderError::OutOfMemory;
  for (uint64_t k = 0; k < written; ++k) {
    halves[2 * k] = static_cast<uint32_t>(framed[k]);
    halves[2 * k + 1] = static_cast<uint32_t>(framed[k] >> 32);
  }
  uint32_t bad_offset = 0;
  bool unused_bits = false;
  if (validate_program(halves.view(), gen, &bad_offset, &unused_bits) != DecodeStatus::Ok || unused_bits) [[unlikely]] {
    return *message = "a scheduling word or instruction the validator does not accept", ShaderError::BadArgument;
  }
  if (!gpu::shader_append_words(code, ArrayView<const uint64_t>(framed.view().data(), written))) [[unlikely]]
    return *message = "out of memory", ShaderError::OutOfMemory;
  return ShaderError::None;
}

ShaderError fail(gpu::ShaderBinary& out, ShaderError e, const char* message, uint32_t line = 0) {
  out.message = message;
  out.line = line;
  return e;
}

template <typename Enc>
ShaderError emit_and_place(allocators::IAllocator& allocator, const Generation& gen, const IrProgram& program, const IrAllocation& allocation,
                           const PixelOutputLayout& outputs, bool standalone, ByteBuffer& code, uint32_t* instructions, gpu::ShaderBinary& out) {
  Emitter<Enc> emitter(allocator, gen, program, allocation, outputs);
  if (const ShaderError e = emitter.run(standalone); e != ShaderError::None) [[unlikely]] return fail(out, e, emitter.message, emitter.line);
  const char* message = "";
  if (const ShaderError e = place_code<Enc>(gen, allocator, emitter.instructions(), emitter.labels(), code, instructions, &message);
      e != ShaderError::None) [[unlikely]] {
    return fail(out, e, message);
  }
  return ShaderError::None;
}

bool pre_volta_encoder(const Generation& g) { return g.encoder == Encoder::Sm20 || g.encoder == Encoder::Sm32 || g.encoder == Encoder::Sm50; }

}  // namespace

bool pre_volta_lop(uint8_t lut, PreVoltaLop* out) {
  if (!lut_ignores_c(lut)) [[unlikely]] return false;
  // Candidates in order of preference: AND, OR and XOR of any operand pair first, PassB only when nothing else fits (LOP32I has no PassB).
  static constexpr Sm50LogicOp kOps[] = {Sm50LogicOp::And, Sm50LogicOp::Or, Sm50LogicOp::Xor, Sm50LogicOp::PassB};
  static constexpr uint8_t kPairs[][2] = {{0, 1}, {2, 1}, {2, 0}, {0, 2}, {2, 2}};
  for (const Sm50LogicOp op : kOps) {
    for (const auto& pair : kPairs) {
      for (uint32_t inv = 0; inv < 4; ++inv) {
        const bool i0 = (inv & 1) != 0, i1 = (inv & 2) != 0;
        if (pair[0] == 2 && i0) continue;   // source 0 is a register: RZ cannot be inverted there
        uint8_t table = 0;
        for (uint32_t a = 0; a < 2; ++a) {
          for (uint32_t b = 0; b < 2; ++b) {
            const uint32_t in[3] = {a, b, 0};
            const uint32_t x = in[pair[0]] ^ (i0 ? 1u : 0u), y = in[pair[1]] ^ (i1 ? 1u : 0u);
            const uint32_t r = op == Sm50LogicOp::And ? x & y : op == Sm50LogicOp::Or ? x | y : op == Sm50LogicOp::Xor ? x ^ y : y;
            table |= static_cast<uint8_t>(r << lut_index(a, b, 0) | r << lut_index(a, b, 1));
          }
        }
        if (table == lut) {
          out->op = static_cast<uint8_t>(op);
          out->src0 = pair[0];
          out->src1 = pair[1];
          out->invert0 = i0;
          out->invert1 = i1;
          return true;
        }
      }
    }
  }
  return false;
}

bool legalize_pre_volta(const Generation& generation, bool vertex, const IrProgram& in, IrProgram& out) {
  Legalizer legalizer(generation, vertex, out);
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

const char* NvIsaPreVoltaBackend::name() const {
  if (!pre_volta_encoder(generation_)) return "NVIDIA SM 2.x-6.x encoder (unusable generation)";
  switch (generation_.family) {
    case Family::Fermi: return "NVIDIA SM 2.x (Fermi)";
    case Family::KeplerA: return "NVIDIA SM 3.0 (Kepler A)";
    case Family::KeplerB: return "NVIDIA SM 3.2-3.7 (Kepler B)";
    case Family::Maxwell: return "NVIDIA SM 5.x (Maxwell)";
    case Family::Pascal: return "NVIDIA SM 6.x (Pascal)";
    default: return "NVIDIA SM 2.x-6.x encoder (unusable generation)";
  }
}

bool NvIsaPreVoltaBackend::supports(ShaderBackendStage stage) const {
  return pre_volta_encoder(generation_) && (stage == ShaderBackendStage::Vertex || stage == ShaderBackendStage::Fragment);
}

ShaderError NvIsaPreVoltaBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  out.message = "";
  out.line = 0;
  out.metadata = gpu::ShaderMetadata{};
  if (!pre_volta_encoder(generation_)) [[unlikely]] return fail(out, ShaderError::BadArgument, "not an SM 2.x to SM 6.x generation");
  if (!supports(source.stage)) [[unlikely]] return fail(out, ShaderError::BadArgument, "a stage this backend does not compile");
  gcn::TgsiShader storage(allocator_);
  ShaderError error = ShaderError::None;
  const gcn::TgsiShader* shader = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (shader == nullptr) [[unlikely]] return error;
  const bool fragment = source.stage == ShaderBackendStage::Fragment;

  IrProgram lowered(allocator_);
  IrLowerOptions lower_options;
  lower_options.color_targets = options.color_targets;
  IrError ir_error;
  if (!lower_tgsi(*shader, lower_options, lowered, &ir_error)) [[unlikely]] return fail(out, ir_error.error, ir_error.message, ir_error.line);
  IrProgram program(allocator_);
  if (!legalize_pre_volta(generation_, !fragment, lowered, program)) [[unlikely]] return fail(out, ShaderError::OutOfMemory, "out of memory");

  uint32_t color_mask = 0;
  for (const IrInst& x : program.code)
    if (x.op == IrOp::PixelOut && x.addr < kPixelOutputSampleMask) color_mask |= 1u << (x.addr / 4u);
  uint32_t target_mask = 0;
  for (uint32_t t = 0; t < kColorTargets; ++t) target_mask |= ((color_mask >> (4 * t)) & 0xf) != 0 ? 1u << t : 0u;
  PixelOutputLayout outputs;
  if (fragment && !pixel_output_layout(target_mask, false, lowered.writes_depth, &outputs)) [[unlikely]]
    return fail(out, ShaderError::Unsupported, "more colour targets than the hardware has");

  const RegisterFiles files = register_files(generation_);
  IrRegisterLimits limits;
  limits.gprs = files.gprs;
  limits.predicates = files.predicates;
  limits.reserved_low = outputs.registers;
  IrAllocation allocation(allocator_);
  if (!allocate_registers(program, limits, allocator_, allocation, &ir_error)) [[unlikely]] return fail(out, ir_error.error, ir_error.message, ir_error.line);

  // The program header (version 3 on every generation here).
  ProgramHeaderDesc desc;
  desc.stage = fragment ? ShaderStage::Fragment : ShaderStage::Vertex;
  desc.kills_pixels = lowered.kills;
  desc.writes_depth = lowered.writes_depth;
  desc.color_outputs = color_mask;
  desc.crs_depth = lowered.max_if_depth;
  for (const IrInst& x : program.code) {
    bool ok = true;
    if (x.op == IrOp::LoadAttr) ok = desc.inputs.add(x.addr);
    if (x.op == IrOp::StoreAttr) ok = desc.outputs.add(x.addr);
    if (x.op == IrOp::Interp) {
      if (x.addr > 0x3fc || (x.addr & 3) != 0) [[unlikely]] return fail(out, ShaderError::BadArgument, "an input outside the attribute space");
      static constexpr PixelInput kModes[] = {PixelInput::Perspective, PixelInput::Constant, PixelInput::ScreenLinear};
      desc.pixel_inputs[x.addr / 4u] = x.sub < 3 ? kModes[x.sub] : PixelInput::Perspective;
    }
    if (!ok) [[unlikely]] return fail(out, ShaderError::BadArgument, "an attribute outside the attribute space");
  }
  uint32_t header[32] = {};
  uint32_t header_words = 0;
  if (build_program_header(generation_, desc, ArrayView<uint32_t>(header, 32), &header_words) != HeaderError::None) [[unlikely]]
    return fail(out, ShaderError::Unsupported, "an attribute the program header cannot describe");
  out.code.clear();
  if (!gpu::shader_append_words(out.code, ArrayView<const uint32_t>(header, header_words))) [[unlikely]] return fail(out, ShaderError::OutOfMemory, "out of memory");

  uint32_t instructions = 0;
  ShaderError e = ShaderError::None;
  switch (generation_.encoder) {
    case Encoder::Sm20: e = emit_and_place<Sm20Encoder>(allocator_, generation_, program, allocation, outputs, options.standalone, out.code, &instructions, out); break;
    case Encoder::Sm32: e = emit_and_place<Sm32Encoder>(allocator_, generation_, program, allocation, outputs, options.standalone, out.code, &instructions, out); break;
    default: e = emit_and_place<Sm50Encoder>(allocator_, generation_, program, allocation, outputs, options.standalone, out.code, &instructions, out); break;
  }
  if (e != ShaderError::None) [[unlikely]] return e;
  if (options.max_code_bytes != 0 && out.code.size() > options.max_code_bytes) [[unlikely]] return fail(out, ShaderError::TooLarge, "the code is larger than allowed");

  gpu::ShaderMetadata& m = out.metadata;
  m.stage = source.stage;
  m.code_bytes = static_cast<uint32_t>(out.code.size());
  m.code_alignment = program_placement(generation_, desc.stage).code_alignment;
  m.input_count = lowered.input_count;
  m.output_count = lowered.output_count;
  for (uint32_t i = 0; i < lowered.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const IrLink& l = lowered.inputs[i];
    m.inputs[i] = gpu::ShaderLink{l.semantic, l.semantic_index, l.flat, l.mask != 0 ? l.address : gpu::ShaderLink::kNoLocation};
    m.attributes_used |= !fragment && l.mask != 0 ? 1u << i : 0u;
  }
  for (uint32_t i = 0; i < lowered.output_count && i < gpu::ShaderMetadata::kMaxOutputs; ++i) {
    const IrLink& l = lowered.outputs[i];
    m.outputs[i] = gpu::ShaderLink{l.semantic, l.semantic_index, l.flat, l.mask != 0 ? l.address : gpu::ShaderLink::kNoLocation};
  }
  m.samplers_used = lowered.samplers_used;
  m.color_outputs = fragment ? target_mask : 0;
  m.constant_rows = lowered.constant_rows;
  m.discards = lowered.kills;
  m.writes_depth = lowered.writes_depth;
  ShaderInfo info;
  if (!hardware_register_count(generation_, allocation.gprs_used, &info.gpr_count)) [[unlikely]] return fail(out, ShaderError::TooLarge, "too many registers");
  m.vector_registers = info.gpr_count;
  info.header_bytes = header_words * 4u;
  info.crs_bytes = crs_bytes_for_depth(lowered.max_if_depth);
  info.writes_depth = lowered.writes_depth;
  info.uses_kill = lowered.kills;
  if (!pack_shader_info(info, ArrayView<uint32_t>(m.target, gpu::ShaderMetadata::kTargetWords))) [[unlikely]]
    return fail(out, ShaderError::BadArgument, "the shader information does not fit its words");
  m.target[target::kConstantBuffer] = kTgsiConstantBuffer;
  m.target[target::kTextureHandleBuffer] = kTgsiTextureHandleBuffer;
  m.target[target::kInstructions] = instructions;
  m.target[target::kPixelOutputRegisters] = outputs.registers;
  m.target[target::kColorOutputMasks] = color_mask;
  return ShaderError::None;
}

}  // namespace hardware::nv_isa

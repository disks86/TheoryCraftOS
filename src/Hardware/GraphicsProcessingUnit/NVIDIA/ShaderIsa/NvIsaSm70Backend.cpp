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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Backend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaFraming.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaInterface.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPlacement.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaProgramHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaShaderInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Encoder.hpp"

namespace hardware::nv_isa {

using gpu::ShaderBackendStage;
using gpu::ShaderError;

namespace {

constexpr uint32_t kNoLabel = 0xffffffffu;
constexpr uint32_t kInvTwoPi = 0x3e22f983u;      // 1 / (2 pi): MUFU.SIN / COS take the angle in turns from SM 7.0
constexpr uint32_t kFloatNegZero = 0x80000000u;
constexpr uint8_t kMovUniformHandle = kSm70MovTextureHandle;   // loaded through the uniform datapath where there is one
constexpr uint8_t kTexPacked = kSm70TexPacked;
constexpr uint32_t kBarriers = 16;                // convergence barriers B0-B15

bool is_register(const IrOperand& o) { return o.kind == IrOperand::Kind::Value || o.kind == IrOperand::Kind::Zero; }

// --- 1. legalisation: every operand where the 128-bit ALU forms (6.5) can take it -----------------------------------------------------------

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
  // Immediates take no modifiers: they are folded into the bits (float sign, or integer negate for IAdd).
  static IrOperand fold(IrOperand o, bool integer) {
    if (o.kind != IrOperand::Kind::Imm || (!o.neg && !o.abs)) return o;
    if (integer) {
      o.imm = o.neg ? 0u - o.imm : o.imm;
    } else {
      if (o.abs) o.imm &= 0x7fffffffu;
      if (o.neg) o.imm ^= 0x80000000u;
    }
    o.neg = o.abs = false;
    return o;
  }
  // A move of `o` into register `comp` of `dst`: MOV for a plain operand, FADD for one with float modifiers (x + -0 for a register; -RZ + c
  // for a constant, which an FADD cannot take as source 0). -0 + x and x + -0 are x for every x, signed zeros included.
  static void move_inst(IrInst& m, uint32_t dst, uint8_t comp, IrOperand o) {
    m = IrInst{};
    m.dst = dst;
    m.dst_comp = comp;
    o = fold(o, false);
    if (o.kind == IrOperand::Kind::Imm || (!o.neg && !o.abs)) {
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
  bool reg(IrOperand o, IrOperand* out) {
    if (is_register(o)) {
      *out = o;
      return true;
    }
    uint32_t v = kIrNoValue;
    IrInst m;
    if (!b_.new_value(IrFile::Gpr, 1, &v)) [[unlikely]] return false;
    move_inst(m, v, 0, o);
    m.line = b_.line;
    if (!b_.emit(m)) [[unlikely]] return false;
    *out = IrOperand::of(v);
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
  // Three-source forms: source 0 a register, and at most one of sources 1 and 2 not.
  bool three_source(IrInst& x, bool swap01) {
    if (swap01 && !commutative_first_register(x)) return false;
    if (!swap01 && !reg(x.src[0], &x.src[0])) return false;
    if (!is_register(x.src[1]) && !is_register(x.src[2])) return reg(x.src[2], &x.src[2]);
    return true;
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
        }
        break;
      case IrOp::FAdd: case IrOp::FMul: case IrOp::FMin: case IrOp::FMax: case IrOp::IMul: case IrOp::IMulWide: case IrOp::IMin: case IrOp::IMax:
        if (!commutative_first_register(x)) return false;
        break;
      case IrOp::FSetP: case IrOp::ISetP: case IrOp::Shl: case IrOp::Shr: case IrOp::StoreAttr:
        if (!reg(x.src[0], &x.src[0])) return false;
        break;
      case IrOp::FFma: case IrOp::IMad:
        if (!three_source(x, true)) return false;
        break;
      case IrOp::IAdd:
        if (x.src[2].kind == IrOperand::Kind::None) x.src[2] = IrOperand::zero();
        if (!three_source(x, true)) return false;
        break;
      case IrOp::Lop3:
        if (!three_source(x, false)) return false;
        break;
      case IrOp::Sel:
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
        break;
      case IrOp::MuFu:
        if (x.sub == static_cast<uint8_t>(IrMuFu::Sin) || x.sub == static_cast<uint8_t>(IrMuFu::Cos)) {
          // Radians to turns, as NAK lowers sin / cos for SM 7.0 and later.
          uint32_t t = kIrNoValue;
          IrOperand a = x.src[0];
          if (!reg(a, &a)) return false;
          if (!b_.op(IrOp::FMul, a, IrOperand::immediate(kInvTwoPi), IrOperand::none(), &t)) [[unlikely]] return false;
          x.src[0] = IrOperand::of(t);
        }
        break;
      case IrOp::Tex:
        return texture(x);
      case IrOp::Interp:
        if (x.sub == static_cast<uint8_t>(IrInterp::Perspective)) return perspective(x);
        break;
      default:
        break;
    }
    return b_.emit(x);
  }

  // Writes `o` into register `comp` of vector value `vec`.
  bool put(uint32_t vec, uint8_t comp, IrOperand o, uint8_t sub = 0) {
    IrInst m;
    move_inst(m, vec, comp, o);
    m.sub = m.op == IrOp::Mov ? sub : 0;
    m.line = b_.line;
    return b_.emit(m);
  }

  // SM 7.x IPA has no perspective mode (11.4: interpolation 0 is pass / perspective): the attribute is interpolated in pass mode and
  // multiplied by w, the reciprocal of the interpolated a[0x7c] (1/w), loaded once at the first perspective input.
  bool perspective(const IrInst& x) {
    if (w_ == kIrNoValue) {
      uint32_t inv_w = kIrNoValue;
      IrInst ipa;
      ipa.op = IrOp::Interp;
      ipa.sub = static_cast<uint8_t>(IrInterp::ScreenLinear);
      ipa.addr = static_cast<uint16_t>(attr::kPosition + 12);
      ipa.line = x.line;
      if (!b_.new_value(IrFile::Gpr, 1, &inv_w)) [[unlikely]] return false;
      ipa.dst = inv_w;
      if (!b_.emit(ipa)) [[unlikely]] return false;
      if (!b_.op(IrOp::MuFu, IrOperand::of(inv_w), IrOperand::none(), IrOperand::none(), &w_, static_cast<uint8_t>(IrMuFu::Rcp))) [[unlikely]]
        return false;
    }
    uint32_t pass = kIrNoValue;
    IrInst ipa = x;
    if (!b_.new_value(IrFile::Gpr, 1, &pass)) [[unlikely]] return false;
    ipa.dst = pass;
    ipa.dst_comp = 0;
    if (!b_.emit(ipa)) [[unlikely]] return false;
    IrInst mul;
    mul.op = IrOp::FMul;
    mul.dst = x.dst;
    mul.dst_comp = x.dst_comp;
    mul.src[0] = IrOperand::of(pass);
    mul.src[1] = IrOperand::of(w_);
    mul.line = x.line;
    return b_.emit(mul);
  }

  static uint8_t width_for(uint32_t registers) { return registers <= 1 ? 1 : registers == 2 ? 2 : 4; }

  // NAK's packing for SM 5.0 and later (not TXD): source 0 is the array layer (an integer) then the coordinates, source 1 the handle then
  // the bias or level.
  bool texture(IrInst x) {
    const IrTexTarget target = static_cast<IrTexTarget>(x.tex_target);
    const bool array = target == IrTexTarget::Array1D || target == IrTexTarget::Array2D || target == IrTexTarget::ArrayCube;
    const uint32_t coords = x.tex_coords;
    if (coords == 0 || coords > 4) [[unlikely]] return false;
    uint32_t v0 = kIrNoValue, v1 = kIrNoValue;
    const bool has_lod = x.tex_lod != static_cast<uint8_t>(IrLod::Auto);
    if (!b_.new_value(IrFile::Gpr, width_for(coords), &v0) || !b_.new_value(IrFile::Gpr, width_for(has_lod ? 2 : 1), &v1)) [[unlikely]] return false;
    uint8_t k = 0;
    if (array) {
      // The layer: rounded to the nearest integer and converted (negative layers become 0).
      uint32_t rounded = kIrNoValue, layer = kIrNoValue;
      if (!b_.op(IrOp::FRnd, x.src[coords - 1], IrOperand::none(), IrOperand::none(), &rounded, static_cast<uint8_t>(IrRound::Nearest)) ||
          !b_.op(IrOp::F2I, IrOperand::of(rounded), IrOperand::none(), IrOperand::none(), &layer, 0, false) || !put(v0, k++, IrOperand::of(layer))) {
        return false;
      }
    }
    for (uint32_t c = 0; c + (array ? 1 : 0) < coords; ++c)
      if (!put(v0, k++, x.src[c])) return false;
    if (!put(v1, 0, IrOperand::constant(kTgsiTextureHandleBuffer, static_cast<uint16_t>(x.sampler * 4u)), kMovUniformHandle)) return false;
    if (has_lod && !put(v1, 1, x.src[4])) return false;
    // A vertex program has no derivatives: implicit-lod lookups read level 0.
    if (vertex_ && !has_lod) x.tex_lod = static_cast<uint8_t>(IrLod::Level) | kSm70TexLodZero;
    x.sub = kTexPacked;
    for (IrOperand& o : x.src) o = IrOperand::none();
    x.src[0] = IrOperand::of(v0);
    x.src[1] = IrOperand::of(v1);
    return b_.emit(x);
  }

  bool vertex_;
  IrProgram& out_;
  IrBuilder b_;
  uint32_t w_ = kIrNoValue;   // pixel: w, the reciprocal of the interpolated 1/w
};

// --- 2. emission ------------------------------------------------------------------------------------------------------------------------------

struct HwInst {
  InstructionBits bits;
  SchedInstr sched;
  BranchKind branch_kind = BranchKind::Bra;
  bool branch = false;            // BRA or BSSY: its offset is written after layout
  bool ends_block = false;        // BRA or EXIT
  bool falls_through = true;      // a guarded BRA / EXIT, or anything else
  uint32_t label = kNoLabel;      // the branch target
};

struct IfFrame {
  uint32_t else_label = kNoLabel, merge_label = kNoLabel;
  uint8_t barrier = 0;
  bool has_else = false;
};

class Emitter {
 public:
  Emitter(allocators::IAllocator& allocator, const Generation& generation, const IrProgram& program, const IrAllocation& allocation,
          const PixelOutputLayout& outputs)
      : gen_(generation), enc_(generation), p_(program), a_(allocation), outputs_(outputs), hw_(allocator),
        labels_(allocator) {}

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
      default: return Sm70Src::unused();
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
  ShaderError put(const Op& op, const SchedInstr& sched, HwInst* extra = nullptr) {
    HwInst h;
    if (extra) h = *extra;
    const Sm70Status status = enc_.encode(op, &h.bits);
    if (status != Sm70Status::Ok) [[unlikely]] return fail(ShaderError::Unsupported, sm70_status_name(status));
    h.sched = sched;
    if (!hw_.push_back(h)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
    return ShaderError::None;
  }
  static SchedInstr sched(SchedOp op, SchedReg d = {}, SchedReg s0 = {}, SchedReg s1 = {}, SchedReg s2 = {}, SchedReg s3 = {}) {
    SchedInstr i;
    i.op = op;
    i.dst[0] = d;
    i.src[0] = s0;
    i.src[1] = s1;
    i.src[2] = s2;
    i.src[3] = s3;
    return i;
  }
  ShaderError inst(const IrInst& x);
  ShaderError mov_out(uint8_t out_reg, const IrOperand& value);

  const Generation& gen_;
  Sm70Encoder enc_;
  const IrProgram& p_;
  const IrAllocation& a_;
  const PixelOutputLayout& outputs_;
  List<HwInst> hw_;
  List<uint32_t> labels_;   // per label: the instruction index it is placed before
  IfFrame frames_[kBarriers];
  uint32_t depth_ = 0;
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

Sm70TexDim tex_dim(IrTexTarget t) {
  switch (t) {
    case IrTexTarget::T1D: return Sm70TexDim::D1;
    case IrTexTarget::T2D: return Sm70TexDim::D2;
    case IrTexTarget::T3D: return Sm70TexDim::D3;
    case IrTexTarget::Cube: return Sm70TexDim::Cube;
    case IrTexTarget::Array1D: return Sm70TexDim::Array1D;
    case IrTexTarget::Array2D: return Sm70TexDim::Array2D;
    case IrTexTarget::ArrayCube: return Sm70TexDim::ArrayCube;
  }
  return Sm70TexDim::D2;
}

ShaderError Emitter::mov_out(uint8_t out_reg, const IrOperand& value) {
  Sm70Mov m;
  m.dst = Sm70Dst::r(out_reg);
  m.src = src(value);
  return put(m, sched(SchedOp::Mov, SchedReg::gpr(out_reg), sreg(value)));
}

ShaderError Emitter::inst(const IrInst& x) {
  const Sm70Src s0 = src(x.src[0]), s1 = src(x.src[1]), s2 = src(x.src[2]);
  const SchedReg r0 = sreg(x.src[0]), r1 = sreg(x.src[1]), r2 = sreg(x.src[2]);
  switch (x.op) {
    case IrOp::Mov: {
      if (x.sub == kMovUniformHandle && gen_.uniform_datapath && x.src[0].kind == IrOperand::Kind::Const) {
        // ULDC UR0, c[cb][offset]; MOV R, UR0 (the handle is warp-uniform, 6.5 bit 91).
        Sm70Ldc ldc;
        ldc.uniform = true;
        ldc.dst = Sm70Dst::r(0);
        ldc.cb = Sm70Src::cbuf(x.src[0].cb, x.src[0].offset);
        SchedInstr si = sched(SchedOp::Ldc, SchedReg::ugpr(0));
        si.uniform = true;
        if (const ShaderError e = put(ldc, si); e != ShaderError::None) return e;
        Sm70Mov m;
        m.dst = dst(x);
        m.src = Sm70Src::ur(0);
        return put(m, sched(SchedOp::Mov, sdst(x), SchedReg::ugpr(0)));
      }
      Sm70Mov m;
      m.dst = dst(x);
      m.src = s0;
      return put(m, sched(SchedOp::Mov, sdst(x), r0));
    }
    case IrOp::FAdd: {
      Sm70FAdd o;
      o.dst = dst(x);
      o.src0 = s0;
      o.src1 = s1;
      o.saturate = x.saturate;
      return put(o, sched(SchedOp::FAdd, sdst(x), r0, r1));
    }
    case IrOp::FMul: {
      Sm70FMul o;
      o.dst = dst(x);
      o.src0 = s0;
      o.src1 = s1;
      o.saturate = x.saturate;
      return put(o, sched(SchedOp::FMul, sdst(x), r0, r1));
    }
    case IrOp::FFma: {
      Sm70FFma o;
      o.dst = dst(x);
      o.src0 = s0;
      o.src1 = s1;
      o.src2 = s2;
      o.saturate = x.saturate;
      return put(o, sched(SchedOp::FFma, sdst(x), r0, r1, r2));
    }
    case IrOp::FMin:
    case IrOp::FMax: {
      Sm70FMnMx o;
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
      Sm70MuFu o;
      o.dst = dst(x);
      o.src = s0;
      o.op = kOps[x.sub];
      if (const ShaderError e = put(o, sched(SchedOp::MuFu, sdst(x), r0)); e != ShaderError::None) return e;
      break;
    }
    case IrOp::FRnd: {
      static constexpr Sm70Rounding kRnd[] = {Sm70Rounding::Rn, Sm70Rounding::Rm, Sm70Rounding::Rp, Sm70Rounding::Rz};
      if (x.sub >= sizeof(kRnd)) [[unlikely]] return fail(ShaderError::BadArgument, "a rounding the IR does not have");
      Sm70FRnd o;
      o.dst = dst(x);
      o.src = s0;
      o.rnd = kRnd[x.sub];
      if (const ShaderError e = put(o, sched(SchedOp::FRnd, sdst(x), r0)); e != ShaderError::None) return e;
      break;
    }
    case IrOp::F2I: {
      Sm70F2I o;
      o.dst = dst(x);
      o.src = s0;
      o.dst_signed = x.is_signed;
      o.rnd = Sm70Rounding::Rz;
      if (const ShaderError e = put(o, sched(SchedOp::F2I, sdst(x), r0)); e != ShaderError::None) return e;
      break;
    }
    case IrOp::I2F: {
      Sm70I2F o;
      o.dst = dst(x);
      o.src = s0;
      o.src_signed = x.is_signed;
      if (const ShaderError e = put(o, sched(SchedOp::I2F, sdst(x), r0)); e != ShaderError::None) return e;
      break;
    }
    case IrOp::FSetP: {
      Sm70FSetP o;
      o.dst = pred(x.dst);
      o.src0 = s0;
      o.src1 = s1;
      o.cmp = float_cmp(static_cast<IrCmp>(x.sub));
      return put(o, sched(SchedOp::FSetP, SchedReg::pred(pred(x.dst)), r0, r1));
    }
    case IrOp::ISetP: {
      Sm70ISetP o;
      o.dst = pred(x.dst);
      o.src0 = s0;
      o.src1 = s1;
      o.cmp = int_cmp(static_cast<IrCmp>(x.sub));
      o.is_signed = x.is_signed;
      return put(o, sched(SchedOp::ISetP, SchedReg::pred(pred(x.dst)), r0, r1));
    }
    case IrOp::Sel: {
      Sm70Sel o;
      o.dst = dst(x);
      o.src0 = s0;
      o.src1 = s1;
      o.cond = Sm70Pred::p(pred(x.pred), x.pred_invert);
      return put(o, sched(SchedOp::Sel, sdst(x), SchedReg::pred(pred(x.pred)), r0, r1));
    }
    case IrOp::IAdd: {
      Sm70IAdd3 o;
      o.dst = dst(x);
      o.src0 = s0;
      o.src1 = s1;
      o.src2 = x.src[2].kind == IrOperand::Kind::None ? Sm70Src::zero() : s2;
      return put(o, sched(SchedOp::IAdd3, sdst(x), r0, r1, r2));
    }
    case IrOp::IMul:
    case IrOp::IMad:
    case IrOp::IMulWide: {
      Sm70IMad o;
      o.src0 = s0;
      o.src1 = s1;
      o.src2 = x.op == IrOp::IMad ? s2 : Sm70Src::zero();
      o.wide = x.op == IrOp::IMulWide;
      if (o.wide) {
        o.dst = Sm70Dst::r(reg(x.dst));
        return put(o, sched(SchedOp::IMad64, SchedReg::gpr(reg(x.dst), 2), r0, r1));
      }
      o.dst = dst(x);
      return put(o, sched(SchedOp::IMad, sdst(x), r0, r1, r2));
    }
    case IrOp::IMin:
    case IrOp::IMax: {
      Sm70IMnMx o;
      o.dst = dst(x);
      o.src0 = s0;
      o.src1 = s1;
      o.min = x.op == IrOp::IMin ? Sm70Pred::always() : Sm70Pred::never();
      o.is_signed = x.is_signed;
      return put(o, sched(SchedOp::IMnMx, sdst(x), r0, r1));
    }
    case IrOp::IAbs: {
      Sm70IAbs o;
      o.dst = dst(x);
      o.src = s0;
      return put(o, sched(SchedOp::IAbs, sdst(x), r0));
    }
    case IrOp::Lop3: {
      Sm70Lop3 o;
      o.dst = dst(x);
      o.src0 = s0;
      o.src1 = s1;
      o.src2 = s2;
      o.lut = x.sub;
      return put(o, sched(SchedOp::Lop3, sdst(x), r0, r1, r2));
    }
    case IrOp::Shl:
    case IrOp::Shr: {
      // NAK's forms: SHF.L.W.I32 dst, x, n, RZ (the low word); SHF.R.W.{I32,U32}.HI dst, RZ, n, x (the high word shifted right).
      Sm70Shf o;
      o.dst = dst(x);
      o.wrap = true;
      o.shift = s1;
      if (x.op == IrOp::Shl) {
        o.low = s0;
        o.high = Sm70Src::zero();
        o.type = Sm70ShfType::I32;
        return put(o, sched(SchedOp::Shf, sdst(x), r0, r1));
      }
      o.low = Sm70Src::zero();
      o.high = s0;
      o.right = true;
      o.dst_high = true;
      o.type = x.is_signed ? Sm70ShfType::I32 : Sm70ShfType::U32;
      return put(o, sched(SchedOp::Shf, sdst(x), SchedReg{}, r1, r0));
    }
    case IrOp::LoadAttr: {
      Sm70ALd o;
      o.dst = dst(x);
      o.addr = x.addr;
      return put(o, sched(SchedOp::ALd, sdst(x)));
    }
    case IrOp::Interp: {
      Sm70Ipa o;
      o.dst = dst(x);
      o.addr = x.addr;
      o.freq = x.sub == static_cast<uint8_t>(IrInterp::Flat) ? Sm70IpaFreq::Constant : Sm70IpaFreq::Pass;
      return put(o, sched(SchedOp::Ipa, sdst(x)));
    }
    case IrOp::StoreAttr: {
      Sm70ASt o;
      o.data = s0;
      o.addr = x.addr;
      return put(o, sched(SchedOp::ASt, SchedReg{}, r0));
    }
    case IrOp::PixelOut: {
      uint8_t out_reg = 0;
      if (!pixel_output_register(outputs_, x.addr, &out_reg)) [[unlikely]] return fail(ShaderError::BadArgument, "a pixel output outside the layout");
      return mov_out(out_reg, x.src[0]);
    }
    case IrOp::Tex: {
      if (x.sub != kTexPacked) [[unlikely]] return fail(ShaderError::BadArgument, "a texture lookup that was not legalised");
      Sm70Tex o;
      o.tex = Sm70TexRef::handle_in_register();
      o.dst0 = Sm70Dst::r(reg(x.dst));
      o.dst1 = Sm70Dst::r(reg(x.dst, 2));
      o.src0 = s0;
      o.src1 = s1;
      o.dim = tex_dim(static_cast<IrTexTarget>(x.tex_target));
      o.channel_mask = 0xf;
      const uint8_t lod = x.tex_lod & static_cast<uint8_t>(~kSm70TexLodZero);
      o.lod = (x.tex_lod & kSm70TexLodZero) != 0 ? Sm70LodMode::Zero
              : lod == static_cast<uint8_t>(IrLod::Bias) ? Sm70LodMode::Bias
              : lod == static_cast<uint8_t>(IrLod::Level) ? Sm70LodMode::Lod
                                                           : Sm70LodMode::Auto;
      const uint8_t w0 = static_cast<uint8_t>(p_.values[x.src[0].value].width), w1 = static_cast<uint8_t>(p_.values[x.src[1].value].width);
      return put(o, sched(SchedOp::Tex, SchedReg::gpr(reg(x.dst), 4), sreg(x.src[0], w0), sreg(x.src[1], w1)));
    }
    case IrOp::Kill: {
      Sm70Kill o;
      if (x.pred != kIrNoValue) o.guard = Sm70Pred::p(pred(x.pred), x.pred_invert);
      SchedInstr si = sched(SchedOp::Kill);
      if (x.pred != kIrNoValue) si.guard = pred(x.pred);
      return put(o, si);
    }
    case IrOp::If: {
      if (depth_ >= kBarriers) [[unlikely]] return fail(ShaderError::Unsupported, "IF nested deeper than the 16 convergence barriers");
      IfFrame& f = frames_[depth_];
      f = IfFrame{};
      f.barrier = static_cast<uint8_t>(depth_);
      ++depth_;
      if (!new_label(&f.else_label) || !new_label(&f.merge_label)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
      Sm70BSsy bssy;
      bssy.barrier = f.barrier;
      HwInst h;
      h.branch = true;
      h.branch_kind = BranchKind::Bssy;
      h.label = f.merge_label;
      if (const ShaderError e = put(bssy, sched(SchedOp::BSSy, SchedReg::barrier(f.barrier)), &h); e != ShaderError::None) return e;
      // @!P BRA else: the fibres where the condition fails skip the THEN part.
      Sm70Bra bra;
      bra.guard = Sm70Pred::p(pred(x.pred), !x.pred_invert);
      HwInst hb;
      hb.branch = true;
      hb.ends_block = true;
      hb.falls_through = true;
      hb.label = f.else_label;
      SchedInstr si = sched(SchedOp::Bra);
      si.guard = pred(x.pred);
      return put(bra, si, &hb);
    }
    case IrOp::Else: {
      if (depth_ == 0) [[unlikely]] return fail(ShaderError::BadArgument, "ELSE without IF");
      IfFrame& f = frames_[depth_ - 1];
      Sm70Bra bra;
      HwInst hb;
      hb.branch = true;
      hb.ends_block = true;
      hb.falls_through = false;
      hb.label = f.merge_label;
      if (const ShaderError e = put(bra, sched(SchedOp::Bra), &hb); e != ShaderError::None) return e;
      place(f.else_label);
      f.has_else = true;
      return ShaderError::None;
    }
    case IrOp::EndIf: {
      if (depth_ == 0) [[unlikely]] return fail(ShaderError::BadArgument, "ENDIF without IF");
      IfFrame& f = frames_[--depth_];
      if (!f.has_else) place(f.else_label);
      place(f.merge_label);
      Sm70BSync bsync;
      bsync.barrier = f.barrier;
      return put(bsync, sched(SchedOp::BSync, SchedReg{}, SchedReg::barrier(f.barrier)));
    }
  }
  return ShaderError::None;
}

ShaderError Emitter::run(bool standalone) {
  for (const IrInst& x : p_.code) {
    line = x.line;
    if (const ShaderError e = inst(x); e != ShaderError::None) return e;
  }
  line = 0;
  if (depth_ != 0) [[unlikely]] return fail(ShaderError::BadArgument, "IF without ENDIF");
  if (standalone) {
    Sm70Exit exit;
    HwInst h;
    h.ends_block = true;
    h.falls_through = false;
    return put(exit, sched(SchedOp::Exit), &h);
  }
  return ShaderError::None;
}

// --- 3. blocks, scheduling and layout -----------------------------------------------------------------------------------------------------------

// Splits the emitted instructions into basic blocks (a block starts at the entry, at every label and after every BRA or EXIT) and gives
// each its successors: the branch target, and the next block where control can fall through.
bool build_blocks(const List<HwInst>& hw, const List<uint32_t>& labels, List<SchedInstr>& program, List<SchedBlock>& blocks, List<uint32_t>& block_at) {
  const uint64_t n = hw.count();
  if (n == 0 || n > 0xfffffff0u) [[unlikely]] return false;
  if (!program.resize(n) || !block_at.resize(n)) [[unlikely]] return false;
  for (uint64_t i = 0; i < n; ++i) {
    program[i] = hw[i].sched;
    block_at[i] = kNoBlock;
  }
  // Mark the starts (kNoBlock - 1: a start not yet numbered).
  constexpr uint32_t kStart = kNoBlock - 1;
  block_at[0] = kStart;
  for (const uint32_t at : labels) {
    if (at >= n) [[unlikely]] return false;
    block_at[at] = kStart;
  }
  for (uint64_t i = 0; i + 1 < n; ++i)
    if (hw[i].ends_block) block_at[i + 1] = kStart;
  // Number the blocks and record their extents.
  uint32_t count = 0;
  for (uint64_t i = 0; i < n; ++i) {
    if (block_at[i] != kStart) continue;
    SchedBlock block;
    block.first = static_cast<uint32_t>(i);
    if (!blocks.push_back(block)) [[unlikely]] return false;
    block_at[i] = count++;
  }
  for (uint32_t b = 0; b < count; ++b) blocks[b].count = (b + 1 < count ? blocks[b + 1].first : static_cast<uint32_t>(n)) - blocks[b].first;
  // Successors.
  for (uint32_t b = 0; b < count; ++b) {
    const HwInst& last = hw[blocks[b].first + blocks[b].count - 1];
    uint32_t k = 0;
    if (last.branch && last.branch_kind == BranchKind::Bra) {
      if (last.label >= labels.count()) [[unlikely]] return false;
      blocks[b].successors[k++] = block_at[labels[last.label]];
    }
    if (last.falls_through && b + 1 < count && (k == 0 || blocks[b].successors[0] != b + 1)) blocks[b].successors[k++] = b + 1;
  }
  return true;
}

ShaderError place_code(const Generation& gen, const List<HwInst>& hw, const List<uint32_t>& labels, const List<uint32_t>& block_at,
                       const List<ScheduledInstr>& scheduled, const List<uint32_t>& block_starts, ByteBuffer& code, const char** message) {
  const Sm70Encoder enc(gen);
  for (uint64_t k = 0; k < scheduled.count(); ++k) {
    const ScheduledInstr& e = scheduled[k];
    InstructionBits bits;
    const HwInst* h = nullptr;
    if (e.instruction == ScheduledInstr::kNop) {
      if (enc.encode(Sm70Nop{}, &bits) != Sm70Status::Ok) [[unlikely]] return *message = "NOP not encodable", ShaderError::BadArgument;
    } else {
      if (e.instruction >= hw.count()) [[unlikely]] return *message = "the scheduler returned an unknown instruction", ShaderError::BadArgument;
      h = &hw[e.instruction];
      bits = h->bits;
    }
    if (!volta_set_control(bits, gen, e.control)) [[unlikely]] return *message = "control fields out of range", ShaderError::BadArgument;
    if (h != nullptr && h->branch) {
      const uint32_t block = block_at[labels[h->label]];
      if (block >= block_starts.count()) [[unlikely]] return *message = "a branch to an unknown block", ShaderError::BadArgument;
      const uint64_t target = uint64_t{block_starts[block]} * 16u;
      if (!set_branch_offset(bits, gen, h->branch_kind, k * 16u, target)) [[unlikely]] return *message = "a branch offset out of range", ShaderError::TooLarge;
    }
    // E12: every instruction must decode, through the decoder built from the document's tables, with every bit it sets read.
    const uint32_t check[4] = {bits.word32(0), bits.word32(1), bits.word32(2), bits.word32(3)};
    Decoded decoded;
    if (sm70_decode(ArrayView<const uint32_t>(check, 4), gen, &decoded) != DecodeStatus::Ok || (decoded.unused[0] | decoded.unused[1]) != 0) [[unlikely]] {
      return *message = "an instruction the decoder does not accept", ShaderError::BadArgument;
    }
    const uint64_t words[2] = {bits.low(), bits.high()};
    if (!gpu::shader_append_words(code, ArrayView<const uint64_t>(words, 2))) [[unlikely]] return *message = "out of memory", ShaderError::OutOfMemory;
  }
  return ShaderError::None;
}

ShaderError fail(gpu::ShaderBinary& out, ShaderError e, const char* message, uint32_t line = 0) {
  out.message = message;
  out.line = line;
  return e;
}

}  // namespace

bool legalize_sm70(bool vertex, const IrProgram& in, IrProgram& out) {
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

const char* NvIsaSm70Backend::name() const {
  switch (generation_.family) {
    case Family::Volta: return "NVIDIA SM 7.0 (Volta)";
    case Family::Turing: return "NVIDIA SM 7.5 (Turing)";
    case Family::Ampere: return "NVIDIA SM 8.x (Ampere)";
    case Family::Ada: return "NVIDIA SM 8.9 (Ada)";
    case Family::Hopper: return "NVIDIA SM 9.0 (Hopper)";
    case Family::BlackwellA: return "NVIDIA SM 10.x (Blackwell A)";
    case Family::BlackwellB: return "NVIDIA SM 12.x (Blackwell B)";
    default: return "NVIDIA SM 7.0 encoder (unusable generation)";
  }
}

bool NvIsaSm70Backend::supports(ShaderBackendStage stage) const {
  return generation_.encoder == Encoder::Sm70 && (stage == ShaderBackendStage::Vertex || stage == ShaderBackendStage::Fragment);
}

ShaderError NvIsaSm70Backend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  out.message = "";
  out.line = 0;
  out.metadata = gpu::ShaderMetadata{};
  if (generation_.encoder != Encoder::Sm70) [[unlikely]] return fail(out, ShaderError::BadArgument, "not an SM 7.0 or later generation");
  if (!supports(source.stage)) [[unlikely]] return fail(out, ShaderError::BadArgument, "a stage this backend does not compile");
  gcn::TgsiShader storage(allocator_);
  ShaderError error = ShaderError::None;
  const gcn::TgsiShader* shader = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (shader == nullptr) [[unlikely]] return error;
  const bool fragment = source.stage == ShaderBackendStage::Fragment;

  // TGSI to IR, then the operand forms of the 128-bit encodings.
  IrProgram lowered(allocator_);
  IrLowerOptions lower_options;
  lower_options.color_targets = options.color_targets;
  IrError ir_error;
  if (!lower_tgsi(*shader, lower_options, lowered, &ir_error)) [[unlikely]] return fail(out, ir_error.error, ir_error.message, ir_error.line);
  IrProgram program(allocator_);
  if (!legalize_sm70(!fragment, lowered, program)) [[unlikely]] return fail(out, ShaderError::OutOfMemory, "out of memory");

  // The pixel outputs: which components of which targets are written.
  uint32_t color_mask = 0;   // 4 bits per target
  for (const IrInst& x : program.code)
    if (x.op == IrOp::PixelOut && x.addr < kPixelOutputSampleMask) color_mask |= 1u << (x.addr / 4u);
  uint32_t target_mask = 0;
  for (uint32_t t = 0; t < kColorTargets; ++t) target_mask |= ((color_mask >> (4 * t)) & 0xf) != 0 ? 1u << t : 0u;
  PixelOutputLayout outputs;
  if (fragment && !pixel_output_layout(target_mask, false, lowered.writes_depth, &outputs)) [[unlikely]]
    return fail(out, ShaderError::Unsupported, "more colour targets than the hardware has");

  // Registers.
  const RegisterFiles files = register_files(generation_);
  IrRegisterLimits limits;
  limits.gprs = files.gprs;
  limits.predicates = files.predicates;
  limits.reserved_low = outputs.registers;
  IrAllocation allocation(allocator_);
  if (!allocate_registers(program, limits, allocator_, allocation, &ir_error)) [[unlikely]] return fail(out, ir_error.error, ir_error.message, ir_error.line);

  // Instructions.
  Emitter emitter(allocator_, generation_, program, allocation, outputs);
  if (const ShaderError e = emitter.run(options.standalone); e != ShaderError::None) [[unlikely]] return fail(out, e, emitter.message, emitter.line);

  // Blocks, scheduling, control fields and branch offsets.
  List<SchedInstr> sched_program(allocator_);
  List<SchedBlock> blocks(allocator_);
  List<uint32_t> block_at(allocator_);
  if (!build_blocks(emitter.instructions(), emitter.labels(), sched_program, blocks, block_at)) [[unlikely]]
    return fail(out, ShaderError::OutOfMemory, "out of memory");
  List<ScheduledInstr> scheduled(allocator_);
  List<uint32_t> block_starts(allocator_);
  const ScheduleError se = schedule_program(generation_, sched_program.view(), blocks.view(), ScheduleMode::Normal, allocator_, scheduled, block_starts);
  if (se != ScheduleError::None) [[unlikely]]
    return fail(out, se == ScheduleError::OutOfMemory ? ShaderError::OutOfMemory : ShaderError::BadArgument, "the program could not be scheduled");

  // The program header.
  ProgramHeaderDesc desc;
  desc.stage = fragment ? ShaderStage::Fragment : ShaderStage::Vertex;
  desc.kills_pixels = lowered.kills;
  desc.writes_depth = lowered.writes_depth;
  desc.color_outputs = color_mask;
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

  // The code: header, then the instructions.
  out.code.clear();
  if (!gpu::shader_append_words(out.code, ArrayView<const uint32_t>(header, header_words))) [[unlikely]] return fail(out, ShaderError::OutOfMemory, "out of memory");
  if (const ShaderError e = place_code(generation_, emitter.instructions(), emitter.labels(), block_at, scheduled, block_starts, out.code, &out.message);
      e != ShaderError::None) [[unlikely]] {
    return e;
  }
  if (options.max_code_bytes != 0 && out.code.size() > options.max_code_bytes) [[unlikely]] return fail(out, ShaderError::TooLarge, "the code is larger than allowed");

  // Metadata.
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
  info.writes_depth = lowered.writes_depth;
  info.uses_kill = lowered.kills;
  if (!pack_shader_info(info, ArrayView<uint32_t>(m.target, gpu::ShaderMetadata::kTargetWords))) [[unlikely]]
    return fail(out, ShaderError::BadArgument, "the shader information does not fit its words");
  m.target[target::kConstantBuffer] = kTgsiConstantBuffer;
  m.target[target::kTextureHandleBuffer] = kTgsiTextureHandleBuffer;
  m.target[target::kInstructions] = static_cast<uint32_t>(scheduled.count());
  m.target[target::kPixelOutputRegisters] = outputs.registers;
  m.target[target::kColorOutputMasks] = color_mask;
  return ShaderError::None;
}

}  // namespace hardware::nv_isa

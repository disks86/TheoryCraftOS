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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30ShaderCompiler.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::nv_nv30 {

namespace {

using gcn::TgsiFile;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gpu::ShaderError;

// The bits of an immediate component. TgsiParse keeps immediates as `float` (the integers' bits for UINT32/INT32); the AArch64 kernel is
// built without floating point, so the four 4-byte values are read as bytes, inside the object. TgsiImmediate is a trivially copyable
// array of four 4-byte values without padding (asserted), and every target is little-endian.
uint32_t immediate_bits(const gcn::TgsiImmediate& imm, uint32_t component) {
  static_assert(sizeof(gcn::TgsiImmediate) == 16, "four 32-bit values");
  const ConstByteView bytes(reinterpret_cast<const uint8_t*>(&imm), sizeof(imm));
  const ConstByteView v = bytes.subview((component & 3u) * 4u, 4);
  return uint32_t(v[0]) | uint32_t(v[1]) << 8 | uint32_t(v[2]) << 16 | uint32_t(v[3]) << 24;
}

// The compiler's own constant row: .x 0.0, .y 1.0, .z 0.5, .w -0.5.
constexpr uint32_t kZero = 0x00000000u, kOne = 0x3f800000u, kHalf = 0x3f000000u, kMinusHalf = 0xbf000000u;
constexpr uint8_t kLitZero = 0, kLitOne = 1, kLitHalf = 2, kLitMinusHalf = 3;

constexpr uint32_t kMaxIfDepth = 16;
constexpr uint32_t kNv30TextureUnits = 8;   // section 11, "Textures": 8 units of methods at 0x1a00 + 0x20i
constexpr uint8_t kNoRegister = 0xff;

enum class Op : uint8_t {
  Mov, Mul, Add, Mad, Dp2, Dp3, Dp4, Min, Max, Slt, Sge, Seq, Sne, Sgt, Sle, Frc, Flr, Ssg,
  Rcp, Rsq, Ex2, Lg2, Sin, Cos, Pow, Lrp, Tex, Txb, Txl, Kil,
};

// Register files of the lowered program: the TGSI ones, the compiler's literal rows, and (fragment) a hardware register by number.
enum class File : uint8_t { None, Temp, Input, Const, Imm, Literal, Output, Register };

struct Operand {
  File file = File::None;
  uint16_t index = 0;
  uint8_t swz[4] = {0, 1, 2, 3};
  bool neg = false;
  bool abs = false;
};

struct Dest {
  File file = File::None;
  uint16_t index = 0;
  uint8_t mask = 0xf;   // bit 0 X
};

struct Ir {
  Op op = Op::Mov;
  Dest dst;
  Operand src[3];
  uint8_t count = 0;
  uint8_t sampler = 0;
  bool sat = false;
  uint8_t cond = kNv30CondTr;
  uint8_t cond_swz[4] = {0, 1, 2, 3};
  bool cc_update = false;
};

bool is_scalar(Op op) {
  return op == Op::Rcp || op == Op::Rsq || op == Op::Ex2 || op == Op::Lg2 || op == Op::Sin || op == Op::Cos || op == Op::Pow;
}
bool is_texture(Op op) { return op == Op::Tex || op == Op::Txb || op == Op::Txl; }
bool is_constant_file(File f) { return f == File::Const || f == File::Imm || f == File::Literal; }

Operand swizzled(Operand o, uint8_t x, uint8_t y, uint8_t z, uint8_t w) {
  const uint8_t s[4] = {o.swz[x & 3u], o.swz[y & 3u], o.swz[z & 3u], o.swz[w & 3u]};
  for (uint32_t i = 0; i < 4; ++i) o.swz[i] = s[i];
  return o;
}
Operand replicate(Operand o, uint8_t c) { return swizzled(o, c, c, c, c); }
Operand negated(Operand o) {
  o.neg = !o.neg;
  return o;
}
Operand absolute(Operand o) {
  o.abs = true;
  o.neg = false;
  return o;
}
Operand temp_operand(uint16_t t) {
  Operand o;
  o.file = File::Temp;
  o.index = t;
  return o;
}
Dest temp_dest(uint16_t t, uint8_t mask) {
  Dest d;
  d.file = File::Temp;
  d.index = t;
  d.mask = mask;
  return d;
}
Dest no_dest(uint8_t mask) {
  Dest d;
  d.mask = mask;
  return d;
}

// What both program kinds share: the walk over the TGSI instructions and the lowering of every float operation to the operations a
// target has (native()), through emit(). Scratch temporaries are numbered after the program's own and reused for every TGSI
// instruction (no lowering keeps a value across instructions).
class Translator {
 public:
  ShaderError run() {
    for (const gcn::TgsiInst& in : program_.instructions) {
      line_ = in.line;
      scratch_used_ = 0;
      if (in.op == TgsiOp::End) break;
      const ShaderError e = translate(in);
      if (e != ShaderError::None) [[unlikely]] return e;
    }
    line_ = 0;
    return ShaderError::None;
  }

 protected:
  Translator(Nv30ShaderIsa isa, const gcn::TgsiShader& program, const gpu::ShaderOptions& options, gpu::ShaderBinary& out)
      : isa_(isa), rankine_(isa == Nv30ShaderIsa::Rankine), program_(program), options_(options), out_(out) {}
  ~Translator() = default;

  virtual bool native(Op op) const = 0;
  [[nodiscard]] virtual ShaderError emit(const Ir& ir) = 0;
  [[nodiscard]] virtual ShaderError begin_if(const Operand& condition) = 0;
  [[nodiscard]] virtual ShaderError else_branch() = 0;
  [[nodiscard]] virtual ShaderError end_if() = 0;
  // The compiler's literal row ({0, 1, 0.5, -0.5}) as an operand.
  [[nodiscard]] virtual ShaderError literal(Operand* out) = 0;

  [[nodiscard]] ShaderError fail(ShaderError e, const char* message) {
    out_.message = message;
    out_.line = line_;
    return e;
  }
  uint16_t scratch() {
    const uint16_t t = uint16_t(program_.temps + scratch_used_);
    ++scratch_used_;
    if (scratch_used_ > scratch_max_) scratch_max_ = scratch_used_;
    return t;
  }
  uint32_t logical_temps() const { return program_.temps + scratch_max_; }

  [[nodiscard]] ShaderError op1(Op op, Dest d, Operand a, bool sat = false) {
    Ir ir;
    ir.op = op;
    ir.dst = d;
    ir.src[0] = a;
    ir.count = 1;
    ir.sat = sat;
    return emit(ir);
  }
  [[nodiscard]] ShaderError op2(Op op, Dest d, Operand a, Operand b, bool sat = false) {
    Ir ir;
    ir.op = op;
    ir.dst = d;
    ir.src[0] = a;
    ir.src[1] = b;
    ir.count = 2;
    ir.sat = sat;
    return emit(ir);
  }
  [[nodiscard]] ShaderError op3(Op op, Dest d, Operand a, Operand b, Operand c, bool sat = false) {
    Ir ir;
    ir.op = op;
    ir.dst = d;
    ir.src[0] = a;
    ir.src[1] = b;
    ir.src[2] = c;
    ir.count = 3;
    ir.sat = sat;
    return emit(ir);
  }
  // A condition-code update from `a` on the components of `mask`, nothing written.
  [[nodiscard]] ShaderError set_condition(Operand a, uint8_t mask) {
    Ir ir;
    ir.op = Op::Mov;
    ir.dst = no_dest(mask);
    ir.src[0] = a;
    ir.count = 1;
    ir.cc_update = true;
    return emit(ir);
  }
  // `d = a` where the condition register (per component) passes `cond`.
  [[nodiscard]] ShaderError move_if(Dest d, Operand a, uint8_t cond) {
    Ir ir;
    ir.op = Op::Mov;
    ir.dst = d;
    ir.src[0] = a;
    ir.count = 1;
    ir.cond = cond;
    return emit(ir);
  }

  const Nv30ShaderIsa isa_;
  const bool rankine_;
  const gcn::TgsiShader& program_;
  const gpu::ShaderOptions& options_;
  gpu::ShaderBinary& out_;
  uint32_t line_ = 0;

 private:
  uint32_t scratch_used_ = 0, scratch_max_ = 0;

  [[nodiscard]] ShaderError source(const gcn::TgsiSrc& s, Operand* out) {
    Operand o;
    switch (s.file) {
      case TgsiFile::Temp:
        if (s.index >= program_.temps) [[unlikely]] return fail(ShaderError::Parse, "temporary not declared");
        o.file = File::Temp;
        break;
      case TgsiFile::In:
        if (s.index >= program_.inputs) [[unlikely]] return fail(ShaderError::Parse, "input not declared");
        o.file = File::Input;
        break;
      case TgsiFile::Out:
        if (s.index >= program_.outputs) [[unlikely]] return fail(ShaderError::Parse, "output not declared");
        o.file = File::Output;
        break;
      case TgsiFile::Const:
        if (s.index >= program_.consts) [[unlikely]] return fail(ShaderError::Parse, "constant not declared");
        o.file = File::Const;
        break;
      case TgsiFile::Imm:
        if (s.index >= program_.immediates.count()) [[unlikely]] return fail(ShaderError::Parse, "immediate not declared");
        o.file = File::Imm;
        break;
      default:
        return fail(ShaderError::Parse, "source register file");
    }
    o.index = s.index;
    for (uint32_t i = 0; i < 4; ++i) o.swz[i] = uint8_t(s.swizzle[i] & 3u);
    o.abs = s.absolute;
    o.neg = s.negate;
    *out = o;
    return ShaderError::None;
  }

  [[nodiscard]] ShaderError dest(const gcn::TgsiDst& d, Dest* out) {
    Dest r;
    if (d.file == TgsiFile::Temp) {
      if (d.index >= program_.temps) [[unlikely]] return fail(ShaderError::Parse, "temporary not declared");
      r.file = File::Temp;
    } else if (d.file == TgsiFile::Out) {
      if (d.index >= program_.outputs) [[unlikely]] return fail(ShaderError::Parse, "output not declared");
      r.file = File::Output;
    } else [[unlikely]] {
      return fail(ShaderError::Parse, "destination register file");
    }
    r.index = d.index;
    r.mask = uint8_t(d.mask & 0xfu);
    *out = r;
    return ShaderError::None;
  }

  // A scalar operation (TGSI's: the result of component X of the sources, written to every component of the mask), native or built.
  [[nodiscard]] ShaderError scalar(Op op, Dest d, Operand a, Operand b, bool sat) {
    a = replicate(a, 0);
    b = replicate(b, 0);
    if (op == Op::Rsq) a = absolute(a);
    if (native(op)) return op == Op::Pow ? op2(op, d, a, b, sat) : op1(op, d, a, sat);
    const uint16_t t = scratch();
    const Operand tx = replicate(temp_operand(t), 0);
    ShaderError e;
    if (op == Op::Rsq) {
      // 1 / sqrt(|a|) = 2^(-0.5 * log2 |a|)
      Operand lit;
      if ((e = literal(&lit)) != ShaderError::None) [[unlikely]] return e;
      if ((e = op1(Op::Lg2, temp_dest(t, 1), a)) != ShaderError::None) [[unlikely]] return e;
      if ((e = op2(Op::Mul, temp_dest(t, 1), tx, replicate(lit, kLitMinusHalf))) != ShaderError::None) [[unlikely]] return e;
      return op1(Op::Ex2, d, tx, sat);
    }
    if (op == Op::Pow) {
      // a^b = 2^(b * log2 a)
      if ((e = op1(Op::Lg2, temp_dest(t, 1), a)) != ShaderError::None) [[unlikely]] return e;
      if ((e = op2(Op::Mul, temp_dest(t, 1), tx, b)) != ShaderError::None) [[unlikely]] return e;
      return op1(Op::Ex2, d, tx, sat);
    }
    return fail(ShaderError::Unsupported, "operation without an encoding");
  }

  [[nodiscard]] ShaderError translate(const gcn::TgsiInst& in) {
    Operand s[3];
    for (uint32_t i = 0; i < in.src_count && i < 3; ++i) {
      const ShaderError e = source(in.src[i], &s[i]);
      if (e != ShaderError::None) [[unlikely]] return e;
    }
    const Operand& a = s[0];
    const Operand& b = s[1];
    const Operand& c = s[2];
    Dest d;
    const bool has_dest = !(in.op == TgsiOp::If || in.op == TgsiOp::Else || in.op == TgsiOp::EndIf || in.op == TgsiOp::Kill ||
                            in.op == TgsiOp::KillIf || in.op == TgsiOp::Uif);
    if (has_dest) {
      const ShaderError e = dest(in.dst, &d);
      if (e != ShaderError::None) [[unlikely]] return e;
    }
    const bool sat = in.dst.saturate;
    ShaderError e = ShaderError::None;
    switch (in.op) {
      case TgsiOp::Mov: return op1(Op::Mov, d, a, sat);
      case TgsiOp::Abs: return op1(Op::Mov, d, absolute(a), sat);
      case TgsiOp::Neg: return op1(Op::Mov, d, negated(a), sat);
      case TgsiOp::Add: return op2(Op::Add, d, a, b, sat);
      case TgsiOp::Sub: return op2(Op::Add, d, a, negated(b), sat);
      case TgsiOp::Mul: return op2(Op::Mul, d, a, b, sat);
      case TgsiOp::Mad: return op3(Op::Mad, d, a, b, c, sat);
      case TgsiOp::Max: return op2(Op::Max, d, a, b, sat);
      case TgsiOp::Min: return op2(Op::Min, d, a, b, sat);
      case TgsiOp::Slt: return op2(Op::Slt, d, a, b, sat);
      case TgsiOp::Sge: return op2(Op::Sge, d, a, b, sat);
      case TgsiOp::Seq: return op2(Op::Seq, d, a, b, sat);
      case TgsiOp::Sne: return op2(Op::Sne, d, a, b, sat);
      case TgsiOp::Sgt: return op2(Op::Sgt, d, a, b, sat);
      case TgsiOp::Sle: return op2(Op::Sle, d, a, b, sat);
      case TgsiOp::Frc: return op1(Op::Frc, d, a, sat);
      case TgsiOp::Flr: return op1(Op::Flr, d, a, sat);
      case TgsiOp::Dp3: return op2(Op::Dp3, d, a, b, sat);
      case TgsiOp::Dp4: return op2(Op::Dp4, d, a, b, sat);
      case TgsiOp::Rcp: return scalar(Op::Rcp, d, a, a, sat);
      case TgsiOp::Rsq: return scalar(Op::Rsq, d, a, a, sat);
      case TgsiOp::Ex2: return scalar(Op::Ex2, d, a, a, sat);
      case TgsiOp::Lg2: return scalar(Op::Lg2, d, a, a, sat);
      case TgsiOp::Sin: return scalar(Op::Sin, d, a, a, sat);
      case TgsiOp::Cos: return scalar(Op::Cos, d, a, a, sat);
      case TgsiOp::Pow: return scalar(Op::Pow, d, a, b, sat);
      case TgsiOp::Sqrt: {
        // sqrt(a) = 1 / rsq(a); rsq(0) is infinite and its reciprocal 0.
        const uint16_t t = scratch();
        if ((e = scalar(Op::Rsq, temp_dest(t, 1), a, a, false)) != ShaderError::None) [[unlikely]] return e;
        return scalar(Op::Rcp, d, temp_operand(t), temp_operand(t), sat);
      }
      case TgsiOp::Div: {
        // Per component: t.c = 1 / b.c, then a * t.
        const uint16_t t = scratch();
        for (uint8_t k = 0; k < 4; ++k) {
          if (((d.mask >> k) & 1u) == 0) continue;
          if ((e = scalar(Op::Rcp, temp_dest(t, uint8_t(1u << k)), replicate(b, k), replicate(b, k), false)) != ShaderError::None)
              [[unlikely]]
            return e;
        }
        return op2(Op::Mul, d, a, temp_operand(t), sat);
      }
      case TgsiOp::Dp2: {
        if (native(Op::Dp2)) return op2(Op::Dp2, d, a, b, sat);
        const uint16_t t = scratch();
        if ((e = op2(Op::Mul, temp_dest(t, 3), a, b)) != ShaderError::None) [[unlikely]] return e;
        return op2(Op::Add, d, replicate(temp_operand(t), 0), replicate(temp_operand(t), 1), sat);
      }
      case TgsiOp::Lrp: {
        if (native(Op::Lrp)) return op3(Op::Lrp, d, a, b, c, sat);
        // a * b + (1 - a) * c = a * (b - c) + c
        const uint16_t t = scratch();
        if ((e = op2(Op::Add, temp_dest(t, d.mask), b, negated(c))) != ShaderError::None) [[unlikely]] return e;
        return op3(Op::Mad, d, a, temp_operand(t), c, sat);
      }
      case TgsiOp::Xpd: {
        // (a.yzx * b.zxy - a.zxy * b.yzx) in xyz, 1 in w.
        const uint16_t t = scratch();
        if ((e = op2(Op::Mul, temp_dest(t, 7), swizzled(a, 2, 0, 1, 3), swizzled(b, 1, 2, 0, 3))) != ShaderError::None) [[unlikely]]
          return e;
        Dest xyz = d;
        xyz.mask = uint8_t(d.mask & 7u);
        if (xyz.mask != 0) {
          if ((e = op3(Op::Mad, xyz, swizzled(a, 1, 2, 0, 3), swizzled(b, 2, 0, 1, 3), negated(temp_operand(t)), sat)) != ShaderError::None)
              [[unlikely]]
            return e;
        }
        if ((d.mask & 8u) != 0) {
          Operand lit;
          if ((e = literal(&lit)) != ShaderError::None) [[unlikely]] return e;
          Dest w = d;
          w.mask = 8;
          return op1(Op::Mov, w, replicate(lit, kLitOne), sat);
        }
        return ShaderError::None;
      }
      case TgsiOp::Cmp: {
        // a < 0 ? b : c per component, into a temporary first (d may be one of the sources).
        const uint16_t t = scratch();
        if ((e = op1(Op::Mov, temp_dest(t, d.mask), c)) != ShaderError::None) [[unlikely]] return e;
        if ((e = set_condition(a, d.mask)) != ShaderError::None) [[unlikely]] return e;
        if ((e = move_if(temp_dest(t, d.mask), b, kNv30CondLt)) != ShaderError::None) [[unlikely]] return e;
        return op1(Op::Mov, d, temp_operand(t), sat);
      }
      case TgsiOp::Ssg: {
        if (native(Op::Ssg)) return op1(Op::Ssg, d, a, sat);
        // (a > 0) - (a < 0)
        Operand lit;
        if ((e = literal(&lit)) != ShaderError::None) [[unlikely]] return e;
        const uint16_t t = scratch(), u = scratch();
        if ((e = op2(Op::Sgt, temp_dest(t, d.mask), a, replicate(lit, kLitZero))) != ShaderError::None) [[unlikely]] return e;
        if ((e = op2(Op::Slt, temp_dest(u, d.mask), a, replicate(lit, kLitZero))) != ShaderError::None) [[unlikely]] return e;
        return op2(Op::Add, d, temp_operand(t), negated(temp_operand(u)), sat);
      }
      case TgsiOp::Ceil: {
        const uint16_t t = scratch();
        if ((e = op1(Op::Flr, temp_dest(t, d.mask), negated(a))) != ShaderError::None) [[unlikely]] return e;
        return op1(Op::Mov, d, negated(temp_operand(t)), sat);
      }
      case TgsiOp::Trunc: {
        // floor(|a|) with the sign of a.
        const uint16_t t = scratch();
        if ((e = set_condition(a, d.mask)) != ShaderError::None) [[unlikely]] return e;
        if ((e = op1(Op::Flr, temp_dest(t, d.mask), absolute(a))) != ShaderError::None) [[unlikely]] return e;
        if ((e = move_if(temp_dest(t, d.mask), negated(temp_operand(t)), kNv30CondLt)) != ShaderError::None) [[unlikely]] return e;
        return op1(Op::Mov, d, temp_operand(t), sat);
      }
      case TgsiOp::Round: {
        Operand lit;
        if ((e = literal(&lit)) != ShaderError::None) [[unlikely]] return e;
        const uint16_t t = scratch();
        if ((e = op2(Op::Add, temp_dest(t, d.mask), a, replicate(lit, kLitHalf))) != ShaderError::None) [[unlikely]] return e;
        return op1(Op::Flr, d, temp_operand(t), sat);
      }
      case TgsiOp::Tex:
      case TgsiOp::Txb:
      case TgsiOp::Txl: {
        Ir ir;
        ir.op = in.op == TgsiOp::Tex ? Op::Tex : (in.op == TgsiOp::Txb ? Op::Txb : Op::Txl);
        ir.dst = d;
        ir.src[0] = a;
        ir.count = 1;
        ir.sampler = in.sampler;
        ir.sat = sat;
        if (in.sampler >= kNv30TextureUnits) [[unlikely]] return fail(ShaderError::TooLarge, "more samplers than the 8 texture units");
        return emit(ir);
      }
      case TgsiOp::Kill: {
        Ir ir;
        ir.op = Op::Kil;
        ir.dst = no_dest(0);
        return emit(ir);
      }
      case TgsiOp::KillIf: {
        // Killed when any component of a is negative.
        if ((e = set_condition(a, 0xf)) != ShaderError::None) [[unlikely]] return e;
        Ir ir;
        ir.op = Op::Kil;
        ir.dst = no_dest(0);
        ir.cond = kNv30CondLt;
        return emit(ir);
      }
      case TgsiOp::If: return begin_if(replicate(a, 0));
      case TgsiOp::Else: return else_branch();
      case TgsiOp::EndIf: return end_if();
      default:
        return fail(ShaderError::Unsupported, "integer and mask operations: the NV30/NV40 shader units compute in floating point only");
    }
  }
};

// ---------------------------------------------------------------------------------------------------------------------------------
// Vertex programs

class VertexTranslator final : public Translator {
 public:
  VertexTranslator(allocators::IAllocator& allocator, Nv30ShaderIsa isa, const gcn::TgsiShader& program, const gpu::ShaderOptions& options,
                   gpu::ShaderBinary& out)
      : Translator(isa, program, options, out), code_(allocator), literals_(allocator) {}

  [[nodiscard]] ShaderError compile() {
    ShaderError e = declare();
    if (e != ShaderError::None) [[unlikely]] return e;
    if ((e = run()) != ShaderError::None) [[unlikely]] return e;
    return finish();
  }

 private:
  struct IfEntry {
    uint32_t bra = 0;
    uint32_t else_bra = UINT32_MAX;
  };

  List<Nv30VpInstruction> code_;
  List<uint32_t> literals_;              // the compiler's rows, four words each
  uint8_t output_register_[gcn::TgsiShader::kMaxOutputs] = {};
  IfEntry ifs_[kMaxIfDepth];
  uint32_t if_depth_ = 0;
  uint32_t texcoords_ = 0, result_en_ = 0;

  uint32_t temp_limit() const { return rankine_ ? kNv30VpRankineTemps : kNv30VpCurieTemps; }

  [[nodiscard]] ShaderError declare() {
    if (program_.inputs > kNv30VpInputs) [[unlikely]] return fail(ShaderError::TooLarge, "more vertex inputs than the 16 attributes");
    for (uint32_t i = 0; i < program_.inputs; ++i) {
      const TgsiSemantic s = program_.input_semantic[i];
      if (s == TgsiSemantic::Instance || s == TgsiSemantic::VertexId || s == TgsiSemantic::Face) [[unlikely]]
        return fail(ShaderError::Unsupported, "system-value vertex inputs: the vertex unit has no register for them");
    }
    for (uint32_t i = 0; i < program_.outputs && i < gcn::TgsiShader::kMaxOutputs; ++i) {
      const uint8_t n = program_.output_semantic_index[i];
      uint8_t reg = kNoRegister;
      switch (program_.output_semantic[i]) {
        case TgsiSemantic::Position: reg = kNv30VpOutPosition; break;
        case TgsiSemantic::Color:
          if (n >= 2) [[unlikely]] return fail(ShaderError::TooLarge, "more than two vertex colour outputs");
          reg = nv30_vp_out_color(isa_, n);
          result_en_ |= n == 0 ? kNv30VpResultCol0 : kNv30VpResultCol1;
          break;
        case TgsiSemantic::Fog:
          reg = kNv30VpOutFog;
          result_en_ |= kNv30VpResultFog;
          break;
        case TgsiSemantic::PointSize:
          reg = kNv30VpOutPointSize;
          result_en_ |= kNv30VpResultPointSize;
          break;
        case TgsiSemantic::Generic:
          if (n >= nv30_vp_texcoords(isa_)) [[unlikely]] return fail(ShaderError::TooLarge, "more texture coordinates than the unit has");
          reg = nv30_vp_out_texcoord(isa_, n);
          texcoords_ |= 1u << n;
          result_en_ |= nv30_vp_result_texcoord_bit(n);
          break;
        default:
          return fail(ShaderError::Unsupported, "a vertex output semantic the unit has no register for");
      }
      output_register_[i] = reg;
    }
    if (program_.consts > kNv30VpConstants) [[unlikely]] return fail(ShaderError::TooLarge, "more constants than the constant memory");
    return ShaderError::None;
  }

  bool native(Op op) const override {
    switch (op) {
      case Op::Dp2: case Op::Pow: case Op::Lrp: case Op::Tex: case Op::Txb: case Op::Txl: case Op::Kil: return false;
      default: return true;
    }
  }

  uint32_t constant_row(const Operand& o) const {
    switch (o.file) {
      case File::Const: return o.index;
      case File::Imm: return program_.consts + o.index;
      default: return program_.consts + uint32_t(program_.immediates.count()) + o.index;
    }
  }

  [[nodiscard]] ShaderError literal(Operand* out) override {
    // One row for the whole program.
    if (literals_.count() == 0) {
      if (!literals_.push_back(kZero) || !literals_.push_back(kOne) || !literals_.push_back(kHalf) || !literals_.push_back(kMinusHalf))
          [[unlikely]]
        return fail(ShaderError::OutOfMemory, "out of memory");
    }
    Operand o;
    o.file = File::Literal;
    o.index = 0;
    *out = o;
    return ShaderError::None;
  }

  [[nodiscard]] ShaderError push(const Nv30VpInstruction& in) {
    if (!code_.push_back(in)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
    return ShaderError::None;
  }

  [[nodiscard]] ShaderError emit(const Ir& ir) override {
    if (is_texture(ir.op)) [[unlikely]]
      return fail(ShaderError::Unsupported, "texture sampling in a vertex program: the document gives no vertex texture unit field");
    if (ir.op == Op::Kil) [[unlikely]] return fail(ShaderError::Unsupported, "KILL in a vertex program");
    if (!native(ir.op)) [[unlikely]] return fail(ShaderError::Unsupported, "operation without a vertex encoding");
    Ir work = ir;
    // One input and one constant register per instruction: the others through temporaries.
    int32_t input = -1, row = -1;
    for (uint32_t i = 0; i < work.count; ++i) {
      Operand& s = work.src[i];
      if (s.file == File::Output) [[unlikely]] return fail(ShaderError::Unsupported, "reading an output in a vertex program");
      bool move = false;
      if (s.file == File::Input) {
        if (input < 0) input = s.index;
        move = input != int32_t(s.index);
      } else if (is_constant_file(s.file)) {
        const int32_t r = int32_t(constant_row(s));
        if (row < 0) row = r;
        move = row != r;
      }
      if (move) {
        const uint16_t t = scratch();
        Operand plain = s;
        plain.neg = plain.abs = false;
        for (uint8_t k = 0; k < 4; ++k) plain.swz[k] = k;
        const ShaderError e = op1(Op::Mov, temp_dest(t, 0xf), plain);
        if (e != ShaderError::None) [[unlikely]] return e;
        s.file = File::Temp;
        s.index = t;
      }
    }
    // Rankine has no saturate bit: clamp through MAX and MIN.
    if (work.sat && rankine_) {
      Operand lit;
      ShaderError e = literal(&lit);
      if (e != ShaderError::None) [[unlikely]] return e;
      const uint16_t r = scratch();
      Ir inner = work;
      inner.sat = false;
      inner.dst = temp_dest(r, work.dst.mask);
      if ((e = emit(inner)) != ShaderError::None) [[unlikely]] return e;
      if ((e = op2(Op::Max, temp_dest(r, work.dst.mask), temp_operand(r), replicate(lit, kLitZero))) != ShaderError::None) [[unlikely]]
        return e;
      return op2(Op::Min, work.dst, temp_operand(r), replicate(lit, kLitOne));
    }
    // Scalar results go to temporaries, then to an output by a MOV.
    if (is_scalar(work.op) && work.dst.file == File::Output) {
      const uint16_t t = scratch();
      Ir inner = work;
      inner.dst = temp_dest(t, work.dst.mask);
      inner.sat = false;
      ShaderError e = emit(inner);
      if (e != ShaderError::None) [[unlikely]] return e;
      Ir mov;
      mov.op = Op::Mov;
      mov.dst = work.dst;
      mov.src[0] = temp_operand(t);
      mov.count = 1;
      mov.sat = work.sat;
      mov.cond = work.cond;
      for (uint8_t k = 0; k < 4; ++k) mov.cond_swz[k] = work.cond_swz[k];
      return emit(mov);
    }

    Nv30VpInstruction in;
    in.scalar = is_scalar(work.op);
    in.opcode = opcode(work.op);
    switch (work.dst.file) {
      case File::Temp:
        if (work.dst.index >= temp_limit()) [[unlikely]] return fail(ShaderError::TooLarge, "more temporaries than the vertex unit has");
        in.dest = Nv30VpDestKind::Temp;
        in.dest_index = uint8_t(work.dst.index);
        break;
      case File::Output:
        in.dest = Nv30VpDestKind::Output;
        in.dest_index = output_register_[work.dst.index];
        break;
      default: in.dest = Nv30VpDestKind::None; break;
    }
    in.mask = work.dst.mask;
    in.saturate = work.sat;
    for (uint32_t i = 0; i < work.count; ++i) {
      const Operand& s = work.src[i];
      const uint32_t slot = in.scalar ? 2 : i;
      Nv30VpSource& hs = in.src[slot];
      in.src_used[slot] = true;
      if (s.file == File::Temp) {
        if (s.index >= temp_limit()) [[unlikely]] return fail(ShaderError::TooLarge, "more temporaries than the vertex unit has");
        hs.type = kNv30VpTemp;
        hs.temp = uint8_t(s.index);
      } else if (s.file == File::Input) {
        hs.type = kNv30VpInput;
        in.input = uint8_t(s.index);
      } else {
        const uint32_t r = constant_row(s);
        if (r >= kNv30VpConstants) [[unlikely]] return fail(ShaderError::TooLarge, "more constants than the constant memory");
        hs.type = kNv30VpConst;
        in.constant = uint16_t(r);
      }
      for (uint8_t k = 0; k < 4; ++k) hs.swizzle[k] = s.swz[k];
      hs.negate = s.neg;
      hs.absolute = s.abs;
    }
    in.condition = work.cond;
    for (uint8_t k = 0; k < 4; ++k) in.condition_swizzle[k] = work.cond_swz[k];
    in.condition_update = work.cc_update;
    return push(in);
  }

  static uint8_t opcode(Op op) {
    switch (op) {
      case Op::Mov: return kNv30VpVecMov;
      case Op::Mul: return kNv30VpVecMul;
      case Op::Add: return kNv30VpVecAdd;
      case Op::Mad: return kNv30VpVecMad;
      case Op::Dp3: return kNv30VpVecDp3;
      case Op::Dp4: return kNv30VpVecDp4;
      case Op::Min: return kNv30VpVecMin;
      case Op::Max: return kNv30VpVecMax;
      case Op::Slt: return kNv30VpVecSlt;
      case Op::Sge: return kNv30VpVecSge;
      case Op::Seq: return kNv30VpVecSeq;
      case Op::Sne: return kNv30VpVecSne;
      case Op::Sgt: return kNv30VpVecSgt;
      case Op::Sle: return kNv30VpVecSle;
      case Op::Frc: return kNv30VpVecFrc;
      case Op::Flr: return kNv30VpVecFlr;
      case Op::Ssg: return kNv30VpVecSsg;
      case Op::Rcp: return kNv30VpScaRcp;
      case Op::Rsq: return kNv30VpScaRsq;
      case Op::Ex2: return kNv30VpScaEx2;
      case Op::Lg2: return kNv30VpScaLg2;
      case Op::Sin: return kNv30VpScaSin;
      case Op::Cos: return kNv30VpScaCos;
      default: return kNv30VpVecNop;
    }
  }

  Nv30VpInstruction branch(uint8_t cond) const {
    Nv30VpInstruction in;
    in.scalar = true;
    in.opcode = kNv30VpScaBra;
    in.mask = 0;
    in.condition = cond;
    for (uint8_t k = 0; k < 4; ++k) in.condition_swizzle[k] = 0;
    return in;
  }

  [[nodiscard]] ShaderError begin_if(const Operand& condition) override {
    if (if_depth_ >= kMaxIfDepth) [[unlikely]] return fail(ShaderError::TooLarge, "IF nested too deep");
    // The condition register from the X component, then a branch to the else part (or the end) when it is 0.
    ShaderError e = set_condition(condition, 1);
    if (e != ShaderError::None) [[unlikely]] return e;
    ifs_[if_depth_] = IfEntry{uint32_t(code_.count()), UINT32_MAX};
    ++if_depth_;
    return push(branch(kNv30CondEq));
  }

  [[nodiscard]] ShaderError else_branch() override {
    if (if_depth_ == 0 || ifs_[if_depth_ - 1].else_bra != UINT32_MAX) [[unlikely]] return fail(ShaderError::Parse, "ELSE without IF");
    ifs_[if_depth_ - 1].else_bra = uint32_t(code_.count());
    return push(branch(kNv30CondTr));
  }

  [[nodiscard]] ShaderError end_if() override {
    if (if_depth_ == 0) [[unlikely]] return fail(ShaderError::Parse, "ENDIF without IF");
    const IfEntry entry = ifs_[--if_depth_];
    const uint32_t here = uint32_t(code_.count());
    if (entry.else_bra == UINT32_MAX) {
      code_[entry.bra].branch_target = uint16_t(here);
    } else {
      code_[entry.bra].branch_target = uint16_t(entry.else_bra + 1);
      code_[entry.else_bra].branch_target = uint16_t(here);
    }
    return ShaderError::None;
  }

  [[nodiscard]] ShaderError finish() {
    if (if_depth_ != 0) [[unlikely]] return fail(ShaderError::Parse, "IF without ENDIF");
    // A branch to the end needs an instruction there; an empty program needs one instruction.
    bool nop = code_.count() == 0;
    for (const Nv30VpInstruction& in : code_) {
      if (in.scalar && in.opcode == kNv30VpScaBra && in.branch_target == code_.count()) nop = true;
    }
    if (nop) {
      Nv30VpInstruction in;
      in.mask = 0;
      const ShaderError e = push(in);
      if (e != ShaderError::None) [[unlikely]] return e;
    }
    const uint32_t slots = rankine_ ? kNv30VpRankineSlots : kNv30VpCurieSlots;
    if (code_.count() > slots) [[unlikely]] return fail(ShaderError::TooLarge, "more instructions than the program memory");
    if (logical_temps() > temp_limit()) [[unlikely]] return fail(ShaderError::TooLarge, "more temporaries than the vertex unit has");
    const uint32_t rows = program_.consts + uint32_t(program_.immediates.count()) + uint32_t(literals_.count() / 4);
    if (rows > kNv30VpConstants) [[unlikely]] return fail(ShaderError::TooLarge, "more constants than the constant memory");
    if (options_.max_code_bytes != 0 && code_.count() * 16u > options_.max_code_bytes) [[unlikely]]
      return fail(ShaderError::TooLarge, "the program is larger than allowed");
    if (options_.standalone) code_[code_.count() - 1].last = true;

    out_.code.clear();
    for (const Nv30VpInstruction& in : code_) {
      Nv30ShaderWords w;
      if (!nv30_encode_vp(isa_, in, &w)) [[unlikely]] return fail(ShaderError::TooLarge, "an instruction field does not fit its encoding");
      if (!out_.code.put32(w.w0) || !out_.code.put32(w.w1) || !out_.code.put32(w.w2) || !out_.code.put32(w.w3)) [[unlikely]]
        return fail(ShaderError::OutOfMemory, "out of memory");
    }
    // The constant image: CONST rows, immediates, the compiler's row.
    out_.uniforms.clear();
    for (uint32_t r = 0; r < rows; ++r) {
      for (uint8_t c = 0; c < 4; ++c) {
        gpu::ShaderUniform u;
        if (r < program_.consts) {
          u.kind = gpu::ShaderUniform::Kind::Constant;
          u.index = uint16_t(r);
          u.component = c;
        } else if (r < program_.consts + program_.immediates.count()) {
          u.kind = gpu::ShaderUniform::Kind::Literal;
          u.bits = immediate_bits(program_.immediates[r - program_.consts], c);
        } else {
          u.kind = gpu::ShaderUniform::Kind::Literal;
          u.bits = literals_[(r - program_.consts - program_.immediates.count()) * 4 + c];
        }
        if (!out_.uniforms.push_back(u)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
      }
    }
    gpu::ShaderMetadata& m = out_.metadata;
    m = gpu::ShaderMetadata{};
    m.stage = gpu::ShaderBackendStage::Vertex;
    m.code_bytes = uint32_t(out_.code.size());
    m.code_alignment = 16;
    m.input_count = program_.inputs;
    for (uint32_t i = 0; i < program_.inputs && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
      m.inputs[i].semantic = program_.input_semantic[i];
      m.inputs[i].semantic_index = program_.input_semantic_index[i];
      m.inputs[i].location = uint16_t(i);
    }
    m.attributes_used = program_.inputs >= 32 ? 0xffffffffu : (1u << program_.inputs) - 1u;
    m.output_count = program_.outputs;
    for (uint32_t i = 0; i < program_.outputs && i < gpu::ShaderMetadata::kMaxOutputs; ++i) {
      m.outputs[i].semantic = program_.output_semantic[i];
      m.outputs[i].semantic_index = program_.output_semantic_index[i];
      m.outputs[i].location = output_register_[i];
    }
    m.constant_rows = rows;
    m.uniform_count = uint32_t(out_.uniforms.count());
    m.vector_registers = logical_temps();
    m.target[kNv30VpTargetInstructions] = uint32_t(code_.count());
    m.target[kNv30VpTargetAttribEn] = m.attributes_used;
    m.target[kNv30VpTargetResultEn] = result_en_;
    m.target[kNv30VpTargetTemps] = logical_temps();
    m.target[kNv30VpTargetConstRows] = rows;
    m.target[kNv30VpTargetTexcoords] = texcoords_;
    return ShaderError::None;
  }
};

// ---------------------------------------------------------------------------------------------------------------------------------
// Fragment programs

class FragmentTranslator final : public Translator {
 public:
  FragmentTranslator(allocators::IAllocator& allocator, Nv30ShaderIsa isa, const gcn::TgsiShader& program, const gpu::ShaderOptions& options,
                     gpu::ShaderBinary& out)
      : Translator(isa, program, options, out), words_(allocator) {}

  [[nodiscard]] ShaderError compile() {
    ShaderError e = declare();
    if (e != ShaderError::None) [[unlikely]] return e;
    if ((e = run()) != ShaderError::None) [[unlikely]] return e;
    return finish();
  }

 private:
  struct IfEntry {
    uint32_t word = 0;          // where the IF instruction is
    uint32_t else_word = UINT32_MAX;
  };

  List<uint32_t> words_;
  uint8_t output_register_[gcn::TgsiShader::kMaxOutputs] = {};
  uint8_t input_attribute_[gcn::TgsiShader::kMaxInputs] = {};
  IfEntry ifs_[kMaxIfDepth];
  uint32_t if_depth_ = 0;
  uint32_t base_ = 1;                    // register of logical temp 0
  uint32_t registers_ = 1;               // highest register used + 1
  uint32_t instructions_ = 0, blocks_ = 0, attributes_ = 0, texcoords_ = 0, samplers_ = 0, colors_ = 0;
  uint32_t last_word_ = UINT32_MAX;      // word 0 of the last instruction
  bool last_branch_ = false, kil_ = false, depth_ = false, all_cbufs_ = false;

  [[nodiscard]] ShaderError declare() {
    for (uint32_t i = 0; i < program_.inputs && i < gcn::TgsiShader::kMaxInputs; ++i) {
      const uint8_t n = program_.input_semantic_index[i];
      uint8_t attr = kNoRegister;
      switch (program_.input_semantic[i]) {
        case TgsiSemantic::Position: attr = kNv30FpAttrPosition; break;
        case TgsiSemantic::Color:
          if (n >= 2) [[unlikely]] return fail(ShaderError::TooLarge, "more than two colour inputs");
          attr = uint8_t(kNv30FpAttrColor0 + n);
          break;
        case TgsiSemantic::Fog: attr = kNv30FpAttrFog; break;
        case TgsiSemantic::Generic:
          if (n >= nv30_fp_texcoords(isa_)) [[unlikely]] return fail(ShaderError::TooLarge, "more texture coordinates than the unit has");
          attr = nv30_fp_attr_texcoord(n);
          break;
        case TgsiSemantic::Face:
          if (rankine_) [[unlikely]] return fail(ShaderError::Unsupported, "the facing input exists on Curie only");
          attr = kNv30FpAttrFacing;
          break;
        default:
          return fail(ShaderError::Unsupported, "a fragment input semantic the unit has no attribute for");
      }
      input_attribute_[i] = attr;
    }
    uint32_t reserved = 1;   // R0 at least (colour 0)
    for (uint32_t i = 0; i < program_.outputs && i < gcn::TgsiShader::kMaxOutputs; ++i) {
      const uint8_t n = program_.output_semantic_index[i];
      uint8_t reg = kNoRegister;
      if (program_.output_semantic[i] == TgsiSemantic::Color) {
        if (n >= 4) [[unlikely]] return fail(ShaderError::TooLarge, "more than four colour outputs");
        reg = nv30_fp_color_register(n);
        colors_ |= 1u << n;
      } else if (program_.output_semantic[i] == TgsiSemantic::Position) {
        reg = kNv30FpDepthRegister;
        depth_ = true;
      } else [[unlikely]] {
        return fail(ShaderError::Unsupported, "a fragment output semantic the unit has no register for");
      }
      output_register_[i] = reg;
      if (reg + 1u > reserved) reserved = reg + 1u;
    }
    all_cbufs_ = program_.color0_writes_all_cbufs && options_.color_targets > 1 && (colors_ & 1u) != 0;
    if (all_cbufs_) {
      const uint32_t targets = options_.color_targets > 4 ? 4 : options_.color_targets;
      for (uint32_t k = 1; k < targets; ++k) {
        colors_ |= 1u << k;
        if (nv30_fp_color_register(uint8_t(k)) + 1u > reserved) reserved = nv30_fp_color_register(uint8_t(k)) + 1u;
      }
    }
    base_ = reserved;
    registers_ = reserved;
    return ShaderError::None;
  }

  bool native(Op op) const override {
    switch (op) {
      case Op::Ssg: return false;
      case Op::Dp2: case Op::Txl: return !rankine_;
      case Op::Rsq: case Op::Pow: case Op::Lrp: return rankine_;
      default: return true;
    }
  }

  [[nodiscard]] ShaderError literal(Operand* out) override {
    Operand o;
    o.file = File::Literal;
    o.index = 0;
    *out = o;
    return ShaderError::None;
  }

  static uint8_t opcode(Op op) {
    switch (op) {
      case Op::Mov: return kNv30FpMov;
      case Op::Mul: return kNv30FpMul;
      case Op::Add: return kNv30FpAdd;
      case Op::Mad: return kNv30FpMad;
      case Op::Dp2: return kNv30FpDp2;
      case Op::Dp3: return kNv30FpDp3;
      case Op::Dp4: return kNv30FpDp4;
      case Op::Min: return kNv30FpMin;
      case Op::Max: return kNv30FpMax;
      case Op::Slt: return kNv30FpSlt;
      case Op::Sge: return kNv30FpSge;
      case Op::Seq: return kNv30FpSeq;
      case Op::Sne: return kNv30FpSne;
      case Op::Sgt: return kNv30FpSgt;
      case Op::Sle: return kNv30FpSle;
      case Op::Frc: return kNv30FpFrc;
      case Op::Flr: return kNv30FpFlr;
      case Op::Rcp: return kNv30FpRcp;
      case Op::Rsq: return kNv30FpRsq;
      case Op::Ex2: return kNv30FpEx2;
      case Op::Lg2: return kNv30FpLg2;
      case Op::Sin: return kNv30FpSin;
      case Op::Cos: return kNv30FpCos;
      case Op::Pow: return kNv30FpPow;
      case Op::Lrp: return kNv30FpLrp;
      case Op::Tex: return kNv30FpTex;
      case Op::Txb: return kNv30FpTxb;
      case Op::Txl: return kNv30FpTxl;
      case Op::Kil: return kNv30FpKil;
      default: return kNv30FpNop;
    }
  }

  [[nodiscard]] ShaderError register_of(File file, uint16_t index, uint8_t* out) {
    uint32_t reg = 0;
    if (file == File::Temp) {
      reg = base_ + index;
    } else if (file == File::Output) {
      reg = output_register_[index];
    } else {
      reg = index;   // File::Register
    }
    if (reg >= nv30_fp_registers(isa_)) [[unlikely]] return fail(ShaderError::TooLarge, "more registers than the fragment unit has");
    if (reg + 1u > registers_) registers_ = reg + 1u;
    *out = uint8_t(reg);
    return ShaderError::None;
  }

  [[nodiscard]] ShaderError push_word(uint32_t w) {
    if (!words_.push_back(w)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
    return ShaderError::None;
  }

  [[nodiscard]] ShaderError push_words(const Nv30ShaderWords& w) {
    ShaderError e;
    if ((e = push_word(w.w0)) != ShaderError::None || (e = push_word(w.w1)) != ShaderError::None ||
        (e = push_word(w.w2)) != ShaderError::None || (e = push_word(w.w3)) != ShaderError::None) [[unlikely]]
      return e;
    return ShaderError::None;
  }

  // The inline constant of `o` (a CONST row, an immediate or the compiler's row): four words and four uniform entries.
  [[nodiscard]] ShaderError push_constant(const Operand& o) {
    for (uint8_t c = 0; c < 4; ++c) {
      gpu::ShaderUniform u;
      uint32_t bits = 0;
      if (o.file == File::Const) {
        u.kind = gpu::ShaderUniform::Kind::Constant;
        u.index = o.index;
        u.component = c;
        if (o.index + 1u > out_.metadata.constant_rows) out_.metadata.constant_rows = o.index + 1u;
      } else {
        static constexpr uint32_t kLiteral[4] = {kZero, kOne, kHalf, kMinusHalf};
        bits = o.file == File::Imm ? immediate_bits(program_.immediates[o.index], c) : kLiteral[c];
        u.kind = gpu::ShaderUniform::Kind::Literal;
        u.bits = bits;
      }
      if (!out_.uniforms.push_back(u)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
      const ShaderError e = push_word(bits);
      if (e != ShaderError::None) [[unlikely]] return e;
    }
    ++blocks_;
    return ShaderError::None;
  }

  [[nodiscard]] ShaderError emit(const Ir& ir) override {
    if (!native(ir.op)) [[unlikely]] {
      if (ir.op == Op::Txl) return fail(ShaderError::Unsupported, "TXL: the Rankine fragment unit has no explicit-LOD lookup");
      return fail(ShaderError::Unsupported, "operation without a fragment encoding");
    }
    Ir work = ir;
    // One input attribute and one inline constant per instruction: the others through temporaries.
    int32_t input = -1;
    const Operand* block = nullptr;
    for (uint32_t i = 0; i < work.count; ++i) {
      Operand& s = work.src[i];
      bool move = false;
      if (s.file == File::Input) {
        if (input < 0) input = s.index;
        move = input_attribute_[s.index] != input_attribute_[input];
      } else if (is_constant_file(s.file)) {
        if (block == nullptr) block = &s;
        move = block->file != s.file || block->index != s.index;
      }
      if (move) {
        const uint16_t t = scratch();
        Operand plain = s;
        plain.neg = plain.abs = false;
        for (uint8_t k = 0; k < 4; ++k) plain.swz[k] = k;
        const ShaderError e = op1(Op::Mov, temp_dest(t, 0xf), plain);
        if (e != ShaderError::None) [[unlikely]] return e;
        s.file = File::Temp;
        s.index = t;
      }
    }
    Nv30FpInstruction in;
    in.opcode = opcode(work.op);
    ShaderError e;
    if (work.op == Op::Kil) {
      in.mask = 0;
      in.no_dest = !rankine_;
    } else if (work.dst.file == File::None) {
      // A condition update only: Curie writes nothing; Rankine has no such bit and writes a scratch register.
      in.mask = work.dst.mask;
      if (rankine_) {
        if ((e = register_of(File::Temp, scratch(), &in.dest)) != ShaderError::None) [[unlikely]] return e;
      } else {
        in.no_dest = true;
      }
    } else {
      if ((e = register_of(work.dst.file, work.dst.index, &in.dest)) != ShaderError::None) [[unlikely]] return e;
      in.mask = work.dst.mask;
    }
    in.condition_update = work.cc_update;
    in.saturate = work.sat;
    in.condition = work.cond;
    for (uint8_t k = 0; k < 4; ++k) in.condition_swizzle[k] = work.cond_swz[k];
    if (is_texture(work.op)) {
      in.texture_unit = work.sampler;
      samplers_ |= 1u << (work.sampler & 7u);
    }
    for (uint32_t i = 0; i < work.count; ++i) {
      const Operand& s = work.src[i];
      Nv30FpSource& hs = in.src[i];
      if (s.file == File::Temp || s.file == File::Output || s.file == File::Register) {
        hs.type = kNv30FpTemp;
        if ((e = register_of(s.file, s.index, &hs.index)) != ShaderError::None) [[unlikely]] return e;
      } else if (s.file == File::Input) {
        hs.type = kNv30FpInput;
        in.input = input_attribute_[s.index];
        attributes_ |= 1u << in.input;
        if (in.input >= 4 && in.input < kNv30FpAttrFacing) texcoords_ |= 1u << (in.input - 4);
      } else {
        hs.type = kNv30FpConst;
      }
      for (uint8_t k = 0; k < 4; ++k) hs.swizzle[k] = s.swz[k];
      hs.negate = s.neg;
      hs.absolute = s.abs;
    }
    Nv30ShaderWords w;
    if (!nv30_encode_fp(isa_, in, &w)) [[unlikely]] return fail(ShaderError::TooLarge, "an instruction field does not fit its encoding");
    last_word_ = uint32_t(words_.count());
    last_branch_ = false;
    if ((e = push_words(w)) != ShaderError::None) [[unlikely]] return e;
    ++instructions_;
    if (work.op == Op::Kil) kil_ = true;
    if (block != nullptr) return push_constant(*block);
    return ShaderError::None;
  }

  [[nodiscard]] ShaderError begin_if(const Operand& condition) override {
    if (rankine_) [[unlikely]] return fail(ShaderError::Unsupported, "IF: the Rankine fragment unit has no flow control");
    if (if_depth_ >= kMaxIfDepth) [[unlikely]] return fail(ShaderError::TooLarge, "IF nested too deep");
    ShaderError e = set_condition(condition, 1);
    if (e != ShaderError::None) [[unlikely]] return e;
    ifs_[if_depth_] = IfEntry{uint32_t(words_.count()), UINT32_MAX};
    ++if_depth_;
    last_word_ = uint32_t(words_.count());
    last_branch_ = true;
    ++instructions_;
    return push_words(Nv30ShaderWords{});   // written at ENDIF
  }

  [[nodiscard]] ShaderError else_branch() override {
    if (if_depth_ == 0 || ifs_[if_depth_ - 1].else_word != UINT32_MAX) [[unlikely]] return fail(ShaderError::Parse, "ELSE without IF");
    ifs_[if_depth_ - 1].else_word = uint32_t(words_.count());
    return ShaderError::None;
  }

  [[nodiscard]] ShaderError end_if() override {
    if (if_depth_ == 0) [[unlikely]] return fail(ShaderError::Parse, "ENDIF without IF");
    const IfEntry entry = ifs_[--if_depth_];
    const uint32_t here = uint32_t(words_.count());
    Nv30FpBranch b;
    b.operation = kNv30FpIf;
    b.condition = kNv30CondNe;
    for (uint8_t k = 0; k < 4; ++k) b.condition_swizzle[k] = 0;
    b.target = entry.else_word == UINT32_MAX ? here : entry.else_word;
    b.end_target = here;
    Nv30ShaderWords w;
    if (!nv30_encode_fp_branch(isa_, b, &w)) [[unlikely]] return fail(ShaderError::TooLarge, "a branch target does not fit");
    words_[entry.word] = w.w0;
    words_[entry.word + 1] = w.w1;
    words_[entry.word + 2] = w.w2;
    words_[entry.word + 3] = w.w3;
    end_targets_ = true;
    end_target_word_ = here;
    return ShaderError::None;
  }

  bool end_targets_ = false;
  uint32_t end_target_word_ = 0;

  [[nodiscard]] ShaderError finish() {
    if (if_depth_ != 0) [[unlikely]] return fail(ShaderError::Parse, "IF without ENDIF");
    ShaderError e;
    if (all_cbufs_) {
      // COLOR[0] to every other colour target.
      const uint32_t targets = options_.color_targets > 4 ? 4 : options_.color_targets;
      for (uint32_t k = 1; k < targets; ++k) {
        Dest d;
        d.file = File::Register;
        d.index = nv30_fp_color_register(uint8_t(k));
        Operand r0;
        r0.file = File::Register;
        r0.index = 0;
        if ((e = op1(Op::Mov, d, r0)) != ShaderError::None) [[unlikely]] return e;
      }
    }
    if (options_.standalone) {
      // The end bit on the last instruction, or a NOP with it when the program is empty, ends in a branch or a branch targets the end.
      const bool nop = last_word_ == UINT32_MAX || last_branch_ || (end_targets_ && end_target_word_ == words_.count());
      if (nop) {
        last_word_ = uint32_t(words_.count());
        if ((e = push_words(Nv30ShaderWords{1u, 0u, 0u, 0u})) != ShaderError::None) [[unlikely]] return e;
        ++instructions_;
      } else {
        words_[last_word_] |= 1u;
      }
    }
    if (options_.max_code_bytes != 0 && words_.count() * 4u > options_.max_code_bytes) [[unlikely]]
      return fail(ShaderError::TooLarge, "the program is larger than allowed");
    if (logical_temps() + base_ > nv30_fp_registers(isa_)) [[unlikely]]
      return fail(ShaderError::TooLarge, "more registers than the fragment unit has");
    out_.code.clear();
    for (const uint32_t w : words_) {
      if (!out_.code.put32(w)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
    }
    gpu::ShaderMetadata& m = out_.metadata;
    const uint32_t constant_rows = m.constant_rows;
    m = gpu::ShaderMetadata{};
    m.stage = gpu::ShaderBackendStage::Fragment;
    m.code_bytes = uint32_t(out_.code.size());
    m.code_alignment = 64;
    m.input_count = program_.inputs;
    for (uint32_t i = 0; i < program_.inputs && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
      m.inputs[i].semantic = program_.input_semantic[i];
      m.inputs[i].semantic_index = program_.input_semantic_index[i];
      m.inputs[i].flat = program_.input_flat[i];
      m.inputs[i].location = input_attribute_[i];
    }
    m.output_count = program_.outputs;
    for (uint32_t i = 0; i < program_.outputs && i < gpu::ShaderMetadata::kMaxOutputs; ++i) {
      m.outputs[i].semantic = program_.output_semantic[i];
      m.outputs[i].semantic_index = program_.output_semantic_index[i];
      m.outputs[i].location = output_register_[i];
    }
    m.samplers_used = samplers_;
    m.color_outputs = colors_;
    m.constant_rows = constant_rows;
    m.uniform_count = uint32_t(out_.uniforms.count());
    m.vector_registers = registers_;
    m.discards = kil_;
    m.writes_depth = depth_;
    uint32_t control = kil_ ? kNv30FpControlKil : 0u;
    if (depth_) control |= kNv30FpControlDepth;
    if (rankine_) {
      control |= ((registers_ - 1u) / 2u) & 0xfu;
    } else {
      control |= registers_ << 24;
    }
    m.target[kNv30FpTargetInstructions] = instructions_;
    m.target[kNv30FpTargetControl] = control;
    m.target[kNv30FpTargetTexUnits] = texcoords_ & 0xffu;
    m.target[kNv30FpTargetRegisters] = registers_;
    m.target[kNv30FpTargetInlineBlocks] = blocks_;
    m.target[kNv30FpTargetAttributes] = attributes_;
    return ShaderError::None;
  }
};

}  // namespace

gpu::ShaderError nv30_compile_vertex(allocators::IAllocator& allocator, Nv30ShaderIsa isa, const gcn::TgsiShader& program,
                                     const gpu::ShaderOptions& options, gpu::ShaderBinary& out) {
  out.code.clear();
  out.uniforms.clear();
  out.metadata = gpu::ShaderMetadata{};
  out.message = "";
  out.line = 0;
  if (program.fragment) [[unlikely]] {
    out.message = "the program is of another stage";
    return ShaderError::BadArgument;
  }
  VertexTranslator t(allocator, isa, program, options, out);
  return t.compile();
}

gpu::ShaderError nv30_compile_fragment(allocators::IAllocator& allocator, Nv30ShaderIsa isa, const gcn::TgsiShader& program,
                                       const gpu::ShaderOptions& options, gpu::ShaderBinary& out) {
  out.code.clear();
  out.uniforms.clear();
  out.metadata = gpu::ShaderMetadata{};
  out.message = "";
  out.line = 0;
  if (!program.fragment) [[unlikely]] {
    out.message = "the program is of another stage";
    return ShaderError::BadArgument;
  }
  FragmentTranslator t(allocator, isa, program, options, out);
  return t.compile();
}

const char* Nv30ShaderBackend::name() const {
  return isa_ == Nv30ShaderIsa::Rankine ? "NV30 Rankine vertex and fragment programs" : "NV40 Curie vertex and fragment programs";
}

bool Nv30ShaderBackend::supports(gpu::ShaderBackendStage stage) const {
  return stage == gpu::ShaderBackendStage::Vertex || stage == gpu::ShaderBackendStage::Fragment;
}

gpu::ShaderError Nv30ShaderBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  if (!supports(source.stage)) [[unlikely]] {
    out.message = "the NV30/NV40 units run vertex and fragment programs only";
    return ShaderError::BadArgument;
  }
  gcn::TgsiShader storage(allocator_);
  ShaderError error;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]] return error;
  return source.stage == gpu::ShaderBackendStage::Vertex ? nv30_compile_vertex(allocator_, isa_, *program, options, out)
                                                         : nv30_compile_fragment(allocator_, isa_, *program, options, out);
}

// ---------------------------------------------------------------------------------------------------------------------------------

namespace {

Nv30ShaderWords read_words(ConstByteView code, uint64_t offset) {
  const ConstByteView b = code.subview(offset, 16);
  auto word = [&](uint32_t i) {
    return uint32_t(b[i * 4]) | uint32_t(b[i * 4 + 1]) << 8 | uint32_t(b[i * 4 + 2]) << 16 | uint32_t(b[i * 4 + 3]) << 24;
  };
  return Nv30ShaderWords{word(0), word(1), word(2), word(3)};
}

void write_word(ByteView code, uint64_t offset, uint32_t w) {
  const ByteView b = code.subview(offset, 4);
  b[0] = uint8_t(w);
  b[1] = uint8_t(w >> 8);
  b[2] = uint8_t(w >> 16);
  b[3] = uint8_t(w >> 24);
}

}  // namespace

bool nv30_vp_relocate(Nv30ShaderIsa isa, ByteView code, uint32_t first_slot, uint32_t first_constant) {
  if ((code.size() % 16u) != 0) [[unlikely]] return false;
  for (uint64_t off = 0; off < code.size(); off += 16) {
    Nv30ShaderWords w = read_words(code, off);
    const Nv30VpFields f = nv30_decode_vp(isa, w);
    const bool branch = f.vector_op == kNv30VpVecNop && (f.scalar_op == kNv30VpScaBra || f.scalar_op == kNv30VpScaCal);
    if (branch) {
      if (!nv30_vp_set_branch_target(isa, &w, uint32_t(f.branch_target) + first_slot)) [[unlikely]] return false;
    }
    if (f.src_type[0] == kNv30VpConst || f.src_type[1] == kNv30VpConst || (!branch && f.src_type[2] == kNv30VpConst)) {
      if (first_constant > kNv30VpConstants || !nv30_vp_set_constant(isa, &w, uint32_t(f.constant) + first_constant)) [[unlikely]]
        return false;
    }
    write_word(code, off, w.w0);
    write_word(code, off + 4, w.w1);
    write_word(code, off + 8, w.w2);
    write_word(code, off + 12, w.w3);
  }
  return true;
}

bool nv30_fp_write_constants(Nv30ShaderIsa isa, ByteView code, ArrayView<const gpu::ShaderUniform> uniforms, ArrayView<const uint32_t> constants) {
  if ((code.size() % 16u) != 0) [[unlikely]] return false;
  uint64_t next = 0;
  uint64_t off = 0;
  while (off < code.size()) {
    const Nv30ShaderWords w = read_words(code, off);
    off += 16;
    if (!nv30_fp_has_inline_constant(isa, w)) continue;
    if (off > code.size() - 16u || next > uniforms.size() || uniforms.size() - next < 4) [[unlikely]] return false;
    for (uint32_t c = 0; c < 4; ++c) {
      const gpu::ShaderUniform& u = uniforms[next + c];
      uint32_t bits = u.bits;
      if (u.kind == gpu::ShaderUniform::Kind::Constant) {
        const uint64_t at = uint64_t(u.index) * 4u + (u.component & 3u);
        if (!constants.try_get(at, &bits)) [[unlikely]] return false;
      } else if (u.kind != gpu::ShaderUniform::Kind::Literal) [[unlikely]] {
        return false;
      }
      write_word(code, off + c * 4u, bits);
    }
    next += 4;
    off += 16;
  }
  return next == uniforms.size();
}

}  // namespace hardware::nv_nv30

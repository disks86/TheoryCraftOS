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

// How each TGSI instruction becomes ALU groups:
//
//   - A "step" is the up to four component instructions that compute one value into one register. It goes out as one group when the
//     assembler's check_group() takes it; otherwise each instruction is a group of its own (results into a step register, then one group
//     of moves when an instruction of the step reads what an earlier one wrote); a single instruction the hardware still cannot read
//     (three constant operands on R7xx) has its constant and literal operands moved into GPRs first.
//   - Multi-step instructions compute into scratch GPRs and write the destination in their last step. Scratch GPRs follow the
//     program's own registers and hold nothing from one TGSI instruction to the next.
//   - Integer instructions take TGSI's negate and absolute value as integer operations (SUB_INT from 0, MAX_INT with the negation),
//     which the hardware's source modifiers are not; float instructions use the modifiers, except |x| on a three-source instruction,
//     which has no ABS bit (a MOV with ABS first).
//   - IF / UIF: an ALU_PUSH_BEFORE clause with PRED_SETNE (PRED_SETNE_INT) of .x against 0, then JUMP to the ELSE (or the POP); ELSE
//     with POP_COUNT 1 jumps past the POP; ENDIF is a POP of 1.
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600ShaderBackend.hpp"

namespace hardware::amd_r600 {

namespace {

using St = AmdR600AsmStatus;
using gcn::TgsiFile;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using Op = AmdR600AluOp;

// IEEE-754 single bit patterns of the constants the lowerings use.
constexpr uint32_t kF32One = 0x3F800000u, kF32Half = 0x3F000000u, kF32OneAndHalf = 0x3FC00000u;
constexpr uint32_t kF32InvTwoPi = 0x3E22F983u;   // 1 / (2 pi)
constexpr uint32_t kF32TwoPi = 0x40C90FDBu;      // 2 pi
constexpr uint32_t kF32MinusPi = 0xC0490FDBu;    // -pi
constexpr uint32_t kF32MinusHalf = 0xBF000000u;

AmdR600AluSrc literal_or_inline(uint32_t bits) {
  switch (bits) {
    case 0: return AmdR600AluSrc::inline_constant(kSelZero);
    case kF32One: return AmdR600AluSrc::inline_constant(kSelOne);
    case kF32Half: return AmdR600AluSrc::inline_constant(kSelHalf);
    case 1: return AmdR600AluSrc::inline_constant(kSelOneInt);
    case 0xFFFFFFFFu: return AmdR600AluSrc::inline_constant(kSelMinusOneInt);
    default: return AmdR600AluSrc::lit(bits);
  }
}

AmdR600AluSrc negated(AmdR600AluSrc s) {
  s.neg = !s.neg;
  return s;
}

AmdR600AluInstr alu(Op op, uint32_t gpr, uint32_t chan, const AmdR600AluSrc& a, const AmdR600AluSrc& b = {}, const AmdR600AluSrc& c = {}) {
  AmdR600AluInstr in;
  in.op = op;
  in.dst_gpr = static_cast<uint8_t>(gpr);
  in.dst_chan = static_cast<uint8_t>(chan);
  in.src[0] = a;
  in.src[1] = b;
  in.src[2] = c;
  return in;
}

// The integer-typed instructions (whose sources' negate and abs are integer operations, and which have no saturate).
bool integer_op(TgsiOp op) {
  switch (op) {
    case TgsiOp::Useq: case TgsiOp::Usne: case TgsiOp::Uslt: case TgsiOp::Usge: case TgsiOp::Islt: case TgsiOp::Isge:
    case TgsiOp::Uadd: case TgsiOp::Umul: case TgsiOp::UmulHi: case TgsiOp::Umad: case TgsiOp::Ineg: case TgsiOp::Imax:
    case TgsiOp::Imin: case TgsiOp::Umax: case TgsiOp::Umin: case TgsiOp::And: case TgsiOp::Or: case TgsiOp::Xor: case TgsiOp::Not:
    case TgsiOp::Shl: case TgsiOp::Ushr: case TgsiOp::Ishr: case TgsiOp::I2f: case TgsiOp::U2f: case TgsiOp::Ucmp: case TgsiOp::Uif:
      return true;
    default:
      return false;
  }
}
// Instructions whose result is a mask or an integer (no saturate).
bool integer_result(TgsiOp op) {
  switch (op) {
    case TgsiOp::Fseq: case TgsiOp::Fsne: case TgsiOp::Fslt: case TgsiOp::Fsge: case TgsiOp::F2i: case TgsiOp::F2u:
      return true;
    case TgsiOp::I2f: case TgsiOp::U2f:
      return false;
    default:
      return integer_op(op);
  }
}
class Compiler {
 public:
  Compiler(const AmdR600Chip& chip, allocators::IAllocator& allocator, const gcn::TgsiShader& program, const gpu::ShaderOptions& options,
           gpu::ShaderBinary& out)
      : chip_(chip), program_(program), options_(options), out_(out), fragment_(program.fragment),
        asm_(chip, program.fragment ? AmdR600ShaderStage::Pixel : AmdR600ShaderStage::Vertex, allocator), words_(allocator),
        ifs_(allocator) {}

  gpu::ShaderError run();

 private:
  struct IfFrame {
    uint32_t jump = 0;
    uint32_t else_index = 0;
    bool has_else = false;
  };

  gpu::ShaderError fail(gpu::ShaderError error, const char* message, uint32_t line) {
    out_.message = message;
    out_.line = line;
    return error;
  }
  gpu::ShaderError asm_error(St s, uint32_t line) {
    out_.line = line;
    out_.message = asm_status_name(s);
    switch (s) {
      case St::OutOfMemory: return gpu::ShaderError::OutOfMemory;
      case St::TooLarge: return gpu::ShaderError::TooLarge;
      default: return gpu::ShaderError::Unsupported;
    }
  }

  gpu::ShaderError layout();
  gpu::ShaderError prologue();
  gpu::ShaderError instruction(const gcn::TgsiInst& in);
  gpu::ShaderError epilogue();
  gpu::ShaderError check_source(const gcn::TgsiSrc& s, uint32_t line);

  // Registers.
  uint32_t temp_gpr(uint32_t i) const { return temp_base_ + i; }
  uint32_t out_gpr(uint32_t i) const { return out_base_ + i; }
  uint32_t scratch(uint32_t i) const { return scratch_base_ + i; }
  // Scratch: 0..2 instruction temporaries, 3 the step register, 4..6 materialised operands, 7..9 pre-processed sources, 10 coordinates.
  static constexpr uint32_t kTmp0 = 0, kStep = 3, kMat0 = 4, kPre0 = 7, kCoord = 10, kScratchCount = 11;

  // A source component as an operand (float modifiers; `allow_abs` false for the three-source form).
  AmdR600AluSrc operand(uint32_t k, uint32_t c) const;
  AmdR600AluSrc raw_operand(const gcn::TgsiSrc& s, uint32_t c) const;

  St step(AmdR600AluInstr* instrs, uint32_t count);
  St single(AmdR600AluInstr in);
  St group_direct(const AmdR600AluInstr* instrs, uint32_t count);
  // Prepares the sources of `in_` so operand() can be used with the instruction's form: integer modifiers and |x| for OP3 forms
  // computed into the pre-processed registers. `needs_abs_free`: sources that feed a three-source instruction.
  St prepare_sources(bool integer, uint32_t abs_free_mask);
  // Writes `value(c)` (instructions into the step register or straight into the destination) for the destination mask.
  St write_components(Op op, uint32_t sources, bool swap01);
  St finish_scalar(Op op, const AmdR600AluSrc& a, const AmdR600AluSrc& b);
  St move_to_dst(uint32_t gpr, const uint8_t* chan_of);
  St texture(const gcn::TgsiInst& in);
  St kill_if();

  const AmdR600Chip& chip_;
  const gcn::TgsiShader& program_;
  const gpu::ShaderOptions& options_;
  gpu::ShaderBinary& out_;
  const bool fragment_;
  AmdR600Assembler asm_;
  List<uint32_t> words_;
  List<IfFrame> ifs_;

  // Layout.
  uint32_t param_of_input_[gcn::TgsiShader::kMaxInputs] = {};
  uint32_t input_gpr_[gcn::TgsiShader::kMaxInputs] = {};
  uint8_t input_chan_fixed_[gcn::TgsiShader::kMaxInputs] = {};   // 0xFF: by swizzle; else the one channel (system values)
  uint32_t params_ = 0;
  uint32_t position_gpr_ = kR600TargetNone, face_gpr_ = kR600TargetNone;
  uint32_t temp_base_ = 0, out_base_ = 0, scratch_base_ = 0;
  uint32_t constant_rows_ = 0;

  // The instruction being translated, and where its pre-processed sources are.
  const gcn::TgsiInst* in_ = nullptr;
  bool pre_[3] = {false, false, false};
};

AmdR600AluSrc Compiler::raw_operand(const gcn::TgsiSrc& s, uint32_t c) const {
  const uint32_t chan = s.swizzle[c & 3] & 3;
  AmdR600AluSrc r;
  switch (s.file) {
    case TgsiFile::Temp: r = AmdR600AluSrc::gpr(temp_gpr(s.index), chan); break;
    case TgsiFile::In: {
      const uint8_t fixed = input_chan_fixed_[s.index];
      r = AmdR600AluSrc::gpr(input_gpr_[s.index], fixed == 0xFF ? chan : fixed);
      break;
    }
    case TgsiFile::Const: r = AmdR600AluSrc::constant(0, s.index, chan); break;
    case TgsiFile::Imm: {
      struct ImmediateBits {
        uint32_t v[4];
      };
      static_assert(sizeof(gcn::TgsiImmediate) == sizeof(ImmediateBits), "an immediate is four 32-bit values");
      // The immediate's bits, read as integers (nothing here computes in floating point).
      const ImmediateBits bits = __builtin_bit_cast(ImmediateBits, program_.immediates[s.index]);
      r = literal_or_inline(bits.v[chan]);
      break;
    }
    default: r = AmdR600AluSrc::inline_constant(kSelZero); break;
  }
  return r;
}

AmdR600AluSrc Compiler::operand(uint32_t k, uint32_t c) const {
  const gcn::TgsiSrc& s = in_->src[k];
  if (pre_[k]) return AmdR600AluSrc::gpr(scratch(kPre0 + k), s.swizzle[c & 3] & 3);
  AmdR600AluSrc r = raw_operand(s, c);
  r.neg = s.negate;
  r.abs = s.absolute;
  return r;
}

St Compiler::group_direct(const AmdR600AluInstr* instrs, uint32_t count) {
  return asm_.alu_group(ArrayView<const AmdR600AluInstr>(instrs, count));
}

// One instruction as a group, with its constants and literals moved into GPRs if the hardware cannot read them together.
St Compiler::single(AmdR600AluInstr in) {
  if (asm_.check_group(ArrayView<const AmdR600AluInstr>(&in, 1)) == St::Ok) return group_direct(&in, 1);
  const uint32_t sources = alu_op_info(in.op).sources;
  for (uint32_t k = 0; k < sources; ++k) {
    AmdR600AluSrc& s = in.src[k];
    if (s.kind != AmdR600SrcKind::Constant && s.kind != AmdR600SrcKind::Literal) continue;
    AmdR600AluSrc plain = s;
    plain.neg = plain.abs = false;
    const AmdR600AluInstr mov = alu(Op::Mov, scratch(kMat0 + k), 0, plain);
    const St m = group_direct(&mov, 1);
    if (m != St::Ok) [[unlikely]] return m;
    const bool neg = s.neg, abs = s.abs;
    s = AmdR600AluSrc::gpr(scratch(kMat0 + k), 0);
    s.neg = neg;
    s.abs = abs;
  }
  return group_direct(&in, 1);
}

// A step: the instructions of one value (one destination register, distinct channels).
St Compiler::step(AmdR600AluInstr* instrs, uint32_t count) {
  if (count == 0) return St::Ok;
  if (asm_.check_group(ArrayView<const AmdR600AluInstr>(instrs, count)) == St::Ok) return group_direct(instrs, count);
  // Split. Does an instruction read a channel of the destination register that an earlier one writes?
  const uint32_t dst = instrs[0].dst_gpr;
  bool alias = false;
  for (uint32_t i = 0; i < count; ++i) {
    for (uint32_t j = 0; j < i; ++j) {
      for (uint32_t k = 0; k < alu_op_info(instrs[i].op).sources; ++k) {
        const AmdR600AluSrc& s = instrs[i].src[k];
        alias |= s.kind == AmdR600SrcKind::Gpr && s.index == dst && s.chan == instrs[j].dst_chan;
      }
    }
  }
  if (!alias) {
    for (uint32_t i = 0; i < count; ++i) {
      const St s = single(instrs[i]);
      if (s != St::Ok) [[unlikely]] return s;
    }
    return St::Ok;
  }
  // Through the step register, then the moves (with the saturate).
  AmdR600AluInstr moves[4];
  uint32_t n = 0;
  for (uint32_t i = 0; i < count; ++i) {
    AmdR600AluInstr in = instrs[i];
    moves[n] = alu(Op::Mov, dst, in.dst_chan, AmdR600AluSrc::gpr(scratch(kStep), in.dst_chan));
    moves[n].clamp = in.clamp;
    ++n;
    in.dst_gpr = static_cast<uint8_t>(scratch(kStep));
    in.clamp = false;
    const St s = single(in);
    if (s != St::Ok) [[unlikely]] return s;
  }
  return step(moves, n);
}

St Compiler::prepare_sources(bool integer, uint32_t abs_free_mask) {
  for (uint32_t k = 0; k < in_->src_count && k < 3; ++k) {
    pre_[k] = false;
    const gcn::TgsiSrc& s = in_->src[k];
    const bool needs = integer ? (s.negate || s.absolute) : (s.absolute && (abs_free_mask >> k & 1));
    if (!needs) continue;
    const uint32_t reg = scratch(kPre0 + k);
    // Every channel of the register (identity: the instruction's swizzle is applied when it is read).
    AmdR600AluInstr g[4];
    if (integer) {
      if (s.absolute) {
        for (uint32_t c = 0; c < 4; ++c) {
          gcn::TgsiSrc id = s;
          for (uint32_t i = 0; i < 4; ++i) id.swizzle[i] = static_cast<uint8_t>(i);
          g[c] = alu(Op::SubInt, scratch(kTmp0), c, AmdR600AluSrc::inline_constant(kSelZero), raw_operand(id, c));
        }
        St st = step(g, 4);
        if (st != St::Ok) [[unlikely]] return st;
        for (uint32_t c = 0; c < 4; ++c) {
          gcn::TgsiSrc id = s;
          for (uint32_t i = 0; i < 4; ++i) id.swizzle[i] = static_cast<uint8_t>(i);
          g[c] = alu(Op::MaxInt, reg, c, raw_operand(id, c), AmdR600AluSrc::gpr(scratch(kTmp0), c));
        }
        st = step(g, 4);
        if (st != St::Ok) [[unlikely]] return st;
        if (s.negate) {
          for (uint32_t c = 0; c < 4; ++c) g[c] = alu(Op::SubInt, reg, c, AmdR600AluSrc::inline_constant(kSelZero), AmdR600AluSrc::gpr(reg, c));
          st = step(g, 4);
          if (st != St::Ok) [[unlikely]] return st;
        }
      } else {
        for (uint32_t c = 0; c < 4; ++c) {
          gcn::TgsiSrc id = s;
          for (uint32_t i = 0; i < 4; ++i) id.swizzle[i] = static_cast<uint8_t>(i);
          g[c] = alu(Op::SubInt, reg, c, AmdR600AluSrc::inline_constant(kSelZero), raw_operand(id, c));
        }
        const St st = step(g, 4);
        if (st != St::Ok) [[unlikely]] return st;
      }
    } else {
      for (uint32_t c = 0; c < 4; ++c) {
        gcn::TgsiSrc id = s;
        for (uint32_t i = 0; i < 4; ++i) id.swizzle[i] = static_cast<uint8_t>(i);
        AmdR600AluSrc v = raw_operand(id, c);
        v.abs = true;
        v.neg = s.negate;
        g[c] = alu(Op::Mov, reg, c, v);
      }
      const St st = step(g, 4);
      if (st != St::Ok) [[unlikely]] return st;
    }
    pre_[k] = true;
  }
  return St::Ok;
}

St Compiler::write_components(Op op, uint32_t sources, bool swap01) {
  const gcn::TgsiDst& d = in_->dst;
  const uint32_t reg = d.file == TgsiFile::Temp ? temp_gpr(d.index) : out_gpr(d.index);
  AmdR600AluInstr g[4];
  uint32_t n = 0;
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(d.mask >> c & 1)) continue;
    AmdR600AluSrc a = operand(swap01 ? 1 : 0, c);
    AmdR600AluSrc b = sources > 1 ? operand(swap01 ? 0 : 1, c) : AmdR600AluSrc{};
    AmdR600AluSrc s2 = sources > 2 ? operand(2, c) : AmdR600AluSrc{};
    g[n] = alu(op, reg, c, a, b, s2);
    g[n].clamp = d.saturate;
    ++n;
  }
  // Trans-only instructions take one component per group; step() splits them (through the step register when they alias).
  return step(g, n);
}

// The destination's components from scratch(kTmp0 + ...) channel `chan_of[c]` of register `gpr`.
St Compiler::move_to_dst(uint32_t gpr, const uint8_t* chan_of) {
  const gcn::TgsiDst& d = in_->dst;
  const uint32_t reg = d.file == TgsiFile::Temp ? temp_gpr(d.index) : out_gpr(d.index);
  AmdR600AluInstr g[4];
  uint32_t n = 0;
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(d.mask >> c & 1)) continue;
    g[n] = alu(Op::Mov, reg, c, AmdR600AluSrc::gpr(gpr, chan_of[c]));
    g[n].clamp = d.saturate;
    ++n;
  }
  return step(g, n);
}

// A scalar result: `op` of (a, b) in the trans slot into scratch tmp0.x, replicated to the destination.
St Compiler::finish_scalar(Op op, const AmdR600AluSrc& a, const AmdR600AluSrc& b) {
  const St s = single(alu(op, scratch(kTmp0), 0, a, b));
  if (s != St::Ok) [[unlikely]] return s;
  const uint8_t x[4] = {0, 0, 0, 0};
  return move_to_dst(scratch(kTmp0), x);
}

St Compiler::kill_if() {
  // Kill the pixel if any component (after the swizzle) is below zero: KILLGT(0, s.c).
  AmdR600AluInstr g[4];
  for (uint32_t c = 0; c < 4; ++c) {
    g[c] = alu(Op::Killgt, 0, c, AmdR600AluSrc::inline_constant(kSelZero), operand(0, c));
    g[c].write = false;
  }
  if (asm_.check_group(ArrayView<const AmdR600AluInstr>(g, 4)) == St::Ok) return group_direct(g, 4);
  for (const AmdR600AluInstr& k : g) {
    const St s = single(k);
    if (s != St::Ok) [[unlikely]] return s;
  }
  return St::Ok;
}

St Compiler::texture(const gcn::TgsiInst& in) {
  const uint8_t target = program_.sampler_target[in.sampler];
  const bool cube = target == gcn::TgsiShader::kTargetCube;
  const bool lod = in.op == TgsiOp::Txl, bias = in.op == TgsiOp::Txb;
  AmdR600TexInstr t;
  t.resource_id = in.sampler;
  t.sampler_id = in.sampler;
  // Vertex programs have no derivatives: TEX at level 0, TXB at level `bias` (relative to 0), TXL at its level.
  if (!fragment_) t.op = (lod || bias) ? AmdR600FetchOp::SampleL : AmdR600FetchOp::SampleLz;
  else t.op = lod ? AmdR600FetchOp::SampleL : bias ? AmdR600FetchOp::SampleLb : AmdR600FetchOp::Sample;

  // The coordinate register: the source as it is when it is a GPR without modifiers, else moved into the coordinate register.
  const gcn::TgsiSrc& s = in.src[0];
  uint32_t coord = 0;
  uint8_t sel[4] = {0, 1, 2, 3};
  const bool plain = (s.file == TgsiFile::Temp || (s.file == TgsiFile::In && input_chan_fixed_[s.index] == 0xFF)) && !s.negate &&
                     !s.absolute && !cube;
  if (plain) {
    coord = s.file == TgsiFile::Temp ? temp_gpr(s.index) : input_gpr_[s.index];
    for (uint32_t c = 0; c < 4; ++c) sel[c] = static_cast<uint8_t>(s.swizzle[c] & 3);
  } else {
    coord = scratch(kCoord);
    AmdR600AluInstr g[4];
    for (uint32_t c = 0; c < 4; ++c) g[c] = alu(Op::Mov, coord, c, operand(0, c));
    const St st = step(g, 4);
    if (st != St::Ok) [[unlikely]] return st;
  }
  if (cube) {
    // CUBE of (z, y), (z, x), (x, z), (y, z): x = t, y = s, z = 2 * major axis, w = face; then s, t = s, t / |2 ma| + 1.5.
    const uint32_t r = scratch(kTmp0);
    constexpr uint8_t kA[4] = {2, 2, 0, 1}, kB[4] = {1, 0, 2, 2};
    AmdR600AluInstr g[4];
    for (uint32_t c = 0; c < 4; ++c) g[c] = alu(Op::Cube, r, c, AmdR600AluSrc::gpr(coord, kA[c]), AmdR600AluSrc::gpr(coord, kB[c]));
    St st = group_direct(g, 4);
    if (st != St::Ok) [[unlikely]] return st;
    AmdR600AluSrc ma = AmdR600AluSrc::gpr(r, 2);
    ma.abs = true;
    st = single(alu(Op::RecipIeee, r, 2, ma));
    if (st != St::Ok) [[unlikely]] return st;
    AmdR600AluInstr m[3];
    m[0] = alu(Op::MuladdIeee, r, 0, AmdR600AluSrc::gpr(r, 0), AmdR600AluSrc::gpr(r, 2), AmdR600AluSrc::lit(kF32OneAndHalf));
    m[1] = alu(Op::MuladdIeee, r, 1, AmdR600AluSrc::gpr(r, 1), AmdR600AluSrc::gpr(r, 2), AmdR600AluSrc::lit(kF32OneAndHalf));
    uint32_t n = 2;
    if (lod || bias) m[n++] = alu(Op::Mov, r, 2, AmdR600AluSrc::gpr(coord, 3));   // the level or bias in .z (read as .w below)
    st = step(m, n);
    if (st != St::Ok) [[unlikely]] return st;
    coord = r;
    sel[0] = 1;
    sel[1] = 0;
    sel[2] = 3;
    sel[3] = 2;
  } else {
    // The components each target reads; the rest read 0 (the level or bias stays in .w).
    const uint32_t dims = target == gcn::TgsiShader::kTarget1D ? 1 : target == gcn::TgsiShader::kTarget3D ||
                                                                         target == gcn::TgsiShader::kTarget2DArray ? 3 : 2;
    for (uint32_t c = dims; c < 3; ++c) sel[c] = 4;
    if (!(lod || bias)) sel[3] = 4;
    // 11.10: the layer of an array is not normalised.
    if (target == gcn::TgsiShader::kTarget1DArray) t.coord_normalized[1] = false;
    if (target == gcn::TgsiShader::kTarget2DArray) t.coord_normalized[2] = false;
  }
  t.src_gpr = static_cast<uint8_t>(coord);
  for (uint32_t c = 0; c < 4; ++c) t.src_sel[c] = sel[c];

  const gcn::TgsiDst& d = in.dst;
  const uint32_t dst = d.file == TgsiFile::Temp ? temp_gpr(d.index) : out_gpr(d.index);
  t.dst_gpr = static_cast<uint8_t>(d.saturate ? scratch(kTmp0 + 1) : dst);
  for (uint32_t c = 0; c < 4; ++c) t.dst_sel[c] = static_cast<uint8_t>((d.mask >> c & 1) ? c : 7);
  St st = asm_.texture(t);
  if (st != St::Ok || !d.saturate) return st;
  const uint8_t id[4] = {0, 1, 2, 3};
  return move_to_dst(scratch(kTmp0 + 1), id);
}

gpu::ShaderError Compiler::check_source(const gcn::TgsiSrc& s, uint32_t line) {
  uint32_t limit = 0;
  switch (s.file) {
    case TgsiFile::Temp: limit = program_.temps; break;
    case TgsiFile::In: limit = program_.inputs; break;
    case TgsiFile::Const: limit = program_.consts; break;
    case TgsiFile::Imm: limit = static_cast<uint32_t>(program_.immediates.count()); break;
    default: return fail(gpu::ShaderError::Parse, "bad source register file", line);
  }
  if (s.index >= limit) [[unlikely]] return fail(gpu::ShaderError::Parse, "source register not declared", line);
  if (s.file == TgsiFile::In && !fragment_) {
    const TgsiSemantic sem = program_.input_semantic[s.index];
    if (sem != TgsiSemantic::Generic && sem != TgsiSemantic::None && sem != TgsiSemantic::VertexId && sem != TgsiSemantic::Instance &&
        sem != TgsiSemantic::Position && sem != TgsiSemantic::Color) [[unlikely]] {
      return fail(gpu::ShaderError::Unsupported, "vertex input semantic", line);
    }
  }
  if (s.file == TgsiFile::Const) {
    constant_rows_ = s.index + 1u > constant_rows_ ? s.index + 1u : constant_rows_;
  }
  if (s.file == TgsiFile::In && !fragment_ && input_chan_fixed_[s.index] == 0xFF) out_.metadata.attributes_used |= 1u << s.index;
  return gpu::ShaderError::None;
}

gpu::ShaderError Compiler::layout() {
  if (program_.inputs > gcn::TgsiShader::kMaxInputs || program_.outputs > gcn::TgsiShader::kMaxOutputs ||
      program_.temps > gcn::TgsiShader::kMaxTemps) [[unlikely]] {
    return fail(gpu::ShaderError::TooLarge, "too many registers", 0);
  }
  gpu::ShaderMetadata& m = out_.metadata;
  for (uint32_t i = 0; i < gpu::ShaderMetadata::kTargetWords; ++i) m.target[i] = 0;
  m.target[kR600TargetPositionGpr] = kR600TargetNone;
  m.target[kR600TargetFaceGpr] = kR600TargetNone;
  for (uint32_t w = 0; w < 8; ++w) m.target[kR600TargetSemantics + w] = 0xFFFFFFFFu;   // every parameter: no semantic
  uint32_t next = 0;
  if (fragment_) {
    // Parameters first (GPR p), then the position, then the face.
    for (uint32_t i = 0; i < program_.inputs; ++i) {
      input_chan_fixed_[i] = 0xFF;
      param_of_input_[i] = kR600TargetNone;
      const TgsiSemantic sem = program_.input_semantic[i];
      if (sem == TgsiSemantic::Position || sem == TgsiSemantic::Face) continue;
      if (sem != TgsiSemantic::Generic && sem != TgsiSemantic::Color && sem != TgsiSemantic::Fog && sem != TgsiSemantic::None)
          [[unlikely]] {
        return fail(gpu::ShaderError::Unsupported, "fragment input semantic", 0);
      }
      if (params_ >= kR600MaxParameters) [[unlikely]] return fail(gpu::ShaderError::TooLarge, "too many fragment inputs", 0);
      param_of_input_[i] = params_;
      input_gpr_[i] = params_;
      const uint8_t id = amd_r600_semantic_id(sem, program_.input_semantic_index[i]);
      uint32_t& word = m.target[kR600TargetSemantics + params_ / 4];
      word = (word & ~(0xFFu << (8 * (params_ % 4)))) | static_cast<uint32_t>(id) << (8 * (params_ % 4));
      if (program_.input_flat[i]) m.target[kR600TargetFlat] |= 1u << params_;
      ++params_;
    }
    next = params_;
    for (uint32_t i = 0; i < program_.inputs; ++i) {
      if (program_.input_semantic[i] != TgsiSemantic::Position) continue;
      if (position_gpr_ == kR600TargetNone) position_gpr_ = next++;
      input_gpr_[i] = position_gpr_;
    }
    for (uint32_t i = 0; i < program_.inputs; ++i) {
      if (program_.input_semantic[i] != TgsiSemantic::Face) continue;
      if (face_gpr_ == kR600TargetNone) face_gpr_ = next++;
      input_gpr_[i] = face_gpr_;
      input_chan_fixed_[i] = 0;
    }
    m.target[kR600TargetParameters] = params_;
    m.target[kR600TargetPositionGpr] = position_gpr_;
    m.target[kR600TargetFaceGpr] = face_gpr_;
  } else {
    // R0: vertex and instance index; IN[i] in R(i + 1).
    next = 1 + program_.inputs;
    for (uint32_t i = 0; i < program_.inputs; ++i) {
      input_gpr_[i] = 1 + i;
      input_chan_fixed_[i] = 0xFF;
      if (program_.input_semantic[i] == TgsiSemantic::VertexId) {
        input_gpr_[i] = 0;
        input_chan_fixed_[i] = 0;
      } else if (program_.input_semantic[i] == TgsiSemantic::Instance) {
        input_gpr_[i] = 0;
        input_chan_fixed_[i] = 3;
      }
    }
    m.target[kR600TargetVertexGprs] = next;
  }
  temp_base_ = next;
  out_base_ = temp_base_ + program_.temps;
  scratch_base_ = out_base_ + program_.outputs;
  if (scratch_base_ + kScratchCount > kGprCount - kClauseTempGprs) [[unlikely]] {
    return fail(gpu::ShaderError::TooLarge, "more registers than the 124 GPRs", 0);
  }
  return gpu::ShaderError::None;
}

gpu::ShaderError Compiler::prologue() {
  if (!fragment_) {
    AmdR600CfFlow call;
    call.op = AmdR600CfOp::CallFs;
    const St s = asm_.flow(call);
    if (s != St::Ok) [[unlikely]] return asm_error(s, 0);
    return gpu::ShaderError::None;
  }
  if (position_gpr_ != kR600TargetNone) {
    // nir's fragcoord-w transform as r600 uses it: the SPI gives the clip w, the program sees 1 / w.
    const St s = single(alu(Op::RecipIeee, position_gpr_, 3, AmdR600AluSrc::gpr(position_gpr_, 3)));
    if (s != St::Ok) [[unlikely]] return asm_error(s, 0);
  }
  if (face_gpr_ != kR600TargetNone) {
    // FRONT_FACE_ALL_BITS: all ones for a front face, 0 for a back face; TGSI wants +1.0 / -1.0.
    const St s = single(alu(Op::CndeInt, face_gpr_, 0, AmdR600AluSrc::gpr(face_gpr_, 0), negated(AmdR600AluSrc::inline_constant(kSelOne)),
                            AmdR600AluSrc::inline_constant(kSelOne)));
    if (s != St::Ok) [[unlikely]] return asm_error(s, 0);
  }
  return gpu::ShaderError::None;
}

gpu::ShaderError Compiler::instruction(const gcn::TgsiInst& in) {
  in_ = &in;
  pre_[0] = pre_[1] = pre_[2] = false;
  const uint32_t line = in.line;
  const TgsiOp op = in.op;
  if (in.src_count > 3) [[unlikely]] return fail(gpu::ShaderError::Parse, "too many sources", line);
  for (uint32_t k = 0; k < in.src_count; ++k) {
    const gpu::ShaderError e = check_source(in.src[k], line);
    if (e != gpu::ShaderError::None) [[unlikely]] return e;
  }
  const bool has_dst = !(op == TgsiOp::Kill || op == TgsiOp::KillIf || op == TgsiOp::If || op == TgsiOp::Uif || op == TgsiOp::Else ||
                         op == TgsiOp::EndIf || op == TgsiOp::End);
  if (has_dst) {
    const gcn::TgsiDst& d = in.dst;
    if (d.file == TgsiFile::Temp ? d.index >= program_.temps : d.file == TgsiFile::Out ? d.index >= program_.outputs : true) [[unlikely]] {
      return fail(gpu::ShaderError::Parse, "destination register not declared", line);
    }
    if (d.saturate && integer_result(op)) [[unlikely]] {
      return fail(gpu::ShaderError::Unsupported, "saturate of an integer result", line);
    }
    if (d.mask == 0) return gpu::ShaderError::None;
  }
  if ((op == TgsiOp::Kill || op == TgsiOp::KillIf) && !fragment_) [[unlikely]] {
    return fail(gpu::ShaderError::Unsupported, "KILL outside a fragment program", line);
  }

  // Sources the instruction's form cannot take as they are.
  uint32_t abs_free = 0;
  switch (op) {
    case TgsiOp::Mad: case TgsiOp::Cmp: abs_free = 0x7; break;
    case TgsiOp::Lrp: abs_free = 0x5; break;           // src0 and src2 feed MULADD
    case TgsiOp::Xpd: abs_free = 0x3; break;           // MULADD
    case TgsiOp::Ssg: abs_free = 0x1; break;           // CNDGT
    case TgsiOp::Sin: case TgsiOp::Cos: abs_free = 0x1; break;   // MULADD
    default: break;
  }
  St st = prepare_sources(integer_op(op), abs_free);
  if (st != St::Ok) [[unlikely]] return asm_error(st, line);

  const AmdR600AluSrc zero = AmdR600AluSrc::inline_constant(kSelZero);
  const AmdR600AluSrc one = AmdR600AluSrc::inline_constant(kSelOne);
  const uint32_t t0 = scratch(kTmp0);
  switch (op) {
    case TgsiOp::Mov: st = write_components(Op::Mov, 1, false); break;
    case TgsiOp::Add: st = write_components(Op::Add, 2, false); break;
    case TgsiOp::Sub: {
      AmdR600AluInstr g[4];
      uint32_t n = 0;
      const uint32_t reg = in.dst.file == TgsiFile::Temp ? temp_gpr(in.dst.index) : out_gpr(in.dst.index);
      for (uint32_t c = 0; c < 4; ++c) {
        if (!(in.dst.mask >> c & 1)) continue;
        g[n] = alu(Op::Add, reg, c, operand(0, c), negated(operand(1, c)));
        g[n++].clamp = in.dst.saturate;
      }
      st = step(g, n);
      break;
    }
    case TgsiOp::Mul: st = write_components(Op::MulIeee, 2, false); break;
    case TgsiOp::Mad: st = write_components(Op::MuladdIeee, 3, false); break;
    case TgsiOp::Div: {
      AmdR600AluInstr g[4];
      uint32_t n = 0;
      for (uint32_t c = 0; c < 4; ++c) {
        if (in.dst.mask >> c & 1) g[n++] = alu(Op::RecipIeee, t0, c, operand(1, c));
      }
      st = step(g, n);
      if (st != St::Ok) break;
      n = 0;
      const uint32_t reg = in.dst.file == TgsiFile::Temp ? temp_gpr(in.dst.index) : out_gpr(in.dst.index);
      for (uint32_t c = 0; c < 4; ++c) {
        if (!(in.dst.mask >> c & 1)) continue;
        g[n] = alu(Op::MulIeee, reg, c, operand(0, c), AmdR600AluSrc::gpr(t0, c));
        g[n++].clamp = in.dst.saturate;
      }
      st = step(g, n);
      break;
    }
    case TgsiOp::Lrp: {
      // a * b + (1 - a) * c = a * (b - c) + c.
      AmdR600AluInstr g[4];
      uint32_t n = 0;
      for (uint32_t c = 0; c < 4; ++c) {
        if (in.dst.mask >> c & 1) g[n++] = alu(Op::Add, t0, c, operand(1, c), negated(operand(2, c)));
      }
      st = step(g, n);
      if (st != St::Ok) break;
      n = 0;
      const uint32_t reg = in.dst.file == TgsiFile::Temp ? temp_gpr(in.dst.index) : out_gpr(in.dst.index);
      for (uint32_t c = 0; c < 4; ++c) {
        if (!(in.dst.mask >> c & 1)) continue;
        g[n] = alu(Op::MuladdIeee, reg, c, operand(0, c), AmdR600AluSrc::gpr(t0, c), operand(2, c));
        g[n++].clamp = in.dst.saturate;
      }
      st = step(g, n);
      break;
    }
    case TgsiOp::Max: st = write_components(Op::MaxDx10, 2, false); break;
    case TgsiOp::Min: st = write_components(Op::MinDx10, 2, false); break;
    case TgsiOp::Abs: {
      AmdR600AluInstr g[4];
      uint32_t n = 0;
      const uint32_t reg = in.dst.file == TgsiFile::Temp ? temp_gpr(in.dst.index) : out_gpr(in.dst.index);
      for (uint32_t c = 0; c < 4; ++c) {
        if (!(in.dst.mask >> c & 1)) continue;
        AmdR600AluSrc a = operand(0, c);
        a.abs = true;
        a.neg = false;
        g[n] = alu(Op::Mov, reg, c, a);
        g[n++].clamp = in.dst.saturate;
      }
      st = step(g, n);
      break;
    }
    case TgsiOp::Neg: {
      AmdR600AluInstr g[4];
      uint32_t n = 0;
      const uint32_t reg = in.dst.file == TgsiFile::Temp ? temp_gpr(in.dst.index) : out_gpr(in.dst.index);
      for (uint32_t c = 0; c < 4; ++c) {
        if (!(in.dst.mask >> c & 1)) continue;
        g[n] = alu(Op::Mov, reg, c, negated(operand(0, c)));
        g[n++].clamp = in.dst.saturate;
      }
      st = step(g, n);
      break;
    }
    case TgsiOp::Frc: st = write_components(Op::Fract, 1, false); break;
    case TgsiOp::Flr: st = write_components(Op::Floor, 1, false); break;
    case TgsiOp::Ceil: st = write_components(Op::Ceil, 1, false); break;
    case TgsiOp::Trunc: st = write_components(Op::Trunc, 1, false); break;
    case TgsiOp::Round: st = write_components(Op::Rndne, 1, false); break;
    case TgsiOp::Ssg: {
      // t = x > 0 ? 1 : x; r = -t > 0 ? -1 : t.
      AmdR600AluInstr g[4];
      uint32_t n = 0;
      for (uint32_t c = 0; c < 4; ++c) {
        if (in.dst.mask >> c & 1) g[n++] = alu(Op::Cndgt, t0, c, operand(0, c), one, operand(0, c));
      }
      st = step(g, n);
      if (st != St::Ok) break;
      n = 0;
      const uint32_t reg = in.dst.file == TgsiFile::Temp ? temp_gpr(in.dst.index) : out_gpr(in.dst.index);
      for (uint32_t c = 0; c < 4; ++c) {
        if (!(in.dst.mask >> c & 1)) continue;
        g[n] = alu(Op::Cndgt, reg, c, negated(AmdR600AluSrc::gpr(t0, c)), negated(one), AmdR600AluSrc::gpr(t0, c));
        g[n++].clamp = in.dst.saturate;
      }
      st = step(g, n);
      break;
    }
    case TgsiOp::Rcp: st = finish_scalar(Op::RecipIeee, operand(0, 0), {}); break;
    case TgsiOp::Rsq: {
      AmdR600AluSrc a = operand(0, 0);
      a.abs = true;   // TGSI RSQ: 1 / sqrt(|x|)
      a.neg = false;
      st = finish_scalar(Op::RecipsqrtIeee, a, {});
      break;
    }
    case TgsiOp::Sqrt: st = finish_scalar(Op::SqrtIeee, operand(0, 0), {}); break;
    case TgsiOp::Ex2: st = finish_scalar(Op::ExpIeee, operand(0, 0), {}); break;
    case TgsiOp::Lg2: st = finish_scalar(Op::LogIeee, operand(0, 0), {}); break;
    case TgsiOp::Pow: {
      // exp2(y * log2(x)), the product with the legacy MUL (0 * inf = 0, so pow(0, 0) = 1).
      st = single(alu(Op::LogIeee, t0, 0, operand(0, 0)));
      if (st == St::Ok) st = single(alu(Op::Mul, t0, 1, AmdR600AluSrc::gpr(t0, 0), operand(1, 0)));
      if (st == St::Ok) st = finish_scalar(Op::ExpIeee, AmdR600AluSrc::gpr(t0, 1), {});
      break;
    }
    case TgsiOp::Sin:
    case TgsiOp::Cos: {
      // Range reduction to one period: fract(x / 2pi + 0.5), then [-pi, pi) on R6xx and [-0.5, 0.5) on R7xx (status file).
      st = single(alu(Op::MuladdIeee, t0, 0, operand(0, 0), AmdR600AluSrc::lit(kF32InvTwoPi), AmdR600AluSrc::inline_constant(kSelHalf)));
      if (st == St::Ok) st = single(alu(Op::Fract, t0, 0, AmdR600AluSrc::gpr(t0, 0)));
      if (st == St::Ok) {
        st = chip_.r7xx() ? single(alu(Op::Add, t0, 0, AmdR600AluSrc::gpr(t0, 0), AmdR600AluSrc::lit(kF32MinusHalf)))
                          : single(alu(Op::MuladdIeee, t0, 0, AmdR600AluSrc::gpr(t0, 0), AmdR600AluSrc::lit(kF32TwoPi),
                                       AmdR600AluSrc::lit(kF32MinusPi)));
      }
      if (st == St::Ok) st = finish_scalar(op == TgsiOp::Sin ? Op::Sin : Op::Cos, AmdR600AluSrc::gpr(t0, 0), {});
      break;
    }
    case TgsiOp::Dp2:
    case TgsiOp::Dp3:
    case TgsiOp::Dp4: {
      const uint32_t used = op == TgsiOp::Dp2 ? 2 : op == TgsiOp::Dp3 ? 3 : 4;
      const uint32_t reg = in.dst.file == TgsiFile::Temp ? temp_gpr(in.dst.index) : out_gpr(in.dst.index);
      AmdR600AluInstr g[4];
      auto build = [&](uint32_t into, bool from_mat) {
        for (uint32_t c = 0; c < 4; ++c) {
          AmdR600AluSrc a = c < used ? (from_mat ? AmdR600AluSrc::gpr(scratch(kMat0), c) : operand(0, c)) : zero;
          AmdR600AluSrc b = c < used ? (from_mat ? AmdR600AluSrc::gpr(scratch(kMat0 + 1), c) : operand(1, c)) : zero;
          g[c] = alu(Op::Dot4Ieee, into, c, a, b);
          g[c].write = into != reg || (in.dst.mask >> c & 1);
          g[c].clamp = in.dst.saturate;
        }
      };
      build(reg, false);
      if (asm_.check_group(ArrayView<const AmdR600AluInstr>(g, 4)) == St::Ok) {
        st = group_direct(g, 4);
        break;
      }
      // The operands as plain GPRs (one channel each per slot): a reduction cannot be split.
      AmdR600AluInstr m[4];
      for (uint32_t k = 0; k < 2 && st == St::Ok; ++k) {
        for (uint32_t c = 0; c < 4; ++c) m[c] = alu(Op::Mov, scratch(kMat0 + k), c, operand(k, c));
        st = step(m, 4);
      }
      if (st != St::Ok) break;
      build(reg, true);
      st = group_direct(g, 4);
      break;
    }
    case TgsiOp::Xpd: {
      // a.yzx * b.zxy - a.zxy * b.yzx; w = 1.
      constexpr uint8_t kY[3] = {1, 2, 0}, kZ[3] = {2, 0, 1};
      AmdR600AluInstr g[4];
      uint32_t n = 0;
      auto comp = [&](uint32_t k, uint32_t c) { return operand(k, c); };
      for (uint32_t c = 0; c < 3; ++c) {
        if (in.dst.mask >> c & 1) g[n++] = alu(Op::MulIeee, t0, c, comp(0, kZ[c]), comp(1, kY[c]));
      }
      st = step(g, n);
      if (st != St::Ok) break;
      n = 0;
      const uint32_t reg = in.dst.file == TgsiFile::Temp ? temp_gpr(in.dst.index) : out_gpr(in.dst.index);
      for (uint32_t c = 0; c < 4; ++c) {
        if (!(in.dst.mask >> c & 1)) continue;
        g[n] = c < 3 ? alu(Op::MuladdIeee, reg, c, comp(0, kY[c]), comp(1, kZ[c]), negated(AmdR600AluSrc::gpr(t0, c)))
                     : alu(Op::Mov, reg, c, one);
        g[n++].clamp = in.dst.saturate;
      }
      st = step(g, n);
      break;
    }
    case TgsiOp::Cmp: {
      // src0 < 0 ? src1 : src2  =  CNDGE(src0, src2, src1).
      AmdR600AluInstr g[4];
      uint32_t n = 0;
      const uint32_t reg = in.dst.file == TgsiFile::Temp ? temp_gpr(in.dst.index) : out_gpr(in.dst.index);
      for (uint32_t c = 0; c < 4; ++c) {
        if (!(in.dst.mask >> c & 1)) continue;
        g[n] = alu(Op::Cndge, reg, c, operand(0, c), operand(2, c), operand(1, c));
        g[n++].clamp = in.dst.saturate;
      }
      st = step(g, n);
      break;
    }
    case TgsiOp::Seq: st = write_components(Op::Sete, 2, false); break;
    case TgsiOp::Sne: st = write_components(Op::Setne, 2, false); break;
    case TgsiOp::Sge: st = write_components(Op::Setge, 2, false); break;
    case TgsiOp::Sgt: st = write_components(Op::Setgt, 2, false); break;
    case TgsiOp::Slt: st = write_components(Op::Setgt, 2, true); break;
    case TgsiOp::Sle: st = write_components(Op::Setge, 2, true); break;
    case TgsiOp::Fseq: st = write_components(Op::SeteDx10, 2, false); break;
    case TgsiOp::Fsne: st = write_components(Op::SetneDx10, 2, false); break;
    case TgsiOp::Fsge: st = write_components(Op::SetgeDx10, 2, false); break;
    case TgsiOp::Fslt: st = write_components(Op::SetgtDx10, 2, true); break;
    case TgsiOp::Useq: st = write_components(Op::SeteInt, 2, false); break;
    case TgsiOp::Usne: st = write_components(Op::SetneInt, 2, false); break;
    case TgsiOp::Usge: st = write_components(Op::SetgeUint, 2, false); break;
    case TgsiOp::Uslt: st = write_components(Op::SetgtUint, 2, true); break;
    case TgsiOp::Isge: st = write_components(Op::SetgeInt, 2, false); break;
    case TgsiOp::Islt: st = write_components(Op::SetgtInt, 2, true); break;
    case TgsiOp::Uadd: st = write_components(Op::AddInt, 2, false); break;
    case TgsiOp::Umul: st = write_components(Op::MulloUint, 2, false); break;
    case TgsiOp::UmulHi: st = write_components(Op::MulhiUint, 2, false); break;
    case TgsiOp::Umad: {
      AmdR600AluInstr g[4];
      uint32_t n = 0;
      for (uint32_t c = 0; c < 4; ++c) {
        if (in.dst.mask >> c & 1) g[n++] = alu(Op::MulloUint, t0, c, operand(0, c), operand(1, c));
      }
      st = step(g, n);
      if (st != St::Ok) break;
      n = 0;
      const uint32_t reg = in.dst.file == TgsiFile::Temp ? temp_gpr(in.dst.index) : out_gpr(in.dst.index);
      for (uint32_t c = 0; c < 4; ++c) {
        if (in.dst.mask >> c & 1) g[n++] = alu(Op::AddInt, reg, c, AmdR600AluSrc::gpr(t0, c), operand(2, c));
      }
      st = step(g, n);
      break;
    }
    case TgsiOp::Ineg: {
      AmdR600AluInstr g[4];
      uint32_t n = 0;
      const uint32_t reg = in.dst.file == TgsiFile::Temp ? temp_gpr(in.dst.index) : out_gpr(in.dst.index);
      for (uint32_t c = 0; c < 4; ++c) {
        if (in.dst.mask >> c & 1) g[n++] = alu(Op::SubInt, reg, c, zero, operand(0, c));
      }
      st = step(g, n);
      break;
    }
    case TgsiOp::Imax: st = write_components(Op::MaxInt, 2, false); break;
    case TgsiOp::Imin: st = write_components(Op::MinInt, 2, false); break;
    case TgsiOp::Umax: st = write_components(Op::MaxUint, 2, false); break;
    case TgsiOp::Umin: st = write_components(Op::MinUint, 2, false); break;
    case TgsiOp::And: st = write_components(Op::AndInt, 2, false); break;
    case TgsiOp::Or: st = write_components(Op::OrInt, 2, false); break;
    case TgsiOp::Xor: st = write_components(Op::XorInt, 2, false); break;
    case TgsiOp::Not: st = write_components(Op::NotInt, 1, false); break;
    case TgsiOp::Shl:
    case TgsiOp::Ushr:
    case TgsiOp::Ishr: {
      // The count's low five bits (TGSI), masked explicitly.
      AmdR600AluInstr g[4];
      uint32_t n = 0;
      for (uint32_t c = 0; c < 4; ++c) {
        if (in.dst.mask >> c & 1) g[n++] = alu(Op::AndInt, t0, c, operand(1, c), AmdR600AluSrc::lit(31));
      }
      st = step(g, n);
      if (st != St::Ok) break;
      const Op shift = op == TgsiOp::Shl ? Op::LshlInt : op == TgsiOp::Ushr ? Op::LshrInt : Op::AshrInt;
      n = 0;
      const uint32_t reg = in.dst.file == TgsiFile::Temp ? temp_gpr(in.dst.index) : out_gpr(in.dst.index);
      for (uint32_t c = 0; c < 4; ++c) {
        if (in.dst.mask >> c & 1) g[n++] = alu(shift, reg, c, operand(0, c), AmdR600AluSrc::gpr(t0, c));
      }
      st = step(g, n);
      break;
    }
    case TgsiOp::F2i: st = write_components(Op::FltToInt, 1, false); break;
    case TgsiOp::F2u: st = write_components(Op::FltToUint, 1, false); break;
    case TgsiOp::I2f: st = write_components(Op::IntToFlt, 1, false); break;
    case TgsiOp::U2f: st = write_components(Op::UintToFlt, 1, false); break;
    case TgsiOp::Ucmp: {
      // src0 != 0 ? src1 : src2  =  CNDE_INT(src0, src2, src1).
      AmdR600AluInstr g[4];
      uint32_t n = 0;
      const uint32_t reg = in.dst.file == TgsiFile::Temp ? temp_gpr(in.dst.index) : out_gpr(in.dst.index);
      for (uint32_t c = 0; c < 4; ++c) {
        if (in.dst.mask >> c & 1) g[n++] = alu(Op::CndeInt, reg, c, operand(0, c), operand(2, c), operand(1, c));
      }
      st = step(g, n);
      break;
    }
    case TgsiOp::Tex:
    case TgsiOp::Txb:
    case TgsiOp::Txl: {
      if (in.sampler >= gcn::TgsiShader::kMaxSamplers || in.sampler >= program_.samplers) [[unlikely]] {
        return fail(gpu::ShaderError::Parse, "sampler not declared", line);
      }
      if (program_.sampler_target[in.sampler] == gcn::TgsiShader::kTargetCubeArray) [[unlikely]] {
        return fail(gpu::ShaderError::Unsupported, "cube map arrays (not on R600/R700)", line);
      }
      out_.metadata.samplers_used |= 1u << in.sampler;
      st = texture(in);
      break;
    }
    case TgsiOp::Kill: {
      AmdR600AluInstr k = alu(Op::Killgt, 0, 0, one, zero);
      k.write = false;
      st = group_direct(&k, 1);
      break;
    }
    case TgsiOp::KillIf: st = kill_if(); break;
    case TgsiOp::If:
    case TgsiOp::Uif: {
      st = asm_.begin_alu_clause(AmdR600AluClauseKind::PushBefore);
      if (st != St::Ok) break;
      AmdR600AluInstr p = alu(op == TgsiOp::If ? Op::PredSetne : Op::PredSetneInt, t0, 0, operand(0, 0), zero);
      p.write = false;
      p.update_execute_mask = true;
      p.update_pred = true;
      st = single(p);
      if (st != St::Ok) break;
      AmdR600CfFlow jump;
      jump.op = AmdR600CfOp::Jump;
      IfFrame f;
      st = asm_.flow(jump, &f.jump);
      if (st != St::Ok) break;
      if (!ifs_.push_back(f)) [[unlikely]] return fail(gpu::ShaderError::OutOfMemory, "out of memory", line);
      break;
    }
    case TgsiOp::Else: {
      if (ifs_.count() == 0 || ifs_[ifs_.count() - 1].has_else) [[unlikely]] return fail(gpu::ShaderError::Parse, "ELSE without IF", line);
      IfFrame& f = ifs_[ifs_.count() - 1];
      AmdR600CfFlow e;
      e.op = AmdR600CfOp::Else;
      e.pop_count = 1;
      st = asm_.flow(e, &f.else_index);
      if (st != St::Ok) break;
      f.has_else = true;
      st = asm_.set_target(f.jump, f.else_index);
      break;
    }
    case TgsiOp::EndIf: {
      if (ifs_.count() == 0) [[unlikely]] return fail(gpu::ShaderError::Parse, "ENDIF without IF", line);
      const IfFrame f = ifs_[ifs_.count() - 1];
      (void)ifs_.remove_at(ifs_.count() - 1);
      AmdR600CfFlow pop;
      pop.op = AmdR600CfOp::Pop;
      pop.pop_count = 1;
      uint32_t at = 0;
      st = asm_.flow(pop, &at);
      if (st != St::Ok) break;
      // Without ELSE the JUMP lands on the POP (which pops); the ELSE jumps past it, popping itself.
      st = f.has_else ? asm_.set_target(f.else_index, at + 1) : asm_.set_target(f.jump, at);
      break;
    }
    case TgsiOp::End: break;
  }
  if (st != St::Ok) [[unlikely]] return asm_error(st, line);
  return gpu::ShaderError::None;
}

gpu::ShaderError Compiler::epilogue() {
  if (ifs_.count() != 0) [[unlikely]] return fail(gpu::ShaderError::Parse, "IF without ENDIF", 0);
  gpu::ShaderMetadata& m = out_.metadata;
  St st = St::Ok;
  if (!fragment_) {
    bool position = false;
    uint32_t params = 0;
    for (uint32_t o = 0; o < program_.outputs; ++o) {
      const TgsiSemantic sem = program_.output_semantic[o];
      gpu::ShaderLink& link = m.outputs[o];
      link.semantic = sem;
      link.semantic_index = program_.output_semantic_index[o];
      link.location = gpu::ShaderLink::kNoLocation;
      if (sem == TgsiSemantic::Position && program_.output_semantic_index[o] == 0 && !position) {
        AmdR600Export e;
        e.type = AmdR600ExportType::Position;
        e.array_base = 60;
        e.gpr = static_cast<uint8_t>(out_gpr(o));
        st = asm_.export_(e);
        position = true;
      } else if (sem == TgsiSemantic::PointSize) {
        AmdR600Export e;
        e.type = AmdR600ExportType::Position;
        e.array_base = 61;
        e.gpr = static_cast<uint8_t>(out_gpr(o));
        e.swizzle[1] = e.swizzle[2] = e.swizzle[3] = 7;
        st = asm_.export_(e);
        m.target[kR600TargetMisc] |= kR600MiscPointSize;
      } else if (sem == TgsiSemantic::Generic || sem == TgsiSemantic::Color || sem == TgsiSemantic::Fog || sem == TgsiSemantic::None) {
        if (params >= kR600MaxParameters) [[unlikely]] return fail(gpu::ShaderError::TooLarge, "too many vertex outputs", 0);
        AmdR600Export e;
        e.type = AmdR600ExportType::Parameter;
        e.array_base = static_cast<uint16_t>(params);
        e.gpr = static_cast<uint8_t>(out_gpr(o));
        st = asm_.export_(e);
        const uint8_t id = amd_r600_semantic_id(sem, program_.output_semantic_index[o]);
        uint32_t& word = m.target[kR600TargetSemantics + params / 4];
        word = (word & ~(0xFFu << (8 * (params % 4)))) | static_cast<uint32_t>(id) << (8 * (params % 4));
        link.location = static_cast<uint16_t>(params);
        ++params;
      } else [[unlikely]] {
        return fail(gpu::ShaderError::Unsupported, "vertex output semantic", 0);
      }
      if (st != St::Ok) [[unlikely]] return asm_error(st, 0);
    }
    if (!position) [[unlikely]] return fail(gpu::ShaderError::Unsupported, "vertex program without POSITION", 0);
    if (params == 0) {
      // 11.10: a vertex program exports at least one parameter.
      AmdR600Export e;
      e.type = AmdR600ExportType::Parameter;
      e.gpr = 0;
      st = asm_.export_(e);
      if (st != St::Ok) [[unlikely]] return asm_error(st, 0);
      params = 1;
    }
    m.output_count = program_.outputs;
    m.target[kR600TargetParameters] = params;
    for (uint32_t i = 0; i < program_.inputs; ++i) {
      gpu::ShaderLink& link = m.inputs[i];
      link.semantic = program_.input_semantic[i];
      link.semantic_index = program_.input_semantic_index[i];
      link.location = input_chan_fixed_[i] == 0xFF ? static_cast<uint16_t>(i) : gpu::ShaderLink::kNoLocation;
    }
    m.input_count = program_.inputs;
  } else {
    uint32_t colours = 0;
    int32_t depth_out = -1;
    for (uint32_t o = 0; o < program_.outputs; ++o) {
      const TgsiSemantic sem = program_.output_semantic[o];
      gpu::ShaderLink& link = m.outputs[o];
      link.semantic = sem;
      link.semantic_index = program_.output_semantic_index[o];
      link.location = gpu::ShaderLink::kNoLocation;
      if (sem == TgsiSemantic::Color) {
        const uint32_t n = program_.output_semantic_index[o];
        if (n >= 8) [[unlikely]] return fail(gpu::ShaderError::Unsupported, "colour output past 7", 0);
        link.location = static_cast<uint16_t>(n);
      } else if (sem == TgsiSemantic::Position) {
        depth_out = static_cast<int32_t>(o);
      } else [[unlikely]] {
        return fail(gpu::ShaderError::Unsupported, "fragment output semantic", 0);
      }
    }
    // Colours in target order (COLOR[0] to every target when the program says so).
    for (uint32_t target = 0; target < 8; ++target) {
      for (uint32_t o = 0; o < program_.outputs; ++o) {
        if (program_.output_semantic[o] != TgsiSemantic::Color) continue;
        const uint32_t n = program_.output_semantic_index[o];
        const bool all = program_.color0_writes_all_cbufs && n == 0;
        const uint32_t targets = options_.color_targets == 0 ? 1 : options_.color_targets > 8 ? 8 : options_.color_targets;
        if (!(all ? target < targets : n == target)) continue;
        AmdR600Export e;
        e.type = AmdR600ExportType::Pixel;
        e.array_base = static_cast<uint16_t>(target);
        e.gpr = static_cast<uint8_t>(out_gpr(o));
        st = asm_.export_(e);
        if (st != St::Ok) [[unlikely]] return asm_error(st, 0);
        colours |= 1u << target;
        break;
      }
    }
    if (depth_out >= 0) {
      AmdR600Export e;
      e.type = AmdR600ExportType::Pixel;
      e.array_base = 61;
      e.gpr = static_cast<uint8_t>(out_gpr(static_cast<uint32_t>(depth_out)));
      e.swizzle[0] = 2;   // TGSI's depth is POSITION.z; the export takes it in .x
      e.swizzle[1] = e.swizzle[2] = e.swizzle[3] = 7;
      st = asm_.export_(e);
      if (st != St::Ok) [[unlikely]] return asm_error(st, 0);
      m.writes_depth = true;
    }
    if (colours == 0 && depth_out < 0) {
      // 11.6: a program that exports nothing exports one masked colour.
      AmdR600Export e;
      e.type = AmdR600ExportType::Pixel;
      e.gpr = 0;
      for (uint8_t& s : e.swizzle) s = 7;
      st = asm_.export_(e);
      if (st != St::Ok) [[unlikely]] return asm_error(st, 0);
    }
    m.color_outputs = colours;
    m.output_count = program_.outputs;
    for (uint32_t i = 0; i < program_.inputs; ++i) {
      gpu::ShaderLink& link = m.inputs[i];
      link.semantic = program_.input_semantic[i];
      link.semantic_index = program_.input_semantic_index[i];
      link.flat = program_.input_flat[i];
      link.location = param_of_input_[i] == kR600TargetNone ? gpu::ShaderLink::kNoLocation : static_cast<uint16_t>(param_of_input_[i]);
    }
    m.input_count = program_.inputs;
  }
  AmdR600ProgramInfo info;
  st = asm_.finish(words_, &info);
  if (st != St::Ok) [[unlikely]] return asm_error(st, 0);
  const uint64_t bytes = words_.count() * 4;
  if (options_.max_code_bytes != 0 && bytes > options_.max_code_bytes) [[unlikely]] {
    return fail(gpu::ShaderError::TooLarge, "code larger than max_code_bytes", 0);
  }
  out_.code.clear();
  if (!gpu::shader_append_words(out_.code, words_.view())) [[unlikely]] return fail(gpu::ShaderError::OutOfMemory, "out of memory", 0);
  m.code_bytes = static_cast<uint32_t>(bytes);
  m.code_alignment = kR600CodeAlignment;
  m.constant_rows = constant_rows_;
  m.discards = info.kills;
  m.target[kR600TargetResources] = info.resources;
  m.target[kR600TargetGprs] = info.num_gprs;
  m.target[kR600TargetStack] = info.stack_size;
  m.target[kR600TargetPixelExports] = info.pixel_exports;
  m.target[kR600TargetGeneration] = chip_.r7xx() ? 1u : 0u;
  if (fragment_ && info.exports_depth != m.writes_depth) [[unlikely]] return fail(gpu::ShaderError::Unsupported, "depth export", 0);
  return gpu::ShaderError::None;
}

gpu::ShaderError Compiler::run() {
  out_.metadata = gpu::ShaderMetadata{};
  out_.metadata.stage = fragment_ ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  out_.uniforms.clear();
  gpu::ShaderError e = layout();
  if (e != gpu::ShaderError::None) [[unlikely]] return e;
  e = prologue();
  if (e != gpu::ShaderError::None) [[unlikely]] return e;
  for (const gcn::TgsiInst& in : program_.instructions.view()) {
    if (in.op == TgsiOp::End) break;
    e = instruction(in);
    if (e != gpu::ShaderError::None) [[unlikely]] return e;
  }
  return epilogue();
}

}  // namespace

uint8_t amd_r600_semantic_id(gcn::TgsiSemantic semantic, uint32_t index) {
  switch (semantic) {
    case TgsiSemantic::Generic: return index < 32 ? static_cast<uint8_t>(1 + index) : kAmdR600NoSemantic;
    case TgsiSemantic::None: return 1;   // an undeclared semantic links as GENERIC[0]
    case TgsiSemantic::Color: return index < 2 ? static_cast<uint8_t>(0x40 + index) : kAmdR600NoSemantic;
    case TgsiSemantic::Fog: return 0x50;
    default: return kAmdR600NoSemantic;
  }
}

uint8_t amd_r600_parameter_semantic(const gpu::ShaderMetadata& metadata, uint32_t parameter) {
  if (parameter >= kR600MaxParameters) [[unlikely]] return kAmdR600NoSemantic;
  return static_cast<uint8_t>(metadata.target[kR600TargetSemantics + parameter / 4] >> (8 * (parameter % 4)));
}

AmdR600ProgramInfo amd_r600_program_info(const gpu::ShaderMetadata& metadata) {
  AmdR600ProgramInfo info;
  info.words = metadata.code_bytes / 4;
  info.num_gprs = metadata.target[kR600TargetGprs];
  info.stack_size = metadata.target[kR600TargetStack];
  info.resources = metadata.target[kR600TargetResources];
  info.pixel_exports = static_cast<uint8_t>(metadata.target[kR600TargetPixelExports]);
  info.exports_depth = metadata.writes_depth;
  info.kills = metadata.discards;
  return info;
}

gpu::ShaderError AmdR600ShaderBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options,
                                               gpu::ShaderBinary& out) const {
  if (!supports(source.stage)) [[unlikely]] {
    out.message = "R600/R700 programs are vertex or fragment programs";
    return gpu::ShaderError::BadArgument;
  }
  gcn::TgsiShader storage(allocator_);
  gpu::ShaderError error = gpu::ShaderError::None;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]] return error;
  Compiler compiler(chip_, allocator_, *program, options, out);
  return compiler.run();
}

}  // namespace hardware::amd_r600

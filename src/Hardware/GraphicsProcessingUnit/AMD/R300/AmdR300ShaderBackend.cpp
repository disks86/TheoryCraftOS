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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300FragmentCompiler.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r300 {

namespace {

using gcn::TgsiFile;
using gcn::TgsiOp;
using gpu::ShaderError;
using S = PvsSwizzle;

constexpr uint32_t kMaxTemporaries = 32, kMaxConstantRows = 256, kMaxInputs = 16, kMaxTexcoordSets = 8;

// Range reduction and the R300 sine polynomial (IEEE single bit patterns: the AArch64 kernel has no floating point).
constexpr uint32_t kInvTwoPi = 0x3E22F983u;     // 1 / (2 pi)
constexpr uint32_t kHalf = 0x3F000000u;         // 0.5
constexpr uint32_t kTwoPi = 0x40C90FDBu;        // 2 pi
constexpr uint32_t kMinusPi = 0xC0490FDBu;      // -pi
constexpr uint32_t kFourOverPi = 0x3FA2F983u;   // 4 / pi
constexpr uint32_t kMinusFourOverPi2 = 0xBECF817Bu;   // -4 / pi^2
constexpr uint32_t kRefine = 0x3E666666u;       // 0.225
constexpr uint32_t kThreeQuarters = 0x3F400000u;// 0.75: the cosine phase (0.5 + a quarter turn)

// A source seen through a further swizzle: component k reads `sel[k]` of the source as it already is (X-W), or a constant.
PvsSource compose(PvsSource s, S x, S y, S z, S w) {
  const S sel[4] = {x, y, z, w};
  PvsSource r = s;
  r.negate = 0;
  for (uint32_t k = 0; k < 4; ++k) {
    const uint32_t c = static_cast<uint32_t>(sel[k]);
    r.swizzle[k] = c <= 3 ? s.swizzle[c] : sel[k];
    r.negate = static_cast<uint8_t>(r.negate | (c <= 3 ? ((s.negate >> c) & 1u) << k : 0u));
  }
  return r;
}
PvsSource scalar(const PvsSource& s, S c = S::X) { return compose(s, c, c, c, c); }
PvsSource negated(PvsSource s) {
  s.negate ^= 0xF;
  return s;
}
bool same_register(const PvsSource& a, const PvsSource& b) {
  return a.type == b.type && a.index == b.index && a.relative == b.relative && a.address_select == b.address_select;
}

class VertexCompiler {
 public:
  VertexCompiler(allocators::IAllocator& allocator, const AmdR300Chip& chip, const gcn::TgsiShader& s, gpu::ShaderBinary& out)
      : allocator_(allocator), chip_(chip), s_(s), out_(out), code_(allocator) {}

  ShaderError run(const gpu::ShaderOptions& options);

 private:
  ShaderError fail(ShaderError e, const char* message, uint32_t line = 0) {
    if (error_ == ShaderError::None) error_ = e, out_.message = message, out_.line = line;
    return e;
  }
  bool ok() const { return error_ == ShaderError::None; }

  ShaderError map_outputs();
  bool source(const gcn::TgsiSrc& s, PvsSource* out, uint32_t line);
  bool dest(const gcn::TgsiDst& d, PvsDest* out, uint32_t line);
  uint16_t scratch(uint32_t line);
  PvsDest scratch_dest(uint16_t t, uint8_t mask = 0xF) { return pvs_dest(PvsDestType::Temporary, t, mask); }
  void emit(PvsInstruction i, uint32_t line);
  // The instruction's final write. Inside an IF it goes to a scratch row first, and the destination takes it only where the
  // predicate of the innermost level is 1 (select on -p < 0).
  void emit_final(PvsInstruction i, const PvsDest& d, bool saturate, uint32_t line) {
    i.saturate = saturate;
    if (depth_ == 0) {
      i.dest = d;
      emit(i, line);
      return;
    }
    const uint16_t s = scratch(line);
    i.dest = scratch_dest(s, d.write_mask);
    emit(i, line);
    emit(pvs_select_less_zero(d, negated(scalar(pvs_temp(predicate(depth_)))), pvs_temp(s), pvs_temp(d.index)), line);
  }
  uint16_t predicate(uint32_t level) const { return static_cast<uint16_t>(pred_base_ + 2 * (level - 1)); }
  void branch(const gcn::TgsiInst& in);
  ShaderError plan_branches();
  PvsInstruction vec(PvsVectorOp op, const PvsSource& a, const PvsSource& b) {
    const PvsSource srcs[2] = {a, b};
    return pvs_vector(op, pvs_dest(PvsDestType::Temporary, 0), ArrayView<const PvsSource>(srcs, 2));
  }
  PvsInstruction vec1(PvsVectorOp op, const PvsSource& a) {
    return pvs_vector(op, pvs_dest(PvsDestType::Temporary, 0), ArrayView<const PvsSource>(&a, 1));
  }
  uint16_t internal_row(uint32_t line);
  void translate(const gcn::TgsiInst& in);
  void sine(const gcn::TgsiInst& in, const PvsSource& x, const PvsDest& d, bool cosine);

  allocators::IAllocator& allocator_;
  const AmdR300Chip& chip_;
  const gcn::TgsiShader& s_;
  gpu::ShaderBinary& out_;
  List<PvsInstruction> code_;
  ShaderError error_ = ShaderError::None;
  uint16_t out_map_[gcn::TgsiShader::kMaxOutputs] = {};
  uint32_t output_vectors_ = 0, color_slots_ = 0, texcoord_sets_ = 0;
  bool point_size_ = false;
  uint32_t scratch_base_ = 0, scratch_next_ = 0, highest_temp_ = 0;
  uint32_t imm_base_ = 0, internal_base_ = 0;
  bool internal_used_ = false;
  uint32_t attributes_used_ = 0;
  // IF / ELSE / ENDIF: the PVS has no conditional branch, so both sides run and their writes are selected by a predicate (1 where the
  // level runs, 0 elsewhere; q is the level's condition). Outputs are built in shadow rows then (an output cannot be read back for the
  // select) and moved out at the end.
  bool has_branches_ = false;
  uint32_t depth_ = 0, max_depth_ = 0, shadow_base_ = 0, pred_base_ = 0;
  uint8_t shadow_written_[gcn::TgsiShader::kMaxOutputs] = {};
};

ShaderError VertexCompiler::plan_branches() {
  uint32_t depth = 0;
  for (const gcn::TgsiInst& in : s_.instructions) {
    if (in.op == TgsiOp::End) break;
    if (in.op == TgsiOp::If || in.op == TgsiOp::Uif) {
      ++depth;
      max_depth_ = depth > max_depth_ ? depth : max_depth_;
    } else if (in.op == TgsiOp::Else && depth == 0) [[unlikely]] {
      return fail(ShaderError::Parse, "ELSE without IF", in.line);
    } else if (in.op == TgsiOp::EndIf) {
      if (depth == 0) [[unlikely]] return fail(ShaderError::Parse, "ENDIF without IF", in.line);
      --depth;
    }
  }
  if (depth != 0) [[unlikely]] return fail(ShaderError::Parse, "IF without ENDIF");
  has_branches_ = max_depth_ != 0;
  return ShaderError::None;
}

void VertexCompiler::branch(const gcn::TgsiInst& in) {
  const uint32_t line = in.line;
  if (in.op == TgsiOp::EndIf) {
    --depth_;
    return;
  }
  if (in.op == TgsiOp::If) {
    PvsSource c;
    if (!source(in.src[0], &c, line)) return;
    ++depth_;
    const uint16_t p = predicate(depth_), q = static_cast<uint16_t>(p + 1);
    const PvsSource x = scalar(c);
    PvsInstruction i = vec(PvsVectorOp::Sne, x, scalar(c, S::Zero));   // q = (c.x != 0)
    i.dest = scratch_dest(q);
    emit(i, line);
    if (depth_ == 1) {
      emit(pvs_move(scratch_dest(p), pvs_temp(q)), line);
    } else {
      i = vec(PvsVectorOp::Mul, pvs_temp(predicate(depth_ - 1)), pvs_temp(q));
      i.dest = scratch_dest(p);
      emit(i, line);
    }
    return;
  }
  // ELSE: p = outer x (1 - q).
  const uint16_t p = predicate(depth_), q = static_cast<uint16_t>(p + 1);
  const PvsSource one = scalar(pvs_temp(q), S::One);
  if (depth_ == 1) {
    PvsInstruction i = vec(PvsVectorOp::Add, one, negated(pvs_temp(q)));
    i.dest = scratch_dest(p);
    emit(i, line);
  } else {
    const PvsSource outer = pvs_temp(predicate(depth_ - 1));
    emit(pvs_mad(scratch_dest(p), outer, negated(pvs_temp(q)), outer), line);
  }
}

ShaderError VertexCompiler::map_outputs() {
  int32_t position = -1;
  uint32_t colors = 0;
  bool fog = false;
  for (uint32_t i = 0; i < s_.outputs; ++i) {
    const gcn::TgsiSemantic sem = s_.output_semantic[i];
    const uint32_t index = s_.output_semantic_index[i];
    switch (sem) {
      case gcn::TgsiSemantic::Position:
        if (position >= 0) [[unlikely]] return fail(ShaderError::Unsupported, "a second POSITION output");
        position = static_cast<int32_t>(i);
        break;
      case gcn::TgsiSemantic::PointSize: point_size_ = true; break;
      case gcn::TgsiSemantic::Color:
        if (index > 1) [[unlikely]] return fail(ShaderError::Unsupported, "COLOR outputs above 1 (two colours are interpolated)");
        colors = index + 1 > colors ? index + 1 : colors;
        break;
      case gcn::TgsiSemantic::Generic: break;
      case gcn::TgsiSemantic::Fog: fog = true; break;
      default: return fail(ShaderError::Unsupported, "an output semantic the vertex engine has no slot for");
    }
  }
  if (position < 0) [[unlikely]] return fail(ShaderError::Unsupported, "no POSITION output");
  // Position, point size, colour slots, then the texture-coordinate sets: generic varyings by index, then fog (11.8).
  uint32_t next = 0;
  out_map_[position] = static_cast<uint16_t>(next++);
  for (uint32_t i = 0; i < s_.outputs; ++i)
    if (s_.output_semantic[i] == gcn::TgsiSemantic::PointSize) out_map_[i] = static_cast<uint16_t>(next);
  next += point_size_ ? 1u : 0u;
  for (uint32_t i = 0; i < s_.outputs; ++i)
    if (s_.output_semantic[i] == gcn::TgsiSemantic::Color) out_map_[i] = static_cast<uint16_t>(next + s_.output_semantic_index[i]);
  next += colors;
  color_slots_ = colors;
  for (uint32_t index = 0; index < 256; ++index) {
    bool found = false;
    for (uint32_t i = 0; i < s_.outputs; ++i) {
      if (s_.output_semantic[i] != gcn::TgsiSemantic::Generic || s_.output_semantic_index[i] != index) continue;
      out_map_[i] = static_cast<uint16_t>(next);
      found = true;
    }
    if (found) ++next, ++texcoord_sets_;
  }
  if (fog) {
    for (uint32_t i = 0; i < s_.outputs; ++i)
      if (s_.output_semantic[i] == gcn::TgsiSemantic::Fog) out_map_[i] = static_cast<uint16_t>(next);
    ++next, ++texcoord_sets_;
  }
  if (texcoord_sets_ > kMaxTexcoordSets) [[unlikely]] return fail(ShaderError::TooLarge, "more than 8 texture-coordinate sets");
  output_vectors_ = next;
  return ShaderError::None;
}

bool VertexCompiler::source(const gcn::TgsiSrc& s, PvsSource* out, uint32_t line) {
  PvsSource r;
  switch (s.file) {
    case TgsiFile::Temp:
      if (s.index >= s_.temps) [[unlikely]] return fail(ShaderError::Parse, "TEMP index not declared", line), false;
      r = pvs_temp(s.index);
      highest_temp_ = s.index > highest_temp_ ? s.index : highest_temp_;
      break;
    case TgsiFile::In:
      if (s.index >= kMaxInputs || s.index >= s_.inputs) [[unlikely]] return fail(ShaderError::Parse, "IN index not declared", line), false;
      r = pvs_input(s.index);
      attributes_used_ |= 1u << s.index;
      break;
    case TgsiFile::Const:
      if (s.index >= s_.consts) [[unlikely]] return fail(ShaderError::Parse, "CONST index not declared", line), false;
      r = pvs_constant(s.index);
      break;
    case TgsiFile::Imm:
      if (s.index >= s_.immediates.count()) [[unlikely]] return fail(ShaderError::Parse, "IMM index not declared", line), false;
      r = pvs_constant(static_cast<uint16_t>(imm_base_ + s.index));
      break;
    default: return fail(ShaderError::Unsupported, "a vertex program cannot read its outputs", line), false;
  }
  for (uint32_t k = 0; k < 4; ++k) r.swizzle[k] = static_cast<S>(s.swizzle[k] & 3);
  r.negate = s.negate ? 0xF : 0;
  r.absolute = s.absolute;
  *out = r;
  return true;
}

bool VertexCompiler::dest(const gcn::TgsiDst& d, PvsDest* out, uint32_t line) {
  if (d.file == TgsiFile::Temp) {
    if (d.index >= s_.temps) [[unlikely]] return fail(ShaderError::Parse, "TEMP index not declared", line), false;
    highest_temp_ = d.index > highest_temp_ ? d.index : highest_temp_;
    *out = pvs_dest(PvsDestType::Temporary, d.index, d.mask & 0xF);
    return true;
  }
  if (d.file == TgsiFile::Out && d.index < s_.outputs) {
    if (has_branches_) {
      shadow_written_[d.index] = static_cast<uint8_t>(shadow_written_[d.index] | (d.mask & 0xF));
      *out = pvs_dest(PvsDestType::Temporary, static_cast<uint16_t>(shadow_base_ + d.index), d.mask & 0xF);
      return true;
    }
    *out = pvs_dest(PvsDestType::Output, out_map_[d.index], d.mask & 0xF);
    return true;
  }
  return fail(ShaderError::Parse, "a destination that is neither TEMP nor OUT", line), false;
}

uint16_t VertexCompiler::scratch(uint32_t line) {
  const uint32_t t = scratch_base_ + scratch_next_++;
  if (t >= kMaxTemporaries) [[unlikely]] {
    fail(ShaderError::TooLarge, "more than 32 temporaries", line);
    return 0;
  }
  highest_temp_ = t > highest_temp_ ? t : highest_temp_;
  return static_cast<uint16_t>(t);
}

uint16_t VertexCompiler::internal_row(uint32_t) {
  internal_used_ = true;
  return static_cast<uint16_t>(internal_base_);
}

// Emits an instruction, first moving a second input or constant register into a temporary (one of each per instruction, 11.8).
void VertexCompiler::emit(PvsInstruction i, uint32_t line) {
  if (!ok()) return;
  const PvsSource* input = nullptr;
  const PvsSource* constant = nullptr;
  for (uint32_t k = 0; k < i.src_count; ++k) {
    PvsSource& s = i.src[k];
    const PvsSource** port = s.type == PvsSourceType::Input ? &input : s.type == PvsSourceType::Constant ? &constant : nullptr;
    if (!port) continue;
    if (!*port || same_register(**port, s)) {
      *port = *port ? *port : &s;
      continue;
    }
    const uint16_t t = scratch(line);
    PvsSource whole = s;
    whole.negate = 0, whole.absolute = false;
    for (uint32_t c = 0; c < 4; ++c) whole.swizzle[c] = static_cast<S>(c);
    if (!code_.push_back(pvs_move(scratch_dest(t), whole))) [[unlikely]] {
      fail(ShaderError::OutOfMemory, "out of memory", line);
      return;
    }
    s.type = PvsSourceType::Temporary, s.index = t, s.relative = false, s.address_select = 0;
  }
  // The single-clock MAD cannot read three different temporaries: rebuild it so that pvs_mad picks the macro form.
  if (i.kind == PvsKind::Vector && i.opcode == static_cast<uint8_t>(PvsVectorOp::Mad)) {
    const PvsInstruction m = pvs_mad(i.dest, i.src[0], i.src[1], i.src[2]);
    i.kind = m.kind, i.opcode = m.opcode;
  }
  if (!code_.push_back(i)) [[unlikely]] fail(ShaderError::OutOfMemory, "out of memory", line);
}

void VertexCompiler::sine(const gcn::TgsiInst& in, const PvsSource& x, const PvsDest& d, bool cosine) {
  const uint32_t line = in.line;
  const PvsSource k0 = pvs_constant(internal_row(line));
  const PvsSource k1 = pvs_constant(static_cast<uint16_t>(internal_base_ + 1));
  const uint16_t t = scratch(line);
  const PvsSource tx = scalar(pvs_temp(t));
  // t = fract(x / 2pi + phase) x 2pi - pi: in [-pi, pi).
  const bool hardware_sine = !(chip_.group() == Group::R300 || chip_.group() == Group::Rs400);
  const PvsSource phase = cosine && !hardware_sine ? scalar(k1, S::W) : scalar(k0, S::Y);
  PvsInstruction i = pvs_mad(scratch_dest(t), scalar(x), scalar(k0, S::X), phase);
  emit(i, line);
  i = vec1(PvsVectorOp::Frc, tx);
  i.dest = scratch_dest(t);
  emit(i, line);
  emit(pvs_mad(scratch_dest(t), tx, scalar(k0, S::Z), scalar(k0, S::W)), line);
  if (hardware_sine) {
    // The R400 and R500 vertex engines: the sine / cosine opcodes on the reduced argument.
    PvsInstruction m = pvs_math(cosine ? PvsMathOp::Cos : PvsMathOp::Sin, d, tx);
    emit_final(m, d, in.dst.saturate, line);
    return;
  }
  // R300 group: y = B x + C x |x|, then y = P (y |y| - y) + y (the cosine came in through the quarter-turn phase).
  const uint16_t u = scratch(line), v = scratch(line);
  PvsSource abs_t = tx;
  abs_t.absolute = true;
  i = vec(PvsVectorOp::Mul, tx, abs_t);
  i.dest = scratch_dest(u);
  emit(i, line);
  i = vec(PvsVectorOp::Mul, tx, scalar(k1, S::X));
  i.dest = scratch_dest(v);
  emit(i, line);
  emit(pvs_mad(scratch_dest(v), scalar(pvs_temp(u)), scalar(k1, S::Y), scalar(pvs_temp(v))), line);
  PvsSource y = scalar(pvs_temp(v)), abs_y = y;
  abs_y.absolute = true;
  emit(pvs_mad(scratch_dest(u), y, abs_y, negated(y)), line);
  emit_final(pvs_mad(d, scalar(pvs_temp(u)), scalar(k1, S::Z), y), d, in.dst.saturate, line);
}

void VertexCompiler::translate(const gcn::TgsiInst& in) {
  const uint32_t line = in.line;
  scratch_next_ = 0;
  switch (in.op) {
    case TgsiOp::End: return;
    case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl: case TgsiOp::Kill: case TgsiOp::KillIf:
      fail(ShaderError::Unsupported, "texture sampling or KILL in a vertex program (the PVS has no texture unit)", line);
      return;
    case TgsiOp::If: case TgsiOp::Else: case TgsiOp::EndIf:
      branch(in);
      return;
    default: break;
  }
  const bool float_op = static_cast<uint32_t>(in.op) <= static_cast<uint32_t>(TgsiOp::Sle);
  if (!float_op) {
    fail(ShaderError::Unsupported, "integer and mask operations (the R300-R500 vertex engine computes in float only)", line);
    return;
  }
  PvsSource a, b, c;
  if (in.src_count > 0 && !source(in.src[0], &a, line)) return;
  if (in.src_count > 1 && !source(in.src[1], &b, line)) return;
  if (in.src_count > 2 && !source(in.src[2], &c, line)) return;
  PvsDest d;
  if (!dest(in.dst, &d, line)) return;
  if (d.write_mask == 0) return;
  const bool sat = in.dst.saturate;
  const PvsSource zero = scalar(a, S::Zero);

  switch (in.op) {
    case TgsiOp::Mov: emit_final(pvs_move(d, a), d, sat, line); return;
    case TgsiOp::Abs: a.absolute = true, a.negate = 0; emit_final(pvs_move(d, a), d, sat, line); return;
    case TgsiOp::Neg: emit_final(pvs_move(d, negated(a)), d, sat, line); return;
    case TgsiOp::Add: emit_final(vec(PvsVectorOp::Add, a, b), d, sat, line); return;
    case TgsiOp::Sub: emit_final(vec(PvsVectorOp::Add, a, negated(b)), d, sat, line); return;
    case TgsiOp::Mul: emit_final(vec(PvsVectorOp::Mul, a, b), d, sat, line); return;
    case TgsiOp::Mad: emit_final(pvs_mad(d, a, b, c), d, sat, line); return;
    case TgsiOp::Max: emit_final(vec(PvsVectorOp::Max, a, b), d, sat, line); return;
    case TgsiOp::Min: emit_final(vec(PvsVectorOp::Min, a, b), d, sat, line); return;
    case TgsiOp::Frc: emit_final(vec1(PvsVectorOp::Frc, a), d, sat, line); return;
    case TgsiOp::Sge: emit_final(vec(PvsVectorOp::Sge, a, b), d, sat, line); return;
    case TgsiOp::Slt: emit_final(vec(PvsVectorOp::Slt, a, b), d, sat, line); return;
    case TgsiOp::Sgt: emit_final(vec(PvsVectorOp::Sgt, a, b), d, sat, line); return;
    case TgsiOp::Sle: emit_final(vec(PvsVectorOp::Sge, b, a), d, sat, line); return;
    case TgsiOp::Seq: emit_final(vec(PvsVectorOp::Seq, a, b), d, sat, line); return;
    case TgsiOp::Sne: emit_final(vec(PvsVectorOp::Sne, a, b), d, sat, line); return;
    case TgsiOp::Dp4: emit_final(vec(PvsVectorOp::Dot4, a, b), d, sat, line); return;
    case TgsiOp::Dp3: emit_final(vec(PvsVectorOp::Dot4, compose(a, S::X, S::Y, S::Z, S::Zero), b), d, sat, line); return;
    case TgsiOp::Dp2: emit_final(vec(PvsVectorOp::Dot4, compose(a, S::X, S::Y, S::Zero, S::Zero), b), d, sat, line); return;
    case TgsiOp::Cmp: emit_final(pvs_select_less_zero(d, a, b, c), d, sat, line); return;
    case TgsiOp::Rcp: emit_final(pvs_math(PvsMathOp::RcpIeee, d, scalar(a)), d, sat, line); return;
    case TgsiOp::Rsq: {
      PvsSource x = scalar(a);
      x.absolute = true, x.negate = 0;
      emit_final(pvs_math(PvsMathOp::RsqIeee, d, x), d, sat, line);
      return;
    }
    case TgsiOp::Ex2: emit_final(pvs_math(PvsMathOp::Exp2FullDx, d, scalar(a)), d, sat, line); return;
    case TgsiOp::Lg2: emit_final(pvs_math(PvsMathOp::Log2Ieee, d, scalar(a)), d, sat, line); return;
    case TgsiOp::Pow: emit_final(pvs_power(PvsMathOp::PowFf, d, scalar(a), scalar(b)), d, sat, line); return;
    case TgsiOp::Sqrt: {
      const uint16_t t = scratch(line);
      emit(pvs_math(PvsMathOp::RsqIeee, scratch_dest(t), scalar(a)), line);
      emit_final(pvs_math(PvsMathOp::RcpIeee, d, scalar(pvs_temp(t))), d, sat, line);
      return;
    }
    case TgsiOp::Div: {
      // a / b per component: the reciprocal of each divisor component written, then one multiply.
      const uint16_t t = scratch(line);
      for (uint32_t k = 0; k < 4; ++k) {
        if (!(d.write_mask & (1u << k))) continue;
        emit(pvs_math(PvsMathOp::RcpIeee, scratch_dest(t, static_cast<uint8_t>(1u << k)), scalar(b, static_cast<S>(k))), line);
      }
      emit_final(vec(PvsVectorOp::Mul, a, pvs_temp(t)), d, sat, line);
      return;
    }
    case TgsiOp::Flr: case TgsiOp::Ceil: {
      // floor(a) = a - fract(a); ceil(a) = a + fract(-a).
      const bool ceil = in.op == TgsiOp::Ceil;
      const uint16_t t = scratch(line);
      PvsInstruction f = vec1(PvsVectorOp::Frc, ceil ? negated(a) : a);
      f.dest = scratch_dest(t);
      emit(f, line);
      emit_final(vec(PvsVectorOp::Add, a, ceil ? pvs_temp(t) : negated(pvs_temp(t))), d, sat, line);
      return;
    }
    case TgsiOp::Trunc: {
      const uint16_t f = scratch(line), g = scratch(line);
      PvsInstruction i = vec1(PvsVectorOp::Frc, a);
      i.dest = scratch_dest(f);
      emit(i, line);
      i = vec(PvsVectorOp::Add, a, negated(pvs_temp(f)));   // floor
      i.dest = scratch_dest(f);
      emit(i, line);
      i = vec1(PvsVectorOp::Frc, negated(a));
      i.dest = scratch_dest(g);
      emit(i, line);
      i = vec(PvsVectorOp::Add, a, pvs_temp(g));            // ceil
      i.dest = scratch_dest(g);
      emit(i, line);
      emit_final(pvs_select_less_zero(d, a, pvs_temp(g), pvs_temp(f)), d, sat, line);
      return;
    }
    case TgsiOp::Round: {
      // floor(a + 0.5).
      const uint16_t t = scratch(line), f = scratch(line);
      PvsInstruction i = vec(PvsVectorOp::Add, a, scalar(pvs_constant(internal_row(line)), S::Y));
      i.dest = scratch_dest(t);
      emit(i, line);
      i = vec1(PvsVectorOp::Frc, pvs_temp(t));
      i.dest = scratch_dest(f);
      emit(i, line);
      emit_final(vec(PvsVectorOp::Add, pvs_temp(t), negated(pvs_temp(f))), d, sat, line);
      return;
    }
    case TgsiOp::Ssg: {
      const uint16_t p = scratch(line), n = scratch(line);
      PvsInstruction i = vec(PvsVectorOp::Sgt, a, zero);
      i.dest = scratch_dest(p);
      emit(i, line);
      i = vec(PvsVectorOp::Slt, a, zero);
      i.dest = scratch_dest(n);
      emit(i, line);
      emit_final(vec(PvsVectorOp::Add, pvs_temp(p), negated(pvs_temp(n))), d, sat, line);
      return;
    }
    case TgsiOp::Lrp: {
      // a x (b - c) + c.
      const uint16_t t = scratch(line);
      PvsInstruction i = vec(PvsVectorOp::Add, b, negated(c));
      i.dest = scratch_dest(t);
      emit(i, line);
      emit_final(pvs_mad(d, a, pvs_temp(t), c), d, sat, line);
      return;
    }
    case TgsiOp::Xpd: {
      // xyz = a.yzx x b.zxy - a.zxy x b.yzx; w = 1.
      const uint16_t t = scratch(line);
      if (d.write_mask & 7) {
        PvsInstruction i = vec(PvsVectorOp::Mul, compose(a, S::Z, S::X, S::Y, S::Zero), compose(b, S::Y, S::Z, S::X, S::Zero));
        i.dest = scratch_dest(t);
        emit(i, line);
        PvsDest xyz = d;
        xyz.write_mask = d.write_mask & 7;
        emit_final(pvs_mad(xyz, compose(a, S::Y, S::Z, S::X, S::Zero), compose(b, S::Z, S::X, S::Y, S::Zero), negated(pvs_temp(t))),
                   xyz, sat, line);
      }
      if (d.write_mask & 8) {
        PvsDest w = d;
        w.write_mask = 8;
        emit_final(pvs_move(w, scalar(a, S::One)), w, sat, line);
      }
      return;
    }
    case TgsiOp::Sin: sine(in, a, d, false); return;
    case TgsiOp::Cos: sine(in, a, d, true); return;
    default: fail(ShaderError::Unsupported, "an operation the vertex engine cannot express", line); return;
  }
}

ShaderError VertexCompiler::run(const gpu::ShaderOptions& options) {
  if (!chip_.has_vertex_engine()) [[unlikely]] {
    return fail(ShaderError::Unsupported, "this chip has no vertex engine: vertices are transformed on the CPU (TCL bypass)");
  }
  if (s_.inputs > kMaxInputs) [[unlikely]] return fail(ShaderError::TooLarge, "more than 16 vertex inputs");
  if (s_.temps > kMaxTemporaries) [[unlikely]] return fail(ShaderError::TooLarge, "more than 32 temporaries");
  if (map_outputs() != ShaderError::None) return error_;
  if (plan_branches() != ShaderError::None) return error_;
  shadow_base_ = s_.temps;
  pred_base_ = shadow_base_ + (has_branches_ ? s_.outputs : 0u);
  scratch_base_ = pred_base_ + 2 * max_depth_;
  if (scratch_base_ > kMaxTemporaries) [[unlikely]] return fail(ShaderError::TooLarge, "more than 32 temporaries");
  imm_base_ = s_.consts;
  internal_base_ = s_.consts + static_cast<uint32_t>(s_.immediates.count());
  for (const gcn::TgsiInst& in : s_.instructions) {
    if (in.op == TgsiOp::End) break;
    translate(in);
    if (!ok()) return error_;
  }
  // With branches the outputs were built in their shadow rows: move them out. The shadow and predicate rows count as used.
  if (has_branches_ && scratch_base_ - 1 > highest_temp_) highest_temp_ = scratch_base_ - 1;
  for (uint32_t o = 0; has_branches_ && o < s_.outputs; ++o) {
    if (!shadow_written_[o]) continue;
    emit(pvs_move(pvs_dest(PvsDestType::Output, out_map_[o], shadow_written_[o]), pvs_temp(static_cast<uint16_t>(shadow_base_ + o))), 0);
    highest_temp_ = shadow_base_ + o > highest_temp_ ? shadow_base_ + o : highest_temp_;
    if (!ok()) return error_;
  }
  // Constant rows: CONST, immediates, and the two internal rows when range reduction is used.
  const uint32_t rows = internal_base_ + (internal_used_ ? 2u : 0u);
  if (rows > kMaxConstantRows) [[unlikely]] return fail(ShaderError::TooLarge, "more than 256 constant rows");

  PvsProgram program(allocator_);
  PvsProgramDesc desc;
  desc.instructions = code_.view();
  desc.inputs = s_.inputs;
  desc.outputs = output_vectors_;
  desc.temporaries = highest_temp_ + 1;
  const PvsStatus status = build_pvs_program(chip_, desc, &program);
  if (status == PvsStatus::NoMemory) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
  if (status == PvsStatus::BadProgram && code_.count() > chip_.pvs_max_instructions()) [[unlikely]] {
    return fail(ShaderError::TooLarge, "more PVS instructions than the chip holds");
  }
  if (status == PvsStatus::BadProgram) [[unlikely]] return fail(ShaderError::Unsupported, "POSITION is never written");
  if (status != PvsStatus::Ok) [[unlikely]] return fail(ShaderError::Unsupported, pvs_status_name(status));
  const uint64_t bytes = program.code.count() * 4;
  if (options.max_code_bytes && bytes > options.max_code_bytes) [[unlikely]] return fail(ShaderError::TooLarge, "code larger than allowed");
  if (!gpu::shader_append_words(out_.code, program.code.view())) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");

  // The constant image.
  for (uint32_t row = 0; row < rows; ++row) {
    for (uint32_t c = 0; c < 4; ++c) {
      gpu::ShaderUniform u;
      if (row < s_.consts) {
        u.kind = gpu::ShaderUniform::Kind::Constant, u.index = static_cast<uint16_t>(row), u.component = static_cast<uint8_t>(c);
      } else if (row < internal_base_) {
        u.kind = gpu::ShaderUniform::Kind::Literal, u.bits = tgsi_immediate_bits(s_.immediates[row - imm_base_], c);
      } else {
        static constexpr uint32_t kRows[2][4] = {{kInvTwoPi, kHalf, kTwoPi, kMinusPi},
                                                 {kFourOverPi, kMinusFourOverPi2, kRefine, kThreeQuarters}};
        u.kind = gpu::ShaderUniform::Kind::Literal, u.bits = kRows[row - internal_base_][c];
      }
      if (!out_.uniforms.push_back(u)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
    }
  }

  gpu::ShaderMetadata& m = out_.metadata;
  m.stage = gpu::ShaderBackendStage::Vertex;
  m.code_bytes = static_cast<uint32_t>(bytes);
  m.code_alignment = 16;
  m.input_count = s_.inputs;
  for (uint32_t i = 0; i < s_.inputs; ++i) {
    m.inputs[i].semantic = s_.input_semantic[i];
    m.inputs[i].semantic_index = s_.input_semantic_index[i];
    m.inputs[i].location = static_cast<uint16_t>(i);
  }
  m.output_count = s_.outputs;
  for (uint32_t i = 0; i < s_.outputs; ++i) {
    m.outputs[i].semantic = s_.output_semantic[i];
    m.outputs[i].semantic_index = s_.output_semantic_index[i];
    m.outputs[i].location = out_map_[i];
  }
  m.attributes_used = attributes_used_;
  m.constant_rows = rows;
  m.uniform_count = rows * 4;
  m.vector_registers = highest_temp_ + 1;
  uint32_t fmt0 = 1u | (point_size_ ? 1u << 16 : 0u), fmt1 = 0;
  for (uint32_t k = 0; k < color_slots_; ++k) fmt0 |= 1u << (1 + k);
  for (uint32_t k = 0; k < texcoord_sets_; ++k) fmt1 |= 4u << (3 * k);
  m.target[kTargetCodeCntl0] = program.code_cntl0;
  m.target[kTargetCodeCntl1] = program.code_cntl1;
  m.target[kTargetVapCntl] = program.vap_cntl;
  m.target[kTargetInstructions] = program.instruction_count;
  m.target[kTargetOutputVtxFmt0] = fmt0;
  m.target[kTargetOutputVtxFmt1] = fmt1;
  m.target[kTargetInputVectors] = s_.inputs;
  m.target[kTargetOutputVectors] = output_vectors_;
  m.target[kTargetTemporaries] = highest_temp_ + 1;
  m.target[kTargetColorSlots] = color_slots_;
  m.target[kTargetTexcoordSets] = texcoord_sets_;
  return ShaderError::None;
}

}  // namespace

ShaderError compile_vertex_tgsi(allocators::IAllocator& allocator, const AmdR300Chip& chip, const gcn::TgsiShader& program,
                                const gpu::ShaderOptions& options, gpu::ShaderBinary& out) {
  if (program.fragment) [[unlikely]] {
    out.message = "the program is of another stage";
    return ShaderError::BadArgument;
  }
  VertexCompiler compiler(allocator, chip, program, out);
  return compiler.run(options);
}

const char* AmdR300ShaderBackend::name() const {
  return chip_.r500_group() ? "ATI R500 PVS" : chip_.group() == Group::R400 ? "ATI R400 PVS" : "ATI R300 PVS";
}

bool AmdR300ShaderBackend::supports(gpu::ShaderBackendStage stage) const {
  // Every chip of the range has the fragment shader; the RS4xx-RS7xx IGPs have no vertex engine.
  return stage == gpu::ShaderBackendStage::Fragment || (stage == gpu::ShaderBackendStage::Vertex && chip_.has_vertex_engine());
}

ShaderError AmdR300ShaderBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options,
                                          gpu::ShaderBinary& out) const {
  if (!supports(source.stage)) [[unlikely]] {
    out.message = source.stage == gpu::ShaderBackendStage::Vertex ? "this chip has no vertex engine" : "stage not supported";
    return ShaderError::BadArgument;
  }
  gcn::TgsiShader storage(allocator_);
  ShaderError error;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]] return error;
  if (source.stage == gpu::ShaderBackendStage::Fragment) return compile_fragment_tgsi(allocator_, chip_, *program, options, out);
  return compile_vertex_tgsi(allocator_, chip_, *program, options, out);
}

}  // namespace hardware::amd_r300

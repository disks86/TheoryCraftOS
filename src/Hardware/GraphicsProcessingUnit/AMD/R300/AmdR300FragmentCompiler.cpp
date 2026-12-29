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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300FragmentCompiler.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_r300 {

namespace {

using gcn::TgsiFile;
using gcn::TgsiOp;
using gpu::ShaderError;

// Operand component selects: 0-3 = x, y, z, w of the register; then the constants 0.0, 1.0, 0.5.
constexpr uint8_t kSZero = 4, kSOne = 5, kSHalf = 6;

// Sine and cosine (IEEE single bit patterns: no floating point in the kernel). Row 0: 1 / (2 pi), 2 pi, -pi, 0.75 (the cosine phase:
// 0.5 plus a quarter turn); row 1: 4 / pi, -4 / pi^2, 0.225 (the refinement factor).
constexpr uint32_t kInternalRows[2][4] = {{0x3E22F983u, 0x40C90FDBu, 0xC0490FDBu, 0x3F400000u},
                                          {0x3FA2F983u, 0xBECF817Bu, 0x3E666666u, 0u}};

constexpr uint32_t kR300Temps = 32, kR400Temps = 64, kR500Temps = 128;
constexpr uint32_t kR300ConstantRows = 32, kR500ConstantRows = 256, kMaxNodes = 4;
constexpr uint32_t kR300MaxDepth = 8;   // predicate levels (two temporaries each)
constexpr uint32_t kR500MaxDepth = 32;  // branch depth in full flow-control mode (11.11)

struct Opd {
  enum class File : uint8_t { None, Temp, Const };
  File file = File::None;
  uint16_t index = 0;
  uint8_t swz[4] = {kSZero, kSZero, kSZero, kSZero};
  bool neg = false, abs = false;
};

Opd konst(uint8_t c, bool neg = false) {
  Opd o;
  for (uint8_t& s : o.swz) s = c;
  o.neg = neg;
  return o;
}
Opd temp(uint16_t t) {
  Opd o;
  o.file = Opd::File::Temp, o.index = t;
  for (uint8_t k = 0; k < 4; ++k) o.swz[k] = k;
  return o;
}
// The operand seen through a further swizzle: entries 0-3 pick a component of the operand as it is, 4-6 are constants.
Opd compose(Opd o, uint8_t x, uint8_t y, uint8_t z, uint8_t w) {
  const uint8_t sel[4] = {x, y, z, w};
  Opd r = o;
  for (uint32_t k = 0; k < 4; ++k) r.swz[k] = sel[k] <= 3 ? o.swz[sel[k]] : sel[k];
  return r;
}
Opd splat(const Opd& o, uint8_t c) { return compose(o, c, c, c, c); }
Opd negate(Opd o) {
  o.neg = !o.neg;
  return o;
}
bool identity(const Opd& o) { return o.swz[0] == 0 && o.swz[1] == 1 && o.swz[2] == 2 && o.swz[3] == 3; }
bool constant_component(uint8_t s) { return s >= kSZero; }
UsArgMod modifier(const Opd& o) {
  return o.abs ? (o.neg ? UsArgMod::NegativeAbsolute : UsArgMod::Absolute) : (o.neg ? UsArgMod::Negate : UsArgMod::None);
}

// RGB / alpha operations; the codes are those of both encoders (11.10 and 11.11 number them the same).
enum class ROp : uint8_t { Mad = 0, Dp3 = 1, Dp4 = 2, D2a = 3, Min = 4, Max = 5, Cnd = 7, Cmp = 8, Frc = 9, Sop = 10 };
enum class AOp : uint8_t { Mad = 0, Dp = 1, Min = 2, Max = 3, Cnd = 5, Cmp = 6, Frc = 7, Ex2 = 8, Ln2 = 9, Rcp = 10, Rsq = 11, Sin = 12, Cos = 13 };

// One ALU instruction: an RGB operation on ra (components 0-2 of each operand) and an alpha operation on aa (component 3).
struct Pair {
  ROp rop = ROp::Mad;
  AOp aop = AOp::Mad;
  Opd ra[3], aa[3];
  uint16_t dest = 0;
  uint8_t rgb_mask = 0;
  bool alpha_write = false;
  bool sat = false;
  uint8_t out_rgb = 0;
  bool out_alpha = false;
  uint8_t target = 0;
  bool depth = false;
  bool alu_result = false;   // R500: red of the RGB result compared not-equal to zero, for the IF after it
};

enum class TexKind : uint8_t { Sample, LodBias, Lod, Kill };
struct Tex {
  TexKind kind = TexKind::Sample;
  uint8_t unit = 0;
  uint16_t src = 0;
  uint8_t src_swz[4] = {0, 1, 2, 3};
  uint16_t dest = 0;
  uint8_t mask = 0xF;
};

enum class ItemKind : uint8_t { Pair, Tex, If, Else, EndIf };
struct Item {
  ItemKind kind = ItemKind::Pair;
  Pair pair;
  Tex tex;
};

// A set of temporaries (0-127).
struct TempSet {
  uint64_t w[2] = {0, 0};
  void set(uint32_t t) { w[(t >> 6) & 1] |= 1ull << (t & 63); }
  bool has(uint32_t t) const { return (w[(t >> 6) & 1] >> (t & 63)) & 1; }
};

UsComponent us_component(uint8_t s) {
  static constexpr UsComponent kMap[7] = {UsComponent::R, UsComponent::G, UsComponent::B, UsComponent::A,
                                          UsComponent::Zero, UsComponent::One, UsComponent::Half};
  return kMap[s < 7 ? s : 4];
}
R5Swizzle r5_swizzle(uint8_t s) {
  static constexpr R5Swizzle kMap[7] = {R5Swizzle::R, R5Swizzle::G, R5Swizzle::B, R5Swizzle::A,
                                        R5Swizzle::Zero, R5Swizzle::One, R5Swizzle::Half};
  return kMap[s < 7 ? s : 4];
}

class FragmentCompiler {
 public:
  FragmentCompiler(allocators::IAllocator& allocator, const AmdR300Chip& chip, const gcn::TgsiShader& s,
                   const gpu::ShaderOptions& options, gpu::ShaderBinary& out)
      : allocator_(allocator), chip_(chip), s_(s), options_(options), out_(out), items_(allocator) {}

  ShaderError run();

 private:
  ShaderError fail(ShaderError e, const char* message, uint32_t line = 0) {
    if (error_ == ShaderError::None) error_ = e, out_.message = message, out_.line = line;
    return e;
  }
  bool ok() const { return error_ == ShaderError::None; }
  uint32_t line() const { return cur_ ? cur_->line : 0; }

  ShaderError layout();
  bool source(const gcn::TgsiSrc& s, Opd* out);
  bool dest(const gcn::TgsiDst& d, uint16_t* out);
  uint16_t scratch();
  void push(const Item& item);
  void push_pair(const Pair& p) {
    Item i;
    i.kind = ItemKind::Pair, i.pair = p;
    push(i);
  }
  void pair_to(Pair p, uint16_t t, uint8_t mask4) {
    p.dest = t, p.rgb_mask = mask4 & 7, p.alpha_write = (mask4 & 8) != 0;
    push_pair(p);
  }
  void final(Pair p, uint8_t mask4);
  static Pair vec(ROp r, AOp a, const Opd& x, const Opd& y, const Opd& z) {
    Pair p;
    p.rop = r, p.aop = a;
    p.ra[0] = p.aa[0] = x, p.ra[1] = p.aa[1] = y, p.ra[2] = p.aa[2] = z;
    return p;
  }
  static Pair mov(const Opd& x) { return vec(ROp::Mad, AOp::Mad, x, konst(kSOne), konst(kSZero)); }
  // Alpha only: the RGB half computes 0 and writes nothing.
  static Pair alpha(AOp a, const Opd& x, const Opd& y, const Opd& z) {
    Pair p;
    p.aop = a, p.aa[0] = x, p.aa[1] = y, p.aa[2] = z;
    return p;
  }
  // A scalar alpha operation replicated into RGB (SOP).
  static Pair scalar(AOp a, const Opd& x, const Opd& y = Opd{}, const Opd& z = Opd{}) {
    Pair p = alpha(a, x, y, z);
    p.rop = ROp::Sop;
    return p;
  }
  Opd internal(uint32_t row, uint8_t component) {
    internal_used_ = true;
    internal_rows_ = row + 1 > internal_rows_ ? row + 1 : internal_rows_;
    Opd o;
    o.file = Opd::File::Const, o.index = static_cast<uint16_t>(internal_base_ + row);
    for (uint8_t& s : o.swz) s = component;
    return o;
  }
  uint16_t predicate(uint32_t level) const { return static_cast<uint16_t>(pred_base_ + 2 * (level - 1)); }
  Opd outer_predicate(uint32_t level) const {   // -1 where the enclosing level is active, 0 elsewhere
    return level <= 1 ? konst(kSOne, true) : splat(temp(predicate(level - 1)), 0);
  }

  void translate(const gcn::TgsiInst& in);
  void arithmetic(const gcn::TgsiInst& in);
  void sine(const Opd& a, bool cosine);
  void texture(const gcn::TgsiInst& in);
  void kill(const gcn::TgsiInst& in);
  void branch(const gcn::TgsiInst& in);
  void epilogue();
  bool coordinates(const Opd& c, uint16_t* src, uint8_t swz[4]);

  ShaderError lower_us(const Pair& p, List<UsAluInstruction>& alu, uint32_t legal_base, uint32_t* legal_used);
  ShaderError emit_r300(uint32_t rows);
  ShaderError emit_r500(uint32_t rows);
  ShaderError finish(uint32_t rows, uint32_t highest);

  allocators::IAllocator& allocator_;
  const AmdR300Chip& chip_;
  const gcn::TgsiShader& s_;
  const gpu::ShaderOptions& options_;
  gpu::ShaderBinary& out_;
  List<Item> items_;
  ShaderError error_ = ShaderError::None;
  const gcn::TgsiInst* cur_ = nullptr;
  uint16_t cur_dest_ = 0;

  bool r500_ = false;
  uint32_t temp_limit_ = kR300Temps, row_limit_ = kR300ConstantRows;
  uint32_t temp_base_ = 0, out_base_ = 0, pred_base_ = 0, scratch_base_ = 0, scratch_next_ = 0, scratch_high_ = 0;
  uint32_t imm_base_ = 0, internal_base_ = 0, internal_rows_ = 0;
  bool internal_used_ = false;
  uint32_t depth_ = 0, max_depth_ = 0;
  bool out_written_[gcn::TgsiShader::kMaxOutputs] = {};
  uint32_t samplers_used_ = 0, color_outputs_ = 0;
  bool discards_ = false, writes_depth_ = false;
};

ShaderError FragmentCompiler::layout() {
  r500_ = chip_.r500_group();
  temp_limit_ = r500_ ? kR500Temps : chip_.r400_class_pixels() ? kR400Temps : kR300Temps;
  row_limit_ = r500_ ? kR500ConstantRows : kR300ConstantRows;
  for (uint32_t i = 0; i < s_.inputs; ++i) {
    if (s_.input_semantic[i] == gcn::TgsiSemantic::Face) [[unlikely]] {
      return fail(ShaderError::Unsupported, "a FACE input (the RS block interpolates no face value)");
    }
  }
  for (uint32_t i = 0; i < s_.outputs; ++i) {
    const gcn::TgsiSemantic sem = s_.output_semantic[i];
    if (sem == gcn::TgsiSemantic::Color) {
      if (s_.output_semantic_index[i] > 3) [[unlikely]] return fail(ShaderError::Unsupported, "COLOR outputs above 3 (four colour targets)");
    } else if (sem != gcn::TgsiSemantic::Position) [[unlikely]] {
      return fail(ShaderError::Unsupported, "a fragment output other than COLOR or POSITION");
    }
  }
  // IF nesting (R300/R400 predicates take two temporaries per level).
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
  if (max_depth_ > (r500_ ? kR500MaxDepth : kR300MaxDepth)) [[unlikely]] return fail(ShaderError::TooLarge, "IF nested too deep");
  temp_base_ = s_.inputs;
  out_base_ = temp_base_ + s_.temps;
  pred_base_ = out_base_ + s_.outputs;
  scratch_base_ = pred_base_ + (r500_ ? 0u : 2u * max_depth_);
  if (scratch_base_ > temp_limit_) [[unlikely]] return fail(ShaderError::TooLarge, "more temporaries than the fragment shader has");
  imm_base_ = s_.consts;
  internal_base_ = s_.consts + static_cast<uint32_t>(s_.immediates.count());
  return ShaderError::None;
}

bool FragmentCompiler::source(const gcn::TgsiSrc& s, Opd* out) {
  Opd o;
  switch (s.file) {
    case TgsiFile::Temp:
      if (s.index >= s_.temps) [[unlikely]] return fail(ShaderError::Parse, "TEMP index not declared", line()), false;
      o = temp(static_cast<uint16_t>(temp_base_ + s.index));
      break;
    case TgsiFile::In:
      if (s.index >= s_.inputs) [[unlikely]] return fail(ShaderError::Parse, "IN index not declared", line()), false;
      o = temp(s.index);
      break;
    case TgsiFile::Const:
      if (s.index >= s_.consts) [[unlikely]] return fail(ShaderError::Parse, "CONST index not declared", line()), false;
      o.file = Opd::File::Const, o.index = s.index;
      break;
    case TgsiFile::Imm:
      if (s.index >= s_.immediates.count()) [[unlikely]] return fail(ShaderError::Parse, "IMM index not declared", line()), false;
      o.file = Opd::File::Const, o.index = static_cast<uint16_t>(imm_base_ + s.index);
      break;
    default: return fail(ShaderError::Parse, "a source that cannot be read", line()), false;
  }
  for (uint32_t k = 0; k < 4; ++k) o.swz[k] = s.swizzle[k] & 3;
  o.neg = s.negate, o.abs = s.absolute;
  *out = o;
  return true;
}

bool FragmentCompiler::dest(const gcn::TgsiDst& d, uint16_t* out) {
  if (d.file == TgsiFile::Temp && d.index < s_.temps) {
    *out = static_cast<uint16_t>(temp_base_ + d.index);
    return true;
  }
  if (d.file == TgsiFile::Out && d.index < s_.outputs) {
    *out = static_cast<uint16_t>(out_base_ + d.index);
    out_written_[d.index] = true;
    return true;
  }
  return fail(ShaderError::Parse, "a destination that is not a declared TEMP or OUT", line()), false;
}

uint16_t FragmentCompiler::scratch() {
  const uint32_t t = scratch_base_ + scratch_next_++;
  scratch_high_ = scratch_next_ > scratch_high_ ? scratch_next_ : scratch_high_;
  if (t >= temp_limit_) [[unlikely]] {
    fail(ShaderError::TooLarge, "more temporaries than the fragment shader has", line());
    return 0;
  }
  return static_cast<uint16_t>(t);
}

void FragmentCompiler::push(const Item& item) {
  if (!ok()) return;
  if (!items_.push_back(item)) [[unlikely]] fail(ShaderError::OutOfMemory, "out of memory", line());
}

// Writes the components `mask4` (of those the instruction's destination names) of the current destination, with its saturate. Inside
// an R300/R400 IF the value goes to a scratch row first and the destination takes it only where the predicate is -1.
void FragmentCompiler::final(Pair p, uint8_t mask4) {
  mask4 &= cur_->dst.mask & 0xF;
  if (mask4 == 0) return;
  p.sat = cur_->dst.saturate;
  if (r500_ || depth_ == 0) {
    pair_to(p, cur_dest_, mask4);
    return;
  }
  const uint16_t s = scratch();
  pair_to(p, s, mask4);
  // CMP: C < 0 ? B : A.
  pair_to(vec(ROp::Cmp, AOp::Cmp, temp(cur_dest_), temp(s), splat(temp(predicate(depth_)), 0)), cur_dest_, mask4);
}

void FragmentCompiler::sine(const Opd& a, bool cosine) {
  const Opd x = splat(a, 0);
  const uint16_t t = scratch();
  const Opd tw = splat(temp(t), 3);
  if (r500_) {
    // The R500 opcodes take the angle in full turns: fract(x / 2 pi).
    pair_to(alpha(AOp::Mad, x, internal(0, 0), konst(kSZero)), t, 8);
    pair_to(alpha(AOp::Frc, tw, konst(kSZero), konst(kSZero)), t, 8);
    final(scalar(cosine ? AOp::Cos : AOp::Sin, tw), 0xF);
    return;
  }
  // t = fract(x / 2 pi + phase) x 2 pi - pi, in [-pi, pi); y = B t + C t |t|; result = P (y |y| - y) + y.
  pair_to(alpha(AOp::Mad, x, internal(0, 0), cosine ? internal(0, 3) : konst(kSHalf)), t, 8);
  pair_to(alpha(AOp::Frc, tw, konst(kSZero), konst(kSZero)), t, 8);
  pair_to(alpha(AOp::Mad, tw, internal(0, 1), internal(0, 2)), t, 8);
  const uint16_t u = scratch(), v = scratch();
  const Opd uw = splat(temp(u), 3), vw = splat(temp(v), 3);
  Opd abs_t = tw;
  abs_t.abs = true;
  pair_to(alpha(AOp::Mad, tw, abs_t, konst(kSZero)), u, 8);
  pair_to(alpha(AOp::Mad, tw, internal(1, 0), konst(kSZero)), v, 8);
  pair_to(alpha(AOp::Mad, uw, internal(1, 1), vw), v, 8);
  Opd abs_v = vw;
  abs_v.abs = true;
  pair_to(alpha(AOp::Mad, vw, abs_v, negate(vw)), u, 8);
  final(scalar(AOp::Mad, uw, internal(1, 2), vw), 0xF);
}

void FragmentCompiler::arithmetic(const gcn::TgsiInst& in) {
  Opd a, b, c;
  if (in.src_count > 0 && !source(in.src[0], &a)) return;
  if (in.src_count > 1 && !source(in.src[1], &b)) return;
  if (in.src_count > 2 && !source(in.src[2], &c)) return;
  if (!dest(in.dst, &cur_dest_)) return;
  if ((in.dst.mask & 0xF) == 0) return;
  const Opd zero = konst(kSZero), one = konst(kSOne);
  switch (in.op) {
    case TgsiOp::Mov: final(mov(a), 0xF); return;
    case TgsiOp::Abs: a.abs = true, a.neg = false; final(mov(a), 0xF); return;
    case TgsiOp::Neg: final(mov(negate(a)), 0xF); return;
    case TgsiOp::Add: final(vec(ROp::Mad, AOp::Mad, a, one, b), 0xF); return;
    case TgsiOp::Sub: final(vec(ROp::Mad, AOp::Mad, a, one, negate(b)), 0xF); return;
    case TgsiOp::Mul: final(vec(ROp::Mad, AOp::Mad, a, b, zero), 0xF); return;
    case TgsiOp::Mad: final(vec(ROp::Mad, AOp::Mad, a, b, c), 0xF); return;
    case TgsiOp::Max: final(vec(ROp::Max, AOp::Max, a, b, zero), 0xF); return;
    case TgsiOp::Min: final(vec(ROp::Min, AOp::Min, a, b, zero), 0xF); return;
    case TgsiOp::Frc: final(vec(ROp::Frc, AOp::Frc, a, zero, zero), 0xF); return;
    case TgsiOp::Dp4: final(vec(ROp::Dp4, AOp::Dp, a, b, zero), 0xF); return;
    case TgsiOp::Dp3: final(vec(ROp::Dp3, AOp::Dp, a, b, zero), 0xF); return;
    case TgsiOp::Dp2: {
      // D2A (A.x B.x + A.y B.y + C) into a scratch row, then replicated.
      const uint16_t t = scratch();
      pair_to(vec(ROp::D2a, AOp::Mad, a, b, zero), t, 1);
      final(mov(splat(temp(t), 0)), 0xF);
      return;
    }
    case TgsiOp::Cmp: final(vec(ROp::Cmp, AOp::Cmp, c, b, a), 0xF); return;   // a < 0 ? b : c; the hardware tests C, B on less
    case TgsiOp::Rcp: final(scalar(AOp::Rcp, splat(a, 0)), 0xF); return;
    case TgsiOp::Rsq: {
      Opd x = splat(a, 0);
      x.abs = true, x.neg = false;
      final(scalar(AOp::Rsq, x), 0xF);
      return;
    }
    case TgsiOp::Ex2: final(scalar(AOp::Ex2, splat(a, 0)), 0xF); return;
    case TgsiOp::Lg2: final(scalar(AOp::Ln2, splat(a, 0)), 0xF); return;
    case TgsiOp::Pow: {
      // 2^(b log2 a).
      const uint16_t t = scratch();
      const Opd tw = splat(temp(t), 3);
      pair_to(alpha(AOp::Ln2, splat(a, 0), zero, zero), t, 8);
      pair_to(alpha(AOp::Mad, tw, splat(b, 0), zero), t, 8);
      final(scalar(AOp::Ex2, tw), 0xF);
      return;
    }
    case TgsiOp::Sqrt: {
      const uint16_t t = scratch();
      Opd x = splat(a, 0);
      x.abs = true, x.neg = false;
      pair_to(alpha(AOp::Rsq, x, zero, zero), t, 8);
      final(scalar(AOp::Rcp, splat(temp(t), 3)), 0xF);
      return;
    }
    case TgsiOp::Div: {
      // The reciprocal of each divisor component written, then one multiply.
      const uint16_t t = scratch();
      for (uint8_t k = 0; k < 4; ++k)
        if (in.dst.mask & (1u << k)) pair_to(scalar(AOp::Rcp, splat(b, k)), t, static_cast<uint8_t>(1u << k));
      final(vec(ROp::Mad, AOp::Mad, a, temp(t), zero), 0xF);
      return;
    }
    case TgsiOp::Flr: case TgsiOp::Ceil: {
      // floor(a) = a - fract(a); ceil(a) = a + fract(-a).
      const bool ceil = in.op == TgsiOp::Ceil;
      const uint16_t t = scratch();
      pair_to(vec(ROp::Frc, AOp::Frc, ceil ? negate(a) : a, zero, zero), t, 0xF);
      final(vec(ROp::Mad, AOp::Mad, a, one, ceil ? temp(t) : negate(temp(t))), 0xF);
      return;
    }
    case TgsiOp::Trunc: {
      const uint16_t f = scratch(), g = scratch();
      pair_to(vec(ROp::Frc, AOp::Frc, a, zero, zero), f, 0xF);
      pair_to(vec(ROp::Mad, AOp::Mad, a, one, negate(temp(f))), f, 0xF);   // floor
      pair_to(vec(ROp::Frc, AOp::Frc, negate(a), zero, zero), g, 0xF);
      pair_to(vec(ROp::Mad, AOp::Mad, a, one, temp(g)), g, 0xF);           // ceil
      final(vec(ROp::Cmp, AOp::Cmp, temp(f), temp(g), a), 0xF);          // a < 0 ? ceil : floor
      return;
    }
    case TgsiOp::Round: {
      // floor(a + 0.5).
      const uint16_t t = scratch(), f = scratch();
      pair_to(vec(ROp::Mad, AOp::Mad, a, one, konst(kSHalf)), t, 0xF);
      pair_to(vec(ROp::Frc, AOp::Frc, temp(t), zero, zero), f, 0xF);
      final(vec(ROp::Mad, AOp::Mad, temp(t), one, negate(temp(f))), 0xF);
      return;
    }
    case TgsiOp::Ssg: {
      const uint16_t t = scratch();
      pair_to(vec(ROp::Cmp, AOp::Cmp, zero, konst(kSOne, true), a), t, 0xF);   // a < 0 ? -1 : 0
      final(vec(ROp::Cmp, AOp::Cmp, temp(t), one, negate(a)), 0xF);           // a > 0 ? 1 : that
      return;
    }
    case TgsiOp::Sge: case TgsiOp::Slt: case TgsiOp::Sgt: case TgsiOp::Sle: {
      // On the difference d: SGE / SLT use a - b (d < 0 means less), SGT / SLE use b - a.
      const bool swapped = in.op == TgsiOp::Sgt || in.op == TgsiOp::Sle;
      const bool true_on_less = in.op == TgsiOp::Slt || in.op == TgsiOp::Sgt;
      const uint16_t t = scratch();
      pair_to(vec(ROp::Mad, AOp::Mad, swapped ? b : a, one, negate(swapped ? a : b)), t, 0xF);
      final(vec(ROp::Cmp, AOp::Cmp, true_on_less ? zero : one, true_on_less ? one : zero, temp(t)), 0xF);
      return;
    }
    case TgsiOp::Seq: case TgsiOp::Sne: {
      const bool equal = in.op == TgsiOp::Seq;
      const uint16_t t = scratch(), u = scratch();
      pair_to(vec(ROp::Mad, AOp::Mad, a, one, negate(b)), t, 0xF);
      // u = (a - b < 0) for SNE, (a - b >= 0) for SEQ; then the other side through -(a - b).
      pair_to(vec(ROp::Cmp, AOp::Cmp, equal ? one : zero, equal ? zero : one, temp(t)), u, 0xF);
      final(vec(ROp::Cmp, AOp::Cmp, temp(u), equal ? zero : one, negate(temp(t))), 0xF);
      return;
    }
    case TgsiOp::Lrp: {
      // a (b - c) + c.
      const uint16_t t = scratch();
      pair_to(vec(ROp::Mad, AOp::Mad, b, one, negate(c)), t, 0xF);
      final(vec(ROp::Mad, AOp::Mad, a, temp(t), c), 0xF);
      return;
    }
    case TgsiOp::Xpd: {
      // xyz = a.yzx b.zxy - a.zxy b.yzx; w = 1.
      const uint16_t t = scratch();
      pair_to(vec(ROp::Mad, AOp::Mad, compose(a, 2, 0, 1, kSZero), compose(b, 1, 2, 0, kSZero), zero), t, 7);
      final(vec(ROp::Mad, AOp::Mad, compose(a, 1, 2, 0, kSZero), compose(b, 2, 0, 1, kSZero), negate(temp(t))), 7);
      final(mov(one), 8);
      return;
    }
    case TgsiOp::Sin: sine(a, false); return;
    case TgsiOp::Cos: sine(a, true); return;
    default: fail(ShaderError::Unsupported, "an operation the fragment shader cannot express", line()); return;
  }
}

// The coordinates of a texture instruction: a temporary as it is (R300/R400: unswizzled; R500: any swizzle), or moved into one.
bool FragmentCompiler::coordinates(const Opd& c, uint16_t* src, uint8_t swz[4]) {
  if (c.file == Opd::File::Temp && !c.neg && !c.abs && (r500_ || identity(c))) {
    *src = c.index;
    for (uint32_t k = 0; k < 4; ++k) swz[k] = c.swz[k];
    return true;
  }
  const uint16_t s = scratch();
  pair_to(mov(c), s, 0xF);
  *src = s;
  for (uint8_t k = 0; k < 4; ++k) swz[k] = k;
  return ok();
}

void FragmentCompiler::texture(const gcn::TgsiInst& in) {
  if (in.sampler >= s_.samplers) [[unlikely]] {
    fail(ShaderError::Parse, "SAMP not declared", in.line);
    return;
  }
  const uint8_t target = s_.sampler_target[in.sampler];
  if (target == gcn::TgsiShader::kTarget2DArray || target == gcn::TgsiShader::kTarget1DArray ||
      target == gcn::TgsiShader::kTargetCubeArray) [[unlikely]] {
    fail(ShaderError::Unsupported, "array textures (the texture unit has 2D, 3D and cube coordinates only)", in.line);
    return;
  }
  TexKind kind = in.op == TgsiOp::Txb ? TexKind::LodBias : TexKind::Sample;
  if (in.op == TgsiOp::Txl) {
    if (!r500_) [[unlikely]] {
      fail(ShaderError::Unsupported, "TXL (the R300/R400 texture unit has no explicit-LOD operation)", in.line);
      return;
    }
    kind = TexKind::Lod;
  }
  Opd c;
  if (!source(in.src[0], &c) || !dest(in.dst, &cur_dest_)) return;
  if ((in.dst.mask & 0xF) == 0) return;
  Tex t;
  t.kind = kind, t.unit = in.sampler;
  if (!coordinates(c, &t.src, t.src_swz)) return;
  // R300/R400 texture instructions write all four components; a partial, saturated or predicated write goes through a scratch row.
  const bool direct = !in.dst.saturate && (r500_ || ((in.dst.mask & 0xF) == 0xF && depth_ == 0));
  uint16_t s = 0;
  if (direct) {
    t.dest = cur_dest_, t.mask = in.dst.mask & 0xF;
  } else {
    s = scratch();
    t.dest = s, t.mask = 0xF;
  }
  Item item;
  item.kind = ItemKind::Tex, item.tex = t;
  push(item);
  if (!direct) final(mov(temp(s)), 0xF);
  samplers_used_ |= 1u << in.sampler;
}

void FragmentCompiler::kill(const gcn::TgsiInst& in) {
  discards_ = true;
  Tex t;
  t.kind = TexKind::Kill, t.mask = 0;
  const bool predicated = !r500_ && depth_ > 0;
  if (in.op == TgsiOp::Kill) {
    if (predicated) {
      t.src = predicate(depth_);   // -1 in every component where the branch runs
    } else {
      t.src = scratch();
      pair_to(mov(konst(kSOne, true)), t.src, 0xF);
    }
  } else {
    Opd c;
    if (!source(in.src[0], &c)) return;
    if (predicated) {
      t.src = scratch();
      pair_to(vec(ROp::Cmp, AOp::Cmp, konst(kSZero), c, splat(temp(predicate(depth_)), 0)), t.src, 0xF);
    } else if (!coordinates(c, &t.src, t.src_swz)) {
      return;
    }
  }
  Item item;
  item.kind = ItemKind::Tex, item.tex = t;
  push(item);
}

void FragmentCompiler::branch(const gcn::TgsiInst& in) {
  const Opd zero = konst(kSZero), one = konst(kSOne);
  if (in.op == TgsiOp::If) {
    Opd c;
    if (!source(in.src[0], &c)) return;
    c = splat(c, 0);
    ++depth_;
    if (r500_) {
      // The condition: red of the RGB result, compared not-equal to zero, written as the ALU result; then the IF.
      Pair p = mov(c);
      p.alu_result = true;
      push_pair(p);
      Item item;
      item.kind = ItemKind::If;
      push(item);
      return;
    }
    const uint16_t p = predicate(depth_), q = static_cast<uint16_t>(p + 1);
    Opd minus_abs = c;
    minus_abs.abs = true, minus_abs.neg = true;
    pair_to(vec(ROp::Cmp, AOp::Cmp, zero, konst(kSOne, true), minus_abs), q, 0xF);   // c != 0 ? -1 : 0
    pair_to(vec(ROp::Mad, AOp::Mad, negate(outer_predicate(depth_)), splat(temp(q), 0), zero), p, 0xF);
    return;
  }
  if (in.op == TgsiOp::Else) {
    if (r500_) {
      Item item;
      item.kind = ItemKind::Else;
      push(item);
      return;
    }
    const uint16_t p = predicate(depth_), q = static_cast<uint16_t>(p + 1);
    pair_to(vec(ROp::Mad, AOp::Mad, splat(temp(q), 0), negate(one), negate(one)), q, 0xF);   // -q - 1: the other side
    pair_to(vec(ROp::Mad, AOp::Mad, negate(outer_predicate(depth_)), splat(temp(q), 0), zero), p, 0xF);
    return;
  }
  // ENDIF.
  --depth_;
  if (r500_) {
    Item item;
    item.kind = ItemKind::EndIf;
    push(item);
  }
}

void FragmentCompiler::translate(const gcn::TgsiInst& in) {
  cur_ = &in;
  scratch_next_ = 0;
  switch (in.op) {
    case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl: texture(in); return;
    case TgsiOp::Kill: case TgsiOp::KillIf: kill(in); return;
    case TgsiOp::If: case TgsiOp::Else: case TgsiOp::EndIf: branch(in); return;
    default: break;
  }
  if (static_cast<uint32_t>(in.op) > static_cast<uint32_t>(TgsiOp::Sle)) [[unlikely]] {
    fail(ShaderError::Unsupported, "integer and mask operations (the R300-R500 fragment shader computes in float only)", in.line);
    return;
  }
  arithmetic(in);
}

// The output instructions: each colour to its targets (COLOR[0] to every bound target when the program says so), the depth from z.
void FragmentCompiler::epilogue() {
  cur_ = nullptr;
  uint32_t targets = options_.color_targets == 0 ? 1u : options_.color_targets;
  targets = targets > 4 ? 4u : targets;
  for (uint32_t o = 0; o < s_.outputs; ++o) {
    if (!out_written_[o]) continue;
    const Opd value = temp(static_cast<uint16_t>(out_base_ + o));
    if (s_.output_semantic[o] == gcn::TgsiSemantic::Position) {
      Pair p = alpha(AOp::Mad, splat(value, 2), konst(kSOne), konst(kSZero));
      p.depth = true;
      push_pair(p);
      writes_depth_ = true;
      continue;
    }
    const uint32_t index = s_.output_semantic_index[o];
    const bool broadcast = index == 0 && s_.color0_writes_all_cbufs;
    for (uint32_t tg = broadcast ? 0u : index; tg < (broadcast ? targets : index + 1); ++tg) {
      Pair p = mov(value);
      p.out_rgb = 7, p.out_alpha = true, p.target = static_cast<uint8_t>(tg);
      push_pair(p);
      color_outputs_ |= 1u << tg;
    }
  }
}

// One pair as R300/R400 ALU instructions: RGB arguments without a selector are built in a legalisation row first (11.10), then the
// registers are placed in the RGB and alpha source slots and the selectors chosen.
ShaderError FragmentCompiler::lower_us(const Pair& p, List<UsAluInstruction>& alu, uint32_t legal_base, uint32_t* legal_used) {
  Pair q = p;
  for (uint32_t k = 0; k < 3; ++k) {
    Opd& o = q.ra[k];
    const UsComponent x = us_component(o.swz[0]), y = us_component(o.swz[1]), z = us_component(o.swz[2]);
    uint8_t select = 0;
    // ABG reads the alpha source of the same slot for its first component; it is built like the swizzles without a selector.
    if (us_rgb_selector(0, x, y, z, &select) && select < 29) continue;
    const uint32_t row = legal_base + k;
    if (row >= temp_limit_) [[unlikely]] return fail(ShaderError::TooLarge, "more temporaries than the fragment shader has");
    *legal_used = k + 1 > *legal_used ? k + 1 : *legal_used;
    UsSwizzleMove moves[3];
    const uint32_t count = us_swizzle_moves(x, y, z, moves);
    UsAluSource reg;
    reg.constant = o.file == Opd::File::Const;
    reg.index = static_cast<uint8_t>(o.file == Opd::File::None ? 0u : o.index);
    for (uint32_t m = 0; m < count; ++m) {
      UsAluInstruction mv = us_alu_nop();
      mv.rgb.src[0] = mv.alpha.src[0] = reg;   // the A splat reads the alpha source
      mv.rgb.arg[0].select = moves[m].select;
      mv.rgb.arg[1].select = us_rgb_sel::kOne;
      mv.rgb.arg[2].select = us_rgb_sel::kZero;
      mv.rgb.dest = static_cast<uint8_t>(row);
      mv.rgb.write_mask = moves[m].write_mask;
      if (!alu.push_back(mv)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
    }
    const uint8_t w = o.swz[3];
    o.file = Opd::File::Temp, o.index = static_cast<uint16_t>(row);
    o.swz[0] = 0, o.swz[1] = 1, o.swz[2] = 2, o.swz[3] = w;
  }

  UsAluInstruction in;
  bool rgb_used[3] = {}, alpha_used[3] = {};
  auto slot = [&](UsAluSource (&src)[3], bool (&used)[3], const Opd& o, uint32_t* out) {
    UsAluSource want;
    want.constant = o.file == Opd::File::Const;
    want.index = static_cast<uint8_t>(o.index);
    for (uint32_t k = 0; k < 3; ++k) {
      if (used[k] && src[k].constant == want.constant && src[k].index == want.index) return *out = k, true;
    }
    for (uint32_t k = 0; k < 3; ++k) {
      if (!used[k]) return used[k] = true, src[k] = want, *out = k, true;
    }
    return false;
  };
  for (uint32_t k = 0; k < 3; ++k) {
    const Opd& o = q.ra[k];
    const UsComponent x = us_component(o.swz[0]), y = us_component(o.swz[1]), z = us_component(o.swz[2]);
    uint32_t j = 0;
    bool placed = true;
    if (o.file == Opd::File::None || (constant_component(o.swz[0]) && constant_component(o.swz[1]) && constant_component(o.swz[2]))) {
      placed = us_rgb_selector(0, x, y, z, &in.rgb.arg[k].select);
    } else if (o.swz[0] == 3 && o.swz[1] == 3 && o.swz[2] == 3) {
      placed = slot(in.alpha.src, alpha_used, o, &j) && us_rgb_selector(j, x, y, z, &in.rgb.arg[k].select);
    } else {
      placed = slot(in.rgb.src, rgb_used, o, &j) && us_rgb_selector(j, x, y, z, &in.rgb.arg[k].select);
    }
    if (!placed) [[unlikely]] return fail(ShaderError::Unsupported, "an instruction reading more than three registers");
    in.rgb.arg[k].mod = modifier(o);
  }
  for (uint32_t k = 0; k < 3; ++k) {
    Opd o = q.aa[k];
    uint8_t c = o.swz[3];
    uint32_t j = 0;
    if (o.file == Opd::File::None || constant_component(c)) {
      if (!us_alpha_selector(0, us_component(c), &in.alpha.arg[k].select)) [[unlikely]] {
        return fail(ShaderError::Unsupported, "an alpha argument without a selector");
      }
      in.alpha.arg[k].mod = modifier(o);
      continue;
    }
    // R, G and B come through the RGB source slots, A through the alpha slots. When the slot list is full (three other registers,
    // or RGB arguments legalised into their rows), the component is moved first: R/G/B into the alpha of a row, A into its red.
    bool placed = c == 3 ? slot(in.alpha.src, alpha_used, o, &j) : slot(in.rgb.src, rgb_used, o, &j);
    if (!placed) {
      const uint32_t row = legal_base + 3 + k;
      if (row >= temp_limit_) [[unlikely]] return fail(ShaderError::TooLarge, "more temporaries than the fragment shader has");
      *legal_used = 4 + k > *legal_used ? 4 + k : *legal_used;
      UsAluInstruction mv = us_alu_nop();
      mv.rgb.src[0] = mv.alpha.src[0] = UsAluSource{o.file == Opd::File::Const, static_cast<uint8_t>(o.index)};
      if (c == 3) {
        mv.rgb.arg[0].select = static_cast<uint8_t>(12);   // alpha of source 0, replicated
        mv.rgb.arg[1].select = us_rgb_sel::kOne;
        mv.rgb.dest = static_cast<uint8_t>(row), mv.rgb.write_mask = 1;
      } else {
        mv.alpha.arg[0].select = c;                        // R, G or B of RGB source 0
        mv.alpha.arg[1].select = us_alpha_sel::kOne;
        mv.alpha.dest = static_cast<uint8_t>(row), mv.alpha.write = true;
      }
      if (!alu.push_back(mv)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
      o.file = Opd::File::Temp, o.index = static_cast<uint16_t>(row);
      c = c == 3 ? 0 : 3;
      placed = c == 3 ? slot(in.alpha.src, alpha_used, o, &j) : slot(in.rgb.src, rgb_used, o, &j);
    }
    if (!placed || !us_alpha_selector(j, us_component(c), &in.alpha.arg[k].select)) [[unlikely]] {
      return fail(ShaderError::Unsupported, "an instruction reading more than three registers");
    }
    in.alpha.arg[k].mod = modifier(o);
  }
  in.rgb.op = static_cast<UsRgbOp>(q.rop);
  in.alpha.op = static_cast<UsAlphaOp>(q.aop);
  in.rgb.dest = in.alpha.dest = static_cast<uint8_t>(q.dest);
  in.rgb.write_mask = q.rgb_mask;
  in.alpha.write = q.alpha_write;
  in.rgb.output_mask = q.out_rgb;
  in.alpha.output = q.out_alpha;
  in.rgb.target = in.alpha.target = q.target;
  in.alpha.depth = q.depth;
  in.rgb.clamp = in.alpha.clamp = q.sat;
  if (!alu.push_back(in)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
  return ShaderError::None;
}

ShaderError FragmentCompiler::emit_r300(uint32_t rows) {
  List<UsAluInstruction> alu(allocator_);
  List<UsTexInstruction> tex(allocator_);
  UsNode nodes[kMaxNodes];
  uint32_t node_count = 1, current = 0;
  TempSet alu_written, alu_read, tex_written;
  const uint32_t legal_base = scratch_base_ + scratch_high_;
  uint32_t legal_used = 0;
  for (const Item& item : items_) {
    if (item.kind == ItemKind::Pair) {
      const uint64_t before = alu.count();
      if (lower_us(item.pair, alu, legal_base, &legal_used) != ShaderError::None) return error_;
      for (uint64_t i = before; i < alu.count(); ++i) {
        const UsAluInstruction& a = alu[i];
        for (uint32_t k = 0; k < 3; ++k) {
          if (!a.rgb.src[k].constant) alu_read.set(a.rgb.src[k].index);
          if (!a.alpha.src[k].constant) alu_read.set(a.alpha.src[k].index);
        }
        if (a.rgb.write_mask) alu_written.set(a.rgb.dest);
        if (a.alpha.write) alu_written.set(a.alpha.dest);
      }
      nodes[current].alu_count += static_cast<uint32_t>(alu.count() - before);
      continue;
    }
    // Only texture instructions reach here (R300/R400 branches are predicated).
    const Tex& t = item.tex;
    const bool kill = t.kind == TexKind::Kill;
    UsTexInstruction u;
    u.op = kill ? UsTexOp::Kill : t.kind == TexKind::LodBias ? UsTexOp::LodBias : UsTexOp::Sample;
    u.unit = kill ? 0 : t.unit;
    u.source = static_cast<uint8_t>(t.src);
    u.dest = static_cast<uint8_t>(kill ? 0 : t.dest);
    // A texture instruction joins the current node's texture block unless it reads a result of this node, or moving it ahead of
    // the node's ALU instructions would change what they read or write.
    const bool has_alu = nodes[current].alu_count != 0;
    const bool conflict = alu_written.has(t.src) || tex_written.has(t.src) ||
                          (!kill && has_alu && (alu_read.has(t.dest) || alu_written.has(t.dest)));
    if (conflict) {
      if (node_count == kMaxNodes) [[unlikely]] {
        return fail(ShaderError::TooLarge, "more than three levels of dependent texture reads (four nodes)");
      }
      current = node_count++;
      nodes[current].tex_first = static_cast<uint32_t>(tex.count());
      nodes[current].alu_first = static_cast<uint32_t>(alu.count());
      alu_written = TempSet{}, alu_read = TempSet{}, tex_written = TempSet{};
    }
    if (!tex.push_back(u)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
    ++nodes[current].tex_count;
    if (!kill) tex_written.set(t.dest);
  }
  if (legal_base + legal_used > temp_limit_) [[unlikely]] return fail(ShaderError::TooLarge, "more temporaries than the fragment shader has");

  UsProgram program(allocator_);
  UsProgramDesc desc;
  desc.tex = tex.view();
  desc.alu = alu.view();
  desc.nodes = ArrayView<const UsNode>(nodes, node_count);
  const FragmentStatus status = build_us_program(chip_, desc, &program);
  if (status == FragmentStatus::NoMemory) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
  if (status == FragmentStatus::NeedsExtendedMode || status == FragmentStatus::BadProgram) [[unlikely]] {
    return fail(ShaderError::TooLarge, "more ALU or texture instructions or temporaries than the fragment shader has");
  }
  if (status != FragmentStatus::Ok) [[unlikely]] return fail(ShaderError::Unsupported, fragment_status_name(status));

  const uint64_t words = program.alu.count() * 5 + program.tex.count();
  if (options_.max_code_bytes && words * 4 > options_.max_code_bytes) [[unlikely]] return fail(ShaderError::TooLarge, "code larger than allowed");
  for (const UsAluWords& a : program.alu) {
    const uint32_t w[5] = {a.rgb_inst, a.rgb_addr, a.alpha_inst, a.alpha_addr, a.ext_addr};
    if (!gpu::shader_append_words(out_.code, ArrayView<const uint32_t>(w, 5))) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
  }
  if (!gpu::shader_append_words(out_.code, program.tex.view())) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");

  uint32_t* t = out_.metadata.target;
  t[kFsConfig] = program.config;
  t[kFsPixsize] = program.pixsize;
  t[kFsCodeOffset] = program.code_offset;
  t[kFsCodeExt] = program.code_ext;
  for (uint32_t r = 0; r < 4; ++r) t[kFsCodeAddr0 + r] = program.code_addr[r];
  t[kFsWFmt] = program.w_fmt;
  t[kFsDepthSrc] = program.fg_depth_src;
  t[kFsAluCount] = static_cast<uint32_t>(program.alu.count());
  t[kFsTexCount] = static_cast<uint32_t>(program.tex.count());
  t[kFsFlags] = (program.extended ? kFsFlagExtended : 0u) | (program.r400 ? kFsFlagR400 : 0u) | (program.kills ? kFsFlagKills : 0u) |
                (program.writes_depth ? kFsFlagDepth : 0u);
  t[kFsNodes] = node_count;
  return finish(rows, program.pixsize);
}

ShaderError FragmentCompiler::emit_r500(uint32_t rows) {
  List<R5Instruction> code(allocator_);
  auto place = [](R5Source (&src)[3], const Opd& o, uint8_t* out) {
    const R5Source want = o.file == Opd::File::Const ? r5_const(static_cast<uint8_t>(o.index)) : r5_temp(static_cast<uint8_t>(o.index));
    for (uint8_t k = 0; k < 3; ++k) {
      if (src[k].kind == want.kind && src[k].index == want.index) return *out = k, true;
    }
    for (uint8_t k = 0; k < 3; ++k) {
      if (src[k].kind == R5Source::Kind::Unused) return src[k] = want, *out = k, true;
    }
    return false;
  };
  for (const Item& item : items_) {
    R5Instruction in;
    switch (item.kind) {
      case ItemKind::If: in.type = R5Type::FlowControl, in.flow = R5Flow::If; break;
      case ItemKind::Else: in.type = R5Type::FlowControl, in.flow = R5Flow::Else; break;
      case ItemKind::EndIf: in.type = R5Type::FlowControl, in.flow = R5Flow::EndIf; break;
      case ItemKind::Tex: {
        const Tex& t = item.tex;
        in.type = R5Type::Texture;
        in.tex.unit = t.kind == TexKind::Kill ? 0 : t.unit;
        in.tex.op = t.kind == TexKind::Kill ? R5TexOp::Kill : t.kind == TexKind::LodBias ? R5TexOp::LodBias
                    : t.kind == TexKind::Lod ? R5TexOp::Lod : R5TexOp::Sample;
        in.tex.source = static_cast<uint8_t>(t.src);
        for (uint32_t k = 0; k < 4; ++k) in.tex.source_swizzle[k] = t.src_swz[k];
        in.tex.dest = static_cast<uint8_t>(t.kind == TexKind::Kill ? 0 : t.dest);
        in.common.rgb_write = t.mask & 7;
        in.common.alpha_write = (t.mask & 8) != 0;
        break;
      }
      case ItemKind::Pair: {
        const Pair& p = item.pair;
        in.type = p.out_rgb || p.out_alpha || p.depth ? R5Type::Output : R5Type::Alu;
        for (uint32_t k = 0; k < 3; ++k) {
          const Opd& o = p.ra[k];
          R5RgbArg& arg = in.alu.rgb_arg[k];
          const bool constant = o.file == Opd::File::None ||
                                (constant_component(o.swz[0]) && constant_component(o.swz[1]) && constant_component(o.swz[2]));
          if (!constant && !place(in.alu.rgb_src, o, &arg.source)) [[unlikely]] {
            return fail(ShaderError::Unsupported, "an instruction reading more than three registers");
          }
          for (uint32_t c = 0; c < 3; ++c) arg.swizzle[c] = r5_swizzle(o.swz[c]);
          arg.mod = modifier(o);
          const Opd& a = p.aa[k];
          R5AlphaArg& aarg = in.alu.alpha_arg[k];
          if (a.file != Opd::File::None && !constant_component(a.swz[3]) && !place(in.alu.alpha_src, a, &aarg.source)) [[unlikely]] {
            return fail(ShaderError::Unsupported, "an instruction reading more than three registers");
          }
          aarg.swizzle = r5_swizzle(a.swz[3]);
          aarg.mod = modifier(a);
        }
        in.alu.rgb_op = static_cast<R5RgbOp>(p.rop);
        in.alu.alpha_op = static_cast<R5AlphaOp>(p.aop);
        in.alu.rgb_dest = in.alu.alpha_dest = static_cast<uint8_t>(p.dest);
        in.alu.rgb_target = in.alu.alpha_target = p.target;
        in.alu.alpha_depth = p.depth;
        in.alu.write_alu_result = p.alu_result;
        in.common.rgb_write = p.rgb_mask;
        in.common.alpha_write = p.alpha_write;
        in.common.rgb_output = p.out_rgb;
        in.common.alpha_output = p.out_alpha;
        in.common.rgb_clamp = in.common.alpha_clamp = p.sat;
        in.common.alu_result_op = R5AluResultOp::NotEqual;
        break;
      }
    }
    if (!code.push_back(in)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
  }
  if (code.count() == 0) {
    // An empty program still ends in an output instruction (the builder appends it after a no-op ALU instruction).
    R5Instruction nop;
    if (!code.push_back(nop)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
  }

  R5Program program(allocator_);
  R5ProgramDesc desc;
  desc.instructions = code.view();
  const FragmentStatus status = build_r5_program(chip_, desc, &program);
  if (status == FragmentStatus::NoMemory) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
  if (status == FragmentStatus::BadProgram && code.count() >= 512) [[unlikely]] {
    return fail(ShaderError::TooLarge, "more than 512 fragment instructions");
  }
  if (status != FragmentStatus::Ok) [[unlikely]] return fail(ShaderError::Unsupported, fragment_status_name(status));

  const uint64_t bytes = program.code.count() * 4;
  if (options_.max_code_bytes && bytes > options_.max_code_bytes) [[unlikely]] return fail(ShaderError::TooLarge, "code larger than allowed");
  if (!gpu::shader_append_words(out_.code, program.code.view())) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");

  uint32_t* t = out_.metadata.target;
  t[kFsConfig] = program.config;
  t[kFsPixsize] = program.pixsize;
  t[kFsWFmt] = program.w_fmt;
  t[kFsDepthSrc] = program.fg_depth_src;
  t[kFsAluCount] = program.instruction_count;
  t[kFsFlags] = kFsFlagR500 | (program.uses_loops ? kFsFlagLoops : 0u) | (program.kills ? kFsFlagKills : 0u) |
                (program.writes_depth ? kFsFlagDepth : 0u);
  t[kFsFcCtrl] = program.fc_ctrl;
  t[kFsR5CodeAddr] = program.code_addr;
  t[kFsR5CodeRange] = program.code_range;
  t[kFsBranchDepth] = program.branch_depth;
  return finish(rows, program.pixsize);
}

ShaderError FragmentCompiler::finish(uint32_t rows, uint32_t highest) {
  for (uint32_t row = 0; row < rows; ++row) {
    for (uint32_t c = 0; c < 4; ++c) {
      gpu::ShaderUniform u;
      if (row < s_.consts) {
        u.kind = gpu::ShaderUniform::Kind::Constant, u.index = static_cast<uint16_t>(row), u.component = static_cast<uint8_t>(c);
      } else if (row < internal_base_) {
        u.kind = gpu::ShaderUniform::Kind::Literal, u.bits = tgsi_immediate_bits(s_.immediates[row - imm_base_], c);
      } else {
        u.kind = gpu::ShaderUniform::Kind::Literal, u.bits = kInternalRows[row - internal_base_][c];
      }
      if (!out_.uniforms.push_back(u)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
    }
  }
  gpu::ShaderMetadata& m = out_.metadata;
  m.stage = gpu::ShaderBackendStage::Fragment;
  m.code_bytes = static_cast<uint32_t>(out_.code.size());
  m.code_alignment = 4;
  m.input_count = s_.inputs;
  for (uint32_t i = 0; i < s_.inputs; ++i) {
    m.inputs[i].semantic = s_.input_semantic[i];
    m.inputs[i].semantic_index = s_.input_semantic_index[i];
    m.inputs[i].flat = s_.input_flat[i];
    m.inputs[i].location = static_cast<uint16_t>(i);   // the temporary the RS block writes
  }
  m.output_count = s_.outputs;
  for (uint32_t i = 0; i < s_.outputs; ++i) {
    m.outputs[i].semantic = s_.output_semantic[i];
    m.outputs[i].semantic_index = s_.output_semantic_index[i];
    const bool color = s_.output_semantic[i] == gcn::TgsiSemantic::Color;
    m.outputs[i].location = color ? s_.output_semantic_index[i] : gpu::ShaderLink::kNoLocation;
  }
  m.samplers_used = samplers_used_;
  m.color_outputs = color_outputs_;
  m.constant_rows = rows;
  m.uniform_count = rows * 4;
  m.vector_registers = highest + 1;
  m.discards = discards_;
  m.writes_depth = writes_depth_;
  return ShaderError::None;
}

ShaderError FragmentCompiler::run() {
  if (layout() != ShaderError::None) return error_;
  for (const gcn::TgsiInst& in : s_.instructions) {
    if (in.op == TgsiOp::End) break;
    translate(in);
    if (!ok()) return error_;
  }
  epilogue();
  if (!ok()) return error_;
  const uint32_t rows = internal_base_ + (internal_used_ ? (r500_ ? 1u : internal_rows_) : 0u);
  if (rows > row_limit_) [[unlikely]] return fail(ShaderError::TooLarge, r500_ ? "more than 256 constant rows" : "more than 32 constant rows");
  if (scratch_base_ + scratch_high_ > temp_limit_) [[unlikely]] return fail(ShaderError::TooLarge, "more temporaries than the fragment shader has");
  return r500_ ? emit_r500(rows) : emit_r300(rows);
}

}  // namespace

uint32_t tgsi_immediate_bits(const gcn::TgsiImmediate& imm, uint32_t component) {
  // TgsiParse keeps the components as `float`; read as bytes (four 4-byte values without padding, every target little-endian) so
  // that no floating-point register is used.
  static_assert(sizeof(gcn::TgsiImmediate) == 16, "four 32-bit values");
  const ConstByteView bytes(reinterpret_cast<const uint8_t*>(&imm), sizeof(imm));
  ByteReader reader(bytes.subview((component & 3u) * 4, 4));
  return reader.le32();
}

ShaderError compile_fragment_tgsi(allocators::IAllocator& allocator, const AmdR300Chip& chip, const gcn::TgsiShader& program,
                                  const gpu::ShaderOptions& options, gpu::ShaderBinary& out) {
  if (!program.fragment) [[unlikely]] {
    out.message = "the program is of another stage";
    return ShaderError::BadArgument;
  }
  FragmentCompiler compiler(allocator, chip, program, options, out);
  return compiler.run();
}

bool fragment_us_program(const gpu::ShaderBinary& binary, UsProgram* out) {
  const gpu::ShaderMetadata& m = binary.metadata;
  const uint32_t flags = m.target[kFsFlags];
  const uint64_t alu = m.target[kFsAluCount], tex = m.target[kFsTexCount];
  if (m.stage != gpu::ShaderBackendStage::Fragment || (flags & kFsFlagR500) || alu == 0 || alu > 512 || tex > 512 ||
      binary.code.size() != (alu * 5 + tex) * 4) [[unlikely]] {
    return false;
  }
  out->alu.clear();
  out->tex.clear();
  ByteReader reader(binary.code.view());
  for (uint64_t i = 0; i < alu; ++i) {
    UsAluWords w;
    w.rgb_inst = reader.le32(), w.rgb_addr = reader.le32(), w.alpha_inst = reader.le32(), w.alpha_addr = reader.le32();
    w.ext_addr = reader.le32();
    if (!out->alu.push_back(w)) [[unlikely]] return false;
  }
  for (uint64_t i = 0; i < tex; ++i)
    if (!out->tex.push_back(reader.le32())) [[unlikely]] return false;
  if (!reader.ok()) [[unlikely]] return false;
  out->config = m.target[kFsConfig];
  out->pixsize = m.target[kFsPixsize];
  out->code_offset = m.target[kFsCodeOffset];
  out->code_ext = m.target[kFsCodeExt];
  for (uint32_t r = 0; r < 4; ++r) out->code_addr[r] = m.target[kFsCodeAddr0 + r];
  out->w_fmt = m.target[kFsWFmt];
  out->fg_depth_src = m.target[kFsDepthSrc];
  out->extended = (flags & kFsFlagExtended) != 0;
  out->r400 = (flags & kFsFlagR400) != 0;
  out->writes_depth = (flags & kFsFlagDepth) != 0;
  out->kills = (flags & kFsFlagKills) != 0;
  out->writes_color = m.color_outputs != 0;
  return true;
}

bool fragment_r5_program(const gpu::ShaderBinary& binary, R5Program* out) {
  const gpu::ShaderMetadata& m = binary.metadata;
  const uint32_t flags = m.target[kFsFlags];
  const uint64_t count = m.target[kFsAluCount];
  if (m.stage != gpu::ShaderBackendStage::Fragment || !(flags & kFsFlagR500) || count == 0 || count > 512 ||
      binary.code.size() != count * 24) [[unlikely]] {
    return false;
  }
  out->code.clear();
  ByteReader reader(binary.code.view());
  for (uint64_t i = 0; i < count * 6; ++i)
    if (!out->code.push_back(reader.le32())) [[unlikely]] return false;
  if (!reader.ok()) [[unlikely]] return false;
  out->instruction_count = static_cast<uint32_t>(count);
  out->config = m.target[kFsConfig];
  out->pixsize = m.target[kFsPixsize];
  out->fc_ctrl = m.target[kFsFcCtrl];
  out->code_addr = m.target[kFsR5CodeAddr];
  out->code_range = m.target[kFsR5CodeRange];
  out->w_fmt = m.target[kFsWFmt];
  out->fg_depth_src = m.target[kFsDepthSrc];
  out->uses_loops = (flags & kFsFlagLoops) != 0;
  out->branch_depth = m.target[kFsBranchDepth];
  out->writes_depth = (flags & kFsFlagDepth) != 0;
  out->kills = (flags & kFsFlagKills) != 0;
  return true;
}

}  // namespace hardware::amd_r300

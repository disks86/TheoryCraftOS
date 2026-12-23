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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Compiler.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen3 {

namespace {

using gcn::TgsiDst;
using gcn::TgsiFile;
using gcn::TgsiInst;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gcn::TgsiShader;
using gcn::TgsiSrc;
using gpu::ShaderError;

constexpr uint32_t kSignBit = 0x80000000u;
constexpr uint32_t kOneBits = 0x3f800000u;

// Literals of the lowering sequences (IEEE-754 singles).
constexpr uint32_t kHalf = 0x3f000000u;          // 0.5
constexpr uint32_t kTwo = 0x40000000u;           // 2.0
constexpr uint32_t kQuarter = 0x3e800000u;       // 0.25
constexpr uint32_t kInvTwoPi = 0x3e22f983u;      // 1 / (2 pi)
constexpr uint32_t kMinusPi = 0xc0490fdbu;       // -pi
constexpr uint32_t kHalfPi = 0x3fc90fdbu;        // pi / 2
constexpr uint32_t kSinC3 = 0xbe2aaaabu;         // -1 / 3!
constexpr uint32_t kSinC5 = 0x3c088889u;         // 1 / 5!
constexpr uint32_t kSinC7 = 0xb9500d01u;         // -1 / 7!
constexpr uint32_t kSinC9 = 0x3638ef1du;         // 1 / 9!

enum class VKind : uint8_t { None, Virtual, T, Const, OC, OD, Literal };
struct VReg {
  VKind kind = VKind::None;
  uint16_t nr = 0;
};
struct VSrc {
  VReg reg;
  Channel swz[4] = {Channel::X, Channel::Y, Channel::Z, Channel::W};
  bool neg[4] = {false, false, false, false};
};

struct MInst {
  bool texture = false;
  uint8_t op = 0;   // AluOp or TexOp
  VReg dst;
  uint8_t mask = 0;
  bool saturate = false;
  uint8_t sampler = 0;
  VSrc src[3];
};

struct VInfo {
  int32_t first = -1, last = -1;
  bool first_is_write = false;
  bool coordinate = false;
  RegType type = RegType::R;
  uint8_t nr = 0;
  bool placed = false;
};

struct Branch {
  VReg condition;   // 1 where the IF condition is false, 0 where it is true
  VReg mask;        // 1 where the current side is not taken (outer branches included), 0 where it is
  VReg outer;       // the enclosing branch's mask (kind None at the top level)
  bool in_else = false;
};

constexpr uint32_t kMaxCode = kMaxAluInstructions + kMaxTexInstructions;
constexpr uint32_t kMaxVregs = 512;
constexpr uint32_t kMaxDepth = 16;
constexpr uint16_t kNoVreg = 0xFFFF;
constexpr uint16_t kNoConst = 0xFFFF;

VSrc plain(VReg r) {
  VSrc s;
  s.reg = r;
  return s;
}
VSrc neg(VSrc s) {
  for (bool& n : s.neg) n = !n;
  return s;
}
VSrc broadcast(VSrc s, uint32_t k) {
  VSrc o = s;
  for (uint32_t i = 0; i < 4; ++i) {
    o.swz[i] = s.swz[k];
    o.neg[i] = s.neg[k];
  }
  return o;
}
// Channel i of the result is channel pick[i] of `s`.
VSrc pick(VSrc s, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
  const uint32_t from[4] = {a, b, c, d};
  VSrc o = s;
  for (uint32_t i = 0; i < 4; ++i) {
    o.swz[i] = s.swz[from[i]];
    o.neg[i] = s.neg[from[i]];
  }
  return o;
}
VSrc constant_select(Channel c, bool negate) {
  VSrc s;
  s.reg.kind = VKind::Literal;
  for (uint32_t i = 0; i < 4; ++i) {
    s.swz[i] = c;
    s.neg[i] = negate;
  }
  return s;
}
VSrc zero() { return constant_select(Channel::Zero, false); }
VSrc one() { return constant_select(Channel::One, false); }

bool identity(const VSrc& s) {
  for (uint32_t i = 0; i < 4; ++i)
    if (s.swz[i] != static_cast<Channel>(i) || s.neg[i]) return false;
  return true;
}

bool integer_op(TgsiOp op) { return static_cast<uint8_t>(op) >= static_cast<uint8_t>(TgsiOp::Fseq); }

class Compiler {
 public:
  Compiler(const TgsiShader& shader, const FragmentCompileOptions& options) : shader_(shader), options_(options) {
    for (uint16_t& t : temp_) t = kNoVreg;
    for (uint16_t& u : uniform_reg_) u = kNoConst;
    for (uint8_t& t : input_t_) t = kNoTRegister;
  }

  ShaderError run(CompiledFragment* out);
  const char* message() const { return message_; }
  uint32_t line() const { return line_; }

 private:
  bool fail(ShaderError e, const char* m) {
    if (error_ == ShaderError::None) {
      error_ = e;
      message_ = m;
      line_ = current_line_;
    }
    return false;
  }
  bool ok() const { return error_ == ShaderError::None; }

  bool assign_inputs();
  bool fresh(VReg* out);
  bool push(const MInst& m);
  bool alu(AluOp op, VReg dst, uint8_t mask, bool saturate, VSrc a = {}, VSrc b = {}, VSrc c = {});
  bool tex(TexOp op, VReg dst, uint8_t sampler, VReg coordinate);
  bool literal(const uint32_t values[4], VSrc* out);
  bool uniform(uint16_t index, VReg* out);
  bool resolve(const TgsiSrc& s, VSrc* out);
  bool temp(uint16_t index, VReg* out);

  struct Dest {
    VReg reg, real;
    uint8_t mask = 0;
    bool saturate = false;
    bool merge = false;
  };
  bool begin_dest(const TgsiDst& d, Dest* out);
  bool end_dest(const Dest& d);
  bool coordinate_of(const VSrc& s, VReg* out);
  bool lower(const TgsiInst& inst);
  bool lower_texture(const TgsiInst& inst, const VSrc& coordinate);
  bool lower_sin(const Dest& d, const VSrc& x, bool cosine);
  bool lower_branch(const TgsiInst& inst, const VSrc* a);
  bool finish_outputs();
  bool allocate();
  bool assemble(CompiledFragment* out);
  Reg physical(VReg r) const;
  Src encode(const VSrc& s) const;

  const TgsiShader& shader_;
  const FragmentCompileOptions& options_;
  ShaderError error_ = ShaderError::None;
  const char* message_ = nullptr;
  uint32_t line_ = 0, current_line_ = 0;

  MInst code_[kMaxCode];
  uint32_t count_ = 0, alu_ = 0, tex_ = 0;
  VInfo vregs_[kMaxVregs];
  uint32_t vreg_count_ = 0;
  uint16_t temp_[TgsiShader::kMaxTemps];
  VReg depth_;
  Branch branches_[kMaxDepth];
  uint32_t depth_count_ = 0;

  ConstantSource pool_[kConstantRegisters][4];
  uint32_t pool_regs_ = 0;
  uint16_t uniform_reg_[TgsiShader::kMaxConsts];
  uint32_t uniform_rows_ = 0;

  uint8_t input_t_[TgsiShader::kMaxInputs];
  Channel input_map_[TgsiShader::kMaxInputs][4] = {};
  uint8_t input_mask_[TgsiShader::kMaxInputs] = {};
  uint16_t samplers_used_ = 0;
  SamplerType sampler_type_[16] = {};
  bool writes_color_ = false, writes_depth_ = false, discards_ = false;

  FragmentProgramBuilder builder_;
};

// Which T register each input the program reads arrives in (11.10 "Input mapping used by the reference").
bool Compiler::assign_inputs() {
  uint32_t read = 0;
  for (uint64_t i = 0; i < shader_.instructions.count(); ++i) {
    const TgsiInst& inst = shader_.instructions[i];
    for (uint32_t s = 0; s < inst.src_count && s < 3; ++s)
      if (inst.src[s].file == TgsiFile::In && inst.src[s].index < TgsiShader::kMaxInputs) read |= 1u << inst.src[s].index;
  }
  uint8_t next = 0;
  for (uint32_t i = 0; i < TgsiShader::kMaxInputs; ++i) {
    if ((read & (1u << i)) == 0) continue;
    current_line_ = 0;
    if (i >= shader_.inputs) [[unlikely]] return fail(ShaderError::Parse, "an input register that was not declared");
    const TgsiSemantic sem = shader_.input_semantic[i];
    const uint8_t index = shader_.input_semantic_index[i];
    Channel* map = input_map_[i];
    for (uint32_t c = 0; c < 4; ++c) map[c] = static_cast<Channel>(c);
    switch (sem) {
      case TgsiSemantic::Color:
        if (index > 1) [[unlikely]] return fail(ShaderError::Unsupported, "only COLOR[0] and COLOR[1] are interpolated (T8, T9)");
        input_t_[i] = index == 0 ? kTDiffuse : kTSpecular;
        input_mask_[i] = index == 0 ? kMaskAll : kMaskXyz;
        if (index == 1) map[3] = Channel::One;
        break;
      case TgsiSemantic::Fog:
        input_t_[i] = kTFogW;
        input_mask_[i] = kMaskW;
        map[0] = Channel::W;
        map[1] = map[2] = Channel::Zero;
        map[3] = Channel::One;
        break;
      case TgsiSemantic::None:
      case TgsiSemantic::Generic:
      case TgsiSemantic::Position:
      case TgsiSemantic::Face:
        if (next >= 8) [[unlikely]] return fail(ShaderError::TooLarge, "more than 8 interpolated coordinate sets (T0 to T7)");
        input_t_[i] = next++;
        input_mask_[i] = kMaskAll;
        if (sem == TgsiSemantic::Face) {
          input_mask_[i] = kMaskX;
          map[1] = map[2] = Channel::Zero;
          map[3] = Channel::One;
        }
        break;
      default:
        return fail(ShaderError::Unsupported, "fragment input not available on Gen3 (instance id, vertex id or point size)");
    }
  }
  return true;
}

bool Compiler::fresh(VReg* out) {
  if (vreg_count_ >= kMaxVregs) [[unlikely]] return fail(ShaderError::TooLarge, "too many values for the 16 R and 3 U temporaries");
  out->kind = VKind::Virtual;
  out->nr = static_cast<uint16_t>(vreg_count_++);
  return true;
}

bool Compiler::push(const MInst& m) {
  if (!ok()) [[unlikely]] return false;
  if (m.texture) {
    if (tex_ >= kMaxTexInstructions) [[unlikely]] return fail(ShaderError::TooLarge, "more than 32 texture instructions");
    ++tex_;
  } else {
    if (alu_ >= kMaxAluInstructions) [[unlikely]] return fail(ShaderError::TooLarge, "more than 64 arithmetic instructions");
    ++alu_;
  }
  code_[count_++] = m;   // count_ = alu_ + tex_ <= kMaxCode
  return true;
}

// An arithmetic instruction; a second (third) distinct CONST register among the sources is first copied into a temporary (11.10).
bool Compiler::alu(AluOp op, VReg dst, uint8_t mask, bool saturate, VSrc a, VSrc b, VSrc c) {
  if (!ok()) [[unlikely]] return false;
  MInst m;
  m.op = static_cast<uint8_t>(op);
  m.dst = dst;
  m.mask = mask;
  m.saturate = saturate;
  VSrc* sources[3] = {&a, &b, &c};
  const uint32_t n = alu_source_count(op);
  int32_t constant = -1;
  for (uint32_t i = 0; i < n; ++i) {
    VSrc& s = *sources[i];
    if (s.reg.kind != VKind::Const) continue;
    if (constant < 0 || constant == s.reg.nr) {
      constant = s.reg.nr;
      continue;
    }
    VReg copy;
    if (!fresh(&copy) || !alu(AluOp::Mov, copy, kMaskAll, false, s)) [[unlikely]] return false;
    s = plain(copy);
  }
  for (uint32_t i = 0; i < n; ++i) m.src[i] = *sources[i];
  return push(m);
}

bool Compiler::tex(TexOp op, VReg dst, uint8_t sampler, VReg coordinate) {
  MInst m;
  m.texture = true;
  m.op = static_cast<uint8_t>(op);
  m.dst = dst;
  m.mask = kMaskAll;
  m.sampler = sampler;
  m.src[0] = plain(coordinate);
  if (coordinate.kind == VKind::Virtual) vregs_[coordinate.nr].coordinate = true;
  return push(m);
}

// A source whose channels hold `values`: 0, 1 and -1 as channel selects, the rest in one constant register (an existing one that holds
// them, negated or not, or has room for them, else a new one).
bool Compiler::literal(const uint32_t values[4], VSrc* out) {
  VSrc s;
  uint32_t needed[4] = {};
  uint32_t n = 0;
  for (uint32_t c = 0; c < 4; ++c) {
    const uint32_t v = values[c];
    const uint32_t magnitude = v & ~kSignBit;
    if (magnitude == 0 || magnitude == kOneBits) {
      s.swz[c] = magnitude == 0 ? Channel::Zero : Channel::One;
      s.neg[c] = (v & kSignBit) != 0 && magnitude == kOneBits;
      continue;
    }
    bool seen = false;
    for (uint32_t k = 0; k < n; ++k) seen |= needed[k] == v;
    if (!seen) needed[n++] = v;
  }
  if (n == 0) {
    s.reg.kind = VKind::Literal;
    *out = s;
    return true;
  }
  // The register: the one with the fewest values missing that has room for them.
  int32_t best = -1;
  uint32_t best_missing = 5;
  for (uint32_t r = 0; r < pool_regs_; ++r) {
    uint32_t missing = 0, free = 0;
    bool literal_register = true;
    for (uint32_t c = 0; c < 4; ++c) {
      literal_register &= pool_[r][c].kind != ConstantSource::Kind::Uniform;
      free += pool_[r][c].kind == ConstantSource::Kind::Unused;
    }
    if (!literal_register) continue;
    for (uint32_t k = 0; k < n; ++k) {
      bool found = false;
      for (uint32_t c = 0; c < 4; ++c)
        found |= pool_[r][c].kind == ConstantSource::Kind::Literal && (pool_[r][c].bits == needed[k] || pool_[r][c].bits == (needed[k] ^ kSignBit));
      missing += !found;
    }
    if (missing <= free && missing < best_missing) {
      best = static_cast<int32_t>(r);
      best_missing = missing;
    }
  }
  if (best < 0) {
    if (pool_regs_ >= kConstantRegisters) [[unlikely]] return fail(ShaderError::TooLarge, "more than 32 constant registers");
    best = static_cast<int32_t>(pool_regs_++);
  }
  ConstantSource* reg = pool_[best];
  for (uint32_t k = 0; k < n; ++k) {
    bool found = false;
    for (uint32_t c = 0; c < 4; ++c)
      found |= reg[c].kind == ConstantSource::Kind::Literal && (reg[c].bits == needed[k] || reg[c].bits == (needed[k] ^ kSignBit));
    for (uint32_t c = 0; c < 4 && !found; ++c) {
      if (reg[c].kind != ConstantSource::Kind::Unused) continue;
      reg[c].kind = ConstantSource::Kind::Literal;
      reg[c].bits = needed[k];
      found = true;
    }
  }
  s.reg.kind = VKind::Const;
  s.reg.nr = static_cast<uint16_t>(best);
  for (uint32_t ch = 0; ch < 4; ++ch) {
    const uint32_t v = values[ch];
    const uint32_t magnitude = v & ~kSignBit;
    if (magnitude == 0 || magnitude == kOneBits) continue;
    for (uint32_t c = 0; c < 4; ++c) {
      if (reg[c].kind != ConstantSource::Kind::Literal) continue;
      if (reg[c].bits == v) {
        s.swz[ch] = static_cast<Channel>(c);
        s.neg[ch] = false;
        break;
      }
      if (reg[c].bits == (v ^ kSignBit)) {
        s.swz[ch] = static_cast<Channel>(c);
        s.neg[ch] = true;
        break;
      }
    }
  }
  *out = s;
  return true;
}

// CONST[index]: a whole constant register whose channels are the row's (filled at draw time, fill_fragment_constants).
bool Compiler::uniform(uint16_t index, VReg* out) {
  if (index >= TgsiShader::kMaxConsts) [[unlikely]] return fail(ShaderError::Parse, "constant register out of range");
  if (uniform_reg_[index] == kNoConst) {
    if (pool_regs_ >= kConstantRegisters) [[unlikely]] return fail(ShaderError::TooLarge, "more than 32 constant registers");
    const uint32_t r = pool_regs_++;
    for (uint32_t c = 0; c < 4; ++c) {
      pool_[r][c].kind = ConstantSource::Kind::Uniform;
      pool_[r][c].index = index;
      pool_[r][c].component = static_cast<uint8_t>(c);
    }
    uniform_reg_[index] = static_cast<uint16_t>(r);
    if (index + 1u > uniform_rows_) uniform_rows_ = index + 1u;
  }
  out->kind = VKind::Const;
  out->nr = uniform_reg_[index];
  return true;
}

bool Compiler::temp(uint16_t index, VReg* out) {
  if (index >= TgsiShader::kMaxTemps) [[unlikely]] return fail(ShaderError::Parse, "temporary register out of range");
  if (temp_[index] == kNoVreg) {
    VReg v;
    if (!fresh(&v)) [[unlikely]] return false;
    temp_[index] = v.nr;
  }
  out->kind = VKind::Virtual;
  out->nr = temp_[index];
  return true;
}

bool Compiler::resolve(const TgsiSrc& s, VSrc* out) {
  if (s.file == TgsiFile::Imm) {
    if (s.index >= shader_.immediates.count()) [[unlikely]] return fail(ShaderError::Parse, "immediate out of range");
    const gcn::TgsiImmediate& imm = shader_.immediates[s.index];
    uint32_t values[4];
    for (uint32_t c = 0; c < 4; ++c) {
      uint32_t v = __builtin_bit_cast(uint32_t, imm.value[s.swizzle[c] & 3]);
      if (s.absolute) v &= ~kSignBit;
      if (s.negate) v ^= kSignBit;
      values[c] = v;
    }
    return literal(values, out);
  }
  VSrc r;
  Channel map[4] = {Channel::X, Channel::Y, Channel::Z, Channel::W};
  switch (s.file) {
    case TgsiFile::Temp:
      if (!temp(s.index, &r.reg)) [[unlikely]] return false;
      break;
    case TgsiFile::In:
      if (s.index >= TgsiShader::kMaxInputs || input_t_[s.index] == kNoTRegister) [[unlikely]]
        return fail(ShaderError::Parse, "input register out of range");
      r.reg.kind = VKind::T;
      r.reg.nr = input_t_[s.index];
      for (uint32_t c = 0; c < 4; ++c) map[c] = input_map_[s.index][c];
      break;
    case TgsiFile::Const:
      if (!uniform(s.index, &r.reg)) [[unlikely]] return false;
      break;
    default:
      return fail(ShaderError::Parse, "source register of an unknown file");
  }
  for (uint32_t c = 0; c < 4; ++c) {
    r.swz[c] = map[s.swizzle[c] & 3];
    r.neg[c] = false;
  }
  if (s.absolute) {   // abs(x) = MAX x, -x (11.10)
    VReg a;
    if (!fresh(&a) || !alu(AluOp::Max, a, kMaskAll, false, r, neg(r))) [[unlikely]] return false;
    r = plain(a);
  }
  if (s.negate) r = neg(r);
  *out = r;
  return true;
}

bool Compiler::begin_dest(const TgsiDst& d, Dest* out) {
  Dest dest;
  dest.mask = d.mask & kMaskAll;
  dest.saturate = d.saturate;
  if (dest.mask == 0) [[unlikely]] return fail(ShaderError::Parse, "empty write mask");
  const bool in_branch = depth_count_ > 0;
  if (d.file == TgsiFile::Temp) {
    if (d.index >= TgsiShader::kMaxTemps) [[unlikely]] return fail(ShaderError::Parse, "temporary register out of range");
    // A full write outside a branch starts a new value of the temporary (a shorter interval for the allocator).
    if (!in_branch && dest.mask == kMaskAll) {
      VReg v;
      if (!fresh(&v)) [[unlikely]] return false;
      temp_[d.index] = v.nr;
    }
    if (!temp(d.index, &dest.real)) [[unlikely]] return false;
  } else if (d.file == TgsiFile::Out) {
    if (d.index >= shader_.outputs) [[unlikely]] return fail(ShaderError::Parse, "output register out of range");
    const TgsiSemantic sem = shader_.output_semantic[d.index];
    if (sem == TgsiSemantic::Color && shader_.output_semantic_index[d.index] == 0) {
      dest.real.kind = VKind::OC;
      writes_color_ = true;
    } else if (sem == TgsiSemantic::Position) {
      if (depth_.kind == VKind::None && !fresh(&depth_)) [[unlikely]] return false;
      dest.real = depth_;
      writes_depth_ = true;
    } else {
      return fail(ShaderError::Unsupported, "Gen3 has one colour output (COLOR[0]) and depth");
    }
  } else {
    return fail(ShaderError::Parse, "bad destination");
  }
  dest.reg = dest.real;
  if (in_branch) {
    dest.merge = true;
    if (!fresh(&dest.reg)) [[unlikely]] return false;
  }
  *out = dest;
  return true;
}

// Inside a branch: real = mask == 0 ? value : real, with CMP (-mask >= 0 holds exactly where the branch is taken).
bool Compiler::end_dest(const Dest& d) {
  if (!d.merge) return ok();
  const VReg mask = branches_[depth_count_ - 1].mask;
  return alu(AluOp::Cmp, d.real, d.mask, false, neg(plain(mask)), plain(d.reg), plain(d.real));
}

// A texture coordinate is a plain T or R register; anything else is copied with a full-mask MOV into an R temporary (11.10).
bool Compiler::coordinate_of(const VSrc& s, VReg* out) {
  if ((s.reg.kind == VKind::Virtual || s.reg.kind == VKind::T) && identity(s)) {
    *out = s.reg;
    return true;
  }
  return fresh(out) && alu(AluOp::Mov, *out, kMaskAll, false, s);
}

bool Compiler::lower_texture(const TgsiInst& inst, const VSrc& coordinate) {
  const uint8_t sampler = inst.sampler;
  if (sampler >= 16) [[unlikely]] return fail(ShaderError::Parse, "sampler out of range");
  SamplerType type;
  switch (shader_.sampler_target[sampler]) {
    case TgsiShader::kTarget1D:
    case TgsiShader::kTarget2D: type = SamplerType::Tex2D; break;
    case TgsiShader::kTarget3D: type = SamplerType::Volume; break;
    case TgsiShader::kTargetCube: type = SamplerType::Cube; break;
    default: return fail(ShaderError::Unsupported, "Gen3 has no array textures");
  }
  samplers_used_ = static_cast<uint16_t>(samplers_used_ | (1u << sampler));
  sampler_type_[sampler] = type;
  const TexOp op = inst.op == TgsiOp::Txb ? TexOp::Texldb : TexOp::Texld;
  VReg coord;
  if (!coordinate_of(coordinate, &coord)) [[unlikely]] return false;
  const TgsiDst& d = inst.dst;
  const bool direct = depth_count_ == 0 && (d.mask & kMaskAll) == kMaskAll && !d.saturate;
  if (direct && d.file == TgsiFile::Out && d.index < shader_.outputs && shader_.output_semantic[d.index] == TgsiSemantic::Color &&
      shader_.output_semantic_index[d.index] == 0) {
    writes_color_ = true;
    VReg oc;
    oc.kind = VKind::OC;
    return tex(op, oc, sampler, coord);
  }
  if (direct && d.file == TgsiFile::Temp) {
    Dest dest;
    return begin_dest(d, &dest) && tex(op, dest.reg, sampler, coord);
  }
  // A partial mask, saturation, another output or a branch: sample all channels into a temporary, then MOV (11.10).
  VReg sample;
  if (!fresh(&sample) || !tex(op, sample, sampler, coord)) [[unlikely]] return false;
  Dest dest;
  return begin_dest(d, &dest) && alu(AluOp::Mov, dest.reg, dest.mask, dest.saturate, plain(sample)) && end_dest(dest);
}

// sin(x) (cos(x) = sin(x + pi/2)): t = 2 frac(x / 2pi + 1/4) - 1 is a triangle wave, y = pi/2 - pi |t| lies in [-pi/2, pi/2] with
// sin(y) = sin(x); then y (1 + y^2 (c3 + y^2 (c5 + y^2 (c7 + y^2 c9)))).
bool Compiler::lower_sin(const Dest& d, const VSrc& x, bool cosine) {
  const uint32_t k1[4] = {kInvTwoPi, cosine ? kHalf : kQuarter, kTwo, 0};
  const uint32_t k2[4] = {kMinusPi, kHalfPi, kSinC9, kSinC7};
  const uint32_t k3[4] = {kSinC5, kSinC3, 0, 0};
  VSrc a, b, c;
  if (!literal(k1, &a) || !literal(k2, &b) || !literal(k3, &c)) [[unlikely]] return false;
  VReg t, y, y2, p;
  if (!fresh(&t) || !fresh(&y) || !fresh(&y2) || !fresh(&p)) [[unlikely]] return false;
  return alu(AluOp::Mad, t, kMaskX, false, broadcast(x, 0), broadcast(a, 0), broadcast(a, 1)) &&
         alu(AluOp::Frc, t, kMaskX, false, plain(t)) &&
         alu(AluOp::Mad, t, kMaskX, false, plain(t), broadcast(a, 2), neg(one())) &&
         alu(AluOp::Max, t, kMaskX, false, plain(t), neg(plain(t))) &&
         alu(AluOp::Mad, y, kMaskX, false, plain(t), broadcast(b, 0), broadcast(b, 1)) &&
         alu(AluOp::Mul, y2, kMaskX, false, plain(y), plain(y)) &&
         alu(AluOp::Mad, p, kMaskX, false, plain(y2), broadcast(b, 2), broadcast(b, 3)) &&
         alu(AluOp::Mad, p, kMaskX, false, plain(p), plain(y2), broadcast(c, 0)) &&
         alu(AluOp::Mad, p, kMaskX, false, plain(p), plain(y2), broadcast(c, 1)) &&
         alu(AluOp::Mad, p, kMaskX, false, plain(p), plain(y2), one()) &&
         alu(AluOp::Mul, d.reg, d.mask, d.saturate, broadcast(plain(p), 0), broadcast(plain(y), 0));
}

bool Compiler::lower_branch(const TgsiInst& inst, const VSrc* a) {
  if (inst.op == TgsiOp::If) {
    if (depth_count_ >= kMaxDepth) [[unlikely]] return fail(ShaderError::TooLarge, "IF nested more than 16 deep");
    // condition = (src.x == 0): SGE(0, |src.x|).
    const VSrc c = broadcast(a[0], 0);
    Branch b;
    VReg magnitude;
    if (!fresh(&magnitude) || !fresh(&b.condition)) [[unlikely]] return false;
    if (!alu(AluOp::Max, magnitude, kMaskAll, false, c, neg(c)) || !alu(AluOp::Sge, b.condition, kMaskAll, false, zero(), plain(magnitude))) [[unlikely]]
      return false;
    b.mask = b.condition;
    if (depth_count_ > 0) {
      b.outer = branches_[depth_count_ - 1].mask;
      if (!fresh(&b.mask) || !alu(AluOp::Max, b.mask, kMaskAll, false, plain(b.outer), plain(b.condition))) [[unlikely]] return false;
    }
    branches_[depth_count_++] = b;
    return true;
  }
  if (depth_count_ == 0) [[unlikely]] return fail(ShaderError::Parse, inst.op == TgsiOp::Else ? "ELSE without IF" : "ENDIF without IF");
  Branch& b = branches_[depth_count_ - 1];
  if (inst.op == TgsiOp::EndIf) {
    --depth_count_;
    return true;
  }
  if (b.in_else) [[unlikely]] return fail(ShaderError::Parse, "two ELSE for one IF");
  b.in_else = true;
  VReg flipped;
  if (!fresh(&flipped) || !alu(AluOp::Add, flipped, kMaskAll, false, one(), neg(plain(b.condition)))) [[unlikely]] return false;
  b.mask = flipped;
  if (b.outer.kind != VKind::None) {
    if (!fresh(&b.mask) || !alu(AluOp::Max, b.mask, kMaskAll, false, plain(b.outer), plain(flipped))) [[unlikely]] return false;
  }
  return true;
}

bool Compiler::lower(const TgsiInst& inst) {
  current_line_ = inst.line;
  if (integer_op(inst.op)) [[unlikely]]
    return fail(ShaderError::Unsupported, "integer and bit operations: the Gen3 ALU computes in floating point only");
  if (inst.op == TgsiOp::Txl) [[unlikely]] return fail(ShaderError::Unsupported, "TXL: Gen3 samples with a LOD bias, not an explicit level");
  VSrc a[3];
  for (uint32_t i = 0; i < inst.src_count && i < 3; ++i)
    if (!resolve(inst.src[i], &a[i])) [[unlikely]] return false;
  switch (inst.op) {
    case TgsiOp::If:
    case TgsiOp::Else:
    case TgsiOp::EndIf: return lower_branch(inst, a);
    case TgsiOp::Tex:
    case TgsiOp::Txb: return lower_texture(inst, a[0]);
    case TgsiOp::Kill:
    case TgsiOp::KillIf: {
      discards_ = true;
      VReg v;
      if (!fresh(&v)) [[unlikely]] return false;
      const bool in_branch = depth_count_ > 0;
      if (inst.op == TgsiOp::Kill) {
        // Unconditional: negated ones (11.10); in a branch mask - 1, negative exactly where the branch is taken.
        if (in_branch) {
          if (!alu(AluOp::Add, v, kMaskAll, false, plain(branches_[depth_count_ - 1].mask), neg(one()))) [[unlikely]] return false;
        } else if (!alu(AluOp::Mov, v, kMaskAll, false, neg(one()))) [[unlikely]] {
          return false;
        }
      } else {
        VSrc values = a[0];
        if (in_branch) {   // 1 (no kill) where the branch is not taken
          VReg selected;
          if (!fresh(&selected) || !alu(AluOp::Cmp, selected, kMaskAll, false, neg(plain(branches_[depth_count_ - 1].mask)), values, one())) [[unlikely]]
            return false;
          values = plain(selected);
        }
        // Z = min(Z, W): any negative channel then shows in X, Y or Z, whether the hardware tests three channels or four (11.10).
        bool w_repeated = false;
        for (uint32_t c = 0; c < 3; ++c) w_repeated |= values.swz[c] == values.swz[3] && values.neg[c] == values.neg[3];
        if (w_repeated) {
          if (!alu(AluOp::Mov, v, kMaskAll, false, values)) [[unlikely]] return false;
        } else if (!alu(AluOp::Mov, v, kMaskX | kMaskY | kMaskW, false, values) || !alu(AluOp::Min, v, kMaskZ, false, values, pick(values, 0, 1, 3, 3))) [[unlikely]] {
          return false;
        }
      }
      return tex(TexOp::Texkill, VReg{}, 0, v);
    }
    case TgsiOp::End: return true;
    default: break;
  }
  Dest d;
  if (!begin_dest(inst.dst, &d)) [[unlikely]] return false;
  bool done = false;
  switch (inst.op) {
    case TgsiOp::Mov: done = alu(AluOp::Mov, d.reg, d.mask, d.saturate, a[0]); break;
    case TgsiOp::Neg: done = alu(AluOp::Mov, d.reg, d.mask, d.saturate, neg(a[0])); break;
    case TgsiOp::Abs: done = alu(AluOp::Max, d.reg, d.mask, d.saturate, a[0], neg(a[0])); break;
    case TgsiOp::Add: done = alu(AluOp::Add, d.reg, d.mask, d.saturate, a[0], a[1]); break;
    case TgsiOp::Sub: done = alu(AluOp::Add, d.reg, d.mask, d.saturate, a[0], neg(a[1])); break;
    case TgsiOp::Mul: done = alu(AluOp::Mul, d.reg, d.mask, d.saturate, a[0], a[1]); break;
    case TgsiOp::Mad: done = alu(AluOp::Mad, d.reg, d.mask, d.saturate, a[0], a[1], a[2]); break;
    case TgsiOp::Max: done = alu(AluOp::Max, d.reg, d.mask, d.saturate, a[0], a[1]); break;
    case TgsiOp::Min: done = alu(AluOp::Min, d.reg, d.mask, d.saturate, a[0], a[1]); break;
    case TgsiOp::Frc: done = alu(AluOp::Frc, d.reg, d.mask, d.saturate, a[0]); break;
    case TgsiOp::Flr: done = alu(AluOp::Flr, d.reg, d.mask, d.saturate, a[0]); break;
    case TgsiOp::Trunc: done = alu(AluOp::Trc, d.reg, d.mask, d.saturate, a[0]); break;
    case TgsiOp::Ceil: {   // FLR of -x, then negate
      VReg t;
      done = fresh(&t) && alu(AluOp::Flr, t, d.mask, false, neg(a[0])) && alu(AluOp::Mov, d.reg, d.mask, d.saturate, neg(plain(t)));
      break;
    }
    case TgsiOp::Round: {   // FLR(x + 0.5)
      const uint32_t half[4] = {kHalf, kHalf, kHalf, kHalf};
      VSrc h;
      VReg t;
      done = literal(half, &h) && fresh(&t) && alu(AluOp::Add, t, d.mask, false, a[0], h) && alu(AluOp::Flr, d.reg, d.mask, d.saturate, plain(t));
      break;
    }
    case TgsiOp::Ssg: {   // SLT(0, x) - SLT(x, 0)
      VReg p, n;
      done = fresh(&p) && fresh(&n) && alu(AluOp::Slt, p, d.mask, false, zero(), a[0]) && alu(AluOp::Slt, n, d.mask, false, a[0], zero()) &&
             alu(AluOp::Add, d.reg, d.mask, d.saturate, plain(p), neg(plain(n)));
      break;
    }
    case TgsiOp::Rcp: done = alu(AluOp::Rcp, d.reg, d.mask, d.saturate, broadcast(a[0], 0)); break;
    case TgsiOp::Rsq: done = alu(AluOp::Rsq, d.reg, d.mask, d.saturate, broadcast(a[0], 0)); break;
    case TgsiOp::Ex2: done = alu(AluOp::Exp, d.reg, d.mask, d.saturate, broadcast(a[0], 0)); break;
    case TgsiOp::Lg2: done = alu(AluOp::Log, d.reg, d.mask, d.saturate, broadcast(a[0], 0)); break;
    case TgsiOp::Sqrt: {   // 1 / (1 / sqrt(x)): 0 gives RCP(inf) = 0
      VReg t;
      done = fresh(&t) && alu(AluOp::Rsq, t, kMaskX, false, broadcast(a[0], 0)) && alu(AluOp::Rcp, d.reg, d.mask, d.saturate, broadcast(plain(t), 0));
      break;
    }
    case TgsiOp::Pow: {   // LOG a; MUL by b; EXP
      VReg t;
      done = fresh(&t) && alu(AluOp::Log, t, kMaskX, false, broadcast(a[0], 0)) && alu(AluOp::Mul, t, kMaskX, false, plain(t), broadcast(a[1], 0)) &&
             alu(AluOp::Exp, d.reg, d.mask, d.saturate, broadcast(plain(t), 0));
      break;
    }
    case TgsiOp::Sin:
    case TgsiOp::Cos: done = lower_sin(d, a[0], inst.op == TgsiOp::Cos); break;
    case TgsiOp::Dp2: {   // DP3 with Z of one operand selected as 0
      VSrc x = a[0];
      x.swz[2] = Channel::Zero;
      x.neg[2] = false;
      done = alu(AluOp::Dp3, d.reg, d.mask, d.saturate, x, a[1]);
      break;
    }
    case TgsiOp::Dp3: done = alu(AluOp::Dp3, d.reg, d.mask, d.saturate, a[0], a[1]); break;
    case TgsiOp::Dp4: done = alu(AluOp::Dp4, d.reg, d.mask, d.saturate, a[0], a[1]); break;
    case TgsiOp::Xpd: {   // a.yzx * b.zxy - a.zxy * b.yzx, W = 1
      done = true;
      const uint8_t xyz = d.mask & kMaskXyz;
      if (xyz) {
        VReg t;
        done = fresh(&t) && alu(AluOp::Mul, t, xyz, false, pick(a[0], 2, 0, 1, 3), pick(a[1], 1, 2, 0, 3)) &&
               alu(AluOp::Mad, d.reg, xyz, d.saturate, pick(a[0], 1, 2, 0, 3), pick(a[1], 2, 0, 1, 3), neg(plain(t)));
      }
      if (done && (d.mask & kMaskW)) done = alu(AluOp::Mov, d.reg, kMaskW, d.saturate, one());
      break;
    }
    case TgsiOp::Cmp: done = alu(AluOp::Cmp, d.reg, d.mask, d.saturate, a[0], a[2], a[1]); break;   // src0 < 0 ? src1 : src2
    case TgsiOp::Lrp: {   // tmp = MAD(-t, b, b); result = MAD(t, a, tmp)
      VReg t;
      done = fresh(&t) && alu(AluOp::Mad, t, d.mask, false, neg(a[0]), a[2], a[2]) && alu(AluOp::Mad, d.reg, d.mask, d.saturate, a[0], a[1], plain(t));
      break;
    }
    case TgsiOp::Seq: {   // SGE(x, y) * SGE(y, x)
      VReg p, q;
      done = fresh(&p) && fresh(&q) && alu(AluOp::Sge, p, d.mask, false, a[0], a[1]) && alu(AluOp::Sge, q, d.mask, false, a[1], a[0]) &&
             alu(AluOp::Mul, d.reg, d.mask, d.saturate, plain(p), plain(q));
      break;
    }
    case TgsiOp::Sne: {   // SLT(x, y) + SLT(y, x): at most one of them is 1
      VReg p, q;
      done = fresh(&p) && fresh(&q) && alu(AluOp::Slt, p, d.mask, false, a[0], a[1]) && alu(AluOp::Slt, q, d.mask, false, a[1], a[0]) &&
             alu(AluOp::Add, d.reg, d.mask, d.saturate, plain(p), plain(q));
      break;
    }
    case TgsiOp::Sge: done = alu(AluOp::Sge, d.reg, d.mask, d.saturate, a[0], a[1]); break;
    case TgsiOp::Slt: done = alu(AluOp::Slt, d.reg, d.mask, d.saturate, a[0], a[1]); break;
    case TgsiOp::Sgt: done = alu(AluOp::Slt, d.reg, d.mask, d.saturate, a[1], a[0]); break;
    case TgsiOp::Sle: done = alu(AluOp::Sge, d.reg, d.mask, d.saturate, a[1], a[0]); break;
    case TgsiOp::Div: {   // RCP of each distinct divisor channel, then MUL
      VReg r;
      done = fresh(&r);
      uint8_t remaining = d.mask;
      for (uint32_t c = 0; c < 4 && done; ++c) {
        if ((remaining & (1u << c)) == 0) continue;
        uint8_t group = 0;
        for (uint32_t k = c; k < 4; ++k)
          if ((remaining & (1u << k)) && a[1].swz[k] == a[1].swz[c] && a[1].neg[k] == a[1].neg[c]) group = static_cast<uint8_t>(group | (1u << k));
        remaining = static_cast<uint8_t>(remaining & ~group);
        done = alu(AluOp::Rcp, r, group, false, broadcast(a[1], c));
      }
      done = done && alu(AluOp::Mul, d.reg, d.mask, d.saturate, a[0], plain(r));
      break;
    }
    default: return fail(ShaderError::Unsupported, "an instruction Gen3 cannot express");
  }
  return done && end_dest(d);
}

// What the program must end with: a defined colour, the depth in OD's W channel, and the target's output swizzle (11.10 "Outputs").
bool Compiler::finish_outputs() {
  current_line_ = 0;
  VReg oc;
  oc.kind = VKind::OC;
  if (!writes_color_) {
    if (!alu(AluOp::Mov, oc, kMaskAll, false, zero())) [[unlikely]] return false;
  }
  if (writes_depth_) {
    VReg od;
    od.kind = VKind::OD;
    if (!alu(AluOp::Mov, od, kMaskAll, false, broadcast(plain(depth_), 2))) [[unlikely]] return false;
  }
  switch (options_.swizzle) {
    case OutputSwizzle::None: return true;
    case OutputSwizzle::Rgba: return alu(AluOp::Mov, oc, kMaskAll, false, pick(plain(oc), 2, 1, 0, 3));
    case OutputSwizzle::Luminance: return alu(AluOp::Mov, oc, kMaskAll, false, pick(plain(oc), 0, 0, 0, 3));
    case OutputSwizzle::Alpha: return alu(AluOp::Mov, oc, kMaskAll, false, broadcast(plain(oc), 3));
  }
  return fail(ShaderError::BadArgument, "unknown output swizzle");
}

// Live intervals and linear scan (see the header): U for values no texture instruction separates from their uses, R otherwise.
bool Compiler::allocate() {
  for (uint32_t i = 0; i < count_; ++i) {
    const MInst& m = code_[i];
    const uint32_t sources = m.texture ? 1 : alu_source_count(static_cast<AluOp>(m.op));
    for (uint32_t s = 0; s < sources; ++s) {
      const VReg r = m.src[s].reg;
      if (r.kind != VKind::Virtual) continue;
      VInfo& v = vregs_[r.nr];
      if (v.first < 0) {
        v.first = static_cast<int32_t>(i);
        v.first_is_write = false;
      }
      v.last = static_cast<int32_t>(i);
    }
    if (m.dst.kind == VKind::Virtual) {
      VInfo& v = vregs_[m.dst.nr];
      if (v.first < 0) {
        v.first = static_cast<int32_t>(i);
        v.first_is_write = true;
      }
      v.last = static_cast<int32_t>(i);
    }
  }
  uint32_t tex_before[kMaxCode + 1] = {};   // texture instructions in [0, i)
  for (uint32_t i = 0; i < count_; ++i) tex_before[i + 1] = tex_before[i] + (code_[i].texture ? 1u : 0u);

  uint16_t r_owner[16], u_owner[3];
  for (uint16_t& o : r_owner) o = kNoVreg;
  for (uint16_t& o : u_owner) o = kNoVreg;
  for (uint32_t i = 0; i < count_; ++i) {
    const MInst& m = code_[i];
    // Free what ended before i; at an arithmetic instruction also what ends at i (sources are read before the destination is written).
    const auto release = [&](uint16_t& owner) {
      if (owner == kNoVreg) return;
      const int32_t last = vregs_[owner].last;
      if (last < static_cast<int32_t>(i) || (last == static_cast<int32_t>(i) && !m.texture)) owner = kNoVreg;
    };
    for (uint16_t& o : r_owner) release(o);
    for (uint16_t& o : u_owner) release(o);
    VReg starting[4];
    uint32_t n = 0;
    const uint32_t sources = m.texture ? 1 : alu_source_count(static_cast<AluOp>(m.op));
    for (uint32_t s = 0; s < sources; ++s) starting[n++] = m.src[s].reg;
    starting[n++] = m.dst;
    for (uint32_t k = 0; k < n; ++k) {
      if (starting[k].kind != VKind::Virtual) continue;
      VInfo& v = vregs_[starting[k].nr];
      if (v.placed || v.first != static_cast<int32_t>(i)) continue;
      const bool u_ok = v.first_is_write && !v.coordinate && tex_before[v.last + 1] == tex_before[v.first + 1];
      bool placed = false;
      for (uint32_t u = 0; u < 3 && u_ok && !placed; ++u) {
        if (u_owner[u] != kNoVreg) continue;
        u_owner[u] = starting[k].nr;
        v.type = RegType::U;
        v.nr = static_cast<uint8_t>(u);
        placed = true;
      }
      for (uint32_t r = 0; r < 16 && !placed; ++r) {
        if (r_owner[r] != kNoVreg) continue;
        r_owner[r] = starting[k].nr;
        v.type = RegType::R;
        v.nr = static_cast<uint8_t>(r);
        placed = true;
      }
      if (!placed) [[unlikely]] return fail(ShaderError::TooLarge, "more values live at once than the 16 R and 3 U temporaries");
      v.placed = true;
    }
  }
  return true;
}

Reg Compiler::physical(VReg r) const {
  switch (r.kind) {
    case VKind::Virtual: return Reg{vregs_[r.nr].type, vregs_[r.nr].nr};
    case VKind::T: return Reg{RegType::T, static_cast<uint8_t>(r.nr)};
    case VKind::Const: return Reg{RegType::Const, static_cast<uint8_t>(r.nr)};
    case VKind::OC: return Reg{RegType::OC, 0};
    case VKind::OD: return Reg{RegType::OD, 0};
    default: return Reg{RegType::R, 0};   // Literal: every channel selects 0 or 1, which works on any register (11.10)
  }
}

Src Compiler::encode(const VSrc& s) const {
  Src out = src(physical(s.reg), s.swz[0], s.swz[1], s.swz[2], s.swz[3]);
  for (uint32_t c = 0; c < 4; ++c) out.negate[c] = s.neg[c];
  return out;
}

bool Compiler::assemble(CompiledFragment* out) {
  CompiledFragment& result = *out;
  for (uint32_t i = 0; i < TgsiShader::kMaxInputs; ++i) {
    if (input_t_[i] == kNoTRegister) continue;
    if (!builder_.declare_input(input_t_[i], input_mask_[i])) [[unlikely]] break;
  }
  for (uint32_t s = 0; s < 16; ++s)
    if (samplers_used_ & (1u << s)) (void)builder_.declare_sampler(static_cast<uint8_t>(s), sampler_type_[s]);
  for (uint32_t r = 0; r < pool_regs_; ++r) {
    uint32_t bits[4];
    for (uint32_t c = 0; c < 4; ++c) bits[c] = pool_[r][c].kind == ConstantSource::Kind::Literal ? pool_[r][c].bits : 0u;
    (void)builder_.set_constant_bits(static_cast<uint8_t>(r), bits);
  }
  for (uint32_t i = 0; i < count_; ++i) {
    const MInst& m = code_[i];
    if (m.texture) {
      (void)builder_.tex(static_cast<TexOp>(m.op), physical(m.dst), m.sampler, physical(m.src[0].reg));
      continue;
    }
    const AluOp op = static_cast<AluOp>(m.op);
    const uint32_t n = alu_source_count(op);
    const Src s0 = n > 0 ? encode(m.src[0]) : Src{};
    const Src s1 = n > 1 ? encode(m.src[1]) : Src{};
    const Src s2 = n > 2 ? encode(m.src[2]) : Src{};
    (void)builder_.alu(op, physical(m.dst), m.mask, m.saturate, s0, s1, s2);
  }
  const char* problem = nullptr;
  if (builder_.finish(&result.program, &problem) != Status::Ok) [[unlikely]] {
    // The selection keeps every rule but the phase limit, which depends on how the program's texture reads chain.
    const bool phases = problem && StringView(problem).equals(StringView("more than 4 phases of texture indirection"));
    return fail(phases ? ShaderError::TooLarge : ShaderError::Unsupported, problem ? problem : "the program does not assemble");
  }
  for (uint32_t r = 0; r < kConstantRegisters; ++r)
    for (uint32_t c = 0; c < 4; ++c) result.constants[r][c] = r < pool_regs_ ? pool_[r][c] : ConstantSource{};
  result.uniform_rows = uniform_rows_;
  result.input_count = shader_.inputs < TgsiShader::kMaxInputs ? shader_.inputs : TgsiShader::kMaxInputs;
  for (uint32_t i = 0; i < TgsiShader::kMaxInputs; ++i) {
    FragmentInput& in = result.inputs[i];
    in = FragmentInput{};
    if (i >= result.input_count) continue;
    in.semantic = shader_.input_semantic[i];
    in.semantic_index = shader_.input_semantic_index[i];
    in.flat = shader_.input_flat[i];
    in.t = input_t_[i];
    in.mask = input_t_[i] == kNoTRegister ? 0 : input_mask_[i];
    if (in.t < 8) result.texcoord_sets = static_cast<uint8_t>(result.texcoord_sets | (1u << in.t));
    result.diffuse |= in.t == kTDiffuse;
    result.specular |= in.t == kTSpecular;
    result.fog |= in.t == kTFogW;
  }
  result.samplers_used = samplers_used_;
  for (uint32_t s = 0; s < 16; ++s) result.sampler_type[s] = sampler_type_[s];
  result.writes_color = writes_color_;
  result.writes_depth = writes_depth_;
  result.discards = discards_;
  return true;
}

ShaderError Compiler::run(CompiledFragment* out) {
  if (!shader_.fragment) [[unlikely]] {
    fail(ShaderError::BadArgument, "Gen3 has no vertex shader hardware: vertices are transformed on the CPU");
    return error_;
  }
  if (assign_inputs()) {
    for (uint64_t i = 0; i < shader_.instructions.count() && ok(); ++i) {
      const TgsiInst& inst = shader_.instructions[i];
      if (inst.op == TgsiOp::End) break;
      (void)lower(inst);
    }
    if (ok() && depth_count_ != 0) fail(ShaderError::Parse, "IF without ENDIF");
    if (ok() && finish_outputs() && allocate()) (void)assemble(out);
  }
  return error_;
}

}  // namespace

gpu::ShaderError compile_fragment(allocators::IAllocator& allocator, const gcn::TgsiShader& shader, const FragmentCompileOptions& options,
                                  CompiledFragment* out, const char** message, uint32_t* line) {
  if (message) *message = "";
  if (line) *line = 0;
  UniquePointer<Compiler> compiler = UniquePointer<Compiler>::make(allocator, shader, options);
  if (!compiler) [[unlikely]] {
    if (message) *message = "out of memory";
    return ShaderError::OutOfMemory;
  }
  const ShaderError e = compiler->run(out);
  if (e != ShaderError::None) [[unlikely]] {
    if (message) *message = compiler->message();
    if (line) *line = compiler->line();
  }
  return e;
}

Status fill_fragment_constants(const CompiledFragment& compiled, ArrayView<const uint32_t> rows, FragmentProgram* program) {
  const uint64_t needed = uint64_t{compiled.uniform_rows} * 4;
  if (needed > rows.size()) [[unlikely]] return Status::BadArgument;
  for (uint32_t r = 0; r < kConstantRegisters; ++r) {
    if ((compiled.program.constant_mask & (1u << r)) == 0) continue;
    for (uint32_t c = 0; c < 4; ++c) {
      const ConstantSource& s = compiled.constants[r][c];
      if (s.kind == ConstantSource::Kind::Uniform) program->constants[r][c] = rows[uint64_t{s.index} * 4 + s.component];
      else if (s.kind == ConstantSource::Kind::Literal) program->constants[r][c] = s.bits;
      else program->constants[r][c] = 0;
    }
  }
  return Status::Ok;
}

gpu::ShaderError IntelGen3ShaderBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  out.message = "";
  out.line = 0;
  if (source.stage != gpu::ShaderBackendStage::Fragment) [[unlikely]] {
    out.message = "Gen3 has no vertex shader hardware: vertices are transformed on the CPU";
    return ShaderError::BadArgument;
  }
  if (options.color_targets > 1) [[unlikely]] {
    out.message = "Gen3 has one colour buffer";
    return ShaderError::Unsupported;
  }
  gcn::TgsiShader storage(allocator_);
  ShaderError error;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]] return error;
  UniquePointer<CompiledFragment> compiled = UniquePointer<CompiledFragment>::make(allocator_);
  if (!compiled) [[unlikely]] {
    out.message = "out of memory";
    return ShaderError::OutOfMemory;
  }
  error = compile_fragment(allocator_, *program, FragmentCompileOptions{}, compiled.get(), &out.message, &out.line);
  if (error != ShaderError::None) [[unlikely]] return error;
  const FragmentProgram& p = compiled->program;
  const uint32_t words = 3 * p.instructions;
  if (options.max_code_bytes != 0 && uint64_t{words} * 4 > options.max_code_bytes) [[unlikely]] {
    out.message = "the program is larger than max_code_bytes";
    return ShaderError::TooLarge;
  }
  out.code.clear();
  out.uniforms.clear();
  if (!gpu::shader_append_words(out.code, ArrayView<const uint32_t>(p.words, words))) [[unlikely]] {
    out.message = "out of memory";
    return ShaderError::OutOfMemory;
  }
  for (uint32_t r = 0; r < kConstantRegisters; ++r) {
    if ((p.constant_mask & (1u << r)) == 0) continue;
    for (uint32_t c = 0; c < 4; ++c) {
      const ConstantSource& s = compiled->constants[r][c];
      gpu::ShaderUniform u;
      if (s.kind == ConstantSource::Kind::Uniform) {
        u.kind = gpu::ShaderUniform::Kind::Constant;
        u.index = s.index;
        u.component = s.component;
      } else {
        u.kind = gpu::ShaderUniform::Kind::Literal;
        u.bits = s.kind == ConstantSource::Kind::Literal ? s.bits : 0u;
      }
      if (!out.uniforms.push_back(u)) [[unlikely]] {
        out.message = "out of memory";
        return ShaderError::OutOfMemory;
      }
    }
  }
  gpu::ShaderMetadata& m = out.metadata;
  m = gpu::ShaderMetadata{};
  m.stage = gpu::ShaderBackendStage::Fragment;
  m.code_bytes = words * 4;
  m.code_alignment = 4;
  m.input_count = compiled->input_count;
  for (uint32_t i = 0; i < compiled->input_count; ++i) {
    const FragmentInput& in = compiled->inputs[i];
    m.inputs[i].semantic = in.semantic;
    m.inputs[i].semantic_index = in.semantic_index;
    m.inputs[i].flat = in.flat;
    m.inputs[i].location = in.t == kNoTRegister ? gpu::ShaderLink::kNoLocation : in.t;
  }
  const uint32_t outputs = program->outputs < gpu::ShaderMetadata::kMaxOutputs ? program->outputs : gpu::ShaderMetadata::kMaxOutputs;
  m.output_count = outputs;
  for (uint32_t i = 0; i < outputs; ++i) {
    m.outputs[i].semantic = program->output_semantic[i];
    m.outputs[i].semantic_index = program->output_semantic_index[i];
    const bool color = program->output_semantic[i] == gcn::TgsiSemantic::Color && program->output_semantic_index[i] == 0;
    const bool depth = program->output_semantic[i] == gcn::TgsiSemantic::Position;
    m.outputs[i].location = color ? 0 : depth ? 1 : gpu::ShaderLink::kNoLocation;   // 0: OC, 1: OD
  }
  m.samplers_used = compiled->samplers_used;
  m.color_outputs = compiled->writes_color ? 1u : 0u;
  m.constant_rows = compiled->uniform_rows;
  m.uniform_count = static_cast<uint32_t>(out.uniforms.count());
  m.discards = compiled->discards;
  m.writes_depth = compiled->writes_depth;
  m.target[shader_target::kInstructions] = p.instructions;
  m.target[shader_target::kConstantMask] = p.constant_mask;
  m.target[shader_target::kPhases] = p.phases;
  m.target[shader_target::kArithmetic] = p.alu;
  m.target[shader_target::kTexture] = p.tex;
  m.target[shader_target::kDeclarations] = p.declarations;
  for (uint32_t i = 0; i < compiled->input_count; ++i) {
    const FragmentInput& in = compiled->inputs[i];
    if (in.t < 8) m.target[shader_target::kTMasksLow] |= uint32_t{in.mask} << (4 * in.t);
    else if (in.t <= kTFogW) m.target[shader_target::kTMasksHigh] |= uint32_t{in.mask} << (4 * (in.t - 8));
  }
  for (uint32_t s = 0; s < 16; ++s)
    if (compiled->samplers_used & (1u << s)) m.target[shader_target::kSamplerTypes] |= uint32_t{static_cast<uint8_t>(compiled->sampler_type[s])} << (2 * s);
  return ShaderError::None;
}

}  // namespace hardware::intel_gen3

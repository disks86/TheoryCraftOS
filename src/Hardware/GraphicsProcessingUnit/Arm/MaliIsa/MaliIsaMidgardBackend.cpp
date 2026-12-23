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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaGpuId.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardBundle.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardValidate.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_isa {

using gcn::TgsiDst;
using gcn::TgsiFile;
using gcn::TgsiInst;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gcn::TgsiShader;
using gcn::TgsiSrc;
using gpu::ShaderError;
namespace mg = hardware::mali_isa::midgard;

Optional<uint32_t> midgard_varying_index(TgsiSemantic semantic, uint32_t index) {
  switch (semantic) {
    case TgsiSemantic::Generic:
      if (index < 32) return Optional<uint32_t>(index);
      return {};
    case TgsiSemantic::Color:
      if (index < 2) return Optional<uint32_t>(32 + index);
      return {};
    case TgsiSemantic::Fog:
      if (index == 0) return Optional<uint32_t>(34);
      return {};
    default:
      return {};
  }
}

namespace {

// The ALU opcodes the lowering uses (MaliShaderIsa.Midgard.md, "ALU opcodes").
namespace opc {
constexpr uint8_t kFadd = 0x10, kFmul = 0x14, kFmin = 0x28, kFmax = 0x2C, kFmov = 0x30, kFroundEven = 0x34, kFtrunc = 0x35, kFfloor = 0x36,
                  kFceil = 0x37;
constexpr uint8_t kIadd = 0x40, kIsub = 0x46, kImul = 0x58, kImin = 0x60, kUmin = 0x61, kImax = 0x62, kUmax = 0x63, kIasr = 0x68, kIlsr = 0x69,
                  kIshl = 0x6E, kIand = 0x70, kIor = 0x71, kIxor = 0x76, kImov = 0x7B;
constexpr uint8_t kFeq = 0x80, kFne = 0x81, kFlt = 0x82, kFle = 0x83, kF2iRtz = 0x99, kF2uRtz = 0x9D;
constexpr uint8_t kIeq = 0xA0, kIne = 0xA1, kUlt = 0xA2, kUle = 0xA3, kIlt = 0xA4, kIle = 0xA5, kI2fRte = 0xB8, kU2fRte = 0xBC;
constexpr uint8_t kFrcp = 0xF0, kFrsqrt = 0xF2, kFsqrt = 0xF3, kFexp2 = 0xF4, kFlog2 = 0xF5, kFsinpi = 0xF6, kFcospi = 0xF7;
}  // namespace opc

// The load/store opcodes.
namespace ldst {
constexpr uint8_t kLdAttr32 = 0x94, kLdAttr32u = 0x96, kLdVary32 = 0x98, kLdVary32i = 0x9B, kLdUbo128 = 0xB0, kStVary32 = 0xD4;
}  // namespace ldst

// Sources of the opcode read as floats (the float modifiers abs/negate apply) and results that are integers (the integer output modifiers
// apply: 2 keeps the low half, 3 the high half; float results take 0 or 3 for [0, 1]).
constexpr bool float_sources(uint8_t o) { return o < 0x40 || (o >= 0x80 && o < 0xA0) || o >= 0xE8; }
constexpr bool integer_result(uint8_t o) { return o >= 0x40 && o < 0xB8; }
// The operand of a move is source 2 (source 1 is r24); the other one-operand opcodes read source 1 and leave r24 in source 2.
constexpr bool move_like(uint8_t o) { return o == opc::kFmov || o == opc::kImov; }
constexpr bool one_operand(uint8_t o) { return move_like(o) || (o >= 0x34 && o <= 0x37) || (o >= 0x98 && o <= 0x9F) || (o >= 0xB8 && o <= 0xBF) || o >= 0xF0; }

constexpr uint8_t kOutmodNone = 0, kOutmodSaturate = 3, kOutmodKeepLow = 2, kOutmodKeepHigh = 3;
constexpr uint8_t kUnusedRegister = mg::kPipelineRegister0;   // r24 as a source: "unused" (section 5.1)
constexpr uint8_t kConstantRegister = 26;
constexpr uint8_t kTextureInput = 28, kTextureOutput = 29;
constexpr uint8_t kZeroSelector = mg::arg_reg::kZero;

constexpr uint16_t kNoVreg = 0xFFFF;
constexpr uint32_t kNoLabel = 0xFFFFFFFF;
constexpr uint32_t kFloatOne = 0x3F800000u, kFloatMinusOne = 0xBF800000u, kInvPi = 0x3EA2F983u;
constexpr uint32_t kMaxPushRows = mg::abi::kMaxUniforms;

// The bits of an immediate component. TgsiParse keeps immediates as `float` (the integers' bits for UINT32 / INT32); the AArch64 kernel is built
// without floating point, so the four 4-byte values are read as bytes within the object's own size. TgsiImmediate is a trivially copyable array of
// four 4-byte values without padding (the static_assert), and every target is little-endian.
uint32_t immediate_bits(const gcn::TgsiImmediate& imm, uint32_t component) {
  static_assert(sizeof(gcn::TgsiImmediate) == 16, "four 32-bit values");
  const ConstByteView bytes(reinterpret_cast<const uint8_t*>(&imm), sizeof(imm));
  const ConstByteView v = bytes.subview((component & 3) * 4, 4);
  return static_cast<uint32_t>(v[0]) | static_cast<uint32_t>(v[1]) << 8 | static_cast<uint32_t>(v[2]) << 16 | static_cast<uint32_t>(v[3]) << 24;
}

// ---- the machine operations the lowering produces

enum class Kind : uint8_t { None, Vreg, Fixed, Push, Const };

struct Opnd {
  Kind kind = Kind::None;
  uint8_t comp = 0;          // the lane: within a block (Vreg of size 4), of the register (Fixed, Push), of the constants (Const: set at emission)
  bool neg = false, abs = false;
  bool zext = false;         // integer: the source is zero-extended (else sign-extended)
  uint16_t index = 0;        // Vreg: the virtual register; Fixed: the register; Push: the push row
  uint32_t bits = 0;         // Const
};

enum class MOp : uint8_t { Alu, Copy4, LdAttr, LdVary, StVary, LdUbo, Tex, Branch, Jump, Discard, Writeout };

struct MInst {
  MOp op = MOp::Alu;
  uint8_t code = 0;          // Alu: the ALU opcode; LdAttr, LdVary, StVary: the load/store opcode; Branch: the comparison (fne or ine)
  bool sat = false, keep_high = false;
  bool removed = false;
  uint8_t mask = 0xF;        // StVary: the component mask; Tex: 1 when the bias comes from the coordinate's w
  Opnd dst;                  // Alu: a lane; Copy4, loads: a block or a fixed register
  Opnd src[2];               // Alu: the operands; Copy4, StVary: the block read; Branch, Discard: the condition
  uint32_t index = 0;        // attribute or varying record, UBO row, sampler, writeout argument
  uint32_t aux = 0;          // LdVary: the interpolation parameters; Tex: the texture format
  uint32_t label = kNoLabel; // Branch, Jump
};

Opnd constant(uint32_t bits) {
  Opnd o;
  o.kind = Kind::Const;
  o.bits = bits;
  return o;
}
Opnd fixed(uint8_t r, uint8_t comp = 0) {
  Opnd o;
  o.kind = Kind::Fixed;
  o.index = r;
  o.comp = comp;
  return o;
}
Opnd reg(uint16_t v, uint8_t comp = 0) {
  Opnd o;
  o.kind = Kind::Vreg;
  o.index = v;
  o.comp = comp;
  return o;
}
Opnd negated(Opnd o) {
  o.neg = !o.neg;
  return o;
}

struct IfFrame {
  uint32_t else_label = kNoLabel, endif_label = kNoLabel;
  bool had_else = false;
};

struct Interval {
  int32_t start = -1, end = -1;
  uint8_t reg = 0, lane = 0;
};

struct Fixup {
  uint32_t bundle = 0, label = 0;
};

constexpr uint32_t kFixedTemps = TgsiShader::kMaxTemps * 4;

class Compiler {
 public:
  Compiler(allocators::IAllocator& allocator, const GpuId& gpu, const TgsiShader& shader, const gpu::ShaderOptions& options, gpu::ShaderBinary& out,
           uint32_t pushed_const_rows)
      : allocator_(allocator), gpu_(gpu), s_(shader), options_(options), out_(out), pushed_const_rows_(pushed_const_rows), vregs_(allocator),
        insts_(allocator), labels_(allocator), ifs_(allocator), temps_(allocator), intervals_(allocator), bundles_(allocator),
        bundle_of_inst_(allocator), fixups_(allocator) {}

  ShaderError run();
  // True when the failure was the register pool (the caller may try again with fewer pushed rows).
  bool out_of_registers() const { return out_of_registers_; }

 private:
  bool fail(ShaderError error, const char* message) {
    if (error_ == ShaderError::None) {
      error_ = error;
      out_.message = message;
      out_.line = line_;
    }
    return false;
  }
  bool oom() { return fail(ShaderError::OutOfMemory, "out of memory"); }

  // ---- building
  uint16_t vreg(uint8_t size);
  bool fresh(Opnd* o) {
    const uint16_t v = vreg(1);
    if (v == kNoVreg) [[unlikely]] return false;
    *o = reg(v);
    return true;
  }
  bool block(Opnd* o) {
    const uint16_t v = vreg(4);
    if (v == kNoVreg) [[unlikely]] return false;
    *o = reg(v);
    return true;
  }
  bool push(const MInst& m) {
    if (!insts_.push_back(m)) [[unlikely]] return oom();
    return true;
  }
  // One ALU operation: `d` = op(a, b), saturated when `sat` (an integer result goes through FMOV for it).
  bool alu(uint8_t code, Opnd d, Opnd a, Opnd b = Opnd(), bool sat = false, bool keep_high = false);
  bool copy(Opnd d, Opnd s, bool sat) { return sat ? alu(opc::kFmov, d, s, Opnd(), true) : alu(opc::kImov, d, s); }
  // d = m ? t : f, for a mask m of all ones or zero: f ^ ((t ^ f) & m).
  bool select(Opnd d, Opnd m, Opnd t, Opnd f, bool sat);
  uint32_t new_label() {
    if (!labels_.push_back(kNoLabel)) [[unlikely]] {
      (void)oom();
      return kNoLabel;
    }
    return static_cast<uint32_t>(labels_.count() - 1);
  }
  // A label starts a block: values loaded before it may not have been loaded on the path that reaches it.
  void place(uint32_t label) {
    labels_[label] = static_cast<uint32_t>(insts_.count());
    for (uint16_t& v : ubo_cache_) v = kNoVreg;
  }

  // ---- TGSI operands
  bool read(const TgsiSrc& s, uint32_t lane, Opnd* o);
  bool dst(const TgsiDst& d, uint32_t comp, Opnd* o);
  bool temp_component(uint32_t index, uint32_t comp, Opnd* o);
  bool fplain(Opnd* o);   // float modifiers applied
  bool iplain(Opnd* o);   // integer modifiers (negate, absolute value) applied

  // ---- lowering
  bool declarations();
  bool prologue();
  bool instruction(const TgsiInst& i);
  bool componentwise(const TgsiInst& i);
  bool lane(const TgsiInst& i, uint32_t c, Opnd d, bool sat);
  bool scalar(const TgsiInst& i);
  bool dot(const TgsiInst& i, uint32_t n);
  bool cross(const TgsiInst& i);
  bool texture(const TgsiInst& i);
  bool kill(const TgsiInst& i);
  bool control(const TgsiInst& i);
  bool epilogue();
  bool vertex_epilogue();
  bool fragment_epilogue();

  // ---- code
  void remove_dead_code();
  bool allocate();
  bool place_operand(const Opnd& o, uint8_t* reg, uint8_t* lane) const;
  bool emit_bundles();
  bool emit_alu(const MInst& m);
  bool emit_load_store(const MInst& m, mg::LoadStoreWord* w) const;
  bool emit_control(const MInst& m);
  bool resolve_branches();
  bool finish();

  allocators::IAllocator& allocator_;
  const GpuId& gpu_;
  const TgsiShader& s_;
  const gpu::ShaderOptions& options_;
  gpu::ShaderBinary& out_;
  const uint32_t pushed_const_rows_;
  ShaderError error_ = ShaderError::None;
  uint32_t line_ = 0;
  bool out_of_registers_ = false;

  List<uint8_t> vregs_;                        // the size of each virtual register (1 or 4)
  List<MInst> insts_;
  List<uint32_t> labels_;
  List<IfFrame> ifs_;
  List<uint16_t> temps_;                       // TEMP[i].c -> virtual register (kNoVreg until first use)
  List<Interval> intervals_;
  List<mg::Bundle> bundles_;
  List<uint32_t> bundle_of_inst_;              // the first bundle emitted for each operation (count + 1 entries)
  List<Fixup> fixups_;
  uint16_t in_[TgsiShader::kMaxInputs] = {};   // the block of each IN that is read
  uint16_t out_regs_[TgsiShader::kMaxOutputs] = {};
  bool in_used_[TgsiShader::kMaxInputs] = {};
  uint16_t ubo_cache_[TgsiShader::kMaxConsts] = {};
  uint16_t kill_flag_ = kNoVreg;
  uint32_t push_base_ = 0;                     // push rows before CONST[0] (the viewport rows of a vertex shader)
  uint32_t constant_rows_ = 0;                 // CONST rows read (the highest + 1)
  uint32_t ubo_rows_ = 0;
  uint32_t attributes_ = 0;                    // attribute records used (the highest + 1)
  uint32_t attributes_used_ = 0;               // IN[k] fetched
  uint32_t varyings_ = 0;                      // varying records used (the highest + 1)
  uint32_t samplers_used_ = 0;
  uint32_t flags_ = 0;
  uint32_t color_outputs_ = 0;
  uint32_t pool_low_ = 0, pool_high_ = 0;      // the allocatable registers
  bool ended_ = false;
};

uint16_t Compiler::vreg(uint8_t size) {
  if (vregs_.count() >= kNoVreg) [[unlikely]] {
    (void)fail(ShaderError::TooLarge, "more than 65534 virtual registers");
    return kNoVreg;
  }
  if (!vregs_.push_back(size)) [[unlikely]] {
    (void)oom();
    return kNoVreg;
  }
  return static_cast<uint16_t>(vregs_.count() - 1);
}

bool Compiler::alu(uint8_t code, Opnd d, Opnd a, Opnd b, bool sat, bool keep_high) {
  if (sat && integer_result(code)) {
    Opnd t;
    if (!fresh(&t) || !alu(code, t, a, b, false, keep_high)) [[unlikely]] return false;
    return alu(opc::kFmov, d, t, Opnd(), true);
  }
  MInst m;
  m.op = MOp::Alu;
  m.code = code;
  m.dst = d;
  m.src[0] = a;
  m.src[1] = b;
  m.sat = sat;
  m.keep_high = keep_high;
  return push(m);
}

bool Compiler::select(Opnd d, Opnd m, Opnd t, Opnd f, bool sat) {
  Opnd x, y;
  if (!fresh(&x) || !fresh(&y)) [[unlikely]] return false;
  if (!alu(opc::kIxor, x, t, f) || !alu(opc::kIand, y, x, m)) [[unlikely]] return false;
  if (!sat) return alu(opc::kIxor, d, f, y);
  Opnd r;
  if (!fresh(&r) || !alu(opc::kIxor, r, f, y)) [[unlikely]] return false;
  return alu(opc::kFmov, d, r, Opnd(), true);
}

// ---- TGSI operands

bool Compiler::temp_component(uint32_t index, uint32_t comp, Opnd* o) {
  if (index >= s_.temps || index >= TgsiShader::kMaxTemps) [[unlikely]] return fail(ShaderError::BadArgument, "a TEMP that is not declared");
  uint16_t& v = temps_[index * 4 + (comp & 3)];
  if (v == kNoVreg) {
    v = vreg(1);
    if (v == kNoVreg) [[unlikely]] return false;
  }
  *o = reg(v);
  return true;
}

bool Compiler::read(const TgsiSrc& s, uint32_t lane, Opnd* o) {
  const uint32_t comp = s.swizzle[lane & 3] & 3u;
  switch (s.file) {
    case TgsiFile::Temp:
      if (!temp_component(s.index, comp, o)) [[unlikely]] return false;
      break;
    case TgsiFile::In:
      if (s.index >= s_.inputs || s.index >= TgsiShader::kMaxInputs) [[unlikely]] return fail(ShaderError::BadArgument, "an IN that is not declared");
      if (in_[s.index] == kNoVreg) [[unlikely]] return fail(ShaderError::BadArgument, "an input that was not loaded");
      *o = reg(in_[s.index], static_cast<uint8_t>(comp));
      break;
    case TgsiFile::Const: {
      if (s.index >= s_.consts || s.index >= TgsiShader::kMaxConsts) [[unlikely]] return fail(ShaderError::BadArgument, "a CONST that is not declared");
      if (s.index < pushed_const_rows_) {
        Opnd u;
        u.kind = Kind::Push;
        u.index = static_cast<uint16_t>(push_base_ + s.index);
        u.comp = static_cast<uint8_t>(comp);
        *o = u;
      } else {
        uint16_t& cached = ubo_cache_[s.index];
        if (cached == kNoVreg) {
          Opnd b;
          if (!block(&b)) [[unlikely]] return false;
          MInst m;
          m.op = MOp::LdUbo;
          m.dst = b;
          m.index = s.index;
          if (!push(m)) [[unlikely]] return false;
          cached = b.index;
          ubo_rows_ = ubo_rows_ > s.index + 1u ? ubo_rows_ : s.index + 1u;
          flags_ |= midgard_target::kFlagUbo;
        }
        *o = reg(cached, static_cast<uint8_t>(comp));
      }
      break;
    }
    case TgsiFile::Imm:
      if (s.index >= s_.immediates.count()) [[unlikely]] return fail(ShaderError::BadArgument, "an IMM that is not declared");
      *o = constant(immediate_bits(s_.immediates[s.index], comp));
      break;
    default:
      return fail(ShaderError::BadArgument, "a source register file the Midgard back end does not read");
  }
  o->neg = s.negate;
  o->abs = s.absolute;
  return true;
}

bool Compiler::dst(const TgsiDst& d, uint32_t comp, Opnd* o) {
  if (d.file == TgsiFile::Temp) return temp_component(d.index, comp, o);
  if (d.file == TgsiFile::Out) {
    if (d.index >= s_.outputs || d.index >= TgsiShader::kMaxOutputs) [[unlikely]] return fail(ShaderError::BadArgument, "an OUT that is not declared");
    *o = reg(out_regs_[d.index], static_cast<uint8_t>(comp));
    return true;
  }
  return fail(ShaderError::BadArgument, "a destination register file the Midgard back end does not write");
}

bool Compiler::fplain(Opnd* o) {
  if (!o->neg && !o->abs) return true;
  Opnd t;
  if (!fresh(&t) || !alu(opc::kFmov, t, *o)) [[unlikely]] return false;
  *o = t;
  return true;
}

bool Compiler::iplain(Opnd* o) {
  if (!o->neg && !o->abs) return true;
  Opnd v = *o;
  const bool neg = v.neg;
  v.neg = v.abs = false;
  if (o->abs) {
    Opnd n, t;
    if (!fresh(&n) || !fresh(&t) || !alu(opc::kIsub, n, constant(0), v) || !alu(opc::kImax, t, v, n)) [[unlikely]] return false;
    v = t;
  }
  if (neg) {
    Opnd t;
    if (!fresh(&t) || !alu(opc::kIsub, t, constant(0), v)) [[unlikely]] return false;
    v = t;
  }
  *o = v;
  return true;
}

// ---- declarations, inputs and outputs

bool Compiler::declarations() {
  if (!temps_.reserve(kFixedTemps)) [[unlikely]] return oom();
  for (uint32_t k = 0; k < kFixedTemps; ++k)
    if (!temps_.push_back(kNoVreg)) [[unlikely]] return oom();
  for (uint16_t& v : in_) v = kNoVreg;
  for (uint16_t& v : out_regs_) v = kNoVreg;
  for (uint16_t& v : ubo_cache_) v = kNoVreg;
  if (s_.inputs > TgsiShader::kMaxInputs || s_.outputs > TgsiShader::kMaxOutputs) [[unlikely]] return fail(ShaderError::BadArgument, "more registers than declared");
  push_base_ = s_.fragment ? 0 : midgard_uniform::kViewportRows;
  for (uint32_t k = 0; k < s_.outputs; ++k) {
    out_regs_[k] = vreg(4);
    if (out_regs_[k] == kNoVreg) [[unlikely]] return false;
  }
  bool kills = false;
  for (const TgsiInst& i : s_.instructions) {
    for (uint32_t k = 0; k < i.src_count && k < 3; ++k) {
      const TgsiSrc& src = i.src[k];
      if (src.file == TgsiFile::In && src.index < TgsiShader::kMaxInputs) in_used_[src.index] = true;
      if (src.file == TgsiFile::Const && src.index < TgsiShader::kMaxConsts) constant_rows_ = constant_rows_ > src.index + 1u ? constant_rows_ : src.index + 1u;
    }
    kills = kills || i.op == TgsiOp::Kill || i.op == TgsiOp::KillIf;
  }
  if (kills && s_.fragment) {
    kill_flag_ = vreg(1);
    if (kill_flag_ == kNoVreg || !alu(opc::kImov, reg(kill_flag_), constant(0))) [[unlikely]] return false;
  }
  return true;
}

bool Compiler::prologue() {
  for (uint32_t k = 0; k < s_.inputs; ++k) {
    if (!in_used_[k]) continue;
    const TgsiSemantic sem = s_.input_semantic[k];
    Opnd b;
    if (!block(&b)) [[unlikely]] return false;
    in_[k] = b.index;
    MInst m;
    m.dst = b;
    if (!s_.fragment) {
      m.op = MOp::LdAttr;
      if (sem == TgsiSemantic::VertexId || sem == TgsiSemantic::Instance) {
        m.code = ldst::kLdAttr32u;
        m.index = sem == TgsiSemantic::VertexId ? midgard_link::kVertexIdAttribute : midgard_link::kInstanceIdAttribute;
      } else {
        if (k >= midgard_link::kMaxAttributes) [[unlikely]] return fail(ShaderError::TooLarge, "a vertex attribute beyond IN[15]");
        m.code = ldst::kLdAttr32;
        m.index = k;
        attributes_used_ |= 1u << k;
      }
      attributes_ = attributes_ > m.index + 1 ? attributes_ : m.index + 1;
      if (!push(m)) [[unlikely]] return false;
      continue;
    }
    m.op = MOp::LdVary;
    mg::VaryingParameters p;
    if (sem == TgsiSemantic::Position) {
      m.code = ldst::kLdVary32;
      m.index = midgard_link::kPositionVarying;
      p.perspective = false;
      flags_ |= midgard_target::kFlagFragCoord;
    } else if (sem == TgsiSemantic::Face) {
      m.code = ldst::kLdVary32i;
      m.index = midgard_link::kFrontFacingVarying;
      p.perspective = false;
      p.flat = true;
      flags_ |= midgard_target::kFlagFrontFacing;
    } else {
      const Optional<uint32_t> location = midgard_varying_index(sem, s_.input_semantic_index[k]);
      if (!location.has_value()) [[unlikely]] {
        return fail(ShaderError::Unsupported, "a fragment input the Midgard back end does not link (GENERIC[0..31], COLOR[0..1], FOG, POSITION, FACE)");
      }
      m.code = ldst::kLdVary32;
      m.index = midgard_link::kFirstLinkedVarying + location.value();
      p.flat = s_.input_flat[k];
      p.perspective = !s_.input_flat[k];
    }
    const Optional<uint32_t> params = mg::pack_varying_parameters(p);
    if (!params.has_value()) [[unlikely]] return fail(ShaderError::Unsupported, "internal: varying parameters out of range");
    m.aux = params.value();
    varyings_ = varyings_ > m.index + 1 ? varyings_ : m.index + 1;
    if (!push(m)) [[unlikely]] return false;
    if (sem == TgsiSemantic::Face) {
      // x: +1.0 when the record reads nonzero (front-facing), else -1.0; y, z, w: 0.
      Opnd face, mask;
      if (!block(&face) || !fresh(&mask)) [[unlikely]] return false;
      if (!alu(opc::kIne, mask, reg(b.index, 0), constant(0)) || !select(reg(face.index, 0), mask, constant(kFloatOne), constant(kFloatMinusOne), false))
        [[unlikely]] {
        return false;
      }
      for (uint8_t c = 1; c < 4; ++c)
        if (!alu(opc::kImov, reg(face.index, c), constant(0))) [[unlikely]] return false;
      in_[k] = face.index;
    }
  }
  return true;
}

bool Compiler::vertex_epilogue() {
  // Exactly one POSITION (the tiler needs it), and each varying record written once.
  uint64_t records = 0;
  for (uint32_t k = 0; k < s_.outputs; ++k) {
    const TgsiSemantic sem = s_.output_semantic[k];
    uint32_t record = 0;
    if (sem == TgsiSemantic::Position) {
      record = midgard_link::kPositionVarying;
    } else if (sem == TgsiSemantic::PointSize) {
      record = midgard_link::kPointSizeVarying;
    } else {
      const Optional<uint32_t> location = midgard_varying_index(sem, s_.output_semantic_index[k]);
      if (!location.has_value()) continue;   // refused below
      record = midgard_link::kFirstLinkedVarying + location.value();
    }
    if (records >> record & 1) [[unlikely]] return fail(ShaderError::BadArgument, "two vertex outputs with the same semantic");
    records |= uint64_t{1} << record;
  }
  if (!(records & 1)) [[unlikely]] return fail(ShaderError::BadArgument, "a vertex shader without a POSITION output");
  for (uint32_t k = 0; k < s_.outputs; ++k) {
    const TgsiSemantic sem = s_.output_semantic[k];
    const Opnd o = reg(out_regs_[k]);
    MInst m;
    m.op = MOp::StVary;
    m.code = ldst::kStVary32;
    if (sem == TgsiSemantic::Position) {
      // Section 11.4 of MaliMidgard.md: the tiler reads transformed positions.
      Opnd rw, p;
      if (!fresh(&rw) || !block(&p)) [[unlikely]] return false;
      if (!alu(opc::kFrcp, rw, reg(o.index, 3))) [[unlikely]] return false;
      for (uint8_t c = 0; c < 3; ++c) {
        Opnd q, s;
        if (!fresh(&q) || !fresh(&s)) [[unlikely]] return false;
        Opnd scale, offset;
        scale.kind = offset.kind = Kind::Push;
        scale.index = 0;
        offset.index = 1;
        scale.comp = offset.comp = c;
        if (!alu(opc::kFmul, q, reg(o.index, c), rw) || !alu(opc::kFmul, s, q, scale) || !alu(opc::kFadd, reg(p.index, c), s, offset)) [[unlikely]] {
          return false;
        }
      }
      if (!alu(opc::kImov, reg(p.index, 3), rw)) [[unlikely]] return false;
      m.src[0] = p;
      m.index = midgard_link::kPositionVarying;
    } else if (sem == TgsiSemantic::PointSize) {
      m.src[0] = o;
      m.mask = 1;
      m.index = midgard_link::kPointSizeVarying;
      flags_ |= midgard_target::kFlagPointSize;
    } else {
      const Optional<uint32_t> location = midgard_varying_index(sem, s_.output_semantic_index[k]);
      if (!location.has_value()) [[unlikely]] {
        return fail(ShaderError::Unsupported, "a vertex output the Midgard back end does not link (POSITION, PSIZE, GENERIC[0..31], COLOR[0..1], FOG)");
      }
      m.src[0] = o;
      m.index = midgard_link::kFirstLinkedVarying + location.value();
    }
    varyings_ = varyings_ > m.index + 1 ? varyings_ : m.index + 1;
    if (!push(m)) [[unlikely]] return false;
  }
  return true;
}

bool Compiler::fragment_epilogue() {
  // The deferred discard (section 7.5): KILL and KILL_IF set the flag; the thread is discarded once, after the last texture operation.
  if (kill_flag_ != kNoVreg) {
    MInst m;
    m.op = MOp::Discard;
    m.src[0] = reg(kill_flag_);
    if (!push(m)) [[unlikely]] return false;
    flags_ |= midgard_target::kFlagDiscards;
  }
  int32_t colour[8];
  for (int32_t& c : colour) c = -1;
  int32_t depth = -1;
  for (uint32_t k = 0; k < s_.outputs; ++k) {
    const TgsiSemantic sem = s_.output_semantic[k];
    const uint32_t index = s_.output_semantic_index[k];
    if (sem == TgsiSemantic::Color && index < 8) {
      if (colour[index] >= 0) [[unlikely]] return fail(ShaderError::BadArgument, "two fragment outputs with the same COLOR index");
      colour[index] = static_cast<int32_t>(k);
    } else if (sem == TgsiSemantic::Position && index == 0) {
      if (depth >= 0) [[unlikely]] return fail(ShaderError::BadArgument, "two depth outputs");
      depth = static_cast<int32_t>(k);
    } else {
      return fail(ShaderError::Unsupported, "a fragment output the Midgard back end does not write (COLOR[0..7], POSITION)");
    }
  }
  if (s_.color0_writes_all_cbufs && colour[0] >= 0) {
    const uint32_t targets = options_.color_targets < 8 ? options_.color_targets : 8;
    for (uint32_t t = 1; t < 8; ++t) colour[t] = t < targets ? colour[0] : -1;
    if (targets == 0) colour[0] = -1;
  }
  if (depth >= 0) {
    if (!alu(opc::kImov, fixed(mg::abi::kWriteoutRegister, mg::abi::kDepthComponent), reg(out_regs_[depth], 2))) [[unlikely]] return false;
    flags_ |= midgard_target::kFlagWritesDepth;
  }
  bool wrote = false;
  for (uint32_t t = 0; t < 8; ++t) {
    if (colour[t] < 0) continue;
    color_outputs_ |= 1u << t;
    MInst c;
    c.op = MOp::Copy4;
    c.dst = fixed(mg::abi::kColourRegister);
    c.src[0] = reg(out_regs_[colour[t]]);
    if (!push(c)) [[unlikely]] return false;
    const Optional<uint16_t> argument = mg::abi::writeout_argument(t, 0);
    if (!argument.has_value()) [[unlikely]] return fail(ShaderError::Unsupported, "internal: writeout argument");
    MInst w;
    w.op = MOp::Writeout;
    w.index = argument.value();
    if (!push(w)) [[unlikely]] return false;
    wrote = true;
  }
  if (!wrote && depth >= 0) {
    MInst w;
    w.op = MOp::Writeout;
    w.index = mg::abi::kDepthStencilOnlyArgument;
    if (!push(w)) [[unlikely]] return false;
  }
  return true;
}

bool Compiler::epilogue() {
  if (!ifs_.empty()) [[unlikely]] return fail(ShaderError::Parse, "IF without ENDIF");
  ended_ = true;
  return s_.fragment ? fragment_epilogue() : vertex_epilogue();
}

// ---- instructions

bool Compiler::instruction(const TgsiInst& i) {
  line_ = i.line;
  if (ended_) [[unlikely]] return fail(ShaderError::Parse, "an instruction after END");
  switch (i.op) {
    case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl: return texture(i);
    case TgsiOp::Rcp: case TgsiOp::Rsq: case TgsiOp::Sqrt: case TgsiOp::Ex2: case TgsiOp::Lg2: case TgsiOp::Pow: case TgsiOp::Sin: case TgsiOp::Cos:
      return scalar(i);
    case TgsiOp::Dp2: return dot(i, 2);
    case TgsiOp::Dp3: return dot(i, 3);
    case TgsiOp::Dp4: return dot(i, 4);
    case TgsiOp::Xpd: return cross(i);
    case TgsiOp::Kill: case TgsiOp::KillIf: return kill(i);
    case TgsiOp::If: case TgsiOp::Uif: case TgsiOp::Else: case TgsiOp::EndIf: return control(i);
    case TgsiOp::End: return epilogue();
    default: return componentwise(i);
  }
}

// Whether the destination is also one of the sources (then the lanes are computed into temporaries first).
bool aliases(const TgsiInst& i) {
  for (uint32_t k = 0; k < i.src_count && k < 3; ++k)
    if (i.src[k].file == i.dst.file && i.src[k].index == i.dst.index && (i.dst.file == TgsiFile::Temp || i.dst.file == TgsiFile::Out)) return true;
  return false;
}

bool Compiler::componentwise(const TgsiInst& i) {
  const bool alias = aliases(i);
  Opnd results[4];
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(i.dst.mask >> c & 1)) continue;
    Opnd d;
    if (alias) {
      if (!fresh(&d)) [[unlikely]] return false;
    } else if (!dst(i.dst, c, &d)) [[unlikely]] {
      return false;
    }
    if (!lane(i, c, d, i.dst.saturate)) [[unlikely]] return false;
    results[c] = d;
  }
  if (!alias) return true;
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(i.dst.mask >> c & 1)) continue;
    Opnd d;
    if (!dst(i.dst, c, &d) || !alu(opc::kImov, d, results[c])) [[unlikely]] return false;
  }
  return true;
}

bool Compiler::lane(const TgsiInst& i, uint32_t c, Opnd d, bool sat) {
  Opnd a, b, e;
  if (i.src_count > 0 && !read(i.src[0], c, &a)) [[unlikely]] return false;
  if (i.src_count > 1 && !read(i.src[1], c, &b)) [[unlikely]] return false;
  if (i.src_count > 2 && !read(i.src[2], c, &e)) [[unlikely]] return false;
  const auto t1 = [&](Opnd* t) { return fresh(t); };
  switch (i.op) {
    case TgsiOp::Mov:
      if (!a.neg && !a.abs && !sat) return alu(opc::kImov, d, a);
      return alu(opc::kFmov, d, a, Opnd(), sat);
    case TgsiOp::Add: return alu(opc::kFadd, d, a, b, sat);
    case TgsiOp::Sub: return alu(opc::kFadd, d, a, negated(b), sat);
    case TgsiOp::Mul: return alu(opc::kFmul, d, a, b, sat);
    case TgsiOp::Mad: {   // MaliShaderIsa.md gives FMA no third source field: a multiply, then an add
      Opnd t;
      if (!t1(&t) || !alu(opc::kFmul, t, a, b)) [[unlikely]] return false;
      return alu(opc::kFadd, d, t, e, sat);
    }
    case TgsiOp::Div: {
      Opnd t;
      if (!t1(&t) || !alu(opc::kFrcp, t, b)) [[unlikely]] return false;
      return alu(opc::kFmul, d, a, t, sat);
    }
    case TgsiOp::Lrp: {   // a * (b - c) + c
      Opnd t, u;
      if (!t1(&t) || !t1(&u) || !alu(opc::kFadd, t, b, negated(e)) || !alu(opc::kFmul, u, a, t)) [[unlikely]] return false;
      return alu(opc::kFadd, d, u, e, sat);
    }
    case TgsiOp::Max: return alu(opc::kFmax, d, a, b, sat);
    case TgsiOp::Min: return alu(opc::kFmin, d, a, b, sat);
    case TgsiOp::Abs:
      a.abs = true;
      a.neg = false;
      return alu(opc::kFmov, d, a, Opnd(), sat);
    case TgsiOp::Neg: return alu(opc::kFmov, d, negated(a), Opnd(), sat);
    case TgsiOp::Frc: {   // a - floor(a)
      Opnd t;
      if (!t1(&t) || !alu(opc::kFfloor, t, a)) [[unlikely]] return false;
      return alu(opc::kFadd, d, a, negated(t), sat);
    }
    case TgsiOp::Flr: return alu(opc::kFfloor, d, a, Opnd(), sat);
    case TgsiOp::Ceil: return alu(opc::kFceil, d, a, Opnd(), sat);
    case TgsiOp::Trunc: return alu(opc::kFtrunc, d, a, Opnd(), sat);
    case TgsiOp::Round: return alu(opc::kFroundEven, d, a, Opnd(), sat);
    case TgsiOp::Ssg: {   // (0 < a) - (a < 0), each as 1.0 or 0.0
      Opnd gt, lt, g, l;
      if (!t1(&gt) || !t1(&lt) || !t1(&g) || !t1(&l)) [[unlikely]] return false;
      if (!alu(opc::kFlt, gt, constant(0), a) || !alu(opc::kFlt, lt, a, constant(0)) || !alu(opc::kIand, g, gt, constant(kFloatOne)) ||
          !alu(opc::kIand, l, lt, constant(kFloatOne))) [[unlikely]] {
        return false;
      }
      return alu(opc::kFadd, d, g, negated(l), sat);
    }
    case TgsiOp::Cmp: {   // a < 0 ? b : c
      Opnd m;
      if (!t1(&m) || !alu(opc::kFlt, m, a, constant(0)) || !fplain(&b) || !fplain(&e)) [[unlikely]] return false;
      return select(d, m, b, e, sat);
    }
    case TgsiOp::Seq: case TgsiOp::Sne: case TgsiOp::Sge: case TgsiOp::Slt: case TgsiOp::Sgt: case TgsiOp::Sle:
    case TgsiOp::Fseq: case TgsiOp::Fsne: case TgsiOp::Fslt: case TgsiOp::Fsge: {
      uint8_t code = opc::kFeq;
      Opnd x = a, y = b;
      switch (i.op) {
        case TgsiOp::Seq: case TgsiOp::Fseq: code = opc::kFeq; break;
        case TgsiOp::Sne: case TgsiOp::Fsne: code = opc::kFne; break;
        case TgsiOp::Slt: case TgsiOp::Fslt: code = opc::kFlt; break;
        case TgsiOp::Sle: code = opc::kFle; break;
        case TgsiOp::Sgt: code = opc::kFlt; x = b; y = a; break;
        default: code = opc::kFle; x = b; y = a; break;   // Sge, Fsge: b <= a
      }
      const bool mask_result = i.op == TgsiOp::Fseq || i.op == TgsiOp::Fsne || i.op == TgsiOp::Fslt || i.op == TgsiOp::Fsge;
      if (mask_result) return alu(code, d, x, y, sat);
      Opnd m;
      if (!t1(&m) || !alu(code, m, x, y)) [[unlikely]] return false;
      return alu(opc::kIand, d, m, constant(kFloatOne), sat);
    }
    case TgsiOp::F2i: return alu(opc::kF2iRtz, d, a, Opnd(), sat);   // a float source: the float modifiers apply
    case TgsiOp::F2u: return alu(opc::kF2uRtz, d, a, Opnd(), sat);
    default:
      break;
  }
  // Integer operations: the TGSI modifiers are integer negation and absolute value.
  if (i.src_count > 0 && !iplain(&a)) [[unlikely]] return false;
  if (i.src_count > 1 && !iplain(&b)) [[unlikely]] return false;
  if (i.src_count > 2 && !iplain(&e)) [[unlikely]] return false;
  switch (i.op) {
    case TgsiOp::Useq: return alu(opc::kIeq, d, a, b, sat);
    case TgsiOp::Usne: return alu(opc::kIne, d, a, b, sat);
    case TgsiOp::Uslt: return alu(opc::kUlt, d, a, b, sat);
    case TgsiOp::Usge: return alu(opc::kUle, d, b, a, sat);
    case TgsiOp::Islt: return alu(opc::kIlt, d, a, b, sat);
    case TgsiOp::Isge: return alu(opc::kIle, d, b, a, sat);
    case TgsiOp::Uadd: return alu(opc::kIadd, d, a, b, sat);
    case TgsiOp::Umul: return alu(opc::kImul, d, a, b, sat);
    case TgsiOp::UmulHi:   // the 64-bit product of the zero-extended sources, high half kept (section 7.3 output modifier 3)
      a.zext = b.zext = true;
      return alu(opc::kImul, d, a, b, sat, true);
    case TgsiOp::Umad: {
      Opnd t;
      if (!t1(&t) || !alu(opc::kImul, t, a, b)) [[unlikely]] return false;
      return alu(opc::kIadd, d, t, e, sat);
    }
    case TgsiOp::Ineg: return alu(opc::kIsub, d, constant(0), a, sat);
    case TgsiOp::Imax: return alu(opc::kImax, d, a, b, sat);
    case TgsiOp::Imin: return alu(opc::kImin, d, a, b, sat);
    case TgsiOp::Umax: return alu(opc::kUmax, d, a, b, sat);
    case TgsiOp::Umin: return alu(opc::kUmin, d, a, b, sat);
    case TgsiOp::And: return alu(opc::kIand, d, a, b, sat);
    case TgsiOp::Or: return alu(opc::kIor, d, a, b, sat);
    case TgsiOp::Xor: return alu(opc::kIxor, d, a, b, sat);
    case TgsiOp::Not: return alu(opc::kIxor, d, a, constant(0xFFFFFFFFu), sat);
    case TgsiOp::Shl: case TgsiOp::Ushr: case TgsiOp::Ishr: {   // TGSI shifts by the low five bits of the count
      Opnd n;
      if (!t1(&n) || !alu(opc::kIand, n, b, constant(31))) [[unlikely]] return false;
      const uint8_t code = i.op == TgsiOp::Shl ? opc::kIshl : i.op == TgsiOp::Ushr ? opc::kIlsr : opc::kIasr;
      return alu(code, d, a, n, sat);
    }
    case TgsiOp::I2f: return alu(opc::kI2fRte, d, a, Opnd(), sat);
    case TgsiOp::U2f: return alu(opc::kU2fRte, d, a, Opnd(), sat);
    case TgsiOp::Ucmp: {   // a != 0 ? b : c
      Opnd m;
      if (!t1(&m) || !alu(opc::kIne, m, a, constant(0))) [[unlikely]] return false;
      return select(d, m, b, e, sat);
    }
    default:
      return fail(ShaderError::Unsupported, "an instruction the Midgard back end does not know");
  }
}

// RCP, RSQ, SQRT, EX2, LG2, POW, SIN, COS: one value from the x components, written to every enabled component. The transcendental unit (VLUT)
// computes each lane on its own.
bool Compiler::scalar(const TgsiInst& i) {
  Opnd a, r;
  if (!read(i.src[0], 0, &a) || !fresh(&r)) [[unlikely]] return false;
  switch (i.op) {
    case TgsiOp::Rcp:
      if (!alu(opc::kFrcp, r, a)) [[unlikely]] return false;
      break;
    case TgsiOp::Rsq:   // 1 / sqrt(|a|)
      a.abs = true;
      a.neg = false;
      if (!alu(opc::kFrsqrt, r, a)) [[unlikely]] return false;
      break;
    case TgsiOp::Sqrt:
      if (!alu(opc::kFsqrt, r, a)) [[unlikely]] return false;
      break;
    case TgsiOp::Ex2:
      if (!alu(opc::kFexp2, r, a)) [[unlikely]] return false;
      break;
    case TgsiOp::Lg2:
      if (!alu(opc::kFlog2, r, a)) [[unlikely]] return false;
      break;
    case TgsiOp::Pow: {   // exp2(b * log2(a))
      Opnd b, l, m;
      if (!read(i.src[1], 0, &b) || !fresh(&l) || !fresh(&m)) [[unlikely]] return false;
      if (!alu(opc::kFlog2, l, a) || !alu(opc::kFmul, m, b, l) || !alu(opc::kFexp2, r, m)) [[unlikely]] return false;
      break;
    }
    case TgsiOp::Sin: case TgsiOp::Cos: {   // FSINPI and FCOSPI take the angle in units of pi
      Opnd t;
      if (!fresh(&t) || !alu(opc::kFmul, t, a, constant(kInvPi)) || !alu(i.op == TgsiOp::Sin ? opc::kFsinpi : opc::kFcospi, r, t)) [[unlikely]] {
        return false;
      }
      break;
    }
    default:
      return fail(ShaderError::Unsupported, "an instruction the Midgard back end does not know");
  }
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(i.dst.mask >> c & 1)) continue;
    Opnd d;
    if (!dst(i.dst, c, &d) || !copy(d, r, i.dst.saturate)) [[unlikely]] return false;
  }
  return true;
}

bool Compiler::dot(const TgsiInst& i, uint32_t n) {
  Opnd acc;
  for (uint32_t c = 0; c < n; ++c) {
    Opnd a, b, p;
    if (!read(i.src[0], c, &a) || !read(i.src[1], c, &b) || !fresh(&p) || !alu(opc::kFmul, p, a, b)) [[unlikely]] return false;
    if (c == 0) {
      acc = p;
      continue;
    }
    Opnd s;
    if (!fresh(&s) || !alu(opc::kFadd, s, acc, p)) [[unlikely]] return false;
    acc = s;
  }
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(i.dst.mask >> c & 1)) continue;
    Opnd d;
    if (!dst(i.dst, c, &d) || !copy(d, acc, i.dst.saturate)) [[unlikely]] return false;
  }
  return true;
}

bool Compiler::cross(const TgsiInst& i) {
  static constexpr uint8_t kNext[3] = {1, 2, 0}, kAfter[3] = {2, 0, 1};
  Opnd r[4];
  for (uint32_t c = 0; c < 3; ++c) {
    Opnd ay, bz, az, by, p, q;
    if (!read(i.src[0], kNext[c], &ay) || !read(i.src[1], kAfter[c], &bz) || !read(i.src[0], kAfter[c], &az) || !read(i.src[1], kNext[c], &by)) [[unlikely]] {
      return false;
    }
    if (!fresh(&p) || !fresh(&q) || !fresh(&r[c])) [[unlikely]] return false;
    if (!alu(opc::kFmul, p, ay, bz) || !alu(opc::kFmul, q, az, by) || !alu(opc::kFadd, r[c], p, negated(q))) [[unlikely]] return false;
  }
  r[3] = constant(kFloatOne);
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(i.dst.mask >> c & 1)) continue;
    Opnd d;
    if (!dst(i.dst, c, &d) || !copy(d, r[c], i.dst.saturate)) [[unlikely]] return false;
  }
  return true;
}

// TEX and TXB (section 7.7): the coordinates (and the bias in w) are moved into the texture input register, the result is read from the texture
// output register.
bool Compiler::texture(const TgsiInst& i) {
  if (i.op == TgsiOp::Txl) [[unlikely]] {
    return fail(ShaderError::Unsupported, "TXL: MaliShaderIsa.md does not say how a texture word tells an explicit LOD from a bias");
  }
  if (i.op == TgsiOp::Txb && !s_.fragment) [[unlikely]] return fail(ShaderError::Unsupported, "TXB in a vertex shader (no implicit LOD to bias)");
  if (i.sampler >= TgsiShader::kMaxSamplers || i.sampler >= s_.samplers) [[unlikely]] return fail(ShaderError::BadArgument, "a SAMP that is not declared");
  uint32_t format = 2, coords = 2;
  switch (s_.sampler_target[i.sampler]) {
    case TgsiShader::kTarget1D: format = 1; coords = 1; break;
    case TgsiShader::kTarget2D: format = 2; coords = 2; break;
    case TgsiShader::kTarget3D: format = 3; coords = 3; break;
    default:
      return fail(ShaderError::Unsupported, "a cube or array texture (the cube coordinate and array layer inputs are not in MaliShaderIsa.md)");
  }
  const bool aliasing = (gpu_.quirks & quirk::kInterpipeRegAliasing) != 0;
  const uint8_t in_reg = aliasing ? 26 : kTextureInput;
  const uint8_t out_reg = aliasing ? 1 : kTextureOutput;
  for (uint32_t c = 0; c < coords; ++c) {
    Opnd a;
    if (!read(i.src[0], c, &a)) [[unlikely]] return false;
    if (!(a.neg || a.abs ? alu(opc::kFmov, fixed(in_reg, static_cast<uint8_t>(c)), a) : alu(opc::kImov, fixed(in_reg, static_cast<uint8_t>(c)), a)))
      [[unlikely]] {
      return false;
    }
  }
  const bool bias = i.op == TgsiOp::Txb;
  if (bias) {
    Opnd w;
    if (!read(i.src[0], 3, &w) || !alu(w.neg || w.abs ? opc::kFmov : opc::kImov, fixed(in_reg, 3), w)) [[unlikely]] return false;
  }
  MInst t;
  t.op = MOp::Tex;
  t.index = i.sampler;
  t.aux = format;
  t.mask = bias ? 1 : 0;
  if (!push(t)) [[unlikely]] return false;
  samplers_used_ |= 1u << i.sampler;
  flags_ |= midgard_target::kFlagTextures;
  // The result goes through temporaries when the destination is also the coordinate source (TEX TEMP[0], TEMP[0], ...): the moves below read
  // the output register only, so no temporaries are needed.
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(i.dst.mask >> c & 1)) continue;
    Opnd d;
    if (!dst(i.dst, c, &d) || !copy(d, fixed(out_reg, static_cast<uint8_t>(c)), i.dst.saturate)) [[unlikely]] return false;
  }
  return true;
}

bool Compiler::kill(const TgsiInst& i) {
  if (!s_.fragment) [[unlikely]] return fail(ShaderError::BadArgument, "KILL in a vertex shader");
  const Opnd flag = reg(kill_flag_);
  if (i.op == TgsiOp::Kill) return alu(opc::kImov, flag, constant(0xFFFFFFFFu));
  for (uint32_t c = 0; c < 4; ++c) {
    Opnd a, m;
    if (!read(i.src[0], c, &a) || !fresh(&m) || !alu(opc::kFlt, m, a, constant(0)) || !alu(opc::kIor, flag, flag, m)) [[unlikely]] return false;
  }
  return true;
}

bool Compiler::control(const TgsiInst& i) {
  switch (i.op) {
    case TgsiOp::If: case TgsiOp::Uif: {
      Opnd a;
      if (!read(i.src[0], 0, &a)) [[unlikely]] return false;
      if (i.op == TgsiOp::Uif && !iplain(&a)) [[unlikely]] return false;
      IfFrame f;
      f.else_label = new_label();
      if (f.else_label == kNoLabel) [[unlikely]] return false;
      if (!ifs_.push_back(f)) [[unlikely]] return oom();
      MInst m;
      m.op = MOp::Branch;
      m.code = i.op == TgsiOp::If ? opc::kFne : opc::kIne;
      m.src[0] = a;
      m.label = f.else_label;
      return push(m);
    }
    case TgsiOp::Else: {
      if (ifs_.empty() || ifs_[ifs_.count() - 1].had_else) [[unlikely]] return fail(ShaderError::Parse, "ELSE without IF");
      IfFrame& f = ifs_[ifs_.count() - 1];
      f.endif_label = new_label();
      if (f.endif_label == kNoLabel) [[unlikely]] return false;
      f.had_else = true;
      MInst m;
      m.op = MOp::Jump;
      m.label = f.endif_label;
      if (!push(m)) [[unlikely]] return false;
      place(f.else_label);
      return true;
    }
    case TgsiOp::EndIf: {
      if (ifs_.empty()) [[unlikely]] return fail(ShaderError::Parse, "ENDIF without IF");
      const IfFrame f = ifs_[ifs_.count() - 1];
      (void)ifs_.remove_at(ifs_.count() - 1);
      place(f.had_else ? f.endif_label : f.else_label);
      return true;
    }
    default:
      return fail(ShaderError::Unsupported, "an instruction the Midgard back end does not know");
  }
}

// ---- code

// Operations whose virtual register result nothing reads are removed, until none is left.
void Compiler::remove_dead_code() {
  for (;;) {
    bool changed = false;
    List<uint8_t>& sizes = vregs_;   // the sizes are 1 or 4: the top bit marks a virtual register something reads
    for (uint8_t& v : sizes) v = static_cast<uint8_t>(v & 0x7F);
    for (const MInst& m : insts_) {
      if (m.removed) continue;
      for (const Opnd& o : m.src)
        if (o.kind == Kind::Vreg) sizes[o.index] = static_cast<uint8_t>(sizes[o.index] | 0x80);
    }
    for (MInst& m : insts_) {
      if (m.removed) continue;
      const bool value = m.op == MOp::Alu || m.op == MOp::LdAttr || m.op == MOp::LdVary || m.op == MOp::LdUbo || m.op == MOp::Copy4;
      if (!value || m.dst.kind != Kind::Vreg) continue;
      if ((sizes[m.dst.index] & 0x80) != 0) continue;
      m.removed = true;
      changed = true;
    }
    if (!changed) break;
  }
  for (uint8_t& v : vregs_) v = static_cast<uint8_t>(v & 0x7F);
}

bool Compiler::allocate() {
  if (!intervals_.reserve(vregs_.count())) [[unlikely]] return oom();
  for (uint64_t v = 0; v < vregs_.count(); ++v)
    if (!intervals_.push_back(Interval{})) [[unlikely]] return oom();
  List<uint16_t> order(allocator_);   // virtual registers by first mention
  int32_t position = 0;
  for (const MInst& m : insts_) {
    if (!m.removed) {
      const Opnd* mentions[3] = {&m.dst, &m.src[0], &m.src[1]};
      for (const Opnd* o : mentions) {
        if (o->kind != Kind::Vreg) continue;
        Interval& iv = intervals_[o->index];
        if (iv.start < 0) {
          iv.start = position;
          if (!order.push_back(o->index)) [[unlikely]] return oom();
        }
        iv.end = position;
      }
    }
    ++position;
  }
  // The end of the interval each lane of r0 to r23 holds (-1: free).
  int32_t lane_end[mg::abi::kRegisterFileRegisters][4];
  for (auto& r : lane_end)
    for (int32_t& l : r) l = -1;
  for (const uint16_t v : order) {
    Interval& iv = intervals_[v];
    const bool whole = vregs_[v] == 4;
    bool placed = false;
    if (whole) {
      for (uint32_t r = pool_low_; r < pool_high_ && !placed; ++r) {
        bool free = true;
        for (const int32_t l : lane_end[r]) free = free && l < iv.start;
        if (!free) continue;
        for (int32_t& l : lane_end[r]) l = iv.end;
        iv.reg = static_cast<uint8_t>(r);
        iv.lane = 0;
        placed = true;
      }
    } else {
      // A free lane of a register that is already partly in use first (the scalars pack four to a register), then any free lane.
      for (uint32_t pass = 0; pass < 2 && !placed; ++pass) {
        for (uint32_t r = pool_low_; r < pool_high_ && !placed; ++r) {
          bool busy = false;
          for (const int32_t l : lane_end[r]) busy = busy || l >= iv.start;
          if (pass == 0 && !busy) continue;
          for (uint8_t l = 0; l < 4 && !placed; ++l) {
            if (lane_end[r][l] >= iv.start) continue;
            lane_end[r][l] = iv.end;
            iv.reg = static_cast<uint8_t>(r);
            iv.lane = l;
            placed = true;
          }
        }
      }
    }
    if (!placed) [[unlikely]] {
      out_of_registers_ = true;
      return fail(ShaderError::TooLarge, "more values live at once than the work registers hold (spilling is not implemented)");
    }
  }
  return true;
}

bool Compiler::place_operand(const Opnd& o, uint8_t* r, uint8_t* l) const {
  switch (o.kind) {
    case Kind::Vreg: {
      const Interval& iv = intervals_[o.index];
      if (iv.start < 0) [[unlikely]] return false;
      *r = iv.reg;
      *l = static_cast<uint8_t>(vregs_[o.index] == 4 ? o.comp & 3 : iv.lane);
      return true;
    }
    case Kind::Fixed:
      *r = static_cast<uint8_t>(o.index);
      *l = static_cast<uint8_t>(o.comp & 3);
      return true;
    case Kind::Push: {
      const Optional<uint8_t> u = mg::abi::uniform_register(o.index, pushed_const_rows_ + push_base_);
      if (!u.has_value()) [[unlikely]] return false;
      *r = u.value();
      *l = static_cast<uint8_t>(o.comp & 3);
      return true;
    }
    default:
      return false;
  }
}

// The vector unit an opcode is placed on: VADD, else VMUL, else VLUT.
uint32_t unit_for(uint8_t code) {
  const mg::AluOpcode* op = mg::find_alu(code);
  const uint8_t units = op != nullptr ? op->units : 0;
  if ((units & mg::unit::kVadd) != 0) return mg::kVadd;
  if ((units & mg::unit::kVmul) != 0) return mg::kVmul;
  return mg::kVlut;
}

uint8_t replicate(uint8_t lane) { return static_cast<uint8_t>((lane & 3u) * 0x55u); }

bool Compiler::emit_alu(const MInst& m) {
  mg::Bundle b;
  b.kind = mg::BundleKind::Alu;
  mg::AluBundle& a = b.alu;
  const uint32_t u = unit_for(m.code);
  a.present[u] = true;
  mg::RegisterWord& w = a.regs[u];
  mg::VectorAlu& v = a.vector[u];
  v.op = m.code;
  v.reg_mode = mg::reg_mode::k32;
  v.shrink_mode = mg::shrink::kNone;
  if (integer_result(m.code)) {
    v.outmod = m.keep_high ? kOutmodKeepHigh : kOutmodKeepLow;
  } else {
    v.outmod = m.sat ? kOutmodSaturate : kOutmodNone;
  }
  uint8_t out_reg = 0, out_lane = 0;
  if (m.op == MOp::Copy4) {
    // A whole register: r0 from a colour block.
    uint8_t src_reg = 0, src_lane = 0;
    if (!place_operand(m.dst, &out_reg, &out_lane) || !place_operand(m.src[0], &src_reg, &src_lane)) [[unlikely]] {
      return fail(ShaderError::Unsupported, "internal: an operand without a register");
    }
    v.op = opc::kImov;
    v.outmod = kOutmodKeepLow;
    v.mask = 0xFF;
    w.src1_reg = kUnusedRegister;
    w.src2_reg = src_reg;
    w.out_reg = out_reg;
    v.src1 = mg::pack_vector_source(mg::VectorSource{}).value_or(0);
    v.src2 = mg::pack_vector_source(mg::VectorSource{}).value_or(0);
    return bundles_.push_back(b) || oom();
  }
  if (!place_operand(m.dst, &out_reg, &out_lane)) [[unlikely]] return fail(ShaderError::Unsupported, "internal: a result without a register");
  w.out_reg = out_reg;
  v.mask = static_cast<uint8_t>(3u << (2 * out_lane));
  // Sources: registers, uniform registers, or the embedded constants (r26, the constant picked by the swizzle).
  const bool fl = float_sources(m.code);
  uint32_t constants = 0;
  uint8_t regs[2] = {kUnusedRegister, kUnusedRegister};
  uint16_t fields[2] = {mg::pack_vector_source(mg::VectorSource{}).value_or(0), mg::pack_vector_source(mg::VectorSource{}).value_or(0)};
  const uint32_t operands = one_operand(m.code) ? 1 : 2;
  for (uint32_t s = 0; s < operands; ++s) {
    const Opnd& o = m.src[s];
    // The slot: a move's operand is source 2.
    const uint32_t slot = move_like(m.code) ? 1 : s;
    uint8_t r = 0, l = 0;
    if (o.kind == Kind::Const) {
      uint32_t k = 0;
      while (k < constants && a.constants[k] != o.bits) ++k;
      if (k == constants) {
        a.constants[constants++] = o.bits;
      }
      r = kConstantRegister;
      l = static_cast<uint8_t>(k);
      a.has_constants = true;
    } else if (!place_operand(o, &r, &l)) [[unlikely]] {
      return fail(ShaderError::Unsupported, "internal: a source without a register");
    }
    mg::VectorSource src;
    src.swizzle = replicate(l);
    if (fl) {
      src.mod = static_cast<uint8_t>((o.abs ? 1u : 0u) | (o.neg ? 2u : 0u));
    } else {
      src.mod = o.zext ? 1 : 0;
    }
    const Optional<uint16_t> packed = mg::pack_vector_source(src);
    if (!packed.has_value()) [[unlikely]] return fail(ShaderError::Unsupported, "internal: a source does not encode");
    regs[slot] = r;
    fields[slot] = packed.value();
  }
  w.src1_reg = regs[0];
  w.src2_reg = regs[1];
  v.src1 = fields[0];
  v.src2 = fields[1];
  return bundles_.push_back(b) || oom();
}

bool Compiler::emit_load_store(const MInst& m, mg::LoadStoreWord* w) const {
  mg::LoadStoreWord x;
  uint8_t r = 0, l = 0;
  if (!place_operand(m.op == MOp::StVary ? m.src[0] : m.dst, &r, &l)) [[unlikely]] return false;
  x.reg = r;
  x.mask = 0xF;
  x.swizzle = mg::kIdentitySwizzle;
  x.arg_reg = kZeroSelector;
  x.index_reg = kZeroSelector;
  switch (m.op) {
    case MOp::LdAttr:
      x.op = m.code;
      x.index_format = 1;   // automatic 32-bit conversion, primary table
      x.signed_offset = static_cast<int32_t>(m.index << 9);
      break;
    case MOp::LdVary:
      x.op = m.code;
      x.index_format = 3;   // automatic 32-bit conversion, secondary table
      x.signed_offset = static_cast<int32_t>(m.index << 9 | m.aux);
      break;
    case MOp::StVary:
      x.op = m.code;
      x.mask = m.mask;
      x.index_format = 3;
      x.signed_offset = static_cast<int32_t>(m.index << 9);
      break;
    case MOp::LdUbo: {
      x.op = ldst::kLdUbo128;
      mg::UboAddress a;
      a.immediate_index = true;
      a.index = midgard_link::kConstantUbo;
      a.byte_offset = m.index * 16;
      if (!mg::set_ubo_address(x, a)) [[unlikely]] return false;
      x.index_reg = kZeroSelector;
      break;
    }
    default:
      return false;
  }
  *w = x;
  return true;
}

bool Compiler::emit_control(const MInst& m) {
  mg::Bundle b;
  b.kind = mg::BundleKind::Alu;
  mg::AluBundle& a = b.alu;
  a.has_branch = true;
  if (m.op == MOp::Jump) {
    a.branch.op = mg::branch_op::kUnconditional;
    a.branch.call_mode = mg::call_mode::kJump;
    a.branch.cond = mg::cond::kAlways;
    if (!bundles_.push_back(b)) [[unlikely]] return oom();
    if (!fixups_.push_back(Fixup{static_cast<uint32_t>(bundles_.count() - 1), m.label})) [[unlikely]] return oom();
    return true;
  }
  if (m.op == MOp::Writeout) {
    // Section 11.2: SADD moves the argument into r1.z, VADD writes r1.w = r31.x + 0, and the writeout branch loops on its own bundle.
    a.writeout = (gpu_.quirks & quirk::kNoUpperAlu) == 0;
    a.present[mg::kSadd] = true;
    mg::RegisterWord& sr = a.regs[mg::kSadd];
    mg::ScalarAlu& s = a.scalar[mg::kSadd];
    sr.src1_reg = kUnusedRegister;
    sr.out_reg = mg::abi::kWriteoutRegister;
    sr.src2_imm = true;
    s.op = opc::kImov;
    s.src1 = mg::pack_scalar_source(mg::ScalarSource{}).value_or(0);
    mg::set_scalar_immediate(static_cast<uint16_t>(m.index), &sr.src2_reg, &s.src2);
    s.outmod = kOutmodKeepLow;
    s.output_full = true;
    s.output_component = mg::abi::kArgumentComponent * 2;
    a.present[mg::kVadd] = true;
    mg::RegisterWord& vr = a.regs[mg::kVadd];
    mg::VectorAlu& v = a.vector[mg::kVadd];
    vr.src1_reg = mg::kConditionRegister;
    vr.out_reg = mg::abi::kWriteoutRegister;
    vr.src2_imm = true;
    v.op = opc::kIadd;
    v.reg_mode = mg::reg_mode::k32;
    v.outmod = kOutmodKeepLow;
    v.mask = 0xC0;
    mg::VectorSource x;
    x.swizzle = replicate(0);
    v.src1 = mg::pack_vector_source(x).value_or(0);
    mg::set_vector_immediate(0, &vr.src2_reg, &v.src2);
    const Optional<uint8_t> tag = mg::alu_tag(a);
    const Optional<uint32_t> size = mg::alu_quadwords(a);
    if (!tag.has_value() || !size.has_value()) [[unlikely]] return fail(ShaderError::Unsupported, "internal: the writeout bundle does not fit");
    a.branch = mg::writeout_branch(tag.value(), mg::cond::kWrite0);
    a.branch.offset = -static_cast<int32_t>(size.value());
    return bundles_.push_back(b) || oom();
  }
  // Branch on a condition, Discard: VADD writes r31.w (mask 0xC0) in the bundle that branches on it (section 7.2).
  uint8_t r = 0, l = 0;
  if (!place_operand(m.src[0], &r, &l)) [[unlikely]] return fail(ShaderError::Unsupported, "internal: a condition without a register");
  const uint8_t code = m.op == MOp::Discard ? opc::kIne : m.code;
  a.present[mg::kVadd] = true;
  mg::RegisterWord& vr = a.regs[mg::kVadd];
  mg::VectorAlu& v = a.vector[mg::kVadd];
  vr.src1_reg = r;
  vr.src2_reg = kConstantRegister;
  vr.out_reg = mg::kConditionRegister;
  v.op = code;
  v.reg_mode = mg::reg_mode::k32;
  v.outmod = kOutmodKeepLow;
  v.mask = 0xC0;
  mg::VectorSource src;
  src.swizzle = replicate(l);
  if (float_sources(code)) src.mod = static_cast<uint8_t>((m.src[0].abs ? 1u : 0u) | (m.src[0].neg ? 2u : 0u));
  v.src1 = mg::pack_vector_source(src).value_or(0);
  v.src2 = mg::pack_vector_source(mg::VectorSource{0, mg::expand::kPassthrough, replicate(0)}).value_or(0);
  a.has_constants = true;
  if (m.op == MOp::Discard) {
    a.branch = mg::discard_branch(false, mg::cond::kTrue);
    return bundles_.push_back(b) || oom();
  }
  a.branch.op = mg::branch_op::kConditional;
  a.branch.call_mode = mg::call_mode::kJump;
  a.branch.cond = mg::cond::kFalse;
  if (!bundles_.push_back(b)) [[unlikely]] return oom();
  if (!fixups_.push_back(Fixup{static_cast<uint32_t>(bundles_.count() - 1), m.label})) [[unlikely]] return oom();
  return true;
}

bool is_load_store(MOp op) { return op == MOp::LdAttr || op == MOp::LdVary || op == MOp::StVary || op == MOp::LdUbo; }

bool Compiler::emit_bundles() {
  if (!bundle_of_inst_.reserve(insts_.count() + 1)) [[unlikely]] return oom();
  // Operations a label points at start a bundle (a load/store word is not paired across a label).
  List<uint8_t> labelled(allocator_);
  if (!labelled.reserve(insts_.count() + 1)) [[unlikely]] return oom();
  for (uint64_t k = 0; k <= insts_.count(); ++k)
    if (!labelled.push_back(0)) [[unlikely]] return oom();
  for (const uint32_t at : labels_)
    if (at <= insts_.count()) labelled[at] = 1;
  const bool vertex = !s_.fragment;
  for (uint64_t k = 0; k < insts_.count(); ++k) {
    if (!bundle_of_inst_.push_back(static_cast<uint32_t>(bundles_.count()))) [[unlikely]] return oom();
    const MInst& m = insts_[k];
    if (m.removed) continue;
    switch (m.op) {
      case MOp::Alu: case MOp::Copy4:
        if (!emit_alu(m)) [[unlikely]] return false;
        break;
      case MOp::LdAttr: case MOp::LdVary: case MOp::StVary: case MOp::LdUbo: {
        mg::Bundle b;
        b.kind = mg::BundleKind::LoadStore;
        if (!emit_load_store(m, &b.load_store.words[0])) [[unlikely]] return fail(ShaderError::Unsupported, "internal: a load/store word does not encode");
        // Pair with the next operation when it is a load/store word that neither reads nor writes this word's register.
        uint64_t n = k + 1;
        while (n < insts_.count() && insts_[n].removed && labelled[n] == 0) ++n;
        if (n < insts_.count() && labelled[n] == 0 && is_load_store(insts_[n].op)) {
          mg::LoadStoreWord second;
          if (!emit_load_store(insts_[n], &second)) [[unlikely]] return fail(ShaderError::Unsupported, "internal: a load/store word does not encode");
          if (second.reg != b.load_store.words[0].reg) {
            b.load_store.words[1] = second;
            for (uint64_t j = k + 1; j <= n; ++j)
              if (!bundle_of_inst_.push_back(static_cast<uint32_t>(bundles_.count()))) [[unlikely]] return oom();
            k = n;
          }
        }
        if (!bundles_.push_back(b)) [[unlikely]] return oom();
        break;
      }
      case MOp::Tex: {
        mg::Bundle b;
        b.kind = mg::BundleKind::Texture;
        mg::TextureWord& t = b.texture;
        t.tag = vertex ? 2 : 3;
        t.op = mg::tex_op::kNormal;
        t.mode = 1;
        t.exec = 3;
        t.format = static_cast<uint8_t>(m.aux);
        t.in_reg_full = true;
        t.in_reg_select = false;
        t.in_reg_swizzle = mg::kIdentitySwizzle;
        t.out_full = true;
        t.sampler_type = 1;
        t.out_reg_select = true;
        t.mask = 15;
        t.swizzle = mg::kIdentitySwizzle;
        t.out_of_order = 0;
        t.sampler_handle = static_cast<uint16_t>(m.index);
        t.texture_handle = static_cast<uint16_t>(m.index);
        if (m.mask != 0) {
          t.lod_register = true;
          t.bias = mg::pack_register_selector(mg::RegisterSelector{true, false, false, 3});
        }
        if (!bundles_.push_back(b)) [[unlikely]] return oom();
        break;
      }
      case MOp::Branch: case MOp::Jump: case MOp::Discard: case MOp::Writeout:
        if (!emit_control(m)) [[unlikely]] return false;
        break;
    }
  }
  if (!bundle_of_inst_.push_back(static_cast<uint32_t>(bundles_.count()))) [[unlikely]] return oom();
  bool needs_end_bundle = bundles_.empty();
  for (const uint32_t at : labels_)
    needs_end_bundle = needs_end_bundle || (at < bundle_of_inst_.count() && bundle_of_inst_[at] >= bundles_.count());
  if (needs_end_bundle) {
    // A branch to the end (or an empty program): one ALU bundle with nothing in it to land on.
    mg::Bundle b;
    b.kind = mg::BundleKind::Alu;
    if (!bundles_.push_back(b)) [[unlikely]] return oom();
  }
  return true;
}

uint32_t quadwords(const mg::Bundle& b) { return b.kind == mg::BundleKind::Alu ? mg::alu_quadwords(b.alu).value_or(4) : 1; }

// Branch offsets count quadwords from the start of the next bundle (section 7.5). A branch starts compact and becomes extended when its offset does
// not fit 7 bits; bundles only grow, so the loop ends.
bool Compiler::resolve_branches() {
  List<uint32_t> start(allocator_);
  if (!start.reserve(bundles_.count() + 1)) [[unlikely]] return oom();
  for (uint64_t k = 0; k <= bundles_.count(); ++k)
    if (!start.push_back(0)) [[unlikely]] return oom();
  for (;;) {
    uint32_t q = 0;
    for (uint64_t k = 0; k < bundles_.count(); ++k) {
      start[k] = q;
      q += quadwords(bundles_[k]);
    }
    start[bundles_.count()] = q;
    bool changed = false;
    for (const Fixup& f : fixups_) {
      mg::Branch& br = bundles_[f.bundle].alu.branch;
      const uint32_t at = labels_[f.label];
      const uint32_t target = bundle_of_inst_[at];
      if (target >= bundles_.count()) [[unlikely]] return fail(ShaderError::Unsupported, "internal: a branch past the last bundle");
      const int64_t offset = int64_t{start[target]} - int64_t{start[f.bundle] + quadwords(bundles_[f.bundle])};
      if (!br.extended && (offset < -64 || offset > 63)) {
        br.extended = true;
        if (br.op == mg::branch_op::kUnconditional) {
          // The extended unconditional branch is unreliable: a conditional one with the condition "always".
          br.op = mg::branch_op::kConditional;
          br.cond = mg::extended_condition(mg::cond::kAlways);
        } else {
          br.cond = mg::extended_condition(static_cast<uint8_t>(br.cond));
        }
        changed = true;
      }
      if (offset < -(int64_t{1} << 22) || offset >= (int64_t{1} << 22)) [[unlikely]] return fail(ShaderError::TooLarge, "a branch farther than 2^22 quadwords");
      br.offset = static_cast<int32_t>(offset);
      const Optional<uint8_t> tag = mg::bundle_tag(bundles_[target]);
      if (!tag.has_value()) [[unlikely]] return fail(ShaderError::Unsupported, "internal: a branch target without a tag");
      br.dest_tag = tag.value();
    }
    if (!changed) break;
  }
  return true;
}

bool Compiler::finish() {
  List<uint8_t> bytes(allocator_);
  const mg::MidgardProgramResult laid = mg::layout_program(bundles_.view(), bytes);
  if (laid.status == mg::MidgardProgramStatus::OutOfMemory) [[unlikely]] return oom();
  if (laid.status != mg::MidgardProgramStatus::Ok) [[unlikely]] return fail(ShaderError::Unsupported, "internal: the program does not lay out");
  // layout_program set the next tags: check the program as it is in memory.
  List<mg::Bundle> decoded(allocator_);
  const mg::MidgardProgramResult back = mg::decode_program(ArrayView<const uint8_t>(bytes.view().data(), bytes.count()), decoded);
  if (back.status == mg::MidgardProgramStatus::OutOfMemory) [[unlikely]] return oom();
  if (back.status != mg::MidgardProgramStatus::Ok) [[unlikely]] return fail(ShaderError::Unsupported, "internal: the program does not decode");
  mg::MidgardValidateOptions vo;
  vo.quirks = gpu_.quirks;
  vo.stage = s_.fragment ? mg::MidgardStage::Fragment : mg::MidgardStage::Vertex;
  vo.uniforms = pushed_const_rows_ + push_base_;
  const mg::MidgardValidateResult rule = mg::validate_program(decoded.view(), vo);
  if (rule.rule != mg::MidgardRule::None) [[unlikely]] return fail(ShaderError::Unsupported, "internal: the program breaks a rule of section 7");
  const Optional<mg::MidgardProgramInfo> info = mg::analyze_program(decoded.view(), vo);
  if (!info.has_value()) [[unlikely]] return fail(ShaderError::Unsupported, "internal: a register outside the work registers");
  if (!out_.code.append(ConstByteView(bytes.view().data(), bytes.count()))) [[unlikely]] return oom();
  if (options_.max_code_bytes != 0 && out_.code.size() > options_.max_code_bytes) [[unlikely]] {
    return fail(ShaderError::TooLarge, "more code than ShaderOptions::max_code_bytes");
  }

  gpu::ShaderMetadata& md = out_.metadata;
  md.stage = s_.fragment ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  md.code_alignment = mg::kQuadwordBytes;
  md.code_bytes = static_cast<uint32_t>(out_.code.size());
  md.input_count = s_.inputs;
  for (uint32_t k = 0; k < s_.inputs; ++k) {
    gpu::ShaderLink& link = md.inputs[k];
    link.semantic = s_.input_semantic[k];
    link.semantic_index = s_.input_semantic_index[k];
    link.flat = s_.input_flat[k];
    if (s_.fragment) {
      const Optional<uint32_t> location = midgard_varying_index(link.semantic, link.semantic_index);
      if (location.has_value()) link.location = static_cast<uint16_t>(midgard_link::kFirstLinkedVarying + location.value());
    } else if (link.semantic != TgsiSemantic::VertexId && link.semantic != TgsiSemantic::Instance) {
      link.location = static_cast<uint16_t>(k);
    }
  }
  md.output_count = s_.outputs;
  for (uint32_t k = 0; k < s_.outputs; ++k) {
    gpu::ShaderLink& link = md.outputs[k];
    link.semantic = s_.output_semantic[k];
    link.semantic_index = s_.output_semantic_index[k];
    if (s_.fragment) {
      if (link.semantic == TgsiSemantic::Color) link.location = link.semantic_index;
    } else {
      const Optional<uint32_t> location = midgard_varying_index(link.semantic, link.semantic_index);
      if (location.has_value()) link.location = static_cast<uint16_t>(midgard_link::kFirstLinkedVarying + location.value());
    }
  }
  const uint32_t push_rows = pushed_const_rows_ + push_base_;
  md.attributes_used = attributes_used_;
  md.samplers_used = samplers_used_;
  md.color_outputs = color_outputs_;
  md.constant_rows = constant_rows_;
  md.uniform_count = push_rows * 4;
  md.discards = (flags_ & midgard_target::kFlagDiscards) != 0;
  md.writes_depth = (flags_ & midgard_target::kFlagWritesDepth) != 0;
  md.vector_registers = info.value().work_registers;
  md.target[midgard_target::kProduct] = gpu_.midgard_product;
  md.target[midgard_target::kArchitecture] = gpu_.arch_major;
  md.target[midgard_target::kWorkRegisters] = info.value().work_registers;
  md.target[midgard_target::kUniformCount] = push_rows;
  md.target[midgard_target::kFirstTag] = laid.first_tag;
  md.target[midgard_target::kFlags] = flags_;
  md.target[midgard_target::kVaryingCount] = varyings_;
  md.target[midgard_target::kAttributeCount] = attributes_;
  md.target[midgard_target::kUboRows] = ubo_rows_;
  md.target[midgard_target::kBundles] = static_cast<uint32_t>(bundles_.count());
  md.target[midgard_target::kRegistersUsed] = info.value().registers;

  if (!out_.uniforms.reserve(push_rows * 4)) [[unlikely]] return oom();
  for (uint32_t r = 0; r < push_rows; ++r) {
    for (uint32_t c = 0; c < 4; ++c) {
      gpu::ShaderUniform u;
      if (r < push_base_) {
        if (c < 3) {
          u.kind = gpu::ShaderUniform::Kind::Target;
          u.bits = (r == 0 ? midgard_uniform::kViewportScaleX : midgard_uniform::kViewportOffsetX) + c;
        } else {
          u.kind = gpu::ShaderUniform::Kind::Literal;
          u.bits = 0;
        }
      } else {
        u.kind = gpu::ShaderUniform::Kind::Constant;
        u.index = static_cast<uint16_t>(r - push_base_);
        u.component = static_cast<uint8_t>(c);
      }
      if (!out_.uniforms.push_back(u)) [[unlikely]] return oom();
    }
  }
  return true;
}

ShaderError Compiler::run() {
  if (!declarations() || !prologue()) [[unlikely]] return error_;
  for (const TgsiInst& i : s_.instructions)
    if (!instruction(i)) [[unlikely]] return error_;
  if (!ended_) [[unlikely]] {
    (void)fail(ShaderError::Parse, "no END");
    return error_;
  }
  line_ = 0;
  const uint32_t push_rows = pushed_const_rows_ + push_base_;
  pool_high_ = mg::abi::max_work_registers(push_rows);
  const bool reserve_writeout = s_.fragment || ((gpu_.quirks & quirk::kInterpipeRegAliasing) != 0 && (flags_ & midgard_target::kFlagTextures) != 0);
  pool_low_ = reserve_writeout ? 2 : 0;
  remove_dead_code();
  if (!allocate() || !emit_bundles() || !resolve_branches() || !finish()) [[unlikely]] return error_;
  return ShaderError::None;
}

}  // namespace

const char* MaliIsaMidgardBackend::name() const { return "Mali Midgard (v4, v5)"; }

bool MaliIsaMidgardBackend::supports(gpu::ShaderBackendStage stage) const {
  const GpuId gpu = decode_gpu_id(uint64_t{product_} << 16);
  return gpu.family == Family::Midgard && (stage == gpu::ShaderBackendStage::Vertex || stage == gpu::ShaderBackendStage::Fragment);
}

gpu::ShaderError MaliIsaMidgardBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  out.code.clear();
  out.uniforms.clear();
  out.metadata = gpu::ShaderMetadata{};
  out.message = "";
  out.line = 0;
  const uint32_t product = options.target_revision != 0 ? options.target_revision : product_;
  const GpuId gpu = decode_gpu_id(uint64_t{product & 0xFFFFu} << 16);
  if (product > 0xFFFF || gpu.family != Family::Midgard) [[unlikely]] {
    out.message = "not a Midgard product (T600 to T880)";
    return ShaderError::BadArgument;
  }
  if (source.stage != gpu::ShaderBackendStage::Vertex && source.stage != gpu::ShaderBackendStage::Fragment) [[unlikely]] {
    out.message = "the Midgard back end compiles vertex and fragment programs (TGSI has no compute programs)";
    return ShaderError::BadArgument;
  }
  if (!options.standalone) [[unlikely]] {
    // A Midgard program ends on its last bundle's break tag, which would have to be the next tag of the program appended to it.
    out.message = "a Midgard program cannot be compiled without its end (the next program's first tag is not known)";
    return ShaderError::Unsupported;
  }
  gcn::TgsiShader storage(allocator_);
  ShaderError error = ShaderError::None;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]] return error;
  // CONST rows pushed: as many as fit 16 push rows; when the registers run out with more than 8 rows, again with 8 rows (16 work registers).
  uint32_t rows = 0;
  for (const TgsiInst& i : program->instructions)
    for (uint32_t k = 0; k < i.src_count && k < 3; ++k)
      if (i.src[k].file == TgsiFile::Const && i.src[k].index + 1u > rows) rows = i.src[k].index + 1u;
  const uint32_t base = program->fragment ? 0 : midgard_uniform::kViewportRows;
  const uint32_t first = rows < kMaxPushRows - base ? rows : kMaxPushRows - base;
  const uint32_t second = rows < 8 - base ? rows : 8 - base;
  ShaderError result = ShaderError::None;
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    const uint32_t pushed = attempt == 0 ? first : second;
    out.code.clear();
    out.uniforms.clear();
    out.metadata = gpu::ShaderMetadata{};
    out.message = "";
    out.line = 0;
    Compiler compiler(allocator_, gpu, *program, options, out, pushed);
    result = compiler.run();
    if (result == ShaderError::None || !compiler.out_of_registers() || first == second) break;
  }
  if (result != ShaderError::None) [[unlikely]] {
    out.code.clear();
    out.uniforms.clear();
  }
  return result;
}

}  // namespace hardware::mali_isa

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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPpCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGpCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPpIsa.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_utgard {

using namespace pp_isa;
using gcn::TgsiFile;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gpu::ShaderError;

uint16_t float32_to_float16(uint32_t f) {
  const uint32_t sign = (f >> 16) & 0x8000u;
  const uint32_t exponent = (f >> 23) & 0xFFu;
  uint32_t mantissa = f & 0x7FFFFFu;
  if (exponent == 0xFF) return static_cast<uint16_t>(sign | 0x7C00u | (mantissa ? 0x200u | (mantissa >> 13) : 0u));
  const int32_t e = static_cast<int32_t>(exponent) - 127 + 15;
  if (e >= 0x1F) return static_cast<uint16_t>(sign | 0x7C00u);
  if (e <= 0) {
    if (e < -10) return static_cast<uint16_t>(sign);   // below half the smallest subnormal: zero
    mantissa |= 0x800000u;
    const uint32_t shift = static_cast<uint32_t>(14 - e);   // 14 .. 24
    uint32_t half = mantissa >> shift;
    const uint32_t rest = mantissa & ((1u << shift) - 1), middle = 1u << (shift - 1);
    half += (rest > middle) | ((rest == middle) & (half & 1u));
    return static_cast<uint16_t>(sign | half);
  }
  uint32_t half = static_cast<uint32_t>(e) << 10 | mantissa >> 13;
  const uint32_t rest = mantissa & 0x1FFFu;
  half += (rest > 0x1000u) | ((rest == 0x1000u) & (half & 1u));   // a carry into the exponent gives infinity, as it should
  return static_cast<uint16_t>(sign | half);
}

namespace {

constexpr uint16_t kHalfZero = 0x0000, kHalfHalf = 0x3800, kHalfOne = 0x3C00, kHalfTwo = 0x4000, kHalfMinusOne = 0xBC00;
constexpr uint32_t kBad = 0xFFFFFFFFu;
constexpr uint16_t kNoVreg = 0xFFFF;
constexpr uint32_t kMaxVregs = 4096;
constexpr uint32_t kMaxUniformRows = gcn::TgsiShader::kMaxConsts;
// Spill slots: STACK_SIZE holds 16 bits (frame word 13), and each slot costs 1 KiB per PP (11.7); 64 slots are 64 KiB per PP.
constexpr uint32_t kMaxStackSlots = 64;
// TGSI ops on integers and masks: the PP has float arithmetic only (11.4; Mesa runs nir_lower_int_to_float for it).
constexpr bool integer_op(TgsiOp op) { return static_cast<uint32_t>(op) >= static_cast<uint32_t>(TgsiOp::Fseq); }

// The bits of an immediate component. TgsiParse keeps immediates as `float` (the integers' bits for UINT32/INT32); the AArch64 kernel is built
// without floating-point registers, so the four 4-byte values are read as bytes within the object. TgsiImmediate is a trivially copyable array of
// four 4-byte values with no padding, and every target is little-endian.
uint32_t immediate_bits(const gcn::TgsiImmediate& imm, uint32_t component) {
  static_assert(sizeof(gcn::TgsiImmediate) == 16, "four 32-bit values");
  const ConstByteView bytes(reinterpret_cast<const uint8_t*>(&imm), sizeof(imm));
  const ConstByteView v = bytes.subview((component & 3u) * 4, 4);
  return static_cast<uint32_t>(v[0]) | static_cast<uint32_t>(v[1]) << 8 | static_cast<uint32_t>(v[2]) << 16 | static_cast<uint32_t>(v[3]) << 24;
}

// The register fields a virtual register goes into, patched after allocation: vec4 fields get the register, scalar fields register x 4 + component.
enum class Ref : uint8_t {
  VaryingImmDest, VaryingRegSource, SamplerLodBias,
  Vec4MulArg0, Vec4MulArg1, Vec4MulDest, Vec4AccArg0, Vec4AccArg1, Vec4AccDest,
  FloatMulArg0, FloatMulArg1, FloatMulDest, FloatAccArg0, FloatAccArg1, FloatAccDest,
  CombineArg0, CombineArg1, CombineDest, BranchArg0, BranchArg1,
  TempWriteSource,   // the register a spill store writes to the fragment stack (scalar index of its x)
  KeepAlive,   // no field: keeps the register live through the instruction (the outputs at the end)
};

struct RegRef {
  uint32_t instruction = 0;
  uint16_t vreg = 0;
  Ref field = Ref::KeepAlive;
  uint8_t component = 0;
};

struct Operand {
  enum class Kind : uint8_t { Vreg, Constant, Uniform, Texture };
  Kind kind = Kind::Vreg;
  uint16_t vreg = 0;
  uint16_t row = 0;           // Uniform
  uint16_t halves[4] = {};    // Constant: the four float16 values (unswizzled)
  uint8_t swizzle[4] = {0, 1, 2, 3};
  bool negate = false, absolute = false;
};

Operand vreg_operand(uint16_t vreg) {
  Operand o;
  o.vreg = vreg;
  return o;
}
Operand constant_operand(uint16_t x, uint16_t y, uint16_t z, uint16_t w) {
  Operand o;
  o.kind = Operand::Kind::Constant;
  o.halves[0] = x, o.halves[1] = y, o.halves[2] = z, o.halves[3] = w;
  return o;
}
Operand constant_operand(uint16_t all) { return constant_operand(all, all, all, all); }
Operand texture_operand() {
  Operand o;
  o.kind = Operand::Kind::Texture;
  return o;
}
// Component c of `o` in every position.
Operand replicate(const Operand& o, uint32_t c) {
  Operand r = o;
  for (uint8_t& s : r.swizzle) s = o.swizzle[c & 3];
  return r;
}
Operand swizzled(const Operand& o, uint8_t x, uint8_t y, uint8_t z, uint8_t w) {
  Operand r = o;
  r.swizzle[0] = o.swizzle[x], r.swizzle[1] = o.swizzle[y], r.swizzle[2] = o.swizzle[z], r.swizzle[3] = o.swizzle[w];
  return r;
}
Operand negated(const Operand& o) {
  Operand r = o;
  r.negate = !r.negate;
  return r;
}
bool same_constant(const Operand& a, const Operand& b) {
  return a.halves[0] == b.halves[0] && a.halves[1] == b.halves[1] && a.halves[2] == b.halves[2] && a.halves[3] == b.halves[3];
}
uint32_t swizzle_bits(const Operand& o) { return o.swizzle[0] | o.swizzle[1] << 2 | o.swizzle[2] << 4 | static_cast<uint32_t>(o.swizzle[3]) << 6; }

struct Dest {
  uint16_t vreg = 0;
  uint8_t mask = 0;     // 0: the product of a multiplier only (^vmul)
  uint8_t outmod = outmod::kNone;
};
struct ScalarDest {
  uint16_t vreg = 0;
  uint8_t component = 0;
  uint8_t outmod = outmod::kNone;
};

class PpCompiler {
 public:
  PpCompiler(allocators::IAllocator& allocator, const gcn::TgsiShader& shader, const gpu::ShaderOptions& options, gpu::ShaderBinary& out)
      : allocator_(allocator), shader_(shader), options_(options), out_(out), code_(allocator), refs_(allocator), branch_label_(allocator),
        labels_(allocator), if_stack_(allocator) {}

  ShaderError run();

 private:
  ShaderError refuse(ShaderError error, const char* message, uint32_t line) {
    out_.message = message;
    out_.line = line;
    return error;
  }

  // --- Instructions and operands.
  uint32_t open() {
    if (oom_) return kBad;
    if (!code_.push_back(PpInstruction()) || !branch_label_.push_back(kBad)) [[unlikely]] {
      oom_ = true;
      return kBad;
    }
    return static_cast<uint32_t>(code_.count() - 1);
  }
  template <class F>
  void put(uint32_t i, F field, uint32_t value) {
    PpInstruction* p = code_.get(i);
    if (!p) return;
    ok_ = p->set(field, value) && ok_;
  }
  void ref(uint32_t i, uint16_t vreg, Ref field, uint8_t component) {
    if (i == kBad) return;
    RegRef r;
    r.instruction = i, r.vreg = vreg, r.field = field, r.component = component;
    if (!refs_.push_back(r)) [[unlikely]] oom_ = true;
  }
  uint16_t new_vreg() {
    if (next_vreg_ >= kMaxVregs) [[unlikely]] {
      too_many_ = true;
      return 0;
    }
    return static_cast<uint16_t>(next_vreg_++);
  }
  uint32_t new_label() {
    if (!labels_.push_back(kBad)) [[unlikely]] {
      oom_ = true;
      return kBad;
    }
    return static_cast<uint32_t>(labels_.count() - 1);
  }
  void bind_label(uint32_t label) {
    uint32_t* l = labels_.get(label);
    if (l) *l = static_cast<uint32_t>(code_.count());
  }

  // Constant slot (0 or 1) holding `o`'s four values, added when needed; -1 when both hold others.
  int32_t constant_slot(uint32_t i, const Operand& o) {
    PpInstruction* p = code_.get(i);
    if (!p) return 0;
    for (uint32_t s = 0; s < 2; ++s) {
      const Slot slot = s == 0 ? Slot::Vec4Const0 : Slot::Vec4Const1;
      if (!p->has(slot)) {
        ok_ = p->set_constant(s, ArrayView<const uint16_t>(o.halves)) && ok_;
        return static_cast<int32_t>(s);
      }
      bool same = true;
      for (uint32_t c = 0; c < 4; ++c) same &= p->constant(s, c) == o.halves[c];
      if (same) return static_cast<int32_t>(s);
    }
    return -1;
  }
  bool uniform_slot(uint32_t i, uint32_t row) {
    PpInstruction* p = code_.get(i);
    if (!p) return true;
    if (p->has(Slot::Uniform)) return p->get(Uniform::Field::Index) == row;
    put(i, Uniform::Field::Source, uniform_src::kUniform);
    put(i, Uniform::Field::Alignment, 2);   // whole vec4s, as Mesa loads them
    put(i, Uniform::Field::Index, row);
    constant_rows_ = row + 1 > constant_rows_ ? row + 1 : constant_rows_;
    return true;
  }
  // The register number of a vec4 operand (a placeholder for virtual registers, patched later).
  uint32_t vec4_register(uint32_t i, const Operand& o, Ref field) {
    switch (o.kind) {
      case Operand::Kind::Vreg: ref(i, o.vreg, field, 0); return 0;
      case Operand::Kind::Constant: {
        const int32_t s = constant_slot(i, o);
        ok_ = s >= 0 && ok_;
        return s == 1 ? vec4_reg::kConstant1 : vec4_reg::kConstant0;
      }
      case Operand::Kind::Uniform: ok_ = uniform_slot(i, o.row) && ok_; return vec4_reg::kUniform;
      case Operand::Kind::Texture: return vec4_reg::kTexture;
    }
    return 0;
  }
  // The 6-bit index of component `c` of a scalar operand (register x 4 + component).
  uint32_t scalar_register(uint32_t i, const Operand& o, uint32_t c, Ref field) {
    const uint8_t component = o.swizzle[c & 3];
    if (o.kind == Operand::Kind::Vreg) {
      ref(i, o.vreg, field, component);
      return component;
    }
    return vec4_register(i, o, field) * 4 + component;
  }

  // --- The units of one instruction.
  void vmul(uint32_t i, uint32_t op, const Dest& d, const Operand& a, const Operand* b) {
    put(i, Vec4Mul::Field::Op, op);
    put(i, Vec4Mul::Field::Arg0Source, vec4_register(i, a, Ref::Vec4MulArg0));
    put(i, Vec4Mul::Field::Arg0Swizzle, swizzle_bits(a));
    put(i, Vec4Mul::Field::Arg0Absolute, a.absolute);
    put(i, Vec4Mul::Field::Arg0Negate, a.negate);
    if (b) {
      put(i, Vec4Mul::Field::Arg1Source, vec4_register(i, *b, Ref::Vec4MulArg1));
      put(i, Vec4Mul::Field::Arg1Swizzle, swizzle_bits(*b));
      put(i, Vec4Mul::Field::Arg1Absolute, b->absolute);
      put(i, Vec4Mul::Field::Arg1Negate, b->negate);
    }
    if (d.mask) {
      ref(i, d.vreg, Ref::Vec4MulDest, 0);
      put(i, Vec4Mul::Field::Mask, d.mask);
      put(i, Vec4Mul::Field::DestModifier, d.outmod);
    }
  }
  // `a` null: arg0 is this instruction's vec4 product (mul_in).
  void vacc(uint32_t i, uint32_t op, const Dest& d, const Operand* a, const Operand* b) {
    put(i, Vec4Acc::Field::Op, op);
    if (a) {
      put(i, Vec4Acc::Field::Arg0Source, vec4_register(i, *a, Ref::Vec4AccArg0));
      put(i, Vec4Acc::Field::Arg0Swizzle, swizzle_bits(*a));
      put(i, Vec4Acc::Field::Arg0Absolute, a->absolute);
      put(i, Vec4Acc::Field::Arg0Negate, a->negate);
    } else {
      put(i, Vec4Acc::Field::MulIn, 1);
      put(i, Vec4Acc::Field::Arg0Swizzle, 0xE4);
    }
    if (b) {
      put(i, Vec4Acc::Field::Arg1Source, vec4_register(i, *b, Ref::Vec4AccArg1));
      put(i, Vec4Acc::Field::Arg1Swizzle, swizzle_bits(*b));
      put(i, Vec4Acc::Field::Arg1Absolute, b->absolute);
      put(i, Vec4Acc::Field::Arg1Negate, b->negate);
    }
    ref(i, d.vreg, Ref::Vec4AccDest, 0);
    put(i, Vec4Acc::Field::Mask, d.mask);
    put(i, Vec4Acc::Field::DestModifier, d.outmod);
  }
  // `d` null: the product feeds this instruction only (^fmul: the scalar adder's mul_in or a select's condition).
  void fmul(uint32_t i, uint32_t op, const ScalarDest* d, const Operand& a, uint32_t ca, const Operand* b, uint32_t cb) {
    put(i, FloatMul::Field::Op, op);
    put(i, FloatMul::Field::Arg0Source, scalar_register(i, a, ca, Ref::FloatMulArg0));
    put(i, FloatMul::Field::Arg0Absolute, a.absolute);
    put(i, FloatMul::Field::Arg0Negate, a.negate);
    if (b) {
      put(i, FloatMul::Field::Arg1Source, scalar_register(i, *b, cb, Ref::FloatMulArg1));
      put(i, FloatMul::Field::Arg1Absolute, b->absolute);
      put(i, FloatMul::Field::Arg1Negate, b->negate);
    }
    if (d) {
      ref(i, d->vreg, Ref::FloatMulDest, d->component);
      put(i, FloatMul::Field::OutputEn, 1);
      put(i, FloatMul::Field::DestModifier, d->outmod);
    }
  }
  void facc(uint32_t i, uint32_t op, const ScalarDest& d, const Operand* a, uint32_t ca, const Operand* b, uint32_t cb) {
    put(i, FloatAcc::Field::Op, op);
    if (a) {
      put(i, FloatAcc::Field::Arg0Source, scalar_register(i, *a, ca, Ref::FloatAccArg0));
      put(i, FloatAcc::Field::Arg0Absolute, a->absolute);
      put(i, FloatAcc::Field::Arg0Negate, a->negate);
    } else {
      put(i, FloatAcc::Field::MulIn, 1);
    }
    if (b) {
      put(i, FloatAcc::Field::Arg1Source, scalar_register(i, *b, cb, Ref::FloatAccArg1));
      put(i, FloatAcc::Field::Arg1Absolute, b->absolute);
      put(i, FloatAcc::Field::Arg1Negate, b->negate);
    }
    ref(i, d.vreg, Ref::FloatAccDest, d.component);
    put(i, FloatAcc::Field::OutputEn, 1);
    put(i, FloatAcc::Field::DestModifier, d.outmod);
  }
  void combine(uint32_t i, uint32_t op, const ScalarDest& d, const Operand& a, uint32_t ca) {
    put(i, CombineScalar::Field::Op, op);
    put(i, CombineScalar::Field::Arg0Src, scalar_register(i, a, ca, Ref::CombineArg0));
    put(i, CombineScalar::Field::Arg0Absolute, a.absolute);
    put(i, CombineScalar::Field::Arg0Negate, a.negate);
    ref(i, d.vreg, Ref::CombineDest, d.component);
    put(i, CombineScalar::Field::DestModifier, d.outmod);
  }
  // A branch to `label` when arg0 <cond> arg1 (both scalar registers).
  void branch(uint32_t i, const Operand& a, uint32_t ca, const Operand& b, uint32_t cb, bool lt, bool eq, bool gt, uint32_t label) {
    PpInstruction* p = code_.get(i);
    if (!p) return;
    ok_ = p->set_branch(0, 0, 0, 0, lt, eq, gt) && ok_;   // target and next_count come from link_pp_program
    put(i, Branch::Field::Arg0Source, scalar_register(i, a, ca, Ref::BranchArg0));
    put(i, Branch::Field::Arg1Source, scalar_register(i, b, cb, Ref::BranchArg1));
    branch_label_[i] = label;
  }

  // One instruction: a vec4 move of `o` into `d`.
  void mov(const Dest& d, const Operand& o) {
    const uint32_t i = open();
    vmul(i, vec4_mul_op::kMov, d, o, nullptr);
  }
  // `o` in a fresh register (its swizzle and modifiers kept on the result's use).
  void to_register(Operand* o) {
    Operand raw = *o;
    for (uint32_t c = 0; c < 4; ++c) raw.swizzle[c] = static_cast<uint8_t>(c);
    raw.negate = raw.absolute = false;
    const uint16_t v = new_vreg();
    mov(Dest{v, 0xF, outmod::kNone}, raw);
    o->kind = Operand::Kind::Vreg;
    o->vreg = v;
  }
  // Makes the operands fit one instruction with `own_constants` constants of the lowering's own: at most two distinct constants and one uniform row.
  void fit(Operand* const* ops, uint32_t n, uint32_t own_constants) {
    const Operand* kept[2] = {};
    uint32_t constants = 0;
    bool have_row = false;
    uint16_t row = 0;
    for (uint32_t k = 0; k < n; ++k) {
      Operand* o = ops[k];
      if (o->kind == Operand::Kind::Constant) {
        bool known = false;
        for (uint32_t c = 0; c < constants; ++c) known |= same_constant(*kept[c], *o);
        if (known) continue;
        if (constants + own_constants < 2) {
          kept[constants++] = o;
          continue;
        }
        to_register(o);
      } else if (o->kind == Operand::Kind::Uniform) {
        if (!have_row) {
          have_row = true;
          row = o->row;
          continue;
        }
        if (o->row != row) to_register(o);
      }
    }
  }
  // An operand that must be a register (branch sources, texture coordinates).
  void as_register(Operand* o) {
    if (o->kind != Operand::Kind::Vreg) to_register(o);
  }

  // --- TGSI registers.
  bool source(const gcn::TgsiSrc& s, uint32_t line, Operand* out);
  bool destination(const gcn::TgsiDst& d, uint32_t line, Dest* out);
  bool load_input(uint32_t index, uint32_t line, uint16_t* vreg);

  // --- Instructions.
  ShaderError instruction(const gcn::TgsiInst& in);
  void scalar_op(uint32_t combine_op, const Dest& d, const Operand& a);
  void texture(const gcn::TgsiInst& in, const Dest& d, Operand coords);

  // --- After generation.
  ShaderError allocate_and_patch();
  ShaderError allocate(List<uint32_t>& physical, uint16_t* victim);
  ShaderError spill(uint16_t victim);
  ShaderError finish();

  allocators::IAllocator& allocator_;
  const gcn::TgsiShader& shader_;
  const gpu::ShaderOptions& options_;
  gpu::ShaderBinary& out_;
  List<PpInstruction> code_;
  List<RegRef> refs_;
  List<uint32_t> branch_label_;   // per instruction: the label it branches to, or kBad
  List<uint32_t> labels_;         // label -> instruction index
  List<uint32_t> if_stack_;       // per open IF: the label of its ELSE (or ENDIF), then of its ENDIF
  uint32_t next_vreg_ = 0;
  uint16_t color_vreg_[2] = {kNoVreg, kNoVreg};
  uint16_t depth_vreg_ = kNoVreg;
  uint16_t depth_out_ = kNoVreg;
  uint32_t stack_slots_ = 0;      // vec4 slots of the fragment stack the spills use
  uint32_t spill_made_from_ = kBad;   // virtual registers from here on are the short ranges spills made
  uint16_t location_[gcn::TgsiShader::kMaxInputs] = {};
  uint32_t varyings_ = 0;
  uint32_t constant_rows_ = 0;
  uint32_t samplers_used_ = 0;
  uint32_t color_written_ = 0;
  uint32_t registers_used_ = 0;
  uint32_t color_register_ = pp_target::kNoRegister, color1_register_ = pp_target::kNoRegister, depth_register_ = pp_target::kNoRegister;
  bool discards_ = false;
  bool oom_ = false, ok_ = true, too_many_ = false;
};

bool PpCompiler::load_input(uint32_t index, uint32_t line, uint16_t* vreg) {
  if (index >= shader_.inputs) [[unlikely]] {
    out_.message = "an input that is not declared";
    out_.line = line;
    return false;
  }
  const uint16_t v = new_vreg();
  *vreg = v;
  const uint32_t i = open();
  switch (shader_.input_semantic[index]) {
    case TgsiSemantic::Generic:
    case TgsiSemantic::Color:
    case TgsiSemantic::Fog:
      if (shader_.input_flat[index]) [[unlikely]] {
        out_.message = "flat interpolation (the PP varying load has no mode for it)";
        out_.line = line;
        return false;
      }
      // A vec4 at varying slot `location` (alignment 2: the index counts vec4s).
      put(i, VaryingImm::Field::Alignment, 2);
      put(i, VaryingImm::Field::Index, location_[index]);
      put(i, VaryingImm::Field::OffsetVector, kPpVaryingNoOffset);
      put(i, VaryingImm::Field::Mask, 0xF);
      ref(i, v, Ref::VaryingImmDest, 0);
      return true;
    case TgsiSemantic::Position: {
      // gl_FragCoord (source code 11); the PP gives w, TGSI wants 1/w.
      put(i, VaryingImm::Field::SourceType, pp_varying_source::kFragCoord >> 2);
      put(i, VaryingImm::Field::Perspective, pp_varying_source::kFragCoord & 3);
      put(i, VaryingImm::Field::Alignment, 2);
      put(i, VaryingImm::Field::OffsetVector, kPpVaryingNoOffset);
      put(i, VaryingImm::Field::Mask, 0xF);
      ref(i, v, Ref::VaryingImmDest, 0);
      const uint32_t r = open();
      combine(r, combine_scalar_op::kRcp, ScalarDest{v, 3, outmod::kNone}, vreg_operand(v), 3);
      return true;
    }
    case TgsiSemantic::Face: {
      // gl_FrontFacing (code 13, 1.0 front / 0.0 back) as TGSI's +1 / -1: 2f - 1 in every component.
      put(i, VaryingImm::Field::SourceType, pp_varying_source::kFrontFacing >> 2);
      put(i, VaryingImm::Field::Perspective, pp_varying_source::kFrontFacing & 3);
      put(i, VaryingImm::Field::Alignment, 0);
      put(i, VaryingImm::Field::OffsetVector, kPpVaryingNoOffset);
      put(i, VaryingImm::Field::Mask, 0x1);
      ref(i, v, Ref::VaryingImmDest, 0);
      const uint32_t r = open();
      const Operand f = replicate(vreg_operand(v), 0), two = constant_operand(kHalfTwo), minus_one = constant_operand(kHalfMinusOne);
      vmul(r, 0, Dest{v, 0, outmod::kNone}, f, &two);
      vacc(r, vec4_acc_op::kAdd, Dest{v, 0xF, outmod::kNone}, nullptr, &minus_one);
      return true;
    }
    default: break;
  }
  out_.message = "an input semantic the PP has no source for";
  out_.line = line;
  return false;
}

bool PpCompiler::source(const gcn::TgsiSrc& s, uint32_t line, Operand* out) {
  Operand o;
  switch (s.file) {
    case TgsiFile::Temp:
      if (s.index >= shader_.temps) [[unlikely]] break;
      o.vreg = s.index;
      break;
    case TgsiFile::Imm: {
      const gcn::TgsiImmediate* imm = shader_.immediates.get(s.index);
      if (!imm) [[unlikely]] break;
      o.kind = Operand::Kind::Constant;
      for (uint32_t c = 0; c < 4; ++c) o.halves[c] = float32_to_float16(immediate_bits(*imm, c));
      break;
    }
    case TgsiFile::Const:
      if (s.index >= kMaxUniformRows) [[unlikely]] break;
      o.kind = Operand::Kind::Uniform;
      o.row = s.index;
      break;
    case TgsiFile::In: {
      uint16_t v = 0;
      if (!load_input(s.index, line, &v)) [[unlikely]] return false;
      o.vreg = v;
      break;
    }
    default:
      out_.message = "a source register file the PP cannot read";
      out_.line = line;
      return false;
  }
  if (s.file == TgsiFile::Temp && s.index >= shader_.temps) [[unlikely]] {
    out_.message = "a temporary that is not declared";
    out_.line = line;
    return false;
  }
  if ((s.file == TgsiFile::Imm && !shader_.immediates.get(s.index)) || (s.file == TgsiFile::Const && s.index >= kMaxUniformRows)) [[unlikely]] {
    out_.message = "an immediate or constant that is not declared";
    out_.line = line;
    return false;
  }
  for (uint32_t c = 0; c < 4; ++c) o.swizzle[c] = s.swizzle[c] & 3;
  o.negate = s.negate;
  o.absolute = s.absolute;
  *out = o;
  return true;
}

bool PpCompiler::destination(const gcn::TgsiDst& d, uint32_t line, Dest* out) {
  Dest r;
  r.mask = d.mask & 0xF;
  r.outmod = d.saturate ? outmod::kClampFraction : outmod::kNone;
  if (d.file == TgsiFile::Temp && d.index < shader_.temps) {
    r.vreg = d.index;
  } else if (d.file == TgsiFile::Out && d.index < shader_.outputs) {
    const TgsiSemantic semantic = shader_.output_semantic[d.index];
    const uint32_t n = shader_.output_semantic_index[d.index];
    if (semantic == TgsiSemantic::Color && n < 2) {
      r.vreg = color_vreg_[n];
      color_written_ |= 1u << n;
    } else if (semantic == TgsiSemantic::Position) {
      r.vreg = depth_vreg_;   // gl_FragDepth in z, moved into the depth register's x at the end
    } else {
      out_.message = "an output semantic the PP cannot write (COLOR 0-1 and POSITION only)";
      out_.line = line;
      return false;
    }
  } else {
    out_.message = "a destination that is not declared";
    out_.line = line;
    return false;
  }
  *out = r;
  return true;
}

// RCP, RSQ, SQRT, EX2, LG2, SIN, COS: the combiner on a.x, replicated into the written components.
void PpCompiler::scalar_op(uint32_t combine_op, const Dest& d, const Operand& a) {
  const uint32_t mask = d.mask;
  if ((mask & (mask - 1)) == 0) {   // one component: straight into it
    const uint32_t i = open();
    combine(i, combine_op, ScalarDest{d.vreg, static_cast<uint8_t>(__builtin_ctz(mask)), d.outmod}, a, 0);
    return;
  }
  const uint16_t s = new_vreg();
  const uint32_t i = open();
  combine(i, combine_op, ScalarDest{s, 0, outmod::kNone}, a, 0);
  mov(d, replicate(vreg_operand(s), 0));
}

void PpCompiler::texture(const gcn::TgsiInst& in, const Dest& d, Operand coords) {
  const uint8_t target = shader_.sampler_target[in.sampler];
  const bool cube = target == gcn::TgsiShader::kTargetCube;
  as_register(&coords);
  const uint32_t i = open();
  // The coordinates into the sampler's coordinate register (the varying field's register form, dest 15 as Mesa writes it).
  const uint32_t code = cube ? pp_varying_source::kCubeRegister : pp_varying_source::kRegister;
  put(i, VaryingReg::Field::SourceType, code >> 2);
  put(i, VaryingReg::Field::Perspective, code & 3);
  put(i, VaryingReg::Field::Source, vec4_register(i, coords, Ref::VaryingRegSource));
  put(i, VaryingReg::Field::Swizzle, swizzle_bits(coords));
  put(i, VaryingReg::Field::Negate, coords.negate);
  put(i, VaryingReg::Field::Absolute, coords.absolute);
  put(i, VaryingReg::Field::Dest, vec4_reg::kDiscard);
  put(i, VaryingReg::Field::Mask, target == gcn::TgsiShader::kTarget3D || cube ? 0x7 : 0x3);
  // The sampler: generic (2D, 3D, 1D read as a one-texel-high 2D) or cube; TXB adds coords.w as a bias, TXL uses it as the LOD.
  PpInstruction* p = code_.get(i);
  if (p) p->add(Slot::Sampler);
  put(i, Sampler::Field::Type, cube ? sampler_type::kCube : sampler_type::kGeneric);
  put(i, Sampler::Field::Index, in.sampler);
  if (in.op == TgsiOp::Txb || in.op == TgsiOp::Txl) {
    put(i, Sampler::Field::LodBiasEn, 1);
    put(i, Sampler::Field::LodBias, scalar_register(i, coords, 3, Ref::SamplerLodBias));
    if (in.op == TgsiOp::Txl) put(i, Sampler::Field::ExplicitLod, 1);
  }
  put(i, Ctrl::Field::Sync, 1);
  samplers_used_ |= 1u << in.sampler;
  // The result is used in this instruction (^texture), as Mesa does.
  vmul(i, vec4_mul_op::kMov, d, texture_operand(), nullptr);
}

ShaderError PpCompiler::instruction(const gcn::TgsiInst& in) {
  if (integer_op(in.op)) [[unlikely]] return refuse(ShaderError::Unsupported, "integer and mask operations (the PP has float arithmetic only)", in.line);
  Operand src[3];
  for (uint32_t s = 0; s < in.src_count && s < 3; ++s)
    if (!source(in.src[s], in.line, &src[s])) [[unlikely]] return oom_ ? refuse(ShaderError::OutOfMemory, "out of memory", in.line) : ShaderError::Unsupported;
  Dest d;
  const bool has_dst = in.op != TgsiOp::Kill && in.op != TgsiOp::KillIf && in.op != TgsiOp::If && in.op != TgsiOp::Else && in.op != TgsiOp::EndIf &&
                       in.op != TgsiOp::End;
  if (has_dst && !destination(in.dst, in.line, &d)) [[unlikely]] return ShaderError::Unsupported;
  if (has_dst && d.mask == 0) return ShaderError::None;
  Operand* const all[3] = {&src[0], &src[1], &src[2]};
  Operand& a = src[0];
  Operand& b = src[1];
  Operand& c = src[2];
  const Operand zero = constant_operand(kHalfZero);

  switch (in.op) {
    case TgsiOp::Mov: mov(d, a); break;
    case TgsiOp::Abs: {
      Operand o = a;
      o.absolute = true;
      o.negate = false;
      mov(d, o);
      break;
    }
    case TgsiOp::Neg: mov(d, negated(a)); break;
    case TgsiOp::Add:
    case TgsiOp::Sub: {
      fit(all, 2, 0);
      const Operand rhs = in.op == TgsiOp::Sub ? negated(b) : b;
      vacc(open(), vec4_acc_op::kAdd, d, &a, &rhs);
      break;
    }
    case TgsiOp::Mul:
      fit(all, 2, 0);
      vmul(open(), 0, d, a, &b);
      break;
    case TgsiOp::Mad: {
      fit(all, 3, 0);
      const uint32_t i = open();
      vmul(i, 0, Dest{}, a, &b);
      vacc(i, vec4_acc_op::kAdd, d, nullptr, &c);
      break;
    }
    case TgsiOp::Max:
    case TgsiOp::Min:
      fit(all, 2, 0);
      vmul(open(), in.op == TgsiOp::Max ? vec4_mul_op::kMax : vec4_mul_op::kMin, d, a, &b);
      break;
    case TgsiOp::Seq:
    case TgsiOp::Sne:
    case TgsiOp::Sge:
    case TgsiOp::Slt:
    case TgsiOp::Sgt:
    case TgsiOp::Sle: {
      fit(all, 2, 0);
      // 1.0 / 0.0 results; a < b is b > a and a <= b is b >= a.
      const bool swap = in.op == TgsiOp::Slt || in.op == TgsiOp::Sle;
      const uint32_t op = in.op == TgsiOp::Seq ? vec4_mul_op::kEq
                          : in.op == TgsiOp::Sne ? vec4_mul_op::kNe
                          : (in.op == TgsiOp::Sge || in.op == TgsiOp::Sle) ? vec4_mul_op::kGe
                                                                            : vec4_mul_op::kGt;
      vmul(open(), op, d, swap ? b : a, swap ? &a : &b);
      break;
    }
    case TgsiOp::Frc: vacc(open(), vec4_acc_op::kFract, d, &a, nullptr); break;
    case TgsiOp::Flr: vacc(open(), vec4_acc_op::kFloor, d, &a, nullptr); break;
    case TgsiOp::Ceil: vacc(open(), vec4_acc_op::kCeil, d, &a, nullptr); break;
    case TgsiOp::Round: {
      // floor(a + 0.5).
      fit(all, 1, 1);
      const uint16_t s = new_vreg();
      const Operand half = constant_operand(kHalfHalf);
      vacc(open(), vec4_acc_op::kAdd, Dest{s, d.mask, outmod::kNone}, &a, &half);
      const Operand so = vreg_operand(s);
      vacc(open(), vec4_acc_op::kFloor, d, &so, nullptr);
      break;
    }
    case TgsiOp::Trunc: {
      // floor(|a|) x (a >= 0 ? 1 : -1).
      fit(all, 1, 1);
      const uint16_t magnitude = new_vreg(), positive = new_vreg(), sign = new_vreg();
      Operand abs_a = a;
      abs_a.absolute = true;
      abs_a.negate = false;
      uint32_t i = open();
      vacc(i, vec4_acc_op::kFloor, Dest{magnitude, d.mask, outmod::kNone}, &abs_a, nullptr);
      vmul(i, vec4_mul_op::kGe, Dest{positive, d.mask, outmod::kNone}, a, &zero);
      i = open();
      const Operand two = constant_operand(kHalfTwo), minus_one = constant_operand(kHalfMinusOne);
      vmul(i, 0, Dest{}, vreg_operand(positive), &two);
      vacc(i, vec4_acc_op::kAdd, Dest{sign, d.mask, outmod::kNone}, nullptr, &minus_one);
      const Operand s = vreg_operand(sign);
      vmul(open(), 0, d, vreg_operand(magnitude), &s);
      break;
    }
    case TgsiOp::Ssg: {
      // (a > 0) - (a < 0).
      fit(all, 1, 1);
      const uint16_t gt = new_vreg(), lt = new_vreg();
      const uint32_t i = open();
      vmul(i, vec4_mul_op::kGt, Dest{gt, d.mask, outmod::kNone}, a, &zero);
      vacc(i, vec4_acc_op::kGt, Dest{lt, d.mask, outmod::kNone}, &zero, &a);
      const Operand g = vreg_operand(gt), l = negated(vreg_operand(lt));
      vacc(open(), vec4_acc_op::kAdd, d, &g, &l);
      break;
    }
    case TgsiOp::Rcp: scalar_op(combine_scalar_op::kRcp, d, a); break;
    case TgsiOp::Rsq: scalar_op(combine_scalar_op::kRsqrt, d, a); break;
    case TgsiOp::Sqrt: scalar_op(combine_scalar_op::kSqrt, d, a); break;
    case TgsiOp::Ex2: scalar_op(combine_scalar_op::kExp2, d, a); break;
    case TgsiOp::Lg2: scalar_op(combine_scalar_op::kLog2, d, a); break;
    // The combiner's sin and cos take radians: Mesa's fragment compiler passes nir fsin/fcos to them unscaled (fs_nir_options has no lower_sincos).
    case TgsiOp::Sin: scalar_op(combine_scalar_op::kSin, d, a); break;
    case TgsiOp::Cos: scalar_op(combine_scalar_op::kCos, d, a); break;
    case TgsiOp::Pow: {
      // exp2(b.x x log2(a.x)).
      const uint16_t s = new_vreg();
      combine(open(), combine_scalar_op::kLog2, ScalarDest{s, 0, outmod::kNone}, a, 0);
      const Operand so = vreg_operand(s);
      const ScalarDest product{s, 1, outmod::kNone};
      fmul(open(), 0, &product, so, 0, &b, 0);
      scalar_op(combine_scalar_op::kExp2, d, replicate(so, 1));
      break;
    }
    case TgsiOp::Div: {
      // a x (1 / b), the reciprocal per written component.
      const uint16_t r = new_vreg();
      for (uint32_t k = 0; k < 4; ++k)
        if (d.mask >> k & 1u) combine(open(), combine_scalar_op::kRcp, ScalarDest{r, static_cast<uint8_t>(k), outmod::kNone}, b, k);
      const Operand ro = vreg_operand(r);
      vmul(open(), 0, d, a, &ro);
      break;
    }
    case TgsiOp::Lrp: {
      // a x (b - c) + c.
      fit(all, 3, 0);
      const uint16_t s = new_vreg();
      const Operand minus_c = negated(c);
      vacc(open(), vec4_acc_op::kAdd, Dest{s, 0xF, outmod::kNone}, &b, &minus_c);
      const uint32_t i = open();
      const Operand so = vreg_operand(s);
      vmul(i, 0, Dest{}, a, &so);
      vacc(i, vec4_acc_op::kAdd, d, nullptr, &c);
      break;
    }
    case TgsiOp::Dp2: {
      fit(all, 2, 0);
      const uint16_t s = new_vreg();
      vmul(open(), 0, Dest{s, 0x3, outmod::kNone}, a, &b);
      const Operand x = replicate(vreg_operand(s), 0), y = replicate(vreg_operand(s), 1);
      vacc(open(), vec4_acc_op::kAdd, d, &x, &y);
      break;
    }
    case TgsiOp::Dp3:
    case TgsiOp::Dp4: {
      fit(all, 2, 0);
      const uint32_t i = open();
      vmul(i, 0, Dest{}, a, &b);
      vacc(i, in.op == TgsiOp::Dp3 ? vec4_acc_op::kSum3 : vec4_acc_op::kSum4, d, nullptr, nullptr);
      break;
    }
    case TgsiOp::Xpd: {
      // a.yzx x b.zxy - a.zxy x b.yzx in xyz; w = 1.
      fit(all, 2, 0);
      const uint16_t s = new_vreg();
      const Operand azxy = swizzled(a, 2, 0, 1, 3), byzx = swizzled(b, 1, 2, 0, 3), ayzx = swizzled(a, 1, 2, 0, 3), bzxy = swizzled(b, 2, 0, 1, 3);
      if (d.mask & 0x7) {
        vmul(open(), 0, Dest{s, 0x7, outmod::kNone}, azxy, &byzx);
        const uint32_t i = open();
        const Operand minus_s = negated(vreg_operand(s));
        vmul(i, 0, Dest{}, ayzx, &bzxy);
        vacc(i, vec4_acc_op::kAdd, Dest{d.vreg, static_cast<uint8_t>(d.mask & 0x7), d.outmod}, nullptr, &minus_s);
      }
      if (d.mask & 0x8) mov(Dest{d.vreg, 0x8, d.outmod}, constant_operand(kHalfOne));
      break;
    }
    case TgsiOp::Cmp: {
      // a < 0 ? b : c per component: the select's condition is the scalar product (0 > a.k), so one instruction per component. Into a fresh register
      // first when the destination is also a source, so that a later component does not read an earlier result.
      fit(all, 3, 1);
      bool aliased = false;
      for (const Operand* o : all) aliased |= o->kind == Operand::Kind::Vreg && o->vreg == d.vreg;
      const uint16_t target = aliased ? new_vreg() : d.vreg;
      for (uint32_t k = 0; k < 4; ++k) {
        if (!(d.mask >> k & 1u)) continue;
        const uint32_t i = open();
        fmul(i, float_mul_op::kGt, nullptr, zero, k, &a, k);
        facc(i, float_acc_op::kSel, ScalarDest{target, static_cast<uint8_t>(k), static_cast<uint8_t>(aliased ? outmod::kNone : d.outmod)}, &b, k, &c, k);
      }
      if (aliased) mov(d, vreg_operand(target));
      break;
    }
    case TgsiOp::Tex:
    case TgsiOp::Txb:
    case TgsiOp::Txl: {
      const uint8_t target = shader_.sampler_target[in.sampler];
      if (target != gcn::TgsiShader::kTarget2D && target != gcn::TgsiShader::kTarget3D && target != gcn::TgsiShader::kTargetCube &&
          target != gcn::TgsiShader::kTarget1D) [[unlikely]]
        return refuse(ShaderError::Unsupported, "array textures (the PP sampler has generic and cube types only)", in.line);
      texture(in, d, a);
      break;
    }
    case TgsiOp::Kill: {
      const uint32_t i = open();
      PpInstruction* p = code_.get(i);
      if (p) p->set_discard();
      discards_ = true;
      break;
    }
    case TgsiOp::KillIf: {
      // Discard when any component is below 0: the minimum of the four, a branch over the discard when it is >= 0.
      const uint16_t m = new_vreg();
      uint32_t i = open();
      const ScalarDest xy{m, 0, outmod::kNone};
      fmul(i, float_mul_op::kMin, &xy, a, 0, &a, 1);
      facc(i, float_acc_op::kMin, ScalarDest{m, 1, outmod::kNone}, &a, 2, &a, 3);
      i = open();
      const Operand mo = vreg_operand(m);
      const ScalarDest all_four{m, 2, outmod::kNone};
      fmul(i, float_mul_op::kMin, &all_four, mo, 0, &mo, 1);
      const uint32_t keep = new_label();
      branch(open(), mo, 2, zero, 0, false, true, true, keep);
      PpInstruction* p = code_.get(open());
      if (p) p->set_discard();
      bind_label(keep);
      discards_ = true;
      break;
    }
    case TgsiOp::If: {
      // To the ELSE (or ENDIF) when a.x == 0.0 (IF takes the branch on a non-zero x; negation and |x| do not change that).
      Operand cond = a;
      as_register(&cond);
      cond.negate = cond.absolute = false;
      const uint32_t otherwise = new_label(), end = new_label();
      if (!if_stack_.push_back(otherwise) || !if_stack_.push_back(end)) [[unlikely]] oom_ = true;
      branch(open(), cond, 0, zero, 0, false, true, false, otherwise);
      break;
    }
    case TgsiOp::Else: {
      if (if_stack_.count() < 2 || if_stack_[if_stack_.count() - 2] == kBad) [[unlikely]]
        return refuse(ShaderError::Parse, "ELSE without IF", in.line);
      const uint32_t end = if_stack_[if_stack_.count() - 1];
      const uint32_t i = open();
      PpInstruction* p = code_.get(i);
      if (p) ok_ = p->set_unconditional_branch(0, 0) && ok_;
      if (i != kBad) branch_label_[i] = end;
      bind_label(if_stack_[if_stack_.count() - 2]);
      if_stack_[if_stack_.count() - 2] = kBad;   // used
      break;
    }
    case TgsiOp::EndIf: {
      if (if_stack_.count() < 2) [[unlikely]] return refuse(ShaderError::Parse, "ENDIF without IF", in.line);
      const uint32_t otherwise = if_stack_[if_stack_.count() - 2], end = if_stack_[if_stack_.count() - 1];
      if (otherwise != kBad) bind_label(otherwise);
      bind_label(end);
      (void)if_stack_.remove_at(if_stack_.count() - 1);
      (void)if_stack_.remove_at(if_stack_.count() - 1);
      break;
    }
    case TgsiOp::End: break;
    default: return refuse(ShaderError::Unsupported, "an operation the PP compiler does not know", in.line);
  }
  if (too_many_) [[unlikely]] return refuse(ShaderError::TooLarge, "too many temporaries", in.line);
  if (oom_) [[unlikely]] return refuse(ShaderError::OutOfMemory, "out of memory", in.line);
  return ShaderError::None;
}

// Linear scan over the program order. On success `physical` maps every referenced virtual register to $0-$5; when six registers do not suffice,
// TooLarge with `victim` = the register to spill (the spillable one live there with the longest range), or kNoVreg when none can be.
ShaderError PpCompiler::allocate(List<uint32_t>& physical, uint16_t* victim) {
  *victim = kNoVreg;
  const uint32_t vregs = next_vreg_;
  const uint32_t instructions = static_cast<uint32_t>(code_.count());
  List<uint32_t> first(allocator_), last(allocator_), head(allocator_), next(allocator_);
  if (!first.resize(vregs) || !last.resize(vregs) || !physical.resize(vregs) || !next.resize(vregs) || !head.resize(instructions)) [[unlikely]]
    return refuse(ShaderError::OutOfMemory, "out of memory", 0);
  for (uint32_t v = 0; v < vregs; ++v) first[v] = kBad, last[v] = 0, physical[v] = kBad;
  for (const RegRef& r : refs_) {
    first[r.vreg] = r.instruction < first[r.vreg] ? r.instruction : first[r.vreg];
    last[r.vreg] = r.instruction > last[r.vreg] ? r.instruction : last[r.vreg];
  }
  // The registers in order of their first instruction (a bucket per instruction).
  for (uint32_t i = 0; i < instructions; ++i) head[i] = kBad;
  for (uint32_t v = vregs; v-- > 0;) {
    if (first[v] == kBad) continue;
    next[v] = head[first[v]];
    head[first[v]] = v;
  }
  // Linear scan: a register is free again after the last instruction that names its holder (ranges include both ends, so a value written by an
  // instruction never shares a register with one read by it).
  uint32_t holder[kPpCompilerRegisters];
  for (uint32_t& h : holder) h = kBad;
  registers_used_ = 0;
  auto spillable = [&](uint32_t v) {
    // The outputs of the last instruction stay in registers (a store after the stop instruction would never run), and so do the short ranges a
    // spill made (reload, use, store).
    return v != color_vreg_[0] && v != color_vreg_[1] && v != depth_out_ && v < spill_made_from_;
  };
  for (uint32_t i = 0; i < instructions; ++i) {
    for (uint32_t& h : holder)
      if (h != kBad && last[h] < i) h = kBad;
    for (uint32_t v = head[i]; v != kBad; v = next[v]) {
      uint32_t reg = kBad;
      for (uint32_t p = 0; p < kPpCompilerRegisters && reg == kBad; ++p)
        if (holder[p] == kBad) reg = p;
      if (reg == kBad) [[unlikely]] {
        uint32_t best = kBad, best_range = 0;
        for (const uint32_t h : holder) {
          if (spillable(h) && last[h] - first[h] + 1 > best_range) best = h, best_range = last[h] - first[h] + 1;
        }
        if (spillable(v) && last[v] - first[v] + 1 > best_range) best = v;
        *victim = best == kBad ? kNoVreg : static_cast<uint16_t>(best);
        return ShaderError::TooLarge;
      }
      holder[reg] = v;
      physical[v] = reg;
      registers_used_ = reg + 1 > registers_used_ ? reg + 1 : registers_used_;
    }
  }
  return ShaderError::None;
}

// Spill everywhere (11.4 temporaries; the encodings beyond the document follow Mesa, see the status file): `victim` lives in a new vec4 slot of the
// fragment stack. Every instruction that names it gets a register of its own for it, loaded from the slot by an instruction just before it (the
// uniform field with source 3 and a vec4 move out of register 15) unless it is the first to name it, and stored back by an instruction just after it
// (the temporary-write field) when it writes it. Labels go to the loads in front of their instruction, so every path that reaches it loads; nothing
// is stored after a branch, as branch instructions write no register. Slot k (1 ..) is index -k from the stack pointer, which the frame sets to the
// stack size.
ShaderError PpCompiler::spill(uint16_t victim) {
  if (stack_slots_ >= kMaxStackSlots) [[unlikely]] return refuse(ShaderError::TooLarge, "more spill slots than the fragment stack takes", 0);
  const uint32_t slot = ++stack_slots_;
  const uint32_t index = (0x10000u - slot) & 0xFFFFu;   // -slot in the 16-bit index field
  const uint32_t instructions = static_cast<uint32_t>(code_.count());
  // Per instruction: 1 read, 2 write (of the victim); the register each one gets.
  List<uint8_t> use(allocator_);
  List<uint16_t> fresh(allocator_);
  if (!use.resize(instructions) || !fresh.resize(instructions)) [[unlikely]] return refuse(ShaderError::OutOfMemory, "out of memory", 0);
  for (const RegRef& r : refs_) {
    if (r.vreg != victim) continue;
    const bool write = r.field == Ref::VaryingImmDest || r.field == Ref::Vec4MulDest || r.field == Ref::Vec4AccDest || r.field == Ref::FloatMulDest ||
                       r.field == Ref::FloatAccDest || r.field == Ref::CombineDest;
    use[r.instruction] |= write ? 2u : 1u;
  }
  uint32_t first_use = kBad, added = 0;
  for (uint32_t i = 0; i < instructions; ++i) {
    if (!use[i]) continue;
    first_use = first_use == kBad ? i : first_use;
    fresh[i] = new_vreg();
    added += (i != first_use) + ((use[i] & 2u) != 0);
  }
  if (too_many_) [[unlikely]] return refuse(ShaderError::TooLarge, "too many temporaries", 0);
  // Where each old instruction starts (its loads) and where it is itself.
  List<uint32_t> start(allocator_), at(allocator_);
  if (!start.resize(uint64_t{instructions} + 1) || !at.resize(instructions)) [[unlikely]] return refuse(ShaderError::OutOfMemory, "out of memory", 0);
  uint32_t n = 0;
  for (uint32_t i = 0; i < instructions; ++i) {
    start[i] = n;
    n += use[i] && i != first_use;
    at[i] = n++;
    n += (use[i] & 2u) != 0;
  }
  start[instructions] = n;
  List<PpInstruction> code(allocator_);
  List<uint32_t> branch_label(allocator_);
  if (!code.resize(n) || !branch_label.resize(n) || !refs_.reserve(refs_.count() + added)) [[unlikely]]
    return refuse(ShaderError::OutOfMemory, "out of memory", 0);
  for (uint32_t i = 0; i < n; ++i) branch_label[i] = kBad;
  for (RegRef& r : refs_) {
    if (r.vreg == victim) r.vreg = fresh[r.instruction];
    r.instruction = at[r.instruction];
  }
  for (uint32_t i = 0; i < instructions; ++i) {
    code[at[i]] = code_[i];
    branch_label[at[i]] = branch_label_[i];
    if (!use[i]) continue;
    RegRef r;
    r.vreg = fresh[i];
    if (i != first_use) {
      PpInstruction& load = code[at[i] - 1];
      bool ok = load.set(Uniform::Field::Source, uniform_src::kTemporary) && load.set(Uniform::Field::Alignment, 2) &&
                load.set(Uniform::Field::Index, index);
      ok = ok && load.set(Vec4Mul::Field::Op, vec4_mul_op::kMov) && load.set(Vec4Mul::Field::Arg0Source, vec4_reg::kUniform) &&
           load.set(Vec4Mul::Field::Arg0Swizzle, 0xE4) && load.set(Vec4Mul::Field::Mask, 0xF);
      ok_ = ok && ok_;
      r.instruction = at[i] - 1, r.field = Ref::Vec4MulDest;
      (void)refs_.push_back(r);   // reserved above
    }
    if (use[i] & 2u) {
      PpInstruction& store = code[at[i] + 1];
      store.add(PpInstruction::Slot::TempWrite);
      // Mesa's ppir_codegen_encode_store_temp: alignment 2 for a vec4, the index unshifted, offset_reg = index >> 2 (offset_en stays 0).
      const bool ok = store.set(TempWrite::Field::Alignment, 2) && store.set(TempWrite::Field::Index, index) &&
                      store.set(TempWrite::Field::OffsetReg, (index >> 2) & 0x3Fu);
      ok_ = ok && ok_;
      r.instruction = at[i] + 1, r.field = Ref::TempWriteSource;
      (void)refs_.push_back(r);
    }
  }
  for (uint32_t& label : labels_)
    if (label != kBad && label <= instructions) label = start[label];
  if (!code_.swap(code) || !branch_label_.swap(branch_label)) [[unlikely]] return refuse(ShaderError::OutOfMemory, "out of memory", 0);
  return ShaderError::None;
}

ShaderError PpCompiler::allocate_and_patch() {
  List<uint32_t> physical(allocator_);
  spill_made_from_ = next_vreg_;
  for (;;) {
    uint16_t victim = kNoVreg;
    const ShaderError e = allocate(physical, &victim);
    if (e == ShaderError::None) break;
    if (e != ShaderError::TooLarge) [[unlikely]] return e;
    if (victim == kNoVreg) [[unlikely]] return refuse(ShaderError::TooLarge, "more than six vec4 values live in one instruction", 0);
    const ShaderError spilled = spill(victim);
    if (spilled != ShaderError::None) [[unlikely]] return spilled;
  }
  for (const RegRef& r : refs_) {
    PpInstruction* p = code_.get(r.instruction);
    if (!p) continue;
    const uint32_t reg = physical[r.vreg];
    const uint32_t scalar = reg * 4 + r.component;
    bool ok = true;
    switch (r.field) {
      case Ref::VaryingImmDest: ok = p->set(VaryingImm::Field::Dest, reg); break;
      case Ref::VaryingRegSource: ok = p->set(VaryingReg::Field::Source, reg); break;
      case Ref::SamplerLodBias: ok = p->set(Sampler::Field::LodBias, scalar); break;
      case Ref::Vec4MulArg0: ok = p->set(Vec4Mul::Field::Arg0Source, reg); break;
      case Ref::Vec4MulArg1: ok = p->set(Vec4Mul::Field::Arg1Source, reg); break;
      case Ref::Vec4MulDest: ok = p->set(Vec4Mul::Field::Dest, reg); break;
      case Ref::Vec4AccArg0: ok = p->set(Vec4Acc::Field::Arg0Source, reg); break;
      case Ref::Vec4AccArg1: ok = p->set(Vec4Acc::Field::Arg1Source, reg); break;
      case Ref::Vec4AccDest: ok = p->set(Vec4Acc::Field::Dest, reg); break;
      case Ref::FloatMulArg0: ok = p->set(FloatMul::Field::Arg0Source, scalar); break;
      case Ref::FloatMulArg1: ok = p->set(FloatMul::Field::Arg1Source, scalar); break;
      case Ref::FloatMulDest: ok = p->set(FloatMul::Field::Dest, scalar); break;
      case Ref::FloatAccArg0: ok = p->set(FloatAcc::Field::Arg0Source, scalar); break;
      case Ref::FloatAccArg1: ok = p->set(FloatAcc::Field::Arg1Source, scalar); break;
      case Ref::FloatAccDest: ok = p->set(FloatAcc::Field::Dest, scalar); break;
      case Ref::CombineArg0: ok = p->set(CombineScalar::Field::Arg0Src, scalar); break;
      case Ref::CombineArg1: ok = p->set(CombineScalar::Field::Arg1Src, scalar); break;
      case Ref::CombineDest: ok = p->set(CombineScalar::Field::Dest, scalar); break;
      case Ref::BranchArg0: ok = p->set(Branch::Field::Arg0Source, scalar); break;
      case Ref::BranchArg1: ok = p->set(Branch::Field::Arg1Source, scalar); break;
      case Ref::TempWriteSource: ok = p->set(TempWrite::Field::Source, reg * 4); break;
      case Ref::KeepAlive: break;
    }
    ok_ = ok && ok_;
  }
  if (color_vreg_[0] != kNoVreg) color_register_ = physical[color_vreg_[0]];
  if ((color_written_ & 2u) && color_vreg_[1] != kNoVreg) color1_register_ = physical[color_vreg_[1]];
  return ShaderError::None;
}

ShaderError PpCompiler::run() {
  out_.metadata = gpu::ShaderMetadata{};
  out_.message = "";
  out_.line = 0;
  if (!shader_.fragment) [[unlikely]] return refuse(ShaderError::BadArgument, "not a fragment program", 0);
  if (options_.color_targets > 1) [[unlikely]] return refuse(ShaderError::Unsupported, "more than one colour target (the PP writes one)", 0);
  if (shader_.temps > gcn::TgsiShader::kMaxTemps || shader_.inputs > gcn::TgsiShader::kMaxInputs || shader_.outputs > gcn::TgsiShader::kMaxOutputs)
    [[unlikely]]
    return refuse(ShaderError::BadArgument, "a declaration count beyond the parsed form's limits", 0);
  next_vreg_ = shader_.temps;
  color_vreg_[0] = new_vreg();
  color_vreg_[1] = new_vreg();
  bool depth = false;
  for (uint32_t o = 0; o < shader_.outputs; ++o) depth |= shader_.output_semantic[o] == TgsiSemantic::Position;
  if (depth) depth_vreg_ = new_vreg();
  for (uint32_t i = 0; i < shader_.inputs; ++i) {
    const TgsiSemantic s = shader_.input_semantic[i];
    if (s == TgsiSemantic::Generic || s == TgsiSemantic::Color || s == TgsiSemantic::Fog) location_[i] = static_cast<uint16_t>(varyings_++);
  }
  for (const gcn::TgsiInst& in : shader_.instructions) {
    const ShaderError e = instruction(in);
    if (e != ShaderError::None) [[unlikely]] return e;
    if (in.op == TgsiOp::End) break;
  }
  if (!if_stack_.empty()) [[unlikely]] return refuse(ShaderError::Parse, "IF without ENDIF", 0);
  // The last instruction: the colour output in its register (a move onto itself), COLOR[1] kept live, the depth from z into its register's x.
  const uint32_t last = open();
  vmul(last, vec4_mul_op::kMov, Dest{color_vreg_[0], 0xF, outmod::kNone}, vreg_operand(color_vreg_[0]), nullptr);
  if (color_written_ & 2u) ref(last, color_vreg_[1], Ref::KeepAlive, 0);
  if (depth) {
    depth_out_ = new_vreg();
    const ScalarDest dx{depth_out_, 0, outmod::kNone};
    fmul(last, float_mul_op::kMov, &dx, vreg_operand(depth_vreg_), 2, nullptr, 0);
  }
  if (too_many_) [[unlikely]] return refuse(ShaderError::TooLarge, "too many temporaries", 0);
  if (oom_) [[unlikely]] return refuse(ShaderError::OutOfMemory, "out of memory", 0);
  const ShaderError allocated = allocate_and_patch();
  if (allocated != ShaderError::None) [[unlikely]] return allocated;
  if (depth) {
    // The register of depth_out: the one its single reference was patched with (the scalar mov's destination / 4).
    depth_register_ = code_[code_.count() - 1].get(FloatMul::Field::Dest) >> 2;
  }
  return finish();
}

ShaderError PpCompiler::finish() {
  if (!ok_) [[unlikely]] return refuse(ShaderError::Unsupported, "internal: an instruction field did not fit", 0);
  const uint32_t instructions = static_cast<uint32_t>(code_.count());
  List<uint32_t> targets(allocator_);
  if (!targets.resize(instructions)) [[unlikely]] return refuse(ShaderError::OutOfMemory, "out of memory", 0);
  for (uint32_t i = 0; i < instructions; ++i) {
    const uint32_t label = branch_label_[i];
    targets[i] = label == kBad ? kPpNoBranch : labels_[label];
  }
  if (!link_pp_program(code_.view(), targets.view())) [[unlikely]] return refuse(ShaderError::Unsupported, "internal: a branch without a target", 0);
  const uint32_t words = pp_program_words(code_.view());
  if (options_.max_code_bytes != 0 && uint64_t{words} * 4 > options_.max_code_bytes) [[unlikely]]
    return refuse(ShaderError::TooLarge, "the program is longer than max_code_bytes", 0);
  List<uint32_t> encoded(allocator_);
  if (!encoded.resize(words)) [[unlikely]] return refuse(ShaderError::OutOfMemory, "out of memory", 0);
  if (!encode_pp_program(code_.view(), encoded.view())) [[unlikely]] return refuse(ShaderError::Unsupported, "internal: encoding failed", 0);
  // Every program the compiler writes passes the PP program rules; anything else is a compiler bug, not something to hand the hardware.
  PpProgramIssue issue;
  if (!check_pp_program(encoded.view(), &issue)) [[unlikely]] return refuse(ShaderError::Unsupported, pp_program_error_name(issue.error), 0);
  out_.code.clear();
  if (!gpu::shader_append_words(out_.code, ArrayView<const uint32_t>(encoded.view()))) [[unlikely]]
    return refuse(ShaderError::OutOfMemory, "out of memory", 0);

  gpu::ShaderMetadata& m = out_.metadata;
  m.stage = gpu::ShaderBackendStage::Fragment;
  m.code_bytes = words * 4;
  m.code_alignment = 32;   // RSW word 9 holds the address in bits 31:5
  m.input_count = shader_.inputs;
  for (uint32_t i = 0; i < shader_.inputs; ++i) {
    gpu::ShaderLink& l = m.inputs[i];
    l.semantic = shader_.input_semantic[i];
    l.semantic_index = shader_.input_semantic_index[i];
    l.flat = shader_.input_flat[i];
    const TgsiSemantic s = l.semantic;
    l.location = s == TgsiSemantic::Generic || s == TgsiSemantic::Color || s == TgsiSemantic::Fog ? location_[i] : gpu::ShaderLink::kNoLocation;
  }
  m.output_count = shader_.outputs;
  for (uint32_t o = 0; o < shader_.outputs; ++o) {
    m.outputs[o].semantic = shader_.output_semantic[o];
    m.outputs[o].semantic_index = shader_.output_semantic_index[o];
  }
  m.samplers_used = samplers_used_;
  m.color_outputs = color_written_;
  m.constant_rows = constant_rows_;
  m.vector_registers = registers_used_;
  m.discards = discards_;
  m.writes_depth = depth_vreg_ != kNoVreg;
  m.target[pp_target::kFirstInstructionWords] = code_[0].words();
  m.target[pp_target::kColorRegister] = color_register_;
  m.target[pp_target::kColor1Register] = color1_register_;
  m.target[pp_target::kDepthRegister] = depth_register_;
  m.target[pp_target::kVaryingCount] = varyings_;
  m.target[pp_target::kInstructionCount] = instructions;
  m.target[pp_target::kStackSlots] = stack_slots_;
  return ShaderError::None;
}

}  // namespace

ShaderError compile_pp_tgsi(allocators::IAllocator& allocator, const gcn::TgsiShader& program, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) {
  PpCompiler compiler(allocator, program, options, out);
  return compiler.run();
}

ShaderError MaliUtgardShaderBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  if (!supports(source.stage)) [[unlikely]] {
    out.message = "the Mali Utgard backend compiles vertex and fragment programs only";
    return ShaderError::BadArgument;
  }
  gcn::TgsiShader storage(allocator_);
  ShaderError error = ShaderError::None;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]] return error;
  if (source.stage == gpu::ShaderBackendStage::Vertex) return compile_gp_tgsi(allocator_, *program, options, out);
  return compile_pp_tgsi(allocator_, *program, options, out);
}

}  // namespace hardware::mali_utgard

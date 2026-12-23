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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Builder.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Layout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Legalize.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Operands.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3RegAlloc.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::adreno_ir3 {

namespace {

using gcn::TgsiFile;
using gcn::TgsiInst;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gcn::TgsiShader;
using gcn::TgsiSrc;
using gpu::ShaderError;

constexpr uint32_t kNoValue = 0xffffffffu;
constexpr uint32_t kTempVars = TgsiShader::kMaxTemps * 4;
constexpr uint32_t kVarCount = kTempVars + TgsiShader::kMaxOutputs * 4;
constexpr uint32_t kMaxIfDepth = 64;
constexpr uint32_t kMaxVregs = 0xfffe;
constexpr uint32_t kFloatOne = 0x3f800000u;
constexpr uint32_t kFloatHalf = 0x3f000000u;

// The bits of an immediate component. TgsiParse keeps immediates as `float` (the integers' bits for UINT32/INT32); the kernel is built
// without floating point on some targets, so the four 4-byte values are read as bytes, within the object's own size. TgsiImmediate is
// a trivially copyable array of four 4-byte values with no padding, and every target is little-endian.
uint32_t immediate_bits(const gcn::TgsiImmediate& imm, uint32_t comp) {
  static_assert(sizeof(gcn::TgsiImmediate) == 16, "four 32-bit values");
  const ConstByteView bytes(reinterpret_cast<const uint8_t*>(&imm), sizeof(imm));
  const ConstByteView v = bytes.subview((comp & 3) * 4, 4);
  return static_cast<uint32_t>(v[0]) | static_cast<uint32_t>(v[1]) << 8 | static_cast<uint32_t>(v[2]) << 16 | static_cast<uint32_t>(v[3]) << 24;
}

// How a TGSI operand's modifiers and immediates are read: float (absneg is a float sign operation), integer (absneg is an integer
// negate/absolute value), bits (bitwise operations, where the multisrc absneg bit means "not": modifiers are applied separately).
enum class Cls : uint8_t { Float, Int, Bits };

struct Opnd {
  enum class Kind : uint8_t { None, Vreg, Const, Imm, Flut, Fixed };
  Kind kind = Kind::None;
  uint16_t vreg = 0;
  uint8_t comp = 0;
  uint16_t value = 0;      // constant regid, float-table index, fixed regid
  uint32_t imm = 0;        // immediate bits
  uint8_t absneg = 0;
};

enum class IKind : uint8_t { Cat1, Cat2, Cat3, Cat4, Cat5, Branch, Jump, Kill, End };

struct Ir {
  IKind kind = IKind::End;
  Encoding op = Encoding::Nop;
  Opnd dst;
  Opnd src[3];
  uint8_t cond = 0;
  bool saturate = false;
  bool dst_convert = false;       // cat2: the destination is half while the sources are full (a 16-bit boolean)
  bool neg[3] = {};               // cat3 negate bits
  uint8_t src_type = kTypeU32;    // cat1
  uint8_t dst_type = kTypeU32;
  uint8_t round = 0;
  uint8_t wrmask = 0;             // cat5
  uint8_t sampler = 0;
  bool is_3d = false;
  bool has_src2 = false;
  bool inv = false;               // branch on p0.x false
  uint32_t label = 0;             // branch target
};

struct IfFrame {
  uint32_t else_label = 0;
  uint32_t end_label = 0;
  bool has_else = false;
  uint32_t first_key = 0;         // this region's merge entries in Compiler::merges_
  uint32_t key_count = 0;
};

struct Merge {
  uint16_t key = 0;               // the variable
  uint32_t merged = kNoValue;     // the value after ENDIF
  uint32_t before = kNoValue;     // the value before IF
};

class Compiler {
 public:
  Compiler(allocators::IAllocator& allocator, const ChipInfo& chip, const TgsiShader& s, const gpu::ShaderOptions& options,
           gpu::ShaderBinary& out)
      : allocator_(allocator), chip_(chip), s_(s), options_(options), out_(out), vars_(allocator), ir_(allocator), vregs_(allocator),
        labels_(allocator), merges_(allocator), written_(allocator),
        region_start_(allocator), region_count_(allocator) {}

  ShaderError run();

 private:
  // --- failure ---
  bool fail(ShaderError e, const char* message, uint32_t line = 0) {
    if (error_ == ShaderError::None) {
      error_ = e;
      out_.message = message;
      out_.line = line;
    }
    return false;
  }
  bool oom() { return fail(ShaderError::OutOfMemory, "out of memory"); }

  // --- values ---
  static uint32_t value(uint16_t vreg, uint8_t comp = 0) { return static_cast<uint32_t>(vreg) << 2 | comp; }
  static Opnd opnd(uint32_t v) {
    Opnd o;
    o.kind = Opnd::Kind::Vreg;
    o.vreg = static_cast<uint16_t>(v >> 2);
    o.comp = static_cast<uint8_t>(v & 3);
    return o;
  }
  uint32_t pos() const { return static_cast<uint32_t>(ir_.count()) + 1; }

  bool new_vreg(RegFile file, uint8_t width, uint16_t* out, uint8_t align = 1, uint8_t fixed = kNotFixed) {
    if (vregs_.count() >= kMaxVregs) [[unlikely]] return fail(ShaderError::TooLarge, "too many values");
    VirtualRegister r;
    r.start = UINT32_MAX;
    r.end = 0;
    r.file = file;
    r.width = width;
    r.align = align;
    r.fixed = fixed;
    if (!vregs_.push_back(r)) [[unlikely]] return oom();
    *out = static_cast<uint16_t>(vregs_.count() - 1);
    return true;
  }
  void touch(uint16_t vreg, uint32_t at) {
    VirtualRegister& r = vregs_[vreg];
    if (at < r.start) r.start = at;
    if (at > r.end) r.end = at;
  }
  bool emit(Ir& ir) {
    const uint32_t at = pos();
    if (ir.dst.kind == Opnd::Kind::Vreg) touch(ir.dst.vreg, at);
    for (const Opnd& o : ir.src)
      if (o.kind == Opnd::Kind::Vreg) touch(o.vreg, at);
    if (!ir_.push_back(ir)) [[unlikely]] return oom();
    return true;
  }
  bool new_label(uint32_t* label) {
    if (!labels_.push_back(kNoValue)) [[unlikely]] return oom();
    *label = static_cast<uint32_t>(labels_.count() - 1);
    return true;
  }
  void place(uint32_t label) { labels_[label] = static_cast<uint32_t>(ir_.count()); }

  // --- instruction helpers; each returns false on failure and writes its result value ---
  bool mov_imm(uint32_t bits, uint32_t* result);
  bool materialize(Opnd o, Cls cls, Opnd* out);
  bool fit_multisrc(Opnd& o, Cls cls);
  bool alu2(Encoding op, Opnd a, Opnd b, Cls cls, uint32_t* result, uint8_t cond = 0);
  bool alu3(Encoding op, Opnd a, Opnd b, Opnd c, Cls cls, bool negate_bits, uint32_t* result);
  bool alu4(Encoding op, Opnd a, uint32_t* result);
  bool cov(Opnd a, uint8_t src_type, uint8_t dst_type, uint8_t round, uint32_t* result);
  bool compare(Encoding op, uint8_t cond, Opnd a, Opnd b, Cls cls, uint32_t* result);
  bool compare_p0(Encoding op, uint8_t cond, Opnd a, Opnd b, Cls cls);
  bool bool_to_float(uint32_t b, uint32_t* result);
  bool bool_to_full(uint32_t b, uint32_t* result);
  bool bool_to_mask(uint32_t b, uint32_t* result);
  bool saturate(uint32_t v, uint32_t first_ir, uint32_t* result);
  bool umul(Opnd a, Opnd b, uint32_t* result);
  bool umul_hi(Opnd a, Opnd b, uint32_t* result);
  bool shift(Encoding op, Opnd a, Opnd b, uint32_t* result);

  // --- TGSI ---
  bool scan();
  bool prologue();
  bool read(const TgsiSrc& s, uint32_t comp, Opnd* out, uint32_t line);
  bool component(const TgsiInst& in, uint32_t comp, uint32_t* result);
  bool scalar_op(const TgsiInst& in, uint32_t* result);
  bool texture(const TgsiInst& in, uint32_t (&results)[4]);
  bool kill(const TgsiInst& in);
  bool begin_if(const TgsiInst& in);
  bool branch_end_copies(const IfFrame& f);
  bool instruction(const TgsiInst& in);
  bool write(const TgsiInst& in, const uint32_t (&results)[4], uint32_t first_ir);
  bool epilogue();
  bool encode(ArrayView<const uint8_t> regids, List<uint64_t>& words);
  bool finish(const List<uint64_t>& words, const RegisterUsage& usage);

  static int32_t key_of(TgsiFile file, uint32_t index, uint32_t comp) {
    if (file == TgsiFile::Temp && index < TgsiShader::kMaxTemps) return static_cast<int32_t>(index * 4 + comp);
    if (file == TgsiFile::Out && index < TgsiShader::kMaxOutputs) return static_cast<int32_t>(kTempVars + index * 4 + comp);
    return -1;
  }

  allocators::IAllocator& allocator_;
  const ChipInfo& chip_;
  const TgsiShader& s_;
  const gpu::ShaderOptions& options_;
  gpu::ShaderBinary& out_;
  ShaderError error_ = ShaderError::None;

  List<uint32_t> vars_;           // the current value of each TEMP/OUT component
  List<Ir> ir_;
  List<VirtualRegister> vregs_;
  List<uint32_t> labels_;         // label -> the IR index it marks
  List<Merge> merges_;            // the merge entries of the open IF regions
  List<uint16_t> written_;        // the keys each IF region writes, grouped by IF (region_start_, region_count_)
  List<uint32_t> region_start_;
  List<uint32_t> region_count_;

  IfFrame frames_[kMaxIfDepth];
  uint32_t depth_ = 0;
  uint32_t max_depth_ = 0;
  uint32_t if_seen_ = 0;          // IF instructions met so far (the index of the next IF's region)

  uint32_t inputs_[TgsiShader::kMaxInputs][4] = {};   // the value of each input component
  uint8_t input_mask_[TgsiShader::kMaxInputs] = {};
  uint16_t input_vreg_[TgsiShader::kMaxInputs] = {};
  bool input_is_vector_[TgsiShader::kMaxInputs] = {};
  uint16_t output_vreg_[TgsiShader::kMaxOutputs] = {};
  uint8_t output_mask_[TgsiShader::kMaxOutputs] = {};
  uint16_t ij_vreg_ = 0;
  bool uses_ij_ = false;
  bool kills_ = false;
  uint32_t const_rows_ = 0;
  uint32_t samplers_used_ = 0;
  uint32_t varying_components_ = 0;
  uint16_t depth_vreg_ = 0;
  bool writes_depth_ = false;
  List<uint8_t>* regids_ = nullptr;   // the allocation, while finish() reads it
  uint8_t key_mark_[kVarCount] = {};
};

// --- helpers ----------------------------------------------------------------------------------------------------------------------------

bool Compiler::mov_imm(uint32_t bits, uint32_t* result) {
  uint16_t v = 0;
  if (!new_vreg(RegFile::Full, 1, &v)) return false;
  Ir ir;
  ir.kind = IKind::Cat1;
  ir.op = Encoding::MovImmed;
  ir.dst = opnd(value(v));
  ir.src[0].kind = Opnd::Kind::Imm;
  ir.src[0].imm = bits;
  ir.src_type = ir.dst_type = kTypeU32;
  *result = value(v);
  return emit(ir);
}

// Applies the modifiers of an immediate to its bits (the float sign operations, or integer negate and absolute value).
uint32_t apply_modifiers(uint32_t bits, uint8_t absneg, Cls cls) {
  if (cls == Cls::Float) {
    if (absneg & kAbsnegAbs) bits &= 0x7fffffffu;
    if (absneg & kAbsnegNeg) bits ^= 0x80000000u;
    return bits;
  }
  const int32_t v = static_cast<int32_t>(bits);
  uint32_t r = bits;
  if ((absneg & kAbsnegAbs) && v < 0) r = 0u - bits;
  if (absneg & kAbsnegNeg) r = 0u - r;
  return r;
}

// Puts an operand into a register of its own: immediates and float-table entries by a 32-bit mov, modifiers by absneg.f/absneg.s, a
// plain constant or register by a mov.
bool Compiler::materialize(Opnd o, Cls cls, Opnd* out) {
  uint32_t v = kNoValue;
  switch (o.kind) {
    case Opnd::Kind::Imm:
      if (!mov_imm(apply_modifiers(o.imm, o.absneg, cls), &v)) return false;
      break;
    case Opnd::Kind::Flut:
      if (!mov_imm(apply_modifiers(flut_f32_bits(o.value), o.absneg, Cls::Float), &v)) return false;
      break;
    case Opnd::Kind::Vreg:
    case Opnd::Kind::Const: {
      uint16_t r = 0;
      if (!new_vreg(RegFile::Full, 1, &r)) return false;
      Ir ir;
      ir.dst = opnd(value(r));
      ir.src[0] = o;
      if (o.absneg != 0) {
        ir.kind = IKind::Cat2;
        ir.op = cls == Cls::Float ? Encoding::AbsnegF : Encoding::AbsnegS;
      } else {
        ir.kind = IKind::Cat1;
        ir.op = o.kind == Opnd::Kind::Const ? Encoding::MovConst : Encoding::MovGpr;
        ir.src_type = ir.dst_type = kTypeU32;
      }
      if (!emit(ir)) return false;
      v = value(r);
      break;
    }
    default:
      return fail(ShaderError::BadArgument, "an operand without a value");
  }
  *out = opnd(v);
  return true;
}

// Brings an operand into a form a cat2/cat4 multisrc accepts: float immediates through the float table (else a register), integer
// immediates as signed 11-bit values (else a register), integer and bitwise modifiers applied by an instruction of their own.
bool Compiler::fit_multisrc(Opnd& o, Cls cls) {
  if (o.kind == Opnd::Kind::Imm) {
    const uint32_t bits = apply_modifiers(o.imm, o.absneg, cls);
    if (cls == Cls::Float) {
      if (const Optional<FlutMatch> m = flut_find_f32(bits); m.has_value()) {
        o.kind = Opnd::Kind::Flut;
        o.value = m.value().index;
        o.absneg = m.value().negate ? kAbsnegNeg : kAbsnegNone;
        return true;
      }
    } else {
      const int32_t v = static_cast<int32_t>(bits);
      if (v >= -1024 && v <= 1023) {
        o.imm = bits;
        o.absneg = 0;
        return true;
      }
    }
    o.absneg = 0;
    o.imm = bits;
    return materialize(o, cls, &o);
  }
  if (cls != Cls::Float && o.absneg != 0 && o.kind != Opnd::Kind::Flut) return materialize(o, Cls::Int, &o);
  return true;
}

bool Compiler::alu2(Encoding op, Opnd a, Opnd b, Cls cls, uint32_t* result, uint8_t cond) {
  const bool two = cat2_has_src2(op);
  if (!fit_multisrc(a, cls)) return false;
  if (two && !fit_multisrc(b, cls)) return false;
  // At most one source that is not a register: the conservative reading of the multisrc rules (the document gives no pairing rule).
  if (two && a.kind != Opnd::Kind::Vreg && b.kind != Opnd::Kind::Vreg && !materialize(b, cls, &b)) return false;
  uint16_t d = 0;
  if (!new_vreg(RegFile::Full, 1, &d)) return false;
  Ir ir;
  ir.kind = IKind::Cat2;
  ir.op = op;
  ir.dst = opnd(value(d));
  ir.src[0] = a;
  if (two) ir.src[1] = b;
  ir.cond = cond;
  *result = value(d);
  return emit(ir);
}

// cat3: source 2 is always a register and the sources take no absolute value; float negation goes into the negate bits when
// `negate_bits` (mad.f32), otherwise every modifier is applied by an instruction of its own (sel.b32, madsh.m16).
bool Compiler::alu3(Encoding op, Opnd a, Opnd b, Opnd c, Cls cls, bool negate_bits, uint32_t* result) {
  Opnd* srcs[3] = {&a, &b, &c};
  bool neg[3] = {};
  for (uint32_t k = 0; k < 3; ++k) {
    Opnd& o = *srcs[k];
    if (o.kind == Opnd::Kind::Imm || o.kind == Opnd::Kind::Flut) {
      if (!materialize(o, cls, &o)) return false;   // (the modifiers are applied to the bits)
      continue;
    }
    if (negate_bits && cls == Cls::Float && (o.absneg & kAbsnegNeg)) {
      neg[k] = true;
      o.absneg = static_cast<uint8_t>(o.absneg & ~kAbsnegNeg);
    }
    if (o.absneg != 0 && !materialize(o, cls == Cls::Float ? Cls::Float : Cls::Int, &o)) return false;
  }
  if (b.kind != Opnd::Kind::Vreg) {
    if (op == Encoding::MadF32 && a.kind == Opnd::Kind::Vreg) {
      const Opnd t = a;
      a = b;
      b = t;
      const bool n = neg[0];
      neg[0] = neg[1];
      neg[1] = n;
    } else if (!materialize(b, cls, &b)) {
      return false;
    }
  }
  if (a.kind == Opnd::Kind::Const && c.kind == Opnd::Kind::Const && !materialize(c, cls, &c)) return false;
  uint16_t d = 0;
  if (!new_vreg(RegFile::Full, 1, &d)) return false;
  Ir ir;
  ir.kind = IKind::Cat3;
  ir.op = op;
  ir.dst = opnd(value(d));
  ir.src[0] = a;
  ir.src[1] = b;
  ir.src[2] = c;
  for (uint32_t k = 0; k < 3; ++k) ir.neg[k] = neg[k];
  *result = value(d);
  return emit(ir);
}

bool Compiler::alu4(Encoding op, Opnd a, uint32_t* result) {
  if (!fit_multisrc(a, Cls::Float)) return false;
  uint16_t d = 0;
  if (!new_vreg(RegFile::Full, 1, &d)) return false;
  Ir ir;
  ir.kind = IKind::Cat4;
  ir.op = op;
  ir.dst = opnd(value(d));
  ir.src[0] = a;
  *result = value(d);
  return emit(ir);
}

bool Compiler::cov(Opnd a, uint8_t src_type, uint8_t dst_type, uint8_t round, uint32_t* result) {
  if (a.absneg != 0 || a.kind == Opnd::Kind::Flut) {
    if (!materialize(a, src_type == kTypeF32 ? Cls::Float : Cls::Int, &a)) return false;
  }
  uint16_t d = 0;
  if (!new_vreg(type_is_half(dst_type) ? RegFile::Half : RegFile::Full, 1, &d)) return false;
  Ir ir;
  ir.kind = IKind::Cat1;
  ir.op = a.kind == Opnd::Kind::Const ? Encoding::MovConst : a.kind == Opnd::Kind::Imm ? Encoding::MovImmed : Encoding::MovGpr;
  ir.dst = opnd(value(d));
  ir.src[0] = a;
  ir.src_type = src_type;
  ir.dst_type = dst_type;
  ir.round = round;
  *result = value(d);
  return emit(ir);
}

// A compare into a boolean register: 1 or 0 in the generation's boolean width (1.2): a full register on A3xx/A4xx, a half one later
// (the destination then has the other size than the full sources, DST_CONV).
bool Compiler::compare(Encoding op, uint8_t cond, Opnd a, Opnd b, Cls cls, uint32_t* result) {
  if (!fit_multisrc(a, cls) || !fit_multisrc(b, cls)) return false;
  if (a.kind != Opnd::Kind::Vreg && b.kind != Opnd::Kind::Vreg && !materialize(b, cls, &b)) return false;
  const bool half = chip_.boolean_bits == 16;
  uint16_t d = 0;
  if (!new_vreg(half ? RegFile::Half : RegFile::Full, 1, &d)) return false;
  Ir ir;
  ir.kind = IKind::Cat2;
  ir.op = op;
  ir.dst = opnd(value(d));
  ir.dst_convert = half;
  ir.src[0] = a;
  ir.src[1] = b;
  ir.cond = cond;
  *result = value(d);
  return emit(ir);
}

// A compare into p0.x (a branch or kill condition).
bool Compiler::compare_p0(Encoding op, uint8_t cond, Opnd a, Opnd b, Cls cls) {
  if (!fit_multisrc(a, cls) || !fit_multisrc(b, cls)) return false;
  if (a.kind != Opnd::Kind::Vreg && b.kind != Opnd::Kind::Vreg && !materialize(b, cls, &b)) return false;
  Ir ir;
  ir.kind = IKind::Cat2;
  ir.op = op;
  ir.dst.kind = Opnd::Kind::Fixed;
  ir.dst.value = kRegP0;
  ir.src[0] = a;
  ir.src[1] = b;
  ir.cond = cond;
  return emit(ir);
}

uint8_t bool_type(const ChipInfo& chip) { return chip.boolean_bits == 16 ? kTypeU16 : kTypeU32; }

bool Compiler::bool_to_float(uint32_t b, uint32_t* result) { return cov(opnd(b), bool_type(chip_), kTypeF32, 1, result); }

bool Compiler::bool_to_full(uint32_t b, uint32_t* result) {
  if (chip_.boolean_bits == 32) {
    *result = b;
    return true;
  }
  return cov(opnd(b), kTypeU16, kTypeU32, 0, result);
}

// 0/1 to 0/~0: the full boolean negated.
bool Compiler::bool_to_mask(uint32_t b, uint32_t* result) {
  uint32_t full = kNoValue;
  if (!bool_to_full(b, &full)) return false;
  Opnd o = opnd(full);
  o.absneg = kAbsnegNeg;
  uint16_t d = 0;
  if (!new_vreg(RegFile::Full, 1, &d)) return false;
  Ir ir;
  ir.kind = IKind::Cat2;
  ir.op = Encoding::AbsnegS;
  ir.dst = opnd(value(d));
  ir.src[0] = o;
  *result = value(d);
  return emit(ir);
}

// The .SAT clamp to [0, 1]: folded into the instruction that produced `v` when it was emitted for this TGSI instruction and accepts
// (sat) (the cat2 float operations and mad.f32), else a (sat)absneg.f of its own.
bool Compiler::saturate(uint32_t v, uint32_t first_ir, uint32_t* result) {
  if (ir_.count() > first_ir) {
    for (uint64_t i = ir_.count(); i-- > first_ir;) {
      Ir& ir = ir_[i];
      if (ir.dst.kind != Opnd::Kind::Vreg || value(ir.dst.vreg, ir.dst.comp) != v) continue;
      const bool float_cat2 = ir.kind == IKind::Cat2 && is_float_alu(ir.op) && ir.op != Encoding::CmpsF && !ir.dst_convert;
      if (float_cat2 || (ir.kind == IKind::Cat3 && ir.op == Encoding::MadF32)) {
        ir.saturate = true;
        *result = v;
        return true;
      }
      break;
    }
  }
  uint16_t d = 0;
  if (!new_vreg(RegFile::Full, 1, &d)) return false;
  Ir ir;
  ir.kind = IKind::Cat2;
  ir.op = Encoding::AbsnegF;
  ir.dst = opnd(value(d));
  ir.src[0] = opnd(v);
  ir.saturate = true;
  *result = value(d);
  return emit(ir);
}

// 32 x 32 -> low 32 bits: mull.u, then madsh.m16 twice (11.2.3).
bool Compiler::umul(Opnd a, Opnd b, uint32_t* result) {
  if (a.kind != Opnd::Kind::Vreg || a.absneg != 0) {
    if (!fit_multisrc(a, Cls::Int) || (a.kind != Opnd::Kind::Vreg && !materialize(a, Cls::Int, &a))) return false;
  }
  if (b.kind != Opnd::Kind::Vreg || b.absneg != 0) {
    if (!fit_multisrc(b, Cls::Int) || (b.kind != Opnd::Kind::Vreg && !materialize(b, Cls::Int, &b))) return false;
  }
  uint32_t lo = kNoValue, t = kNoValue;
  if (!alu2(Encoding::MullU, a, b, Cls::Int, &lo)) return false;
  if (!alu3(Encoding::MadshM16, a, b, opnd(lo), Cls::Int, false, &t)) return false;
  return alu3(Encoding::MadshM16, b, a, opnd(t), Cls::Int, false, result);
}

// 32 x 32 -> high 32 bits from 16-bit pieces: hh + (lh >> 16) + (hl >> 16) + (((ll >> 16) + (lh & 0xffff) + (hl & 0xffff)) >> 16).
bool Compiler::umul_hi(Opnd a, Opnd b, uint32_t* result) {
  Opnd sixteen;
  sixteen.kind = Opnd::Kind::Imm;
  sixteen.imm = 16;
  Opnd low_mask;
  low_mask.kind = Opnd::Kind::Imm;
  low_mask.imm = 0xffff;
  if (!fit_multisrc(a, Cls::Int) || !fit_multisrc(b, Cls::Int)) return false;
  if (a.kind != Opnd::Kind::Vreg && !materialize(a, Cls::Int, &a)) return false;
  if (b.kind != Opnd::Kind::Vreg && !materialize(b, Cls::Int, &b)) return false;
  if (!fit_multisrc(low_mask, Cls::Bits)) return false;
  uint32_t ah, bh, ll, lh, hl, hh, t, mid, hi;
  if (!alu2(Encoding::ShrB, a, sixteen, Cls::Bits, &ah) || !alu2(Encoding::ShrB, b, sixteen, Cls::Bits, &bh)) return false;
  if (!alu2(Encoding::MullU, a, b, Cls::Int, &ll) || !alu2(Encoding::MullU, a, opnd(bh), Cls::Int, &lh) ||
      !alu2(Encoding::MullU, opnd(ah), b, Cls::Int, &hl) || !alu2(Encoding::MullU, opnd(ah), opnd(bh), Cls::Int, &hh)) {
    return false;
  }
  uint32_t ll_hi, lh_lo, hl_lo, lh_hi, hl_hi, mid_hi;
  if (!alu2(Encoding::ShrB, opnd(ll), sixteen, Cls::Bits, &ll_hi) || !alu2(Encoding::AndB, opnd(lh), low_mask, Cls::Bits, &lh_lo) ||
      !alu2(Encoding::AndB, opnd(hl), low_mask, Cls::Bits, &hl_lo) || !alu2(Encoding::AddU, opnd(ll_hi), opnd(lh_lo), Cls::Int, &t) ||
      !alu2(Encoding::AddU, opnd(t), opnd(hl_lo), Cls::Int, &mid) || !alu2(Encoding::ShrB, opnd(lh), sixteen, Cls::Bits, &lh_hi) ||
      !alu2(Encoding::ShrB, opnd(hl), sixteen, Cls::Bits, &hl_hi) || !alu2(Encoding::ShrB, opnd(mid), sixteen, Cls::Bits, &mid_hi) ||
      !alu2(Encoding::AddU, opnd(hh), opnd(lh_hi), Cls::Int, &hi) || !alu2(Encoding::AddU, opnd(hi), opnd(hl_hi), Cls::Int, &t)) {
    return false;
  }
  return alu2(Encoding::AddU, opnd(t), opnd(mid_hi), Cls::Int, result);
}

// Shifts by the low five bits of the count (the TGSI rule): the count is masked first.
bool Compiler::shift(Encoding op, Opnd a, Opnd b, uint32_t* result) {
  if (b.kind == Opnd::Kind::Imm) {
    b.imm = apply_modifiers(b.imm, b.absneg, Cls::Int) & 31u;
    b.absneg = 0;
  } else {
    Opnd mask;
    mask.kind = Opnd::Kind::Imm;
    mask.imm = 31;
    uint32_t masked = kNoValue;
    if (!fit_multisrc(b, Cls::Int) || !alu2(Encoding::AndB, b, mask, Cls::Bits, &masked)) return false;
    b = opnd(masked);
  }
  return alu2(op, a, b, Cls::Bits, result);
}

// --- TGSI ---------------------------------------------------------------------------------------------------------------------------------

// Checks the program and records which inputs are read, which constants and samplers are used, and the variables each IF region writes.
// The channels of each source an instruction reads (before the swizzle): the written channels for a component-wise operation, x for the
// scalar ones and the conditions, the coordinate channels of a lookup. Only the inputs fetched depend on it.
uint8_t channels_read(const TgsiInst& in) {
  switch (in.op) {
    case TgsiOp::Rcp: case TgsiOp::Rsq: case TgsiOp::Sqrt: case TgsiOp::Ex2: case TgsiOp::Lg2: case TgsiOp::Sin: case TgsiOp::Cos:
    case TgsiOp::Pow: case TgsiOp::If: case TgsiOp::Uif:
      return 0x1;
    case TgsiOp::Dp2: return 0x3;
    case TgsiOp::Dp3: case TgsiOp::Xpd: return 0x7;
    case TgsiOp::Dp4: case TgsiOp::KillIf: return 0xf;
    case TgsiOp::Tex: return 0x7;
    case TgsiOp::Txb: case TgsiOp::Txl: return 0xf;
    default: return static_cast<uint8_t>(in.dst.mask & 0xf);
  }
}

bool Compiler::scan() {
  if (!vars_.resize(kVarCount)) [[unlikely]] return oom();
  for (uint64_t i = 0; i < vars_.count(); ++i) vars_[i] = kNoValue;
  uint32_t open[kMaxIfDepth] = {};
  uint32_t depth = 0;
  // The keys each IF region writes (nested regions included), collected as (IF index << 16 | key) pairs, then grouped by IF.
  List<uint32_t> pairs(allocator_);
  uint32_t ifs = 0;
  const bool fragment = s_.fragment;
  for (const TgsiInst& in : s_.instructions) {
    for (uint32_t k = 0; k < in.src_count && k < 3; ++k) {
      const TgsiSrc& src = in.src[k];
      if (src.file == TgsiFile::In) {
        if (src.index >= s_.inputs || src.index >= TgsiShader::kMaxInputs) [[unlikely]] return fail(ShaderError::BadArgument, "an input that is not declared", in.line);
        const uint8_t read = channels_read(in);
        for (uint32_t c = 0; c < 4; ++c)
          if (read >> c & 1) input_mask_[src.index] |= static_cast<uint8_t>(1u << (src.swizzle[c] & 3));
      } else if (src.file == TgsiFile::Const) {
        if (src.index >= TgsiShader::kMaxConsts) [[unlikely]] return fail(ShaderError::BadArgument, "a constant out of range", in.line);
        if (src.index + 1u > const_rows_) const_rows_ = src.index + 1u;
      } else if (src.file == TgsiFile::Imm) {
        if (src.index >= s_.immediates.count()) [[unlikely]] return fail(ShaderError::BadArgument, "an immediate that is not declared", in.line);
      } else if (src.file == TgsiFile::Temp) {
        if (src.index >= TgsiShader::kMaxTemps) [[unlikely]] return fail(ShaderError::BadArgument, "a temporary out of range", in.line);
      } else if (src.file == TgsiFile::Out) {
        if (src.index >= s_.outputs || src.index >= TgsiShader::kMaxOutputs) [[unlikely]] return fail(ShaderError::BadArgument, "an output that is not declared", in.line);
      } else if (src.file == TgsiFile::None) [[unlikely]] {
        return fail(ShaderError::BadArgument, "a source without a register file", in.line);
      }
    }
    const bool writes = in.dst.file == TgsiFile::Temp || in.dst.file == TgsiFile::Out;
    if (in.dst.file == TgsiFile::Out && (in.dst.index >= s_.outputs || in.dst.index >= TgsiShader::kMaxOutputs)) [[unlikely]] {
      return fail(ShaderError::BadArgument, "an output that is not declared", in.line);
    }
    if (in.dst.file == TgsiFile::Temp && in.dst.index >= TgsiShader::kMaxTemps) [[unlikely]] {
      return fail(ShaderError::BadArgument, "a temporary out of range", in.line);
    }
    if (writes && depth > 0) {
      for (uint32_t c = 0; c < 4; ++c) {
        if (!(in.dst.mask >> c & 1)) continue;
        const uint32_t key = static_cast<uint32_t>(key_of(in.dst.file, in.dst.index, c));
        for (uint32_t d = 0; d < depth; ++d)
          if (!pairs.push_back(open[d] << 16 | key)) [[unlikely]] return oom();
      }
    }
    switch (in.op) {
      case TgsiOp::Tex:
      case TgsiOp::Txb:
      case TgsiOp::Txl:
        if (in.sampler >= TgsiShader::kMaxSamplers || in.sampler >= 16) [[unlikely]] return fail(ShaderError::BadArgument, "a sampler out of range", in.line);
        if (in.op == TgsiOp::Txb && !fragment) [[unlikely]] return fail(ShaderError::Unsupported, "TXB in a vertex shader", in.line);
        samplers_used_ |= 1u << in.sampler;
        break;
      case TgsiOp::Kill:
      case TgsiOp::KillIf:
        if (!fragment) [[unlikely]] return fail(ShaderError::Unsupported, "discard in a vertex shader", in.line);
        kills_ = true;
        break;
      case TgsiOp::If:
      case TgsiOp::Uif:
        if (depth >= kMaxIfDepth) [[unlikely]] return fail(ShaderError::Unsupported, "IF nested too deeply", in.line);
        if (ifs >= 0xffff) [[unlikely]] return fail(ShaderError::TooLarge, "too many IF instructions", in.line);
        open[depth++] = ifs++;
        if (depth > max_depth_) max_depth_ = depth;
        break;
      case TgsiOp::Else:
        if (depth == 0) [[unlikely]] return fail(ShaderError::BadArgument, "ELSE without IF", in.line);
        break;
      case TgsiOp::EndIf:
        if (depth == 0) [[unlikely]] return fail(ShaderError::BadArgument, "ENDIF without IF", in.line);
        --depth;
        break;
      default:
        break;
    }
  }
  if (depth != 0) [[unlikely]] return fail(ShaderError::BadArgument, "IF without ENDIF");
  // Group the keys by IF: IF i's keys are written_[region_start_[i], region_start_[i] + region_count_[i]) (a counting sort).
  if (!region_start_.resize(ifs) || !region_count_.resize(ifs) || !written_.resize(pairs.count())) [[unlikely]] return oom();
  for (uint32_t i = 0; i < ifs; ++i) region_count_[i] = 0;
  for (const uint32_t p : pairs) ++region_count_[p >> 16];
  uint32_t total = 0;
  for (uint32_t i = 0; i < ifs; ++i) {
    region_start_[i] = total;
    total += region_count_[i];
  }
  List<uint32_t> fill(allocator_);
  if (!fill.resize(ifs)) [[unlikely]] return oom();
  for (uint32_t i = 0; i < ifs; ++i) fill[i] = region_start_[i];
  for (const uint32_t p : pairs) written_[fill[p >> 16]++] = static_cast<uint16_t>(p & 0xffff);
  return true;
}

// The inputs: vertex attributes and system values in registers the hardware fills before the first instruction (position 0); fragment
// varyings fetched with bary.f/flat.b at the start of the program from location base + 4 * input + component (11.3.2, 11.4).
bool Compiler::prologue() {
  for (auto& in : inputs_)
    for (uint32_t& v : in) v = kNoValue;
  const uint32_t count = s_.inputs < TgsiShader::kMaxInputs ? s_.inputs : TgsiShader::kMaxInputs;
  if (!s_.fragment) {
    for (uint32_t i = 0; i < count; ++i) {
      if (input_mask_[i] == 0) continue;
      const TgsiSemantic sem = s_.input_semantic[i];
      uint16_t v = 0;
      if (sem == TgsiSemantic::VertexId || sem == TgsiSemantic::Instance) {
        // A system value of VFD_CNTL_1: one register (11.3.1); every component reads it.
        if (!new_vreg(RegFile::Full, 1, &v)) return false;
        for (uint32_t c = 0; c < 4; ++c) inputs_[i][c] = value(v);
        input_is_vector_[i] = false;
      } else {
        const uint8_t width = static_cast<uint8_t>(32 - __builtin_clz(static_cast<uint32_t>(input_mask_[i])));
        if (!new_vreg(RegFile::Full, width, &v)) return false;
        for (uint32_t c = 0; c < width; ++c) inputs_[i][c] = value(v, static_cast<uint8_t>(c));
        input_is_vector_[i] = true;
      }
      input_vreg_[i] = v;
      touch(v, 0);
    }
    return true;
  }
  bool any = false;
  for (uint32_t i = 0; i < count; ++i) {
    if (input_mask_[i] == 0) continue;
    const TgsiSemantic sem = s_.input_semantic[i];
    if (sem == TgsiSemantic::Position || sem == TgsiSemantic::Face) [[unlikely]] {
      // The document names the registers (XYCOORDREGID, FACEREGID) but not the format of their values (status file).
      return fail(ShaderError::Unsupported, "the fragment position and face are not supported");
    }
    any = true;
  }
  if (!any) return true;
  uses_ij_ = true;
  if (!new_vreg(RegFile::Full, 2, &ij_vreg_, 1, regid(0, 0))) return false;
  touch(ij_vreg_, 0);
  const uint32_t base = chip_.generation <= Generation::A4xx ? 8 : 0;
  for (uint32_t i = 0; i < count; ++i) {
    for (uint32_t c = 0; c < 4; ++c) {
      if (!(input_mask_[i] >> c & 1)) continue;
      const uint32_t location = base + i * 4 + c;
      uint16_t v = 0;
      if (!new_vreg(RegFile::Full, 1, &v)) return false;
      Ir ir;
      ir.kind = IKind::Cat2;
      // flat.b (A6xx+) fetches the provoking vertex's value; before A6xx a flat input is a bary.f with the flat interpolation mode the
      // family unit programs from ShaderLink::flat.
      ir.op = s_.input_flat[i] && chip_.has(kFeatureA6xxBase) ? Encoding::FlatB : Encoding::BaryF;
      ir.dst = opnd(value(v));
      ir.src[0].kind = Opnd::Kind::Imm;
      ir.src[0].imm = location;
      ir.src[1] = opnd(value(ij_vreg_));
      if (!emit(ir)) return false;
      inputs_[i][c] = value(v);
      if (location + 1 > varying_components_) varying_components_ = location + 1;
    }
  }
  return true;
}

// One component of a TGSI source, after the swizzle, with its modifiers.
bool Compiler::read(const TgsiSrc& s, uint32_t comp, Opnd* out, uint32_t line) {
  const uint8_t sw = static_cast<uint8_t>(s.swizzle[comp & 3] & 3);
  Opnd o;
  switch (s.file) {
    case TgsiFile::Temp:
    case TgsiFile::Out: {
      const int32_t key = key_of(s.file, s.index, sw);
      if (key < 0) [[unlikely]] return fail(ShaderError::BadArgument, "a register out of range", line);
      uint32_t v = vars_[static_cast<uint32_t>(key)];
      if (v == kNoValue) {
        // Read before it is written: TGSI promises no value. The component gets a register of its own so later reads agree.
        uint16_t r = 0;
        if (!new_vreg(RegFile::Full, 1, &r)) return false;
        v = value(r);
        vars_[static_cast<uint32_t>(key)] = v;
      }
      o = opnd(v);
      break;
    }
    case TgsiFile::In: {
      const uint32_t v = s.index < TgsiShader::kMaxInputs ? inputs_[s.index][sw] : kNoValue;
      if (v == kNoValue) [[unlikely]] return fail(ShaderError::BadArgument, "an input that is not declared", line);
      o = opnd(v);
      break;
    }
    case TgsiFile::Const:
      o.kind = Opnd::Kind::Const;
      o.value = static_cast<uint16_t>(s.index * 4u + sw);
      break;
    case TgsiFile::Imm:
      if (s.index >= s_.immediates.count()) [[unlikely]] return fail(ShaderError::BadArgument, "an immediate that is not declared", line);
      o.kind = Opnd::Kind::Imm;
      o.imm = immediate_bits(s_.immediates[s.index], sw);
      break;
    default:
      return fail(ShaderError::BadArgument, "a source without a register file", line);
  }
  o.absneg = static_cast<uint8_t>((s.absolute ? kAbsnegAbs : 0) | (s.negate ? kAbsnegNeg : 0));
  *out = o;
  return true;
}

Opnd immediate(uint32_t bits) {
  Opnd o;
  o.kind = Opnd::Kind::Imm;
  o.imm = bits;
  return o;
}

Opnd negated(Opnd o) {
  o.absneg = static_cast<uint8_t>(o.absneg ^ kAbsnegNeg);
  return o;
}

Opnd absolute(Opnd o) {
  o.absneg = kAbsnegAbs;   // |x| of whatever sign the source had
  return o;
}

// The component-wise operations: one result per written component.
bool Compiler::component(const TgsiInst& in, uint32_t comp, uint32_t* result) {
  Opnd a, b, c;
  if (in.src_count > 0 && !read(in.src[0], comp, &a, in.line)) return false;
  if (in.src_count > 1 && !read(in.src[1], comp, &b, in.line)) return false;
  if (in.src_count > 2 && !read(in.src[2], comp, &c, in.line)) return false;
  uint32_t t = kNoValue, u = kNoValue;
  switch (in.op) {
    case TgsiOp::Mov:
      if (a.kind == Opnd::Kind::Vreg && a.absneg == 0) {
        *result = value(a.vreg, a.comp);
        return true;
      }
      if (a.kind == Opnd::Kind::Imm && a.absneg == 0) return mov_imm(a.imm, result);
      if (!materialize(a, Cls::Float, &a)) return false;
      *result = value(a.vreg, a.comp);
      return true;
    case TgsiOp::Abs:
    case TgsiOp::Neg: {
      Opnd m = in.op == TgsiOp::Abs ? absolute(a) : negated(a);
      if (!materialize(m, Cls::Float, &m)) return false;
      *result = value(m.vreg, m.comp);
      return true;
    }
    case TgsiOp::Add: return alu2(Encoding::AddF, a, b, Cls::Float, result);
    case TgsiOp::Sub: return alu2(Encoding::AddF, a, negated(b), Cls::Float, result);
    case TgsiOp::Mul: return alu2(Encoding::MulF, a, b, Cls::Float, result);
    case TgsiOp::Max: return alu2(Encoding::MaxF, a, b, Cls::Float, result);
    case TgsiOp::Min: return alu2(Encoding::MinF, a, b, Cls::Float, result);
    case TgsiOp::Mad: return alu3(Encoding::MadF32, a, b, c, Cls::Float, true, result);
    case TgsiOp::Div:
      return alu4(Encoding::Rcp, b, &t) && alu2(Encoding::MulF, a, opnd(t), Cls::Float, result);
    case TgsiOp::Lrp:   // a * b + (1 - a) * c = a * (b - c) + c
      return alu2(Encoding::AddF, b, negated(c), Cls::Float, &t) && alu3(Encoding::MadF32, a, opnd(t), c, Cls::Float, true, result);
    case TgsiOp::Frc:   // a - floor(a)
      return alu2(Encoding::FloorF, a, Opnd(), Cls::Float, &t) && alu2(Encoding::AddF, a, negated(opnd(t)), Cls::Float, result);
    case TgsiOp::Flr: return alu2(Encoding::FloorF, a, Opnd(), Cls::Float, result);
    case TgsiOp::Ceil: return alu2(Encoding::CeilF, a, Opnd(), Cls::Float, result);
    case TgsiOp::Trunc: return alu2(Encoding::TruncF, a, Opnd(), Cls::Float, result);
    case TgsiOp::Round: return alu2(Encoding::RndneF, a, Opnd(), Cls::Float, result);
    case TgsiOp::Ssg: return alu2(Encoding::SignF, a, Opnd(), Cls::Float, result);
    case TgsiOp::Cmp:   // a < 0 ? b : c
      return compare(Encoding::CmpsF, kCondLt, a, immediate(0), Cls::Float, &t) && bool_to_full(t, &u) &&
             alu3(Encoding::SelB32, b, opnd(u), c, Cls::Float, false, result);
    case TgsiOp::Seq: return compare(Encoding::CmpsF, kCondEq, a, b, Cls::Float, &t) && bool_to_float(t, result);
    case TgsiOp::Sne: return compare(Encoding::CmpsF, kCondNe, a, b, Cls::Float, &t) && bool_to_float(t, result);
    case TgsiOp::Sge: return compare(Encoding::CmpsF, kCondGe, a, b, Cls::Float, &t) && bool_to_float(t, result);
    case TgsiOp::Slt: return compare(Encoding::CmpsF, kCondLt, a, b, Cls::Float, &t) && bool_to_float(t, result);
    case TgsiOp::Sgt: return compare(Encoding::CmpsF, kCondGt, a, b, Cls::Float, &t) && bool_to_float(t, result);
    case TgsiOp::Sle: return compare(Encoding::CmpsF, kCondLe, a, b, Cls::Float, &t) && bool_to_float(t, result);
    case TgsiOp::Fseq: return compare(Encoding::CmpsF, kCondEq, a, b, Cls::Float, &t) && bool_to_mask(t, result);
    case TgsiOp::Fsne: return compare(Encoding::CmpsF, kCondNe, a, b, Cls::Float, &t) && bool_to_mask(t, result);
    case TgsiOp::Fslt: return compare(Encoding::CmpsF, kCondLt, a, b, Cls::Float, &t) && bool_to_mask(t, result);
    case TgsiOp::Fsge: return compare(Encoding::CmpsF, kCondGe, a, b, Cls::Float, &t) && bool_to_mask(t, result);
    case TgsiOp::Useq: return compare(Encoding::CmpsU, kCondEq, a, b, Cls::Int, &t) && bool_to_mask(t, result);
    case TgsiOp::Usne: return compare(Encoding::CmpsU, kCondNe, a, b, Cls::Int, &t) && bool_to_mask(t, result);
    case TgsiOp::Uslt: return compare(Encoding::CmpsU, kCondLt, a, b, Cls::Int, &t) && bool_to_mask(t, result);
    case TgsiOp::Usge: return compare(Encoding::CmpsU, kCondGe, a, b, Cls::Int, &t) && bool_to_mask(t, result);
    case TgsiOp::Islt: return compare(Encoding::CmpsS, kCondLt, a, b, Cls::Int, &t) && bool_to_mask(t, result);
    case TgsiOp::Isge: return compare(Encoding::CmpsS, kCondGe, a, b, Cls::Int, &t) && bool_to_mask(t, result);
    case TgsiOp::Uadd: return alu2(Encoding::AddU, a, b, Cls::Int, result);
    case TgsiOp::Umul: return umul(a, b, result);
    case TgsiOp::UmulHi: return umul_hi(a, b, result);
    case TgsiOp::Umad: return umul(a, b, &t) && alu2(Encoding::AddU, opnd(t), c, Cls::Int, result);
    case TgsiOp::Ineg:
      if (a.kind == Opnd::Kind::Imm) return mov_imm(apply_modifiers(a.imm, static_cast<uint8_t>(a.absneg ^ kAbsnegNeg), Cls::Int), result);
      if (!materialize(negated(a), Cls::Int, &a)) return false;
      *result = value(a.vreg, a.comp);
      return true;
    case TgsiOp::Imax: return alu2(Encoding::MaxS, a, b, Cls::Int, result);
    case TgsiOp::Imin: return alu2(Encoding::MinS, a, b, Cls::Int, result);
    case TgsiOp::Umax: return alu2(Encoding::MaxU, a, b, Cls::Int, result);
    case TgsiOp::Umin: return alu2(Encoding::MinU, a, b, Cls::Int, result);
    case TgsiOp::And: return alu2(Encoding::AndB, a, b, Cls::Bits, result);
    case TgsiOp::Or: return alu2(Encoding::OrB, a, b, Cls::Bits, result);
    case TgsiOp::Xor: return alu2(Encoding::XorB, a, b, Cls::Bits, result);
    case TgsiOp::Not: return alu2(Encoding::NotB, a, Opnd(), Cls::Bits, result);
    case TgsiOp::Shl: return shift(Encoding::ShlB, a, b, result);
    case TgsiOp::Ushr: return shift(Encoding::ShrB, a, b, result);
    case TgsiOp::Ishr: return shift(Encoding::AshrB, a, b, result);
    // Conversions: float to integer toward zero (ROUND 0), integer to float to nearest even (ROUND 1).
    case TgsiOp::F2i: return cov(a, kTypeF32, kTypeS32, 0, result);
    case TgsiOp::F2u: return cov(a, kTypeF32, kTypeU32, 0, result);
    case TgsiOp::I2f: return cov(a, kTypeS32, kTypeF32, 1, result);
    case TgsiOp::U2f: return cov(a, kTypeU32, kTypeF32, 1, result);
    case TgsiOp::Ucmp:   // a != 0 ? b : c
      return alu3(Encoding::SelB32, b, a, c, Cls::Int, false, result);
    default:
      return fail(ShaderError::Unsupported, "an instruction the compiler does not know", in.line);
  }
}

// RCP, RSQ, SQRT, EX2, LG2, SIN, COS, POW and the dot products: one value for every written component.
bool Compiler::scalar_op(const TgsiInst& in, uint32_t* result) {
  Opnd a, b;
  if (!read(in.src[0], 0, &a, in.line)) return false;
  uint32_t t = kNoValue, u = kNoValue;
  switch (in.op) {
    case TgsiOp::Rcp: return alu4(Encoding::Rcp, a, result);
    case TgsiOp::Rsq: return alu4(Encoding::Rsq, absolute(a), result);   // 1 / sqrt(|x|)
    case TgsiOp::Sqrt: return alu4(Encoding::Sqrt, a, result);
    case TgsiOp::Ex2: return alu4(Encoding::Exp2, a, result);
    case TgsiOp::Lg2: return alu4(Encoding::Log2, a, result);
    case TgsiOp::Sin: return alu4(Encoding::Sin, a, result);   // radians (11.2.5)
    case TgsiOp::Cos: return alu4(Encoding::Cos, a, result);
    case TgsiOp::Pow:   // exp2(b * log2(a))
      return read(in.src[1], 0, &b, in.line) && alu4(Encoding::Log2, a, &t) && alu2(Encoding::MulF, opnd(t), b, Cls::Float, &u) &&
             alu4(Encoding::Exp2, opnd(u), result);
    case TgsiOp::Dp2:
    case TgsiOp::Dp3:
    case TgsiOp::Dp4: {
      const uint32_t n = in.op == TgsiOp::Dp2 ? 2 : in.op == TgsiOp::Dp3 ? 3 : 4;
      if (!read(in.src[1], 0, &b, in.line) || !alu2(Encoding::MulF, a, b, Cls::Float, &t)) return false;
      for (uint32_t k = 1; k < n; ++k) {
        if (!read(in.src[0], k, &a, in.line) || !read(in.src[1], k, &b, in.line)) return false;
        if (!alu3(Encoding::MadF32, a, b, opnd(t), Cls::Float, true, &t)) return false;
      }
      *result = t;
      return true;
    }
    default:
      return fail(ShaderError::Unsupported, "an instruction the compiler does not know", in.line);
  }
}

bool Compiler::texture(const TgsiInst& in, uint32_t (&results)[4]) {
  const uint8_t target = in.sampler < TgsiShader::kMaxSamplers ? s_.sampler_target[in.sampler] : 0xff;
  uint8_t coords = 0;
  bool is_3d = false, one_d = false;
  switch (target) {
    case TgsiShader::kTarget2D: coords = 2; break;
    case TgsiShader::kTarget1D: coords = 2; one_d = true; break;
    case TgsiShader::kTarget3D:
    case TgsiShader::kTargetCube: coords = 3; is_3d = true; break;
    default:
      // How the array layer is passed (rounding, integer or float) is not in the document (status file).
      return fail(ShaderError::Unsupported, "array textures are not supported", in.line);
  }
  if (in.dst.mask == 0) return true;
  uint16_t cv = 0, dv = 0;
  if (!new_vreg(RegFile::Full, coords, &cv)) return false;
  for (uint8_t k = 0; k < coords; ++k) {
    Ir ir;
    ir.dst = opnd(value(cv, k));
    if (one_d && k == 1) {
      // A 1D texture is sampled as 2D with t = 0.5 (the open driver's convention; status file).
      ir.kind = IKind::Cat1;
      ir.op = Encoding::MovImmed;
      ir.src[0] = immediate(kFloatHalf);
      ir.src_type = ir.dst_type = kTypeU32;
    } else {
      Opnd o;
      if (!read(in.src[0], k, &o, in.line)) return false;
      if (o.kind == Opnd::Kind::Imm) {
        o.imm = apply_modifiers(o.imm, o.absneg, Cls::Float);
        o.absneg = 0;
      }
      if (o.absneg != 0) {
        ir.kind = IKind::Cat2;
        ir.op = Encoding::AbsnegF;
      } else {
        ir.kind = IKind::Cat1;
        ir.op = o.kind == Opnd::Kind::Const ? Encoding::MovConst : o.kind == Opnd::Kind::Imm ? Encoding::MovImmed : Encoding::MovGpr;
        ir.src_type = ir.dst_type = kTypeU32;
      }
      ir.src[0] = o;
    }
    if (!emit(ir)) return false;
  }
  Encoding op = Encoding::Sam;
  Opnd lod;
  bool has_lod = false;
  if (in.op == TgsiOp::Txb || in.op == TgsiOp::Txl) {
    op = in.op == TgsiOp::Txb ? Encoding::Samb : Encoding::Saml;
    if (!read(in.src[0], 3, &lod, in.line)) return false;
    has_lod = true;
  } else if (!s_.fragment) {
    // No implicit derivatives outside the fragment stage: level 0 explicitly.
    op = Encoding::Saml;
    lod = immediate(0);
    has_lod = true;
  }
  if (has_lod && (lod.kind != Opnd::Kind::Vreg || lod.absneg != 0) && !materialize(lod, Cls::Float, &lod)) return false;
  if (!new_vreg(RegFile::Full, 4, &dv)) return false;
  Ir ir;
  ir.kind = IKind::Cat5;
  ir.op = op;
  ir.dst = opnd(value(dv));
  ir.src[0] = opnd(value(cv));
  if (has_lod) ir.src[1] = lod;
  ir.has_src2 = has_lod;
  ir.wrmask = in.dst.mask;
  ir.sampler = in.sampler;
  ir.is_3d = is_3d;
  if (!emit(ir)) return false;
  for (uint8_t c = 0; c < 4; ++c) results[c] = value(dv, c);
  return true;
}

// KILL: unconditional (p0.x = 0 == 0); KILL_IF: kill where any component of the source is negative.
bool Compiler::kill(const TgsiInst& in) {
  Ir k;
  k.kind = IKind::Kill;
  if (in.op == TgsiOp::Kill) {
    uint32_t zero = kNoValue;
    if (!mov_imm(0, &zero) || !compare_p0(Encoding::CmpsU, kCondEq, opnd(zero), immediate(0), Cls::Int)) return false;
    return emit(k);
  }
  bool seen[4] = {};
  for (uint32_t c = 0; c < 4; ++c) {
    const uint8_t sw = static_cast<uint8_t>(in.src[0].swizzle[c] & 3);
    if (seen[sw]) continue;
    seen[sw] = true;
    Opnd a;
    if (!read(in.src[0], c, &a, in.line) || !compare_p0(Encoding::CmpsF, kCondLt, a, immediate(0), Cls::Float)) return false;
    if (!emit(k)) return false;
  }
  return true;
}

// IF/UIF: every variable the region writes gets a merge register, copied from the value before the branch, and again at the end of
// each branch, so that after ENDIF the variable is one register whichever way the fibers went.
bool Compiler::begin_if(const TgsiInst& in) {
  if (depth_ >= kMaxIfDepth || if_seen_ >= region_start_.count()) [[unlikely]] return fail(ShaderError::BadArgument, "IF nested too deeply", in.line);
  IfFrame f;
  if (!new_label(&f.else_label) || !new_label(&f.end_label)) return false;
  const uint32_t region = if_seen_++;
  f.first_key = static_cast<uint32_t>(merges_.count());
  for (uint32_t i = 0; i < region_count_[region]; ++i) {
    const uint16_t key = written_[region_start_[region] + i];
    if (key_mark_[key]) continue;
    key_mark_[key] = 1;
    Merge m;
    m.key = key;
    m.before = vars_[key];
    uint16_t r = 0;
    if (!new_vreg(RegFile::Full, 1, &r)) return false;
    m.merged = value(r);
    if (m.before != kNoValue) {
      Ir ir;
      ir.kind = IKind::Cat1;
      ir.op = Encoding::MovGpr;
      ir.dst = opnd(m.merged);
      ir.src[0] = opnd(m.before);
      if (!emit(ir)) return false;
    }
    if (!merges_.push_back(m)) [[unlikely]] return oom();
  }
  f.key_count = static_cast<uint32_t>(merges_.count()) - f.first_key;
  for (uint32_t i = 0; i < f.key_count; ++i) key_mark_[merges_[f.first_key + i].key] = 0;
  Opnd a;
  if (!read(in.src[0], 0, &a, in.line)) return false;
  const bool ok = in.op == TgsiOp::If ? compare_p0(Encoding::CmpsF, kCondNe, a, immediate(0), Cls::Float)
                                      : compare_p0(Encoding::CmpsU, kCondNe, a, immediate(0), Cls::Int);
  if (!ok) return false;
  Ir br;
  br.kind = IKind::Branch;
  br.op = Encoding::Br;
  br.inv = true;   // to ELSE (or ENDIF) where the condition is false
  br.label = f.else_label;
  if (!emit(br)) return false;
  frames_[depth_++] = f;
  return true;
}

bool Compiler::branch_end_copies(const IfFrame& f) {
  for (uint32_t i = 0; i < f.key_count; ++i) {
    const Merge& m = merges_[f.first_key + i];
    const uint32_t cur = vars_[m.key];
    if (cur == kNoValue || cur == m.merged) continue;
    Ir ir;
    ir.kind = IKind::Cat1;
    ir.op = Encoding::MovGpr;
    ir.dst = opnd(m.merged);
    ir.src[0] = opnd(cur);
    if (!emit(ir)) return false;
  }
  return true;
}

bool Compiler::write(const TgsiInst& in, const uint32_t (&results)[4], uint32_t first_ir) {
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(in.dst.mask >> c & 1)) continue;
    uint32_t v = results[c];
    if (v == kNoValue) [[unlikely]] return fail(ShaderError::BadArgument, "an instruction without a result", in.line);
    if (in.dst.saturate && !saturate(v, first_ir, &v)) return false;
    const int32_t key = key_of(in.dst.file, in.dst.index, c);
    if (key < 0) [[unlikely]] return fail(ShaderError::BadArgument, "a destination that is not a temporary or an output", in.line);
    vars_[static_cast<uint32_t>(key)] = v;
    if (in.dst.file == TgsiFile::Out) output_mask_[in.dst.index] |= static_cast<uint8_t>(1u << c);
  }
  return true;
}

bool Compiler::instruction(const TgsiInst& in) {
  const uint32_t first_ir = static_cast<uint32_t>(ir_.count());
  uint32_t results[4] = {kNoValue, kNoValue, kNoValue, kNoValue};
  switch (in.op) {
    case TgsiOp::If:
    case TgsiOp::Uif:
      return begin_if(in);
    case TgsiOp::Else: {
      if (depth_ == 0) [[unlikely]] return fail(ShaderError::BadArgument, "ELSE without IF", in.line);
      IfFrame& f = frames_[depth_ - 1];
      if (f.has_else) [[unlikely]] return fail(ShaderError::BadArgument, "a second ELSE", in.line);
      if (!branch_end_copies(f)) return false;
      Ir j;
      j.kind = IKind::Jump;
      j.op = Encoding::Jump;
      j.label = f.end_label;
      if (!emit(j)) return false;
      place(f.else_label);
      f.has_else = true;
      for (uint32_t i = 0; i < f.key_count; ++i) vars_[merges_[f.first_key + i].key] = merges_[f.first_key + i].before;
      return true;
    }
    case TgsiOp::EndIf: {
      if (depth_ == 0) [[unlikely]] return fail(ShaderError::BadArgument, "ENDIF without IF", in.line);
      const IfFrame f = frames_[--depth_];
      if (!branch_end_copies(f)) return false;
      if (!f.has_else) place(f.else_label);
      place(f.end_label);
      for (uint32_t i = 0; i < f.key_count; ++i) vars_[merges_[f.first_key + i].key] = merges_[f.first_key + i].merged;
      while (merges_.count() > f.first_key) (void)merges_.remove_at(merges_.count() - 1);
      return true;
    }
    case TgsiOp::Kill:
    case TgsiOp::KillIf:
      return kill(in);
    case TgsiOp::Tex:
    case TgsiOp::Txb:
    case TgsiOp::Txl:
      if (!texture(in, results)) return false;
      break;
    case TgsiOp::Rcp: case TgsiOp::Rsq: case TgsiOp::Sqrt: case TgsiOp::Ex2: case TgsiOp::Lg2: case TgsiOp::Sin: case TgsiOp::Cos:
    case TgsiOp::Pow: case TgsiOp::Dp2: case TgsiOp::Dp3: case TgsiOp::Dp4: {
      if (in.dst.mask == 0) return true;
      uint32_t v = kNoValue;
      if (!scalar_op(in, &v)) return false;
      for (uint32_t& r : results) r = v;
      break;
    }
    case TgsiOp::Xpd: {   // (a.y b.z - a.z b.y, a.z b.x - a.x b.z, a.x b.y - a.y b.x, 1)
      static constexpr uint8_t kFirst[3] = {1, 2, 0}, kSecond[3] = {2, 0, 1};
      for (uint32_t c = 0; c < 3; ++c) {
        if (!(in.dst.mask >> c & 1)) continue;
        Opnd a1, b2, a2, b1;
        uint32_t t = kNoValue;
        if (!read(in.src[0], kFirst[c], &a1, in.line) || !read(in.src[1], kSecond[c], &b2, in.line) ||
            !read(in.src[0], kSecond[c], &a2, in.line) || !read(in.src[1], kFirst[c], &b1, in.line)) {
          return false;
        }
        if (!alu2(Encoding::MulF, a2, b1, Cls::Float, &t) || !alu3(Encoding::MadF32, a1, b2, negated(opnd(t)), Cls::Float, true, &results[c])) {
          return false;
        }
      }
      if ((in.dst.mask & 8) && !mov_imm(kFloatOne, &results[3])) return false;
      break;
    }
    default:
      for (uint32_t c = 0; c < 4; ++c)
        if ((in.dst.mask >> c & 1) && !component(in, c, &results[c])) return false;
      break;
  }
  return write(in, results, first_ir);
}

// The outputs go into the registers the stage registers point at, live until `end` (11.3).
bool Compiler::epilogue() {
  const uint32_t count = s_.outputs < TgsiShader::kMaxOutputs ? s_.outputs : TgsiShader::kMaxOutputs;
  List<uint16_t> live(allocator_);
  for (uint32_t o = 0; o < count; ++o) {
    const uint8_t mask = output_mask_[o];
    if (mask == 0) continue;
    const TgsiSemantic sem = s_.output_semantic[o];
    uint8_t first = 0, width = static_cast<uint8_t>(32 - __builtin_clz(static_cast<uint32_t>(mask)));
    if (s_.fragment) {
      if (sem == TgsiSemantic::Position) {
        if (!(mask & 4)) continue;   // depth is the z component
        first = 2;
        width = 1;
      } else if (sem != TgsiSemantic::Color) [[unlikely]] {
        return fail(ShaderError::Unsupported, "a fragment output other than colour and depth");
      }
    } else if (sem == TgsiSemantic::PointSize) {
      if (!(mask & 1)) continue;
      width = 1;
    }
    uint16_t r = 0;
    if (!new_vreg(RegFile::Full, width, &r)) return false;
    for (uint8_t k = 0; k < width; ++k) {
      const uint8_t c = static_cast<uint8_t>(first + k);
      if (!(mask >> c & 1)) continue;
      Ir ir;
      ir.kind = IKind::Cat1;
      ir.op = Encoding::MovGpr;
      ir.dst = opnd(value(r, k));
      ir.src[0] = opnd(vars_[kTempVars + o * 4 + c]);
      if (!emit(ir)) return false;
    }
    output_vreg_[o] = r;
    if (s_.fragment && sem == TgsiSemantic::Position) {
      depth_vreg_ = r;
      writes_depth_ = true;
    }
    if (!live.push_back(r)) [[unlikely]] return oom();
  }
  const uint32_t at = pos();
  Ir end;
  end.kind = IKind::End;
  end.op = Encoding::End;
  if (!emit(end)) return false;
  for (const uint16_t r : live) touch(r, at);
  return true;
}

// The words, through the typed builders, with the allocated registers.
bool Compiler::encode(ArrayView<const uint8_t> regids, List<uint64_t>& words) {
  auto reg = [&](const Opnd& o) -> uint8_t {
    return o.kind == Opnd::Kind::Fixed ? static_cast<uint8_t>(o.value) : static_cast<uint8_t>(regids[o.vreg] + o.comp);
  };
  auto source = [&](const Opnd& o) -> Source {
    Source s;
    switch (o.kind) {
      case Opnd::Kind::Vreg: s = Source::gpr(reg(o)); break;
      case Opnd::Kind::Const: s = Source::constant(o.value); break;
      case Opnd::Kind::Imm: s = Source::immediate(static_cast<int32_t>(o.imm)); break;
      case Opnd::Kind::Flut: s = Source::flut(static_cast<uint8_t>(o.value), false); break;
      default: break;
    }
    s.absneg = o.absneg;
    return s;
  };
  if (!words.reserve(ir_.count())) [[unlikely]] return oom();
  for (uint64_t i = 0; i < ir_.count(); ++i) {
    const Ir& ir = ir_[i];
    uint64_t w = 0;
    BuildStatus st = BuildStatus::Ok;
    switch (ir.kind) {
      case IKind::Cat1: {
        Cat1Mov m;
        m.dst = reg(ir.dst);
        m.src = source(ir.src[0]);
        m.src_type = ir.src_type;
        m.dst_type = ir.dst_type;
        m.round = ir.round;
        st = build_mov(chip_, m, &w);
        break;
      }
      case IKind::Cat2: {
        Cat2 c;
        c.op = ir.op;
        c.dst = reg(ir.dst);
        c.dst_convert = ir.dst_convert;
        c.src1 = source(ir.src[0]);
        if (ir.src[1].kind != Opnd::Kind::None) c.src2 = source(ir.src[1]);
        c.cond = ir.cond;
        c.saturate = ir.saturate;
        st = build_cat2(chip_, c, &w);
        break;
      }
      case IKind::Cat3: {
        Cat3 c;
        c.op = ir.op;
        c.dst = reg(ir.dst);
        c.src1 = source(ir.src[0]);
        c.src2 = reg(ir.src[1]);
        c.src3 = source(ir.src[2]);
        c.mod1 = ir.neg[0];
        c.mod2 = ir.neg[1];
        c.mod3 = ir.neg[2];
        c.saturate = ir.saturate;
        st = build_cat3(chip_, c, &w);
        break;
      }
      case IKind::Cat4: {
        Cat4 c;
        c.op = ir.op;
        c.dst = reg(ir.dst);
        c.src = source(ir.src[0]);
        c.saturate = ir.saturate;
        st = build_cat4(chip_, c, &w);
        break;
      }
      case IKind::Cat5: {
        Cat5 c;
        c.op = ir.op;
        c.dst = reg(ir.dst);
        c.wrmask = ir.wrmask;
        c.type = kTypeF32;
        c.full = true;
        c.has_src1 = true;
        c.src1 = reg(ir.src[0]);
        c.has_src2 = ir.has_src2;
        if (ir.has_src2) c.src2 = reg(ir.src[1]);
        c.is_3d = ir.is_3d;
        c.select.samp = ir.sampler;
        c.select.tex = ir.sampler;
        c.select.has_samp = c.select.has_tex = true;
        st = build_cat5(chip_, c, &w);
        break;
      }
      case IKind::Branch:
      case IKind::Jump: {
        Cat0 c;
        c.op = ir.op;
        c.offset = static_cast<int32_t>(labels_[ir.label]) - static_cast<int32_t>(i);
        c.inv1 = ir.inv;
        st = build_cat0(chip_, c, &w);
        break;
      }
      case IKind::Kill:
      case IKind::End: {
        Cat0 c;
        c.op = ir.kind == IKind::Kill ? Encoding::Kill : Encoding::End;
        st = build_cat0(chip_, c, &w);
        break;
      }
    }
    if (st != BuildStatus::Ok) [[unlikely]] {
      return fail(st == BuildStatus::OutOfRange ? ShaderError::TooLarge : ShaderError::Unsupported,
                  st == BuildStatus::OutOfRange ? "a value does not fit its instruction field" : "an instruction the chip cannot encode");
    }
    if (!words.push_back(w)) [[unlikely]] return oom();
  }
  return true;
}

bool Compiler::finish(const List<uint64_t>& words, const RegisterUsage& usage) {
  LegalizeOptions lo;
  lo.stage = s_.fragment ? ShaderStage::Fragment : ShaderStage::Vertex;
  List<uint64_t> legal(allocator_);
  const ArrayView<const uint64_t> in(words.count() ? &words[0] : nullptr, words.count());
  const LegalizeResult lr = legalize(allocator_, chip_, lo, in, legal);
  if (lr.status != LegalizeStatus::Ok) [[unlikely]] {
    if (lr.status == LegalizeStatus::OutOfMemory) return oom();
    return fail(lr.status == LegalizeStatus::BranchOutOfRange ? ShaderError::TooLarge : ShaderError::Unsupported, legalize_status_name(lr.status));
  }
  ConstlenInput ci;
  ci.stage = s_.fragment ? Stage::Fragment : Stage::Vertex;
  ci.used_vec4 = const_rows_;
  const Optional<uint32_t> cl = constlen(chip_, ci);
  if (!cl.has_value()) [[unlikely]] return fail(ShaderError::TooLarge, "more constants than the stage may have");
  out_.code.clear();
  ObjectLayout layout;
  const ArrayView<const uint64_t> legal_view(legal.count() ? &legal[0] : nullptr, legal.count());
  if (!write_object(chip_, legal_view, ConstByteView(), out_.code, &layout)) [[unlikely]] return oom();
  if (options_.max_code_bytes != 0 && layout.total_bytes > options_.max_code_bytes) [[unlikely]] {
    return fail(ShaderError::TooLarge, "the code is larger than the limit");
  }
  gpu::ShaderMetadata& md = out_.metadata;
  md = gpu::ShaderMetadata();
  md.stage = s_.fragment ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  md.code_bytes = layout.total_bytes;
  md.code_alignment = chip_.generation >= Generation::A6xx ? 128 : 32;
  md.target[kTargetPosition] = md.target[kTargetPointSize] = md.target[kTargetDepth] = kTargetNoRegister;
  md.target[kTargetVertexId] = md.target[kTargetInstanceId] = kTargetNoRegister;
  // Inputs.
  const uint32_t inputs = s_.inputs < TgsiShader::kMaxInputs ? s_.inputs : TgsiShader::kMaxInputs;
  md.input_count = inputs;
  const uint32_t base = chip_.generation <= Generation::A4xx ? 8 : 0;
  for (uint32_t i = 0; i < inputs; ++i) {
    gpu::ShaderLink& l = md.inputs[i];
    l.semantic = s_.input_semantic[i];
    l.semantic_index = s_.input_semantic_index[i];
    l.flat = s_.input_flat[i];
    if (input_mask_[i] == 0) continue;
    if (s_.fragment) {
      l.location = static_cast<uint16_t>(base + i * 4);
    } else {
      l.location = (*regids_)[input_vreg_[i]];
      if (input_is_vector_[i]) md.attributes_used |= 1u << i;
      if (l.semantic == TgsiSemantic::VertexId) md.target[kTargetVertexId] = l.location;
      if (l.semantic == TgsiSemantic::Instance) md.target[kTargetInstanceId] = l.location;
    }
    md.target[kTargetInputMasks + i / 8] |= static_cast<uint32_t>(input_mask_[i]) << ((i % 8) * 4);
  }
  // Outputs.
  const uint32_t outputs = s_.outputs < TgsiShader::kMaxOutputs ? s_.outputs : TgsiShader::kMaxOutputs;
  md.output_count = outputs;
  for (uint32_t o = 0; o < outputs; ++o) {
    gpu::ShaderLink& l = md.outputs[o];
    l.semantic = s_.output_semantic[o];
    l.semantic_index = s_.output_semantic_index[o];
    uint8_t mask = output_mask_[o];
    if (s_.fragment && l.semantic == TgsiSemantic::Position) mask &= 4;
    if (!s_.fragment && l.semantic == TgsiSemantic::PointSize) mask &= 1;
    if (mask == 0) continue;
    const uint8_t r = (*regids_)[output_vreg_[o]];
    l.location = r;
    md.target[kTargetOutputMasks + o / 8] |= static_cast<uint32_t>(mask) << ((o % 8) * 4);
    if (s_.fragment) {
      if (l.semantic == TgsiSemantic::Position) {
        md.target[kTargetDepth] = r;
      } else if (l.semantic == TgsiSemantic::Color && l.semantic_index < 32) {
        if (s_.color0_writes_all_cbufs && l.semantic_index == 0) {
          const uint32_t targets = options_.color_targets > 32 ? 32 : options_.color_targets;
          md.color_outputs |= targets >= 32 ? 0xffffffffu : (1u << targets) - 1u;
        } else {
          md.color_outputs |= 1u << l.semantic_index;
        }
      }
    } else if (l.semantic == TgsiSemantic::Position) {
      md.target[kTargetPosition] = r;
    } else if (l.semantic == TgsiSemantic::PointSize) {
      md.target[kTargetPointSize] = r;
    }
  }
  md.samplers_used = samplers_used_;
  md.constant_rows = const_rows_;
  md.vector_registers = usage.full_footprint;
  md.discards = kills_;
  md.writes_depth = writes_depth_;
  md.target[kTargetInstructions] = static_cast<uint32_t>(legal.count());
  md.target[kTargetInstrlen] = layout.instrlen;
  md.target[kTargetFullFootprint] = usage.full_footprint;
  md.target[kTargetHalfFootprint] = usage.half_footprint;
  md.target[kTargetConstlen] = cl.value();
  md.target[kTargetBranchStack] = max_depth_;
  md.target[kTargetFlags] = (chip_.has(kFeatureMergedRegisters) ? kTargetFlagMergedRegs : 0) | (lr.end_of_quad ? kTargetFlagEndOfQuad : 0) |
                            (uses_ij_ ? kTargetFlagUsesIj : 0) | (kills_ ? kTargetFlagKill : 0);
  md.target[kTargetIjPerspPixel] = uses_ij_ ? (*regids_)[ij_vreg_] : kTargetNoRegister;
  md.target[kTargetVaryingBase] = base;
  md.target[kTargetVaryingComponents] = varying_components_;
  md.target[kTargetGeneration] = chip_.gen();
  return true;
}

ShaderError Compiler::run() {
  if (!options_.standalone) [[unlikely]] {
    fail(ShaderError::Unsupported, "ir3 code always ends the program with end");
    return error_;
  }
  if (!scan() || !prologue()) return error_;
  for (const TgsiInst& in : s_.instructions) {
    if (in.op == TgsiOp::End) break;
    if (!instruction(in)) return error_;
  }
  if (depth_ != 0) [[unlikely]] {
    fail(ShaderError::BadArgument, "IF without ENDIF");
    return error_;
  }
  if (!epilogue()) return error_;
  for (VirtualRegister& r : vregs_) {
    if (r.start > r.end) r.start = r.end = 0;   // (not expected: every value is defined or used)
  }
  List<uint8_t> regids(allocator_);
  if (!regids.resize(vregs_.count())) [[unlikely]] {
    oom();
    return error_;
  }
  const ArrayView<const VirtualRegister> regs(vregs_.count() ? &vregs_[0] : nullptr, vregs_.count());
  const AllocResult ar = allocate_registers(allocator_, chip_, regs, ArrayView<uint8_t>(regids.count() ? &regids[0] : nullptr, regids.count()));
  if (ar.status != AllocStatus::Ok) [[unlikely]] {
    if (ar.status == AllocStatus::OutOfMemory) oom();
    else if (ar.status == AllocStatus::OutOfRegisters) fail(ShaderError::TooLarge, "more live values than the chip has registers (no spilling)");
    else fail(ShaderError::BadArgument, alloc_status_name(ar.status));
    return error_;
  }
  regids_ = &regids;
  List<uint64_t> words(allocator_);
  const ArrayView<const uint8_t> view(regids.count() ? &regids[0] : nullptr, regids.count());
  if (!encode(view, words) || !finish(words, ar.usage)) return error_;
  return ShaderError::None;
}

}  // namespace

gpu::ShaderError compile_tgsi(allocators::IAllocator& allocator, const ChipInfo& chip, const gcn::TgsiShader& program,
                              const gpu::ShaderOptions& options, gpu::ShaderBinary& out) {
  out.message = "";
  out.line = 0;
  Compiler compiler(allocator, chip, program, options, out);
  return compiler.run();
}

const char* AdrenoIr3ShaderBackend::name() const {
  static constexpr const char* kNames[] = {"ir3 a3xx", "ir3 a4xx", "ir3 a5xx", "ir3 a6xx", "ir3 a7xx", "ir3 a8xx"};
  const uint32_t g = chip_.gen();
  return g >= 3 && g <= 8 ? kNames[g - 3] : "ir3";
}

bool AdrenoIr3ShaderBackend::supports(gpu::ShaderBackendStage stage) const {
  return stage == gpu::ShaderBackendStage::Vertex || stage == gpu::ShaderBackendStage::Fragment;
}

gpu::ShaderError AdrenoIr3ShaderBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options,
                                                 gpu::ShaderBinary& out) const {
  if (!supports(source.stage)) [[unlikely]] {
    out.message = "ir3 compiles vertex and fragment shaders from TGSI only";
    return ShaderError::BadArgument;
  }
  gcn::TgsiShader storage(allocator_);
  gpu::ShaderError error = ShaderError::None;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]] return error;
  return compile_tgsi(allocator_, chip_, *program, options, out);
}

}  // namespace hardware::adreno_ir3

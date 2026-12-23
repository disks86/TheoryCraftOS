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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaCodec.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMathSequences.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaText.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhall.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaVarying.hpp"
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

Optional<uint32_t> varying_location(TgsiSemantic semantic, uint32_t index) {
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

constexpr uint16_t kNoVreg = 0xFFFF;
constexpr uint32_t kNoLabel = 0xFFFFFFFF;
constexpr uint32_t kPoolRegisters = 48;        // r0 to r47 (r48 is the blend link register, r49 to r63 hold preloads)
constexpr uint32_t kBlendClobbered = 16;       // a blend shader call clobbers r0 to r15 (and r48)
constexpr uint32_t kMaxPushRows = abi::kMaxPushWords / 4;
constexpr uint32_t kFloatOne = 0x3F800000u, kFloatMinusOne = 0xBF800000u, kFloatHalf = 0x3F000000u, kFloat2Pow24 = 0x4B800000u;
constexpr uint8_t kRegVertexId = 60, kRegInstanceId = 61, kRegVertexIndex = 59, kRegCoverage = 60, kRegPrimitiveFlags = 58, kRegPixelPosition = 59;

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

enum class Kind : uint8_t { None, Vreg, Fixed, Uniform, Const, Special };

struct Opnd {
  Kind kind = Kind::None;
  uint8_t comp = 0;       // Vreg: the register within the virtual register's block
  bool neg = false, abs = false;
  uint16_t index = 0;     // Vreg: the virtual register; Fixed: the register; Uniform: the 32-bit FAU word
  uint32_t bits = 0;      // Const
};

enum class Op : uint8_t {
  // register result
  FAdd, Fma, FMin, FMax, FRcp, FRsq, FSqrt, FRound, FExp, F2S, F2U, S2F, U2F, F2F16, PixelToF, Csel, Mov, MovImm, IAdd, ISub, IMul, IAbs, And, Or, Xor, Not, Lsh,
  Rsh, Ars,
  // no result
  Discard, Branch,
  // messages: `dst` is the first staging register written
  LdAttr, LeaBuf, Store, Store16, Tex, LdVarBuf, LdVarBufFlat14, LdVar, LdVarFlat, LdVarSpecial, Atest, ZsEmit, Blend,
};

enum class CselType : uint8_t { F32, U32, S32 };
enum Cmp : uint8_t { kEq, kGt, kGe, kNe, kLt, kLe };
constexpr const char* kCmpNames[] = {"eq", "gt", "ge", "ne", "lt", "le"};
enum Round : uint8_t { kRoundNone, kRoundUp, kRoundDown, kRoundZero };
constexpr const char* kRoundNames[] = {"", ".round_up", ".round_down", ".round_zero"};

constexpr uint8_t kStorePosition = 1, kStoreVarying = 2;   // which vertex variant keeps the instruction
constexpr uint8_t kBranchUniform = 4;
constexpr uint8_t kFlatLoad = 8;
constexpr uint8_t kStorePointSize = 16;
constexpr uint8_t kLodComputed = 1, kLodExplicit = 4, kLodComputedBias = 5;   // tex_lod_mode_m
constexpr uint32_t kFloat16 = 0x41800000u, kFloat256 = 0x43800000u;                    // the point-size store: dropped from the position program for non-point draws

struct MInst {
  Op op = Op::Mov;
  CselType type = CselType::F32;
  uint8_t cmp = kEq;
  uint8_t round = kRoundNone;
  bool clamp = false;
  uint8_t flags = 0;
  uint8_t count = 0;      // sources
  uint32_t label = kNoLabel;
  Opnd dst;
  Opnd src[4];
  uint32_t imm = 0, imm2 = 0;
};

struct OpInfo {
  uint8_t mods;           // bit s: source s takes abs/neg
  bool clamp;
  bool alu;               // legalized: at most one source that is not a register
};
constexpr OpInfo info(Op op) {
  switch (op) {
    case Op::FAdd: return {3, true, true};
    case Op::Fma: return {7, true, true};
    case Op::FMin: case Op::FMax: return {3, true, true};
    case Op::FRcp: case Op::FRsq: case Op::FSqrt: case Op::FRound: case Op::F2S: case Op::F2U: return {1, false, true};
    case Op::FExp: return {2, false, true};
    case Op::Discard: return {3, false, true};
    case Op::F2F16: case Op::PixelToF: case Op::Csel: case Op::Mov: case Op::IAdd: case Op::ISub: case Op::IMul: case Op::IAbs: case Op::And: case Op::Or:
    case Op::Xor: case Op::Not: case Op::Lsh: case Op::Rsh: case Op::Ars: case Op::S2F: case Op::U2F: case Op::Branch:
      return {0, false, true};
    default: return {0, false, false};
  }
}
constexpr bool side_effect(Op op) {
  return op == Op::Store || op == Op::Store16 || op == Op::Discard || op == Op::Branch || op == Op::Atest || op == Op::ZsEmit || op == Op::Blend;
}

Opnd constant(uint32_t bits, bool neg = false) {
  Opnd o;
  o.kind = Kind::Const;
  o.bits = bits;
  o.neg = neg;
  return o;
}
Opnd negative_zero() { return constant(0, true); }   // x + -0 is x for every x, -0 included
Opnd fixed(uint8_t r) {
  Opnd o;
  o.kind = Kind::Fixed;
  o.index = r;
  return o;
}
Opnd reg(uint16_t v, uint8_t comp = 0) {
  Opnd o;
  o.kind = Kind::Vreg;
  o.index = v;
  o.comp = comp;
  return o;
}
bool is_register(const Opnd& o) { return o.kind == Kind::Vreg || o.kind == Kind::Fixed; }
Opnd toggled(Opnd o) {
  o.neg = !o.neg;
  return o;
}

struct VReg {
  uint8_t size = 1;
};

struct IfFrame {
  uint32_t else_label = kNoLabel, endif_label = kNoLabel;
  bool had_else = false;
};

struct Interval {
  int32_t start = -1, end = -1;
  uint8_t phys = 0;
  bool avoid_low = false;
};

// One compiled program (the fragment shader, or one vertex variant).
struct Variant {
  explicit Variant(allocators::IAllocator& a) : bytes(a) {}
  List<uint8_t> bytes;
  uint64_t used = 0;        // registers written or read
  uint64_t preloads = 0;    // preloaded registers read
  uint32_t instructions = 0;
};

class Compiler {
 public:
  Compiler(allocators::IAllocator& allocator, uint8_t arch, const TgsiShader& shader, const gpu::ShaderOptions& options, gpu::ShaderBinary& out)
      : allocator_(allocator), codec_(table::kValhallTables), arch_(arch), s_(shader), options_(options), out_(out), vregs_(allocator),
        insts_(allocator), labels_(allocator), ifs_(allocator), temps_(allocator) {}

  ShaderError run();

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
  bool push(const MInst& m) {
    if (!insts_.push_back(m)) [[unlikely]] return oom();
    return true;
  }
  bool materialize(Opnd* o);
  bool emit(MInst m);
  bool emit1(Op op, Opnd d, Opnd a) {
    MInst m;
    m.op = op;
    m.dst = d;
    m.src[0] = a;
    m.count = 1;
    return emit(m);
  }
  bool emit2(Op op, Opnd d, Opnd a, Opnd b) {
    MInst m;
    m.op = op;
    m.dst = d;
    m.src[0] = a;
    m.src[1] = b;
    m.count = 2;
    return emit(m);
  }
  bool emit3(Op op, Opnd d, Opnd a, Opnd b, Opnd c) {
    MInst m;
    m.op = op;
    m.dst = d;
    m.src[0] = a;
    m.src[1] = b;
    m.src[2] = c;
    m.count = 3;
    return emit(m);
  }
  bool csel(CselType type, uint8_t cmp, Opnd d, Opnd a, Opnd b, Opnd t, Opnd f, bool sat = false) {
    MInst m;
    m.op = Op::Csel;
    m.type = type;
    m.cmp = cmp;
    m.src[0] = a;
    m.src[1] = b;
    m.src[2] = t;
    m.src[3] = f;
    m.count = 4;
    return result(m, d, sat);
  }
  // Emits `m` with its result in `d`, saturated to [0, 1] when `sat` (by the instruction's clamp, or a FADD after it).
  bool result(MInst m, Opnd d, bool sat);
  bool copy(Opnd d, Opnd s, bool sat) {
    if (sat) {
      MInst m;
      m.op = Op::FAdd;
      m.clamp = true;
      m.dst = d;
      m.src[0] = s;
      m.src[1] = negative_zero();
      m.count = 2;
      return emit(m);
    }
    return emit1(Op::Mov, d, s);
  }
  uint32_t new_label() {
    if (!labels_.push_back(kNoLabel)) [[unlikely]] {
      (void)oom();
      return kNoLabel;
    }
    return static_cast<uint32_t>(labels_.count() - 1);
  }
  // A label starts a block: values put into registers before it may not have been on the path that reaches it.
  void place(uint32_t label) {
    labels_[label] = static_cast<uint32_t>(insts_.count());
    cached_ = 0;
  }

  // ---- TGSI operands
  bool read(const TgsiSrc& s, uint32_t lane, Opnd* o);
  bool dst(const TgsiDst& d, uint32_t comp, Opnd* o);
  bool temp_component(uint32_t index, uint32_t comp, Opnd* o);
  bool fplain(Opnd* o);     // float modifiers applied: a register or constant without them
  bool iplain(Opnd* o);     // integer modifiers applied
  bool as_register(Opnd* o) { return is_register(*o) || materialize(o); }

  // ---- lowering
  bool declarations();
  bool prologue();
  bool instruction(const TgsiInst& i);
  bool componentwise(const TgsiInst& i);
  bool lane(const TgsiInst& i, uint32_t c, Opnd d, bool sat);
  bool scalar(const TgsiInst& i);
  bool exp2_of(Opnd d, Opnd a);
  bool log2_of(Opnd d, Opnd a);
  bool sincos_of(Opnd d, Opnd a, bool cosine);
  bool dot(const TgsiInst& i, uint32_t n);
  bool cross(const TgsiInst& i);
  bool umulhi(Opnd d, Opnd a, Opnd b, bool sat);
  bool kill(const TgsiInst& i);
  bool control(const TgsiInst& i);
  bool texture(const TgsiInst& i);
  bool lod_fixed_point(Opnd d, Opnd a);
  bool epilogue();
  bool vertex_epilogue();
  bool point_size_store(uint32_t output);
  bool fragment_epilogue();

  // ---- code
  bool build_variant(uint8_t drop, Variant& v);
  bool allocate(ArrayView<const uint8_t> live, List<Interval>& intervals, uint32_t* blend_count);
  bool format(const MInst& m, const List<Interval>& iv, TextWriter& t);
  bool put_source(TextWriter& t, const Opnd& o, const List<Interval>& iv, bool mods_ok);
  bool put_register(TextWriter& t, const Opnd& o, const List<Interval>& iv);
  bool metadata(const Variant& first, const Variant* second, const Variant* third);

  allocators::IAllocator& allocator_;
  const Codec codec_;
  const uint8_t arch_;
  const TgsiShader& s_;
  const gpu::ShaderOptions& options_;
  gpu::ShaderBinary& out_;
  ShaderError error_ = ShaderError::None;
  uint32_t line_ = 0;

  List<VReg> vregs_;
  List<MInst> insts_;
  List<uint32_t> labels_;
  List<IfFrame> ifs_;
  List<uint16_t> temps_;                       // TEMP[i].c -> virtual register (kNoVreg until first use)
  uint16_t in_[TgsiShader::kMaxInputs] = {};   // the four registers of each IN that is read (kNoVreg: not loaded)
  uint16_t out_regs_[TgsiShader::kMaxOutputs] = {};
  bool in_used_[TgsiShader::kMaxInputs] = {};
  uint32_t constant_rows_ = 0;
  uint32_t attributes_used_ = 0;
  uint32_t samplers_used_ = 0;
  uint32_t varying_bytes_ = 0;
  uint32_t flags_ = 0;
  uint32_t color_outputs_ = 0;
  bool ended_ = false;
  // Constants and uniforms already in a register in the current block (materialize()).
  struct CacheEntry {
    Kind kind;
    uint32_t key;
    uint16_t vreg;
  };
  static constexpr uint32_t kCacheEntries = 16;
  CacheEntry cache_[kCacheEntries] = {};
  uint32_t cached_ = 0;
};

uint16_t Compiler::vreg(uint8_t size) {
  if (vregs_.count() >= kNoVreg) [[unlikely]] {
    (void)fail(ShaderError::TooLarge, "more than 65534 virtual registers");
    return kNoVreg;
  }
  if (!vregs_.push_back(VReg{size})) [[unlikely]] {
    (void)oom();
    return kNoVreg;
  }
  return static_cast<uint16_t>(vregs_.count() - 1);
}

// A source that is not a register goes into one: a constant by MOV_IMM, a uniform or special value by MOV. Its modifiers stay on the operand.
bool Compiler::materialize(Opnd* o) {
  const uint32_t key = o->kind == Kind::Const ? o->bits : o->index;
  for (uint32_t k = 0; k < cached_; ++k) {
    if (cache_[k].kind == o->kind && cache_[k].key == key) {
      Opnd t = reg(cache_[k].vreg);
      t.neg = o->neg;
      t.abs = o->abs;
      *o = t;
      return true;
    }
  }
  Opnd t;
  if (!fresh(&t)) [[unlikely]] return false;
  if (cached_ < kCacheEntries) cache_[cached_++] = CacheEntry{o->kind, key, t.index};
  MInst m;
  m.dst = t;
  if (o->kind == Kind::Const) {
    m.op = Op::MovImm;
    m.imm = o->bits;
  } else {
    m.op = Op::Mov;
    m.src[0] = *o;
    m.src[0].neg = m.src[0].abs = false;
    m.count = 1;
  }
  if (!push(m)) [[unlikely]] return false;
  t.neg = o->neg;
  t.abs = o->abs;
  *o = t;
  return true;
}

// Section 9.5: the sources of an arithmetic instruction are taken in order, and one that would break the FAU limits of the architecture
// (valhall::check_fau) goes into a register first, as does a constant the small constant table does not have.
bool Compiler::emit(MInst m) {
  if (info(m.op).alu) {
    valhall::Source kept[4];
    uint32_t count = 0;
    for (uint32_t s = 0; s < m.count; ++s) {
      Opnd& o = m.src[s];
      if (is_register(o)) continue;
      valhall::Source candidate;
      bool fits = true;
      if (o.kind == Kind::Const) {
        const Optional<uint8_t> index = valhall::find_small_constant(o.bits, arch_);
        fits = index.has_value();
        if (fits) candidate = valhall::constant_source(index.value());
      } else if (o.kind == Kind::Uniform) {
        candidate = valhall::uniform_source(static_cast<uint8_t>(o.index / 2), static_cast<uint8_t>(o.index & 1));
      } else {
        candidate = valhall::special_source(0, 5, 0);   // the ATEST datum, the one special value the lowering names
      }
      if (fits) {
        kept[count] = candidate;
        fits = valhall::check_fau(ArrayView<const valhall::Source>(kept, count + 1), valhall::FauUse::Arithmetic, arch_) == valhall::FauError::None;
      }
      if (fits) {
        ++count;
      } else if (!materialize(&o)) [[unlikely]] {
        return false;
      }
    }
  }
  return push(m);
}

bool Compiler::result(MInst m, Opnd d, bool sat) {
  if (!sat) {
    m.dst = d;
    return emit(m);
  }
  if (info(m.op).clamp) {
    m.clamp = true;
    m.dst = d;
    return emit(m);
  }
  Opnd t;
  if (!fresh(&t)) [[unlikely]] return false;
  m.dst = t;
  if (!emit(m)) [[unlikely]] return false;
  return copy(d, t, true);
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
    case TgsiFile::In: {
      if (s.index >= s_.inputs) [[unlikely]] return fail(ShaderError::BadArgument, "an IN that is not declared");
      const TgsiSemantic sem = s_.input_semantic[s.index];
      if (!s_.fragment && sem == TgsiSemantic::VertexId) {
        *o = fixed(kRegVertexId);
      } else if (!s_.fragment && sem == TgsiSemantic::Instance) {
        *o = fixed(kRegInstanceId);
      } else {
        if (in_[s.index] == kNoVreg) [[unlikely]] return fail(ShaderError::BadArgument, "an input that was not loaded");
        *o = reg(in_[s.index], static_cast<uint8_t>(comp));
      }
      break;
    }
    case TgsiFile::Const: {
      if (s.index >= s_.consts) [[unlikely]] return fail(ShaderError::BadArgument, "a CONST that is not declared");
      if (s.index >= kMaxPushRows) [[unlikely]] return fail(ShaderError::TooLarge, "a CONST beyond row 31 (the FAU holds 64 slots of 64 bits)");
      Opnd u;
      u.kind = Kind::Uniform;
      u.index = static_cast<uint16_t>(s.index * 4 + comp);
      *o = u;
      constant_rows_ = constant_rows_ > s.index + 1u ? constant_rows_ : s.index + 1u;
      break;
    }
    case TgsiFile::Imm:
      if (s.index >= s_.immediates.count()) [[unlikely]] return fail(ShaderError::BadArgument, "an IMM that is not declared");
      *o = constant(immediate_bits(s_.immediates[s.index], comp));
      break;
    default:
      return fail(ShaderError::BadArgument, "a source register file the Valhall back end does not read");
  }
  o->neg = s.negate;
  o->abs = s.absolute;
  return true;
}

bool Compiler::dst(const TgsiDst& d, uint32_t comp, Opnd* o) {
  if (d.file == TgsiFile::Temp) return temp_component(d.index, comp, o);
  if (d.file == TgsiFile::Out) {
    if (d.index >= s_.outputs) [[unlikely]] return fail(ShaderError::BadArgument, "an OUT that is not declared");
    *o = reg(out_regs_[d.index], static_cast<uint8_t>(comp));
    return true;
  }
  return fail(ShaderError::BadArgument, "a destination register file the Valhall back end does not write");
}

bool Compiler::fplain(Opnd* o) {
  if (!o->neg && !o->abs) return true;
  Opnd t;
  if (!fresh(&t) || !emit2(Op::FAdd, t, *o, negative_zero())) [[unlikely]] return false;
  *o = t;
  return true;
}

bool Compiler::iplain(Opnd* o) {
  if (!o->neg && !o->abs) return true;
  Opnd v = *o;
  const bool neg = v.neg;
  v.neg = false;
  if (v.abs) {
    v.abs = false;
    Opnd t;
    if (!fresh(&t) || !emit1(Op::IAbs, t, v)) [[unlikely]] return false;
    v = t;
  }
  if (neg) {
    Opnd t;
    if (!fresh(&t) || !emit2(Op::ISub, t, constant(0), v)) [[unlikely]] return false;
    v = t;
  }
  *o = v;
  return true;
}

// ---- declarations, inputs and outputs

bool Compiler::declarations() {
  if (!temps_.reserve(uint64_t{TgsiShader::kMaxTemps} * 4)) [[unlikely]] return oom();
  for (uint32_t k = 0; k < TgsiShader::kMaxTemps * 4; ++k)
    if (!temps_.push_back(kNoVreg)) [[unlikely]] return oom();
  for (uint16_t& v : in_) v = kNoVreg;
  for (uint16_t& v : out_regs_) v = kNoVreg;
  if (s_.inputs > TgsiShader::kMaxInputs || s_.outputs > TgsiShader::kMaxOutputs) [[unlikely]] return fail(ShaderError::BadArgument, "more registers than declared");
  for (uint32_t k = 0; k < s_.outputs; ++k) {
    out_regs_[k] = vreg(4);
    if (out_regs_[k] == kNoVreg) [[unlikely]] return false;
  }
  for (const TgsiInst& i : s_.instructions)
    for (uint32_t k = 0; k < i.src_count && k < 3; ++k)
      if (i.src[k].file == TgsiFile::In && i.src[k].index < TgsiShader::kMaxInputs) in_used_[i.src[k].index] = true;
  return true;
}

bool Compiler::prologue() {
  for (uint32_t k = 0; k < s_.inputs; ++k) {
    if (!in_used_[k]) continue;
    const TgsiSemantic sem = s_.input_semantic[k];
    if (!s_.fragment) {
      if (sem == TgsiSemantic::VertexId || sem == TgsiSemantic::Instance) continue;
      in_[k] = vreg(4);
      if (in_[k] == kNoVreg) [[unlikely]] return false;
      MInst m;
      m.op = Op::LdAttr;
      m.dst = reg(in_[k]);
      m.src[0] = fixed(kRegVertexId);
      m.src[1] = fixed(kRegInstanceId);
      m.count = 2;
      m.imm = k;
      m.imm2 = kAttributeTable;
      if (!push(m)) [[unlikely]] return false;
      attributes_used_ |= 1u << k;
      continue;
    }
    in_[k] = vreg(4);
    if (in_[k] == kNoVreg) [[unlikely]] return false;
    const uint16_t v = in_[k];
    if (sem == TgsiSemantic::Position) {
      // gl_FragCoord: the pixel position (two 16-bit integers in r59) plus 0.5, then the hardware's z and w.
      flags_ |= valhall_target::kFlagFragCoord;
      for (uint32_t c = 0; c < 2; ++c) {
        Opnd t;
        if (!fresh(&t)) [[unlikely]] return false;
        MInst m;
        m.op = Op::PixelToF;
        m.dst = t;
        m.src[0] = fixed(kRegPixelPosition);
        m.count = 1;
        m.imm = c;
        if (!push(m) || !emit2(Op::FAdd, reg(v, static_cast<uint8_t>(c)), t, constant(kFloatHalf))) [[unlikely]] return false;
      }
      for (uint32_t c = 2; c < 4; ++c) {
        MInst m;
        m.op = Op::LdVarSpecial;
        m.dst = reg(v, static_cast<uint8_t>(c));
        m.imm = c == 2 ? 3 : 2;   // varying_name_m: frag_z 3, frag_w 2
        if (!push(m)) [[unlikely]] return false;
      }
      continue;
    }
    if (sem == TgsiSemantic::Face) {
      // r58 bit 0 is set for a back-facing primitive (section 11.1).
      flags_ |= valhall_target::kFlagFrontFacing;
      Opnd t;
      if (!fresh(&t) || !emit2(Op::And, t, fixed(kRegPrimitiveFlags), constant(1)) ||
          !csel(CselType::U32, kEq, reg(v, 0), t, constant(0), constant(kFloatOne), constant(kFloatMinusOne)))
        [[unlikely]] return false;
      for (uint8_t c = 1; c < 4; ++c)
        if (!emit1(Op::Mov, reg(v, c), constant(0))) [[unlikely]] return false;
      continue;
    }
    const Optional<uint32_t> location = varying_location(sem, s_.input_semantic_index[k]);
    if (!location.has_value()) [[unlikely]] {
      line_ = 0;
      return fail(ShaderError::Unsupported, "a fragment input the Valhall back end does not link (GENERIC[0..31], COLOR[0..1], FOG, POSITION, FACE)");
    }
    const uint32_t offset = location.value() * 16;
    const bool flat = s_.input_flat[k];
    MInst m;
    m.dst = reg(v);
    m.flags = flat ? kFlatLoad : 0;
    if (flat) flags_ |= valhall_target::kFlagFlatVaryings;
    if (valhall::ld_var_buf_offset_fits(offset, arch_)) {
      m.op = flat && arch_ >= 0xE0 ? Op::LdVarBufFlat14 : Op::LdVarBuf;
      m.imm = offset;
    } else {
      m.op = flat ? Op::LdVarFlat : Op::LdVar;
      m.imm = location.value();
      flags_ |= valhall_target::kFlagAttributeVaryings;
    }
    varying_bytes_ = varying_bytes_ > offset + 16 ? varying_bytes_ : offset + 16;
    if (!push(m)) [[unlikely]] return false;
  }
  return true;
}

bool Compiler::vertex_epilogue() {
  int32_t position = -1, point_size = -1;
  bool locations[kVaryingLocations] = {};
  bool any_varying = false;
  for (uint32_t k = 0; k < s_.outputs; ++k) {
    const TgsiSemantic sem = s_.output_semantic[k];
    if (sem == TgsiSemantic::Position) {
      if (position >= 0) [[unlikely]] return fail(ShaderError::BadArgument, "two POSITION outputs");
      position = static_cast<int32_t>(k);
      continue;
    }
    if (sem == TgsiSemantic::PointSize) {
      if (point_size >= 0) [[unlikely]] return fail(ShaderError::BadArgument, "two PSIZE outputs");
      point_size = static_cast<int32_t>(k);
      continue;
    }
    const Optional<uint32_t> location = varying_location(sem, s_.output_semantic_index[k]);
    if (!location.has_value()) [[unlikely]]
      return fail(ShaderError::Unsupported, "a vertex output the Valhall back end does not link (POSITION, GENERIC[0..31], COLOR[0..1], FOG)");
    if (locations[location.value()]) [[unlikely]] return fail(ShaderError::BadArgument, "two outputs with one semantic");
    locations[location.value()] = true;
    any_varying = true;
  }
  if (position < 0) [[unlikely]] return fail(ShaderError::BadArgument, "a vertex program without a POSITION output");

  // The position FIFO entry of this vertex: LEA_BUF_IMM of the internal vertex index, then the 16-byte position (section 11.3).
  const uint16_t address = vreg(2);
  if (address == kNoVreg) [[unlikely]] return false;
  MInst lea;
  lea.op = Op::LeaBuf;
  lea.dst = reg(address);
  lea.src[0] = fixed(kRegVertexIndex);
  lea.count = 1;
  lea.imm = varying::kPositionFifoIndex;
  lea.imm2 = varying::kIdvsTable;
  lea.flags = kStorePosition;
  MInst store;
  store.op = Op::Store;
  store.src[0] = reg(out_regs_[position]);
  store.src[1] = reg(address);
  store.count = 2;
  store.imm = 0;
  store.imm2 = varying::kAccessIStream;
  store.flags = kStorePosition;
  if (!push(lea) || !push(store)) [[unlikely]] return false;

  if (point_size >= 0 && !point_size_store(static_cast<uint32_t>(point_size))) [[unlikely]] return false;

  if (any_varying) {
    const uint16_t vaddress = vreg(2);
    if (vaddress == kNoVreg) [[unlikely]] return false;
    lea.dst = reg(vaddress);
    lea.imm = varying::varying_buffer_index(arch_);
    lea.flags = kStoreVarying;
    if (!push(lea)) [[unlikely]] return false;
    for (uint32_t k = 0; k < s_.outputs; ++k) {
      const Optional<uint32_t> location = varying_location(s_.output_semantic[k], s_.output_semantic_index[k]);
      if (!location.has_value()) continue;
      store.src[0] = reg(out_regs_[k]);
      store.src[1] = reg(vaddress);
      store.imm = location.value() * 16;
      store.imm2 = varying::kAccessEStream;
      store.flags = kStoreVarying;
      if (!push(store)) [[unlikely]] return false;
      varying_bytes_ = varying_bytes_ > store.imm + 16 ? varying_bytes_ : store.imm + 16;
    }
  }
  return true;
}

// gl_PointSize goes into the attribs section of the position FIFO (section 11.3: the internal vertex index plus 4) as a 16-bit float at byte 0,
// stored with the istream hint. Mesa's layout (PSIZ fp16 at offset 0 of the attribs section) is the source of the offset and the format (see the
// status file). The store is tagged kStorePointSize so that run() can also build the position program without it, which the driver uses for
// draws that are not points (MaliShaderIsa.md 11.3: "the point-size store is tagged specially so the driver can patch it out").
bool Compiler::point_size_store(uint32_t output) {
  constexpr uint8_t kFlags = kStorePosition | kStorePointSize;
  const uint16_t half = vreg(1), index = vreg(1), address = vreg(2);
  if (half == kNoVreg || index == kNoVreg || address == kNoVreg) [[unlikely]] return false;
  MInst cvt;
  cvt.op = Op::F2F16;
  cvt.dst = reg(half);
  cvt.src[0] = reg(out_regs_[output]);
  cvt.count = 1;
  cvt.flags = kFlags;
  MInst add;
  add.op = Op::IAdd;
  add.dst = reg(index);
  add.src[0] = fixed(kRegVertexIndex);
  add.src[1] = constant(varying::index_addend(varying::IdvsBuffer::Attribs, true, 0));
  add.count = 2;
  add.flags = kFlags;
  MInst lea;
  lea.op = Op::LeaBuf;
  lea.dst = reg(address);
  lea.src[0] = reg(index);
  lea.count = 1;
  lea.imm = varying::kPositionFifoIndex;
  lea.imm2 = varying::kIdvsTable;
  lea.flags = kFlags;
  MInst store;
  store.op = Op::Store16;
  store.src[0] = reg(half);
  store.src[1] = reg(address);
  store.count = 2;
  store.imm = 0;
  store.imm2 = varying::store_access(varying::IdvsBuffer::Attribs);
  store.flags = kFlags;
  if (!emit(cvt) || !emit(add) || !push(lea) || !push(store)) [[unlikely]] return false;
  flags_ |= valhall_target::kFlagPointSize;
  return true;
}

bool Compiler::fragment_epilogue() {
  int32_t colour[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
  int32_t depth = -1;
  for (uint32_t k = 0; k < s_.outputs; ++k) {
    const TgsiSemantic sem = s_.output_semantic[k];
    const uint32_t index = s_.output_semantic_index[k];
    if (sem == TgsiSemantic::Color && index < 8) {
      if (colour[index] >= 0) [[unlikely]] return fail(ShaderError::BadArgument, "two outputs with one semantic");
      colour[index] = static_cast<int32_t>(k);
    } else if (sem == TgsiSemantic::Position) {
      if (depth >= 0) [[unlikely]] return fail(ShaderError::BadArgument, "two POSITION outputs");
      depth = static_cast<int32_t>(k);
    } else [[unlikely]] {
      return fail(ShaderError::Unsupported, "a fragment output the Valhall back end does not write (COLOR[0..7], POSITION)");
    }
  }

  // ATEST: the coverage r60, the alpha of render target 0 and the ATEST datum (sections 8.9 and 9.4); its result is the coverage BLEND takes.
  const uint16_t coverage = vreg(1);
  if (coverage == kNoVreg) [[unlikely]] return false;
  Opnd alpha = colour[0] >= 0 ? reg(out_regs_[colour[0]], 3) : constant(kFloatOne);
  if (!as_register(&alpha)) [[unlikely]] return false;
  MInst atest;
  atest.op = Op::Atest;
  atest.dst = reg(coverage);
  atest.src[0] = fixed(kRegCoverage);
  atest.src[1] = alpha;
  atest.src[2].kind = Kind::Special;
  atest.count = 3;
  if (!push(atest)) [[unlikely]] return false;
  Opnd cov = reg(coverage);

  if (depth >= 0) {
    // ZS_EMIT.z: the depth, a stencil value (not written), the coverage; the updated coverage comes back.
    const uint16_t updated = vreg(1);
    if (updated == kNoVreg) [[unlikely]] return false;
    MInst zs;
    zs.op = Op::ZsEmit;
    zs.dst = reg(updated);
    zs.src[0] = reg(out_regs_[depth], 2);
    zs.src[1] = constant(0);
    zs.src[2] = cov;
    zs.count = 3;
    if (!push(zs)) [[unlikely]] return false;
    cov = reg(updated);
    flags_ |= valhall_target::kFlagWritesDepth;
  }

  const uint32_t targets = options_.color_targets < 8 ? options_.color_targets : 8;
  for (uint32_t rt = 0; rt < targets; ++rt) {
    const int32_t k = s_.color0_writes_all_cbufs ? colour[0] : colour[rt];
    if (k < 0) continue;
    MInst blend;
    blend.op = Op::Blend;
    blend.src[0] = reg(out_regs_[k]);
    blend.src[1] = cov;
    blend.count = 2;
    blend.imm = rt;
    if (!push(blend)) [[unlikely]] return false;
    color_outputs_ |= 1u << rt;
    flags_ |= valhall_target::kFlagBlend;
  }
  return true;
}

bool Compiler::epilogue() {
  if (!ifs_.view().empty()) [[unlikely]] return fail(ShaderError::Parse, "END inside IF");
  ended_ = true;
  return s_.fragment ? fragment_epilogue() : vertex_epilogue();
}

// ---- instructions

bool Compiler::instruction(const TgsiInst& i) {
  line_ = i.line;
  if (ended_) [[unlikely]] return fail(ShaderError::Parse, "an instruction after END");
  switch (i.op) {
    case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl: return texture(i);
    case TgsiOp::Lg2: case TgsiOp::Pow: case TgsiOp::Sin: case TgsiOp::Cos:
    case TgsiOp::Rcp: case TgsiOp::Rsq: case TgsiOp::Sqrt: case TgsiOp::Ex2: return scalar(i);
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

bool Compiler::componentwise(const TgsiInst& i) {
  // Lanes are written in order; when a later lane reads a register an earlier lane writes, every lane goes into a temporary first.
  bool alias = false;
  if (i.dst.file == TgsiFile::Temp) {
    for (uint32_t k = 0; k < i.src_count && k < 3; ++k) {
      if (i.src[k].file != TgsiFile::Temp || i.src[k].index != i.dst.index) continue;
      for (uint32_t l = 0; l < 4; ++l) {
        const uint32_t comp = i.src[k].swizzle[l] & 3u;
        alias |= (i.dst.mask >> l & 1) && comp < l && (i.dst.mask >> comp & 1);   // lane l reads a component an earlier lane wrote
      }
    }
  }
  Opnd lanes[4];
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(i.dst.mask >> c & 1)) continue;
    Opnd d;
    if (alias ? !fresh(&d) : !dst(i.dst, c, &d)) [[unlikely]] return false;
    if (!lane(i, c, d, alias ? false : i.dst.saturate)) [[unlikely]] return false;
    lanes[c] = d;
  }
  if (alias) {
    for (uint32_t c = 0; c < 4; ++c) {
      if (!(i.dst.mask >> c & 1)) continue;
      Opnd d;
      if (!dst(i.dst, c, &d) || !copy(d, lanes[c], i.dst.saturate)) [[unlikely]] return false;
    }
  }
  return true;
}

bool Compiler::lane(const TgsiInst& i, uint32_t c, Opnd d, bool sat) {
  Opnd a, b, e;
  if (i.src_count > 0 && !read(i.src[0], c, &a)) [[unlikely]] return false;
  if (i.src_count > 1 && !read(i.src[1], c, &b)) [[unlikely]] return false;
  if (i.src_count > 2 && !read(i.src[2], c, &e)) [[unlikely]] return false;
  MInst m;
  auto two = [&](Op op, Opnd x, Opnd y) {
    m.op = op;
    m.src[0] = x;
    m.src[1] = y;
    m.count = 2;
    return result(m, d, sat);
  };
  auto one = [&](Op op, Opnd x) {
    m.op = op;
    m.src[0] = x;
    m.count = 1;
    return result(m, d, sat);
  };
  switch (i.op) {
    case TgsiOp::Mov:
      if (a.neg || a.abs || sat) return two(Op::FAdd, a, negative_zero());
      return one(Op::Mov, a);
    case TgsiOp::Add: return two(Op::FAdd, a, b);
    case TgsiOp::Sub: return two(Op::FAdd, a, toggled(b));
    case TgsiOp::Mul:
      m.src[2] = negative_zero();
      m.count = 3;
      m.op = Op::Fma;
      m.src[0] = a;
      m.src[1] = b;
      return result(m, d, sat);
    case TgsiOp::Mad:
      m.op = Op::Fma;
      m.src[0] = a;
      m.src[1] = b;
      m.src[2] = e;
      m.count = 3;
      return result(m, d, sat);
    case TgsiOp::Div: {
      Opnd r;
      if (!fresh(&r) || !emit1(Op::FRcp, r, b)) [[unlikely]] return false;
      m.op = Op::Fma;
      m.src[0] = a;
      m.src[1] = r;
      m.src[2] = negative_zero();
      m.count = 3;
      return result(m, d, sat);
    }
    case TgsiOp::Lrp: {   // a * b + (1 - a) * c = a * (b - c) + c
      Opnd t;
      if (!fresh(&t) || !emit2(Op::FAdd, t, b, toggled(e))) [[unlikely]] return false;
      m.op = Op::Fma;
      m.src[0] = a;
      m.src[1] = t;
      m.src[2] = e;
      m.count = 3;
      return result(m, d, sat);
    }
    case TgsiOp::Max: return two(Op::FMax, a, b);
    case TgsiOp::Min: return two(Op::FMin, a, b);
    case TgsiOp::Abs:
      a.abs = true;
      a.neg = false;
      return two(Op::FAdd, a, negative_zero());
    case TgsiOp::Neg: return two(Op::FAdd, toggled(a), negative_zero());
    case TgsiOp::Frc: {   // a - floor(a)
      Opnd t;
      MInst f;
      f.op = Op::FRound;
      f.round = kRoundDown;
      f.src[0] = a;
      f.count = 1;
      if (!fresh(&t) || !result(f, t, false)) [[unlikely]] return false;
      return two(Op::FAdd, a, toggled(t));
    }
    case TgsiOp::Flr: m.round = kRoundDown; return one(Op::FRound, a);
    case TgsiOp::Ceil: m.round = kRoundUp; return one(Op::FRound, a);
    case TgsiOp::Trunc: m.round = kRoundZero; return one(Op::FRound, a);
    case TgsiOp::Round: m.round = kRoundNone; return one(Op::FRound, a);
    case TgsiOp::Ssg: {   // (a > 0) ? 1 : (a < 0) ? -1 : 0
      Opnd t;
      if (!fplain(&a) || !as_register(&a) || !fresh(&t) || !csel(CselType::F32, kGt, t, a, constant(0), constant(kFloatOne), constant(0)))
        [[unlikely]] return false;
      return csel(CselType::F32, kLt, d, a, constant(0), constant(kFloatMinusOne), t, sat);
    }
    case TgsiOp::Cmp:     // a < 0 ? b : c
      if (!fplain(&a) || !fplain(&b) || !fplain(&e)) [[unlikely]] return false;
      return csel(CselType::F32, kLt, d, a, constant(0), b, e, sat);
    case TgsiOp::Seq: case TgsiOp::Sne: case TgsiOp::Sge: case TgsiOp::Slt: case TgsiOp::Sgt: case TgsiOp::Sle: {
      static constexpr uint8_t kCmp[] = {kEq, kNe, kGe, kLt, kGt, kLe};
      if (!fplain(&a) || !fplain(&b)) [[unlikely]] return false;
      return csel(CselType::F32, kCmp[static_cast<uint32_t>(i.op) - static_cast<uint32_t>(TgsiOp::Seq)], d, a, b, constant(kFloatOne), constant(0), sat);
    }
    case TgsiOp::Fseq: case TgsiOp::Fsne: case TgsiOp::Fslt: case TgsiOp::Fsge: {
      static constexpr uint8_t kCmp[] = {kEq, kNe, kLt, kGe};
      if (!fplain(&a) || !fplain(&b)) [[unlikely]] return false;
      return csel(CselType::F32, kCmp[static_cast<uint32_t>(i.op) - static_cast<uint32_t>(TgsiOp::Fseq)], d, a, b, constant(~0u), constant(0), sat);
    }
    case TgsiOp::Useq: case TgsiOp::Usne: case TgsiOp::Uslt: case TgsiOp::Usge: case TgsiOp::Islt: case TgsiOp::Isge: {
      static constexpr uint8_t kCmp[] = {kEq, kNe, kLt, kGe, kLt, kGe};
      const uint32_t n = static_cast<uint32_t>(i.op) - static_cast<uint32_t>(TgsiOp::Useq);
      if (!iplain(&a) || !iplain(&b)) [[unlikely]] return false;
      return csel(n >= 4 ? CselType::S32 : CselType::U32, kCmp[n], d, a, b, constant(~0u), constant(0), sat);
    }
    case TgsiOp::Uadd:
      if (!iplain(&a) || !iplain(&b)) [[unlikely]] return false;
      return two(Op::IAdd, a, b);
    case TgsiOp::Umul:
      if (!iplain(&a) || !iplain(&b)) [[unlikely]] return false;
      return two(Op::IMul, a, b);
    case TgsiOp::UmulHi:
      if (!iplain(&a) || !iplain(&b)) [[unlikely]] return false;
      return umulhi(d, a, b, sat);
    case TgsiOp::Umad: {
      Opnd t;
      if (!iplain(&a) || !iplain(&b) || !iplain(&e) || !fresh(&t) || !emit2(Op::IMul, t, a, b)) [[unlikely]] return false;
      return two(Op::IAdd, t, e);
    }
    case TgsiOp::Ineg:
      if (!iplain(&a)) [[unlikely]] return false;
      return two(Op::ISub, constant(0), a);
    case TgsiOp::Imax: case TgsiOp::Imin: case TgsiOp::Umax: case TgsiOp::Umin: {
      const bool is_max = i.op == TgsiOp::Imax || i.op == TgsiOp::Umax;
      const CselType type = i.op == TgsiOp::Imax || i.op == TgsiOp::Imin ? CselType::S32 : CselType::U32;
      if (!iplain(&a) || !iplain(&b) || !as_register(&a) || !as_register(&b)) [[unlikely]] return false;
      return csel(type, is_max ? kGt : kLt, d, a, b, a, b, sat);
    }
    case TgsiOp::And: case TgsiOp::Or: case TgsiOp::Xor: {
      if (!iplain(&a) || !iplain(&b)) [[unlikely]] return false;
      const Op op = i.op == TgsiOp::And ? Op::And : i.op == TgsiOp::Or ? Op::Or : Op::Xor;
      return two(op, a, b);
    }
    case TgsiOp::Not:
      if (!iplain(&a)) [[unlikely]] return false;
      return one(Op::Not, a);
    case TgsiOp::Shl: case TgsiOp::Ushr: case TgsiOp::Ishr: {
      // TGSI shifts by the low five bits of the count; what the hardware does with a larger count is not documented, so it is masked.
      if (!iplain(&a) || !iplain(&b)) [[unlikely]] return false;
      Opnd count = b;
      if (b.kind == Kind::Const) {
        count = constant(b.bits & 31u);
      } else {
        if (!fresh(&count) || !emit2(Op::And, count, b, constant(31))) [[unlikely]] return false;
      }
      const Op op = i.op == TgsiOp::Shl ? Op::Lsh : i.op == TgsiOp::Ushr ? Op::Rsh : Op::Ars;
      return two(op, a, count);
    }
    case TgsiOp::F2i: m.round = kRoundZero; return one(Op::F2S, a);
    case TgsiOp::F2u: m.round = kRoundZero; return one(Op::F2U, a);
    case TgsiOp::I2f:
      if (!iplain(&a)) [[unlikely]] return false;
      return one(Op::S2F, a);
    case TgsiOp::U2f:
      if (!iplain(&a)) [[unlikely]] return false;
      return one(Op::U2F, a);
    case TgsiOp::Ucmp:    // a != 0 ? b : c
      if (!iplain(&a) || !iplain(&b) || !iplain(&e)) [[unlikely]] return false;
      return csel(CselType::U32, kNe, d, a, constant(0), b, e, sat);
    default:
      return fail(ShaderError::Unsupported, "an instruction the Valhall back end does not know");
  }
}

// The high 32 bits of a 32 x 32-bit product from four 16 x 16-bit products, so that no 64-bit register pair is needed.
bool Compiler::umulhi(Opnd d, Opnd a, Opnd b, bool sat) {
  Opnd al, ah, bl, bh, ll, lh, hl, hh, mid, t1, t2, t3, t4, t5, t6, t7;
  Opnd* all[] = {&al, &ah, &bl, &bh, &ll, &lh, &hl, &hh, &mid, &t1, &t2, &t3, &t4, &t5, &t6, &t7};
  for (Opnd* o : all)
    if (!fresh(o)) [[unlikely]] return false;
  const Opnd low = constant(0xFFFF), sixteen = constant(16);
  if (!emit2(Op::And, al, a, low) || !emit2(Op::Rsh, ah, a, sixteen) || !emit2(Op::And, bl, b, low) || !emit2(Op::Rsh, bh, b, sixteen) ||
      !emit2(Op::IMul, ll, al, bl) || !emit2(Op::IMul, lh, al, bh) || !emit2(Op::IMul, hl, ah, bl) || !emit2(Op::IMul, hh, ah, bh) ||
      // mid = (ll >> 16) + (lh & 0xFFFF) + (hl & 0xFFFF): at most 3 x 0xFFFF, no overflow
      !emit2(Op::Rsh, t1, ll, sixteen) || !emit2(Op::And, t2, lh, low) || !emit2(Op::And, t3, hl, low) || !emit2(Op::IAdd, t4, t1, t2) ||
      !emit2(Op::IAdd, mid, t4, t3) ||
      // hi = hh + (lh >> 16) + (hl >> 16) + (mid >> 16)
      !emit2(Op::Rsh, t5, lh, sixteen) || !emit2(Op::Rsh, t6, hl, sixteen) || !emit2(Op::IAdd, t7, hh, t5) || !emit2(Op::IAdd, t5, t7, t6) ||
      !emit2(Op::Rsh, t6, mid, sixteen))
    [[unlikely]] return false;
  MInst m;
  m.op = Op::IAdd;
  m.src[0] = t5;
  m.src[1] = t6;
  m.count = 2;
  return result(m, d, sat);
}

// EX2 (`a` any operand): FEXP.f32 takes the argument as 8:24 fixed point and as a float (for the special cases). MaliShaderIsa.md leaves its
// operands open; the fact is from Mesa's description of the instruction (see the status file).
bool Compiler::exp2_of(Opnd d, Opnd a) {
  Opnd scaled, fixed_point;
  if (!fplain(&a) || !as_register(&a) || !fresh(&scaled) || !fresh(&fixed_point) ||
      !emit3(Op::Fma, scaled, a, constant(kFloat2Pow24), negative_zero()))
    [[unlikely]] return false;
  MInst f;
  f.op = Op::F2S;
  f.round = kRoundNone;
  f.src[0] = scaled;
  f.count = 1;
  f.dst = fixed_point;
  return emit(f) && emit2(Op::FExp, d, fixed_point, a);
}

// log2(a) from the bits of `a` and the atanh series of MaliIsaMathSequences.hpp; no table instruction.
bool Compiler::log2_of(Opnd d, Opnd a) {
  Opnd scaled, x, bias, ebits, ei, mbits, m, mhalf, folded, big, ef, ef2, ef3, num, den, inv, s2, z, poly, l, special, r1;
  Opnd* all[] = {&scaled, &x, &bias, &ebits, &ei, &mbits, &m, &mhalf, &folded, &big, &ef, &ef2, &ef3, &num, &den, &inv, &s2, &z, &poly, &l,
                 &special, &r1};
  if (!fplain(&a) || !as_register(&a)) [[unlikely]] return false;
  for (Opnd* o : all)
    if (!fresh(o)) [[unlikely]] return false;
  const Opnd smallest = constant(math::kSmallestNormal);
  // A denormal is scaled into the normal range first (exact), its exponent corrected by -24.
  if (!emit3(Op::Fma, scaled, a, constant(math::kTwoPow24), negative_zero()) ||
      !csel(CselType::F32, kLt, x, a, smallest, scaled, a) ||
      !csel(CselType::F32, kLt, bias, a, smallest, constant(math::kMinusTwentyFour), constant(0)) ||
      // x = m * 2^e: e from bits 30:23, m with the exponent of 1.0
      !emit2(Op::Rsh, ebits, x, constant(math::kMantissaBits)) || !emit2(Op::ISub, ei, ebits, constant(math::kExponentBias)) ||
      !emit2(Op::And, mbits, x, constant(math::kMantissaMask)) || !emit2(Op::Or, m, mbits, constant(math::kOne)) ||
      // m in [sqrt(2)/2, sqrt(2)]
      !emit3(Op::Fma, mhalf, m, constant(math::kHalf), negative_zero()) ||
      !csel(CselType::F32, kGt, folded, m, constant(math::kSqrtTwo), mhalf, m) ||
      !csel(CselType::F32, kGt, big, m, constant(math::kSqrtTwo), constant(math::kOne), constant(0)) ||
      !emit1(Op::S2F, ef, ei) || !emit2(Op::FAdd, ef2, ef, bias) || !emit2(Op::FAdd, ef3, ef2, big) ||
      // s = (m - 1) / (m + 1); log2(m) = s * P(s^2)
      !emit2(Op::FAdd, num, folded, constant(math::kOne, true)) || !emit2(Op::FAdd, den, folded, constant(math::kOne)) ||
      !emit1(Op::FRcp, inv, den) || !emit3(Op::Fma, s2, num, inv, negative_zero()) || !emit3(Op::Fma, z, s2, s2, negative_zero()) ||
      !emit3(Op::Fma, poly, z, constant(math::kLog2Coefficients[0]), constant(math::kLog2Coefficients[1])))
    [[unlikely]] return false;
  for (uint32_t k = 2; k < sizeof(math::kLog2Coefficients) / sizeof(math::kLog2Coefficients[0]); ++k) {
    Opnd next;
    if (!fresh(&next) || !emit3(Op::Fma, next, poly, z, constant(math::kLog2Coefficients[k]))) [[unlikely]] return false;
    poly = next;
  }
  // e + log2(m); then zero gives -inf, a negative number or NaN gives NaN, +inf gives +inf.
  return emit3(Op::Fma, l, s2, poly, ef3) &&
         csel(CselType::F32, kEq, special, a, constant(0), constant(math::kNegativeInfinity), constant(math::kQuietNan)) &&
         csel(CselType::F32, kGt, r1, a, constant(0), l, special) &&
         csel(CselType::F32, kEq, d, a, constant(math::kPositiveInfinity), constant(math::kPositiveInfinity), r1);
}

// sin(a) or cos(a) by the range reduction and Taylor series of MaliIsaMathSequences.hpp; no table instruction.
bool Compiler::sincos_of(Opnd d, Opnd a, bool cosine) {
  Opnd t, r, u, w, y, z, yz;
  if (!fplain(&a) || !fresh(&t) || !fresh(&r) || !fresh(&u) || !fresh(&w) || !fresh(&y) || !fresh(&z) || !fresh(&yz)) [[unlikely]] return false;
  MInst round;
  round.op = Op::FRound;
  round.round = kRoundNone;
  round.src[0] = t;
  round.count = 1;
  round.dst = r;
  if (!emit3(Op::Fma, t, a, constant(math::kInverseTwoPi), negative_zero()) || !emit(round) || !emit2(Op::FAdd, u, t, toggled(r)))
    [[unlikely]] return false;
  if (cosine) {
    Opnd mu = u;
    mu.abs = true;
    mu.neg = true;
    if (!emit2(Op::FAdd, w, constant(math::kQuarter), mu)) [[unlikely]] return false;   // 0.25 - |u|
  } else {
    Opnd upper, low, lower;
    if (!fresh(&upper) || !fresh(&low) || !fresh(&lower) || !emit2(Op::FAdd, upper, constant(math::kHalf), toggled(u)) ||
        !emit2(Op::FMin, low, u, upper) || !emit2(Op::FAdd, lower, constant(math::kHalf, true), toggled(u)) || !emit2(Op::FMax, w, low, lower))
      [[unlikely]] return false;
  }
  Opnd poly;
  if (!emit3(Op::Fma, y, w, constant(math::kTwoPi), negative_zero()) || !emit3(Op::Fma, z, y, y, negative_zero()) ||
      !emit3(Op::Fma, yz, y, z, negative_zero()) || !fresh(&poly) ||
      !emit3(Op::Fma, poly, z, constant(math::kSineCoefficients[0]), constant(math::kSineCoefficients[1])))
    [[unlikely]] return false;
  for (uint32_t k = 2; k < sizeof(math::kSineCoefficients) / sizeof(math::kSineCoefficients[0]); ++k) {
    Opnd next;
    if (!fresh(&next) || !emit3(Op::Fma, next, poly, z, constant(math::kSineCoefficients[k]))) [[unlikely]] return false;
    poly = next;
  }
  return emit3(Op::Fma, d, yz, poly, y);
}

// RCP, RSQ, SQRT, EX2, LG2, POW, SIN, COS: the x component (POW: of both sources), the result in every written component.
bool Compiler::scalar(const TgsiInst& i) {
  Opnd a, s;
  if (!read(i.src[0], 0, &a) || !fresh(&s)) [[unlikely]] return false;
  switch (i.op) {
    case TgsiOp::Rcp:
      if (!emit1(Op::FRcp, s, a)) [[unlikely]] return false;
      break;
    case TgsiOp::Rsq:   // 1 / sqrt(|a|)
      a.abs = true;
      a.neg = false;
      if (!emit1(Op::FRsq, s, a)) [[unlikely]] return false;
      break;
    case TgsiOp::Sqrt:
      if (arch_ >= 0xE0) {
        if (!emit1(Op::FSqrt, s, a)) [[unlikely]] return false;
      } else {
        // FSQRT.f32 exists from v14 only: 1 / (1 / sqrt(a)), right for 0 (1 / inf), infinity (1 / 0), -0 (1 / -inf) and negative values (NaN).
        Opnd r;
        if (!fresh(&r) || !emit1(Op::FRsq, r, a) || !emit1(Op::FRcp, s, r)) [[unlikely]] return false;
      }
      break;
    case TgsiOp::Ex2:
      if (!exp2_of(s, a)) [[unlikely]] return false;
      break;
    case TgsiOp::Lg2:
      if (!log2_of(s, a)) [[unlikely]] return false;
      break;
    case TgsiOp::Pow: {   // 2^(b * log2(a))
      Opnd b, l, p;
      if (!read(i.src[1], 0, &b) || !fresh(&l) || !fresh(&p) || !log2_of(l, a) || !emit3(Op::Fma, p, b, l, negative_zero()) || !exp2_of(s, p))
        [[unlikely]] return false;
      break;
    }
    case TgsiOp::Sin: case TgsiOp::Cos:
      if (!sincos_of(s, a, i.op == TgsiOp::Cos)) [[unlikely]] return false;
      break;
    default:
      return fail(ShaderError::Unsupported, "an instruction the Valhall back end does not know");
  }
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(i.dst.mask >> c & 1)) continue;
    Opnd d;
    if (!dst(i.dst, c, &d) || !copy(d, s, i.dst.saturate)) [[unlikely]] return false;
  }
  return true;
}

// A LOD or bias as the signed 8.8 fixed-point number of the low 16 bits (section 8.8, LOD modes 4 and 5), clamped to [-16, 16]; the high 16 bits
// (the lower LOD clamp of the bias mode) are zero.
bool Compiler::lod_fixed_point(Opnd d, Opnd a) {
  Opnd lo, hi, scaled, fixed_point;
  if (!fplain(&a) || !fresh(&lo) || !fresh(&hi) || !fresh(&scaled) || !fresh(&fixed_point) ||
      !emit2(Op::FMin, lo, a, constant(kFloat16)) || !emit2(Op::FMax, hi, lo, constant(kFloat16, true)) ||
      !emit3(Op::Fma, scaled, hi, constant(kFloat256), negative_zero()))
    [[unlikely]] return false;
  MInst f;
  f.op = Op::F2S;
  f.round = kRoundZero;
  f.src[0] = scaled;
  f.count = 1;
  f.dst = fixed_point;
  return emit(f) && emit2(Op::And, d, fixed_point, constant(0xFFFF));
}

// TEX, TXB, TXL of 1D, 2D and 3D textures: TEX_SINGLE with the coordinates (and the LOD or bias) in its staging registers, in the order of the
// companion's sr_count formula (coordinates first, the LOD register last), and the sampler and texture handles as a register pair
// (`.wide`, low word the sampler). The handle layout and the tables (samplers 3, textures 4) are the conventions of Mesa's Gallium driver (see
// the status file); a fragment TEX lets the hardware compute the LOD, a vertex TEX samples level 0 (an explicit LOD of 0: no derivatives there).
bool Compiler::texture(const TgsiInst& i) {
  if (i.op == TgsiOp::Txb && !s_.fragment) [[unlikely]] return fail(ShaderError::Unsupported, "TXB in a vertex shader (no implicit LOD to bias)");
  if (i.sampler >= TgsiShader::kMaxSamplers || i.sampler >= s_.samplers) [[unlikely]] return fail(ShaderError::BadArgument, "a SAMP that is not declared");
  uint32_t coords = 2;
  switch (s_.sampler_target[i.sampler]) {
    case TgsiShader::kTarget1D: coords = 1; break;
    case TgsiShader::kTarget2D: coords = 2; break;
    case TgsiShader::kTarget3D: coords = 3; break;
    default:
      return fail(ShaderError::Unsupported, "a cube or array texture (the cube descriptor and array index inputs are not in MaliShaderIsa.md)");
  }
  // lod: 1 computed (fragment TEX), 4 explicit (TXL, vertex TEX), 5 computed_bias (TXB)
  const uint8_t lod = i.op == TgsiOp::Txb ? kLodComputedBias : i.op == TgsiOp::Txl || !s_.fragment ? kLodExplicit : kLodComputed;
  const uint32_t count = coords + (lod == kLodComputed ? 0 : 1);
  const uint16_t staging = vreg(static_cast<uint8_t>(count)), handles = vreg(2), result = vreg(4);
  if (staging == kNoVreg || handles == kNoVreg || result == kNoVreg) [[unlikely]] return false;
  for (uint32_t c = 0; c < coords; ++c) {
    Opnd a;
    if (!read(i.src[0], c, &a)) [[unlikely]] return false;
    const Opnd slot = reg(staging, static_cast<uint8_t>(c));
    if (!(a.neg || a.abs ? emit2(Op::FAdd, slot, a, negative_zero()) : copy(slot, a, false))) [[unlikely]] return false;
  }
  if (lod != kLodComputed) {
    const Opnd slot = reg(staging, static_cast<uint8_t>(coords));
    if (i.op == TgsiOp::Tex) {
      MInst zero;
      zero.op = Op::MovImm;
      zero.dst = slot;
      zero.imm = 0;
      if (!push(zero)) [[unlikely]] return false;
    } else {
      Opnd w;
      if (!read(i.src[0], 3, &w) || !lod_fixed_point(slot, w)) [[unlikely]] return false;
    }
  }
  for (uint32_t c = 0; c < 2; ++c) {
    MInst h;
    h.op = Op::MovImm;
    h.dst = reg(handles, static_cast<uint8_t>(c));
    h.imm = (c == 0 ? valhall_target::kSamplerTable : valhall_target::kTextureTable) << 24 | i.sampler;
    if (!push(h)) [[unlikely]] return false;
  }
  MInst t;
  t.op = Op::Tex;
  t.dst = reg(result);
  t.src[0] = reg(staging);
  t.src[1] = reg(handles);
  t.count = 2;
  t.imm = coords;
  t.imm2 = lod;
  if (!push(t)) [[unlikely]] return false;
  samplers_used_ |= 1u << i.sampler;
  flags_ |= valhall_target::kFlagTextures;
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(i.dst.mask >> c & 1)) continue;
    Opnd d;
    if (!dst(i.dst, c, &d) || !copy(d, reg(result, static_cast<uint8_t>(c)), i.dst.saturate)) [[unlikely]] return false;
  }
  return true;
}

bool Compiler::dot(const TgsiInst& i, uint32_t n) {
  Opnd acc;
  for (uint32_t k = 0; k < n; ++k) {
    Opnd a, b, next;
    if (!read(i.src[0], k, &a) || !read(i.src[1], k, &b) || !fresh(&next) || !emit3(Op::Fma, next, a, b, k == 0 ? negative_zero() : acc))
      [[unlikely]] return false;
    acc = next;
  }
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(i.dst.mask >> c & 1)) continue;
    Opnd d;
    if (!dst(i.dst, c, &d) || !copy(d, acc, i.dst.saturate)) [[unlikely]] return false;
  }
  return true;
}

// XPD: x = a.y b.z - a.z b.y, y = a.z b.x - a.x b.z, z = a.x b.y - a.y b.x, w = 1. Computed into temporaries first (the destination may be a source).
bool Compiler::cross(const TgsiInst& i) {
  static constexpr uint8_t kNext[3] = {1, 2, 0}, kNext2[3] = {2, 0, 1};
  Opnd lanes[3];
  for (uint32_t c = 0; c < 3; ++c) {
    if (!(i.dst.mask >> c & 1)) continue;
    const uint32_t p = kNext[c], q = kNext2[c];
    Opnd ap, aq, bp, bq, t;
    if (!read(i.src[0], p, &ap) || !read(i.src[0], q, &aq) || !read(i.src[1], p, &bp) || !read(i.src[1], q, &bq) || !fresh(&t) ||
        !fresh(&lanes[c]) || !emit3(Op::Fma, t, ap, bq, negative_zero()) || !emit3(Op::Fma, lanes[c], toggled(aq), bp, t))
      [[unlikely]] return false;
  }
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(i.dst.mask >> c & 1)) continue;
    Opnd d;
    if (!dst(i.dst, c, &d) || !copy(d, c < 3 ? lanes[c] : constant(kFloatOne), i.dst.saturate)) [[unlikely]] return false;
  }
  return true;
}

bool Compiler::kill(const TgsiInst& i) {
  if (!s_.fragment) [[unlikely]] return fail(ShaderError::BadArgument, "KILL in a vertex program");
  flags_ |= valhall_target::kFlagDiscards;
  MInst m;
  m.op = Op::Discard;
  m.count = 2;
  if (i.op == TgsiOp::Kill) {
    m.cmp = kEq;
    m.src[0] = constant(0);
    m.src[1] = constant(0);
    return emit(m);
  }
  // KILL_IF: discard when any component (as swizzled) is below zero.
  uint32_t seen = 0;
  for (uint32_t c = 0; c < 4; ++c) {
    const uint32_t comp = i.src[0].swizzle[c] & 3u;
    if (seen >> comp & 1) continue;
    seen |= 1u << comp;
    Opnd a;
    if (!read(i.src[0], c, &a)) [[unlikely]] return false;
    m.cmp = kLt;
    m.src[0] = a;
    m.src[1] = constant(0);
    if (!emit(m)) [[unlikely]] return false;
  }
  return true;
}

bool Compiler::control(const TgsiInst& i) {
  MInst branch;
  branch.op = Op::Branch;
  branch.count = 1;
  switch (i.op) {
    case TgsiOp::If: case TgsiOp::Uif: {
      Opnd a;
      if (!read(i.src[0], 0, &a)) [[unlikely]] return false;
      Opnd cond;
      if (i.op == TgsiOp::If) {
        // A float is true when it is not +-0: x + 0 turns -0 into +0, so the bits are zero exactly for false.
        if (!fresh(&cond) || !emit2(Op::FAdd, cond, a, constant(0))) [[unlikely]] return false;
      } else {
        cond = a;
        if (!iplain(&cond)) [[unlikely]] return false;
      }
      IfFrame frame;
      frame.else_label = new_label();
      if (frame.else_label == kNoLabel) [[unlikely]] return false;
      if (!ifs_.push_back(frame)) [[unlikely]] return oom();
      branch.src[0] = cond;          // BRANCH.not: taken when the condition is zero
      branch.label = frame.else_label;
      if (!emit(branch)) [[unlikely]] return false;
      cached_ = 0;                   // the then-block starts
      return true;
    }
    case TgsiOp::Else: {
      if (ifs_.view().empty() || ifs_[ifs_.count() - 1].had_else) [[unlikely]] return fail(ShaderError::Parse, "ELSE without IF");
      const uint32_t endif = new_label();
      if (endif == kNoLabel) [[unlikely]] return false;
      IfFrame& frame = ifs_[ifs_.count() - 1];
      frame.had_else = true;
      frame.endif_label = endif;
      branch.src[0] = constant(0);   // always taken
      branch.label = endif;
      branch.flags = kBranchUniform;
      if (!emit(branch)) [[unlikely]] return false;
      place(ifs_[ifs_.count() - 1].else_label);
      return true;
    }
    case TgsiOp::EndIf: {
      if (ifs_.view().empty()) [[unlikely]] return fail(ShaderError::Parse, "ENDIF without IF");
      const IfFrame frame = ifs_[ifs_.count() - 1];
      (void)ifs_.remove_at(ifs_.count() - 1);
      place(frame.had_else ? frame.endif_label : frame.else_label);
      return true;
    }
    default:
      return fail(ShaderError::Unsupported, "an instruction the Valhall back end does not know");
  }
}

// ---- register allocation

bool Compiler::allocate(ArrayView<const uint8_t> live, List<Interval>& iv, uint32_t* blend_count) {
  iv.clear();
  if (!iv.reserve(vregs_.count())) [[unlikely]] return oom();
  for (uint64_t k = 0; k < vregs_.count(); ++k)
    if (!iv.push_back(Interval{})) [[unlikely]] return oom();
  List<int32_t> blends(allocator_);
  int32_t p = 0;
  for (uint64_t n = 0; n < insts_.count(); ++n) {
    if (!live[n]) continue;
    const MInst& m = insts_[n];
    auto mention = [&](const Opnd& o) {
      if (o.kind != Kind::Vreg) return;
      Interval& x = iv[o.index];
      if (x.start < 0) x.start = p;
      x.end = p;
    };
    mention(m.dst);
    for (uint32_t s = 0; s < m.count; ++s) mention(m.src[s]);
    if (m.op == Op::Blend && !blends.push_back(p)) [[unlikely]] return oom();
    ++p;
  }
  *blend_count = static_cast<uint32_t>(blends.count());
  // A value live across a BLEND (its interval reaches past it) must survive a blend shader call: not in r0 to r15.
  for (Interval& x : iv)
    for (const int32_t b : blends) x.avoid_low |= x.start >= 0 && x.start < b && x.end > b;

  // Intervals by start (insertion sort: virtual registers are made in nearly the order they are first used).
  List<uint16_t> order(allocator_);
  for (uint64_t k = 0; k < iv.count(); ++k)
    if (iv[k].start >= 0 && !order.push_back(static_cast<uint16_t>(k))) [[unlikely]] return oom();
  ArrayView<uint16_t> o = order.view();
  for (uint64_t a = 1; a < o.size(); ++a) {
    const uint16_t v = o[a];
    uint64_t b = a;
    while (b > 0 && iv[o[b - 1]].start > iv[v].start) {
      o[b] = o[b - 1];
      --b;
    }
    o[b] = v;
  }

  List<uint16_t> active(allocator_);
  uint64_t busy = 0;
  for (const uint16_t v : o) {
    Interval& x = iv[v];
    for (uint64_t a = active.count(); a > 0; --a) {
      const uint16_t w = active[a - 1];
      if (iv[w].end < x.start) {
        busy &= ~(((uint64_t{1} << vregs_[w].size) - 1) << iv[w].phys);
        (void)active.remove_at(a - 1);
      }
    }
    const uint32_t size = vregs_[v].size;
    const uint64_t ones = (uint64_t{1} << size) - 1;
    bool placed = false;
    for (uint32_t r = x.avoid_low ? kBlendClobbered : 0; r + size <= kPoolRegisters; r += size) {
      if (((busy >> r) & ones) == 0) {
        x.phys = static_cast<uint8_t>(r);
        busy |= ones << r;
        placed = true;
        break;
      }
    }
    if (!placed) [[unlikely]] return fail(ShaderError::TooLarge, "more values live at once than the 48 work registers (spilling is not implemented)");
    if (!active.push_back(v)) [[unlikely]] return oom();
  }
  return true;
}

// ---- text of one instruction

bool Compiler::put_register(TextWriter& t, const Opnd& o, const List<Interval>& iv) {
  if (o.kind == Kind::Vreg) {
    t.put('r');
    t.put_unsigned(uint32_t{iv[o.index].phys} + o.comp);
    return true;
  }
  if (o.kind == Kind::Fixed) {
    t.put('r');
    t.put_unsigned(o.index);
    return true;
  }
  return false;
}

bool Compiler::put_source(TextWriter& t, const Opnd& o, const List<Interval>& iv, bool mods_ok) {
  switch (o.kind) {
    case Kind::Vreg: case Kind::Fixed:
      if (!put_register(t, o, iv)) [[unlikely]] return false;
      break;
    case Kind::Uniform:
      t.put('u');
      t.put_unsigned(o.index / 2u);
      t.put(o.index & 1 ? StringView(".w1") : StringView(".w0"));
      break;
    case Kind::Const:
      t.put_unsigned(o.bits, true);
      break;
    case Kind::Special:
      t.put(StringView("atest_datum.w0"));
      break;
    case Kind::None:
      return false;
  }
  if ((o.abs || o.neg) && !mods_ok) [[unlikely]] return false;
  if (o.abs) t.put(StringView(".abs"));
  if (o.neg) t.put(StringView(".neg"));
  return true;
}

bool Compiler::format(const MInst& m, const List<Interval>& iv, TextWriter& t) {
  auto name = [&](const char* text) { t.put(StringView(text)); };
  auto sources = [&](uint32_t from) {
    const uint8_t mods = info(m.op).mods;
    for (uint32_t s = from; s < m.count; ++s) {
      t.put(StringView(", "));
      if (!put_source(t, m.src[s], iv, (mods >> s & 1) != 0)) [[unlikely]] return false;
    }
    return true;
  };
  auto staging = [&](const Opnd& o) {
    t.put('@');
    return put_register(t, o, iv);
  };
  auto number = [&](uint32_t value) {
    t.put(StringView(", #"));
    t.put_unsigned(value);
  };
  const char* clamp = m.clamp ? ".clamp_0_1" : "";
  switch (m.op) {
    case Op::FAdd: name("FADD.f32"); name(clamp); break;
    case Op::Fma: name("FMA.f32"); name(clamp); break;
    case Op::FMin: name("FMIN.f32"); name(clamp); break;
    case Op::FMax: name("FMAX.f32"); name(clamp); break;
    case Op::FRcp: name("FRCP.f32"); break;
    case Op::FRsq: name("FRSQ.f32"); break;
    case Op::FSqrt: name("FSQRT.f32"); break;
    case Op::FRound: name("FROUND.f32"); name(kRoundNames[m.round & 3]); break;
    case Op::FExp: name("FEXP.f32"); break;
    case Op::F2S: name("F32_TO_S32"); name(kRoundNames[m.round & 3]); break;
    case Op::F2U: name("F32_TO_U32"); name(kRoundNames[m.round & 3]); break;
    case Op::S2F: name("S32_TO_F32"); break;
    case Op::F2F16:
      // To a 16-bit float in the low half: V2F32_TO_V2F16 of the value twice on v9 and v10 (both halves get it, so the order of the halves does
      // not matter), the F32_TO_F16 alias writing h0 from v11 (the companion has no V2F32_TO_V2F16 there).
      if (arch_ >= 0xB0) {
        name("F32_TO_F16 ");
        if (!put_register(t, m.dst, iv)) [[unlikely]] return false;
        t.put(StringView(".h0, "));
        return put_register(t, m.src[0], iv);
      }
      name("V2F32_TO_V2F16 ");
      if (!put_register(t, m.dst, iv)) [[unlikely]] return false;
      t.put(StringView(", "));
      if (!put_register(t, m.src[0], iv)) [[unlikely]] return false;
      t.put(StringView(", "));
      return put_register(t, m.src[0], iv);
    case Op::U2F: name("U32_TO_F32"); break;
    case Op::PixelToF:
      // The half of the pixel position: U16_TO_F32 on v9 and v10, U32_TO_F32 with the 16-bit widening from v11 (the 16-bit form was removed).
      name(arch_ >= 0xB0 ? "U32_TO_F32 " : "U16_TO_F32 ");
      if (!put_register(t, m.dst, iv)) [[unlikely]] return false;
      t.put(StringView(", "));
      if (!put_register(t, m.src[0], iv)) [[unlikely]] return false;
      t.put(m.imm ? StringView(".h1") : StringView(".h0"));
      return true;
    case Op::Csel:
      name(m.type == CselType::F32 ? "CSEL.f32." : m.type == CselType::U32 ? "CSEL.u32." : "CSEL.s32.");
      name(kCmpNames[m.cmp % 6]);
      break;
    case Op::Mov: name("MOV.i32"); break;
    case Op::MovImm:
      name("MOV_IMM.i32 ");
      if (!put_register(t, m.dst, iv)) [[unlikely]] return false;
      t.put(StringView(", #"));
      t.put_unsigned(m.imm, true);
      return true;
    case Op::IAdd: name("IADD.u32"); break;
    case Op::ISub: name("ISUB.s32"); break;
    case Op::IMul: name("IMUL.u32"); break;
    case Op::IAbs: name("IABS.s32"); break;
    case Op::And: name("AND.i32"); break;
    case Op::Or: name("OR.i32"); break;
    case Op::Xor: name("XOR.i32"); break;
    case Op::Not: name("NOT.i32"); break;
    case Op::Lsh: name("LSHIFT.i32"); break;
    case Op::Rsh: name("RSHIFT.i32"); break;
    case Op::Ars: name("ARSHIFT.i32"); break;
    case Op::Discard:
      name("DISCARD.f32.");
      name(kCmpNames[m.cmp % 6]);
      t.put(' ');
      if (!put_source(t, m.src[0], iv, true)) [[unlikely]] return false;
      return sources(1);
    case Op::Branch:
      name("BRANCH.not ");
      if (!put_source(t, m.src[0], iv, false)) [[unlikely]] return false;
      t.put(StringView(", #0"));
      return true;
    case Op::LdAttr:
      name("LD_ATTR_IMM.slot0.v4.f32 ");
      if (!staging(m.dst) || !sources(0)) [[unlikely]] return false;
      number(m.imm);
      number(m.imm2);
      return true;
    case Op::LeaBuf:
      name("LEA_BUF_IMM.slot0 ");
      if (!staging(m.dst) || !sources(0)) [[unlikely]] return false;
      number(m.imm);
      number(m.imm2);
      return true;
    case Op::Store:
      name(m.imm2 == varying::kAccessEStream ? "STORE.i128.slot0.estream " : "STORE.i128.slot0.istream ");
      if (!staging(m.src[0])) [[unlikely]] return false;
      t.put(StringView(", "));
      if (!put_register(t, m.src[1], iv)) [[unlikely]] return false;
      number(m.imm);
      return true;
    case Op::Tex:
      name(m.imm == 1 ? "TEX_SINGLE.slot0.tex1d.dst32.wide" : m.imm == 3 ? "TEX_SINGLE.slot0.tex3d.dst32.wide" : "TEX_SINGLE.slot0.tex2d.dst32.wide");
      name(m.imm2 == kLodComputedBias ? ".computed_bias " : m.imm2 == kLodExplicit ? ".explicit " : ".computed ");
      if (!staging(m.dst)) [[unlikely]] return false;
      t.put(StringView(", "));
      if (!staging(m.src[0])) [[unlikely]] return false;
      t.put(StringView(", "));
      return put_register(t, m.src[1], iv);
    case Op::Store16:
      name("STORE.i16.slot0.istream ");
      if (!staging(m.src[0])) [[unlikely]] return false;
      t.put(StringView(", "));
      if (!put_register(t, m.src[1], iv)) [[unlikely]] return false;
      number(m.imm);
      return true;
    case Op::LdVarBuf:
      name(m.flags & kFlatLoad ? "LD_VAR_BUF_IMM.f32.slot0.v4.src_flat32 " : "LD_VAR_BUF_IMM.f32.slot0.v4.src_f32.center.store ");
      if (!staging(m.dst)) [[unlikely]] return false;
      t.put(StringView(", 0x0"));
      number(m.imm);
      return true;
    case Op::LdVarBufFlat14:
      name("LD_VAR_BUF_FLAT_IMM.slot0.v4.flat32 ");
      if (!staging(m.dst)) [[unlikely]] return false;
      number(m.imm);
      return true;
    case Op::LdVar:
      name("LD_VAR_IMM.slot0.v4.f32.center.store ");
      if (!staging(m.dst)) [[unlikely]] return false;
      t.put(StringView(", 0x0"));
      number(m.imm);
      number(kVaryingTable);
      return true;
    case Op::LdVarFlat:
      name("LD_VAR_FLAT_IMM.slot0.v4.f32 ");
      if (!staging(m.dst)) [[unlikely]] return false;
      number(m.imm);
      number(kVaryingTable);
      return true;
    case Op::LdVarSpecial:
      name(m.imm == 3 ? "LD_VAR_SPECIAL.slot0.frag_z.center.clobber " : "LD_VAR_SPECIAL.slot0.frag_w.center.clobber ");
      if (!staging(m.dst)) [[unlikely]] return false;
      t.put(StringView(", 0x0"));
      return true;
    case Op::Atest:
      name("ATEST ");
      if (!staging(m.dst)) [[unlikely]] return false;
      return sources(0);
    case Op::ZsEmit:
      name("ZS_EMIT.z ");
      if (!staging(m.dst)) [[unlikely]] return false;
      return sources(0);
    case Op::Blend:
      return false;   // append_blend_call
  }
  t.put(' ');
  if (!put_register(t, m.dst, iv)) [[unlikely]] return false;
  return sources(0);
}

// ---- one program

bool Compiler::build_variant(uint8_t drop, Variant& v) {
  const uint64_t n = insts_.count();
  List<uint8_t> live(allocator_), needed(allocator_);
  if (!live.reserve(n) || !needed.reserve(vregs_.count())) [[unlikely]] return oom();
  for (uint64_t k = 0; k < n; ++k)
    if (!live.push_back(0)) [[unlikely]] return oom();
  for (uint64_t k = 0; k < vregs_.count(); ++k)
    if (!needed.push_back(0)) [[unlikely]] return oom();

  // Dead code: an instruction stays when it has an effect or writes a register something that stays reads (the registers are not SSA, so every
  // write of a needed register stays). Repeated until nothing changes.
  for (bool changed = true; changed;) {
    changed = false;
    for (uint64_t k = n; k > 0; --k) {
      const MInst& m = insts_[k - 1];
      if (live[k - 1] || (m.flags & drop) != 0) continue;
      const bool writes_needed = m.dst.kind == Kind::Vreg && needed[m.dst.index];
      if (!side_effect(m.op) && !writes_needed) continue;
      live[k - 1] = 1;
      changed = true;
      for (uint32_t s = 0; s < m.count; ++s)
        if (m.src[s].kind == Kind::Vreg) needed[m.src[s].index] = 1;
      if (m.dst.kind == Kind::Vreg) needed[m.dst.index] = 1;
    }
  }

  List<Interval> iv(allocator_);
  uint32_t blends = 0;
  if (!allocate(live.view(), iv, &blends)) [[unlikely]] return false;

  // Words, with the item where each instruction starts (dead ones: where the next live one does), for the branch targets.
  List<valhall::ProgramItem> items(allocator_);
  List<uint32_t> first(allocator_);
  if (!first.reserve(n + 1)) [[unlikely]] return oom();
  char buffer[160];
  for (uint64_t k = 0; k < n; ++k) {
    if (!first.push_back(static_cast<uint32_t>(items.count()))) [[unlikely]] return oom();
    if (!live[k]) continue;
    const MInst& m = insts_[k];
    for (uint32_t s = 0; s < m.count; ++s)
      if (m.src[s].kind == Kind::Fixed) v.preloads |= uint64_t{1} << m.src[s].index;
    if (m.op == Op::Blend) {
      bool last = true;
      for (uint64_t j = k + 1; j < n; ++j) last &= !live[j];
      valhall::BlendCall call;
      call.colour = iv[m.src[0].index].phys;
      call.register_format = StringView("f32");
      call.render_target = static_cast<uint8_t>(m.imm);
      call.coverage = valhall::register_source(static_cast<uint8_t>(iv[m.src[1].index].phys + m.src[1].comp));
      call.last = last;
      const valhall::ProgramError e = valhall::append_blend_call(codec_, arch_, items, call);
      if (e == valhall::ProgramError::OutOfMemory) [[unlikely]] return oom();
      if (e != valhall::ProgramError::None) [[unlikely]] return fail(ShaderError::Unsupported, "internal: the blend call does not encode");
      v.used |= uint64_t{1} << abi::kBlendReturn;
      continue;
    }
    TextWriter t(ArrayView<char>(buffer, sizeof(buffer)));
    if (!format(m, iv, t) || t.overflow()) [[unlikely]] return fail(ShaderError::Unsupported, "internal: an instruction has no text form");
    const Optional<uint64_t> word = valhall::assemble_one(codec_, arch_, t.text());
    if (!word.has_value()) [[unlikely]] return fail(ShaderError::Unsupported, "internal: an instruction does not assemble");
    if (!items.push_back(valhall::ProgramItem{word.value(), kNoLabel, static_cast<uint8_t>(m.flags & kBranchUniform ? valhall::kItemUniform : 0)}))
      [[unlikely]] return oom();
  }
  if (!first.push_back(static_cast<uint32_t>(items.count()))) [[unlikely]] return oom();
  for (uint64_t k = n; k > 0; --k)
    if (!live[k - 1]) first[k - 1] = first[k];
  for (uint64_t k = 0; k < n; ++k) {
    const MInst& m = insts_[k];
    if (!live[k] || m.op != Op::Branch) continue;
    if (m.label >= labels_.count() || labels_[m.label] > n) [[unlikely]] return fail(ShaderError::Parse, "internal: a branch without a target");
    items[first[k]].target = first[labels_[m.label]];
  }
  for (uint64_t k = 0; k < iv.count(); ++k)
    if (iv[k].start >= 0) v.used |= ((uint64_t{1} << vregs_[k].size) - 1) << iv[k].phys;
  v.used |= v.preloads;

  valhall::ScheduleOptions so;
  so.fragment = s_.fragment;
  so.end = options_.standalone;
  const valhall::ProgramError scheduled = valhall::schedule_flow(codec_, arch_, allocator_, items, so);
  if (scheduled == valhall::ProgramError::OutOfMemory) [[unlikely]] return oom();
  if (scheduled == valhall::ProgramError::OffsetRange) [[unlikely]] return fail(ShaderError::TooLarge, "a branch farther than its offset field reaches");
  if (scheduled != valhall::ProgramError::None) [[unlikely]] return fail(ShaderError::Unsupported, "internal: the dependency pass refused the program");

  List<uint64_t> words(allocator_);
  if (!words.reserve(items.count())) [[unlikely]] return oom();
  for (const valhall::ProgramItem& item : items) {
    if (valhall::validate_instruction(codec_, arch_, item.word).error != valhall::InstructionError::None) [[unlikely]]
      return fail(ShaderError::Unsupported, "internal: an instruction breaks a rule of section 9");
    if (!words.push_back(item.word)) [[unlikely]] return oom();
  }
  v.instructions = static_cast<uint32_t>(words.count());
  valhall::ProgramLayout layout;
  const valhall::LayoutError laid = valhall::layout_program(words.view(), ArrayView<const uint8_t>(), v.bytes, &layout);
  if (laid == valhall::LayoutError::OutOfMemory) [[unlikely]] return oom();
  if (laid != valhall::LayoutError::None) [[unlikely]] return fail(ShaderError::TooLarge, "the program does not lay out");
  return true;
}

bool Compiler::metadata(const Variant& first, const Variant* second, const Variant* third) {
  gpu::ShaderMetadata& md = out_.metadata;
  const abi::Stage stage = s_.fragment ? abi::Stage::Fragment : abi::Stage::Vertex;
  md.stage = s_.fragment ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  md.code_alignment = valhall::kProgramAlignment;
  md.code_bytes = static_cast<uint32_t>(out_.code.size());
  md.input_count = s_.inputs;
  for (uint32_t k = 0; k < s_.inputs; ++k) {
    gpu::ShaderLink& link = md.inputs[k];
    link.semantic = s_.input_semantic[k];
    link.semantic_index = s_.input_semantic_index[k];
    link.flat = s_.input_flat[k];
    if (s_.fragment) {
      const Optional<uint32_t> location = varying_location(link.semantic, link.semantic_index);
      if (location.has_value()) link.location = static_cast<uint16_t>(location.value());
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
      const Optional<uint32_t> location = varying_location(link.semantic, link.semantic_index);
      if (location.has_value()) link.location = static_cast<uint16_t>(location.value());
    }
  }
  md.attributes_used = attributes_used_;
  md.samplers_used = samplers_used_;
  md.color_outputs = color_outputs_;
  md.constant_rows = constant_rows_;
  md.uniform_count = constant_rows_ * 4;
  md.discards = (flags_ & valhall_target::kFlagDiscards) != 0;
  md.writes_depth = (flags_ & valhall_target::kFlagWritesDepth) != 0;
  md.scalar_registers = 0;
  md.vector_registers = first.used ? 64u - static_cast<uint32_t>(__builtin_clzll(first.used)) : 0;

  const Optional<uint16_t> preload = abi::valhall_preload_mask(stage, first.preloads);
  const Optional<uint32_t> slots = abi::fau_uniform_slots(constant_rows_ * 4);
  if (!preload.has_value() || !slots.has_value()) [[unlikely]] return fail(ShaderError::Unsupported, "internal: a preload or uniform count out of range");
  md.target[valhall_target::kArchitecture] = arch_;
  md.target[valhall_target::kRegisterAllocation] = abi::valhall_register_allocation(first.used);
  md.target[valhall_target::kPreloadMask] = preload.value();
  md.target[valhall_target::kFauSlots] = slots.value();
  md.target[valhall_target::kRegistersUsed] = static_cast<uint32_t>(first.used);
  md.target[valhall_target::kRegistersUsedHigh] = static_cast<uint32_t>(first.used >> 32);
  md.target[valhall_target::kFlags] = flags_;
  md.target[valhall_target::kVaryingBytes] = varying_bytes_;
  md.target[valhall_target::kInstructions] = first.instructions;
  if (!s_.fragment) md.target[valhall_target::kPositionProgramBytes] = static_cast<uint32_t>(first.bytes.count());
  if (second) {
    const Optional<uint16_t> vpreload = abi::valhall_preload_mask(stage, second->preloads);
    if (!vpreload.has_value()) [[unlikely]] return fail(ShaderError::Unsupported, "internal: a preload out of range");
    md.target[valhall_target::kVaryingProgramOffset] = static_cast<uint32_t>(first.bytes.count());
    md.target[valhall_target::kVaryingRegisterAllocation] = abi::valhall_register_allocation(second->used);
    md.target[valhall_target::kVaryingPreloadMask] = vpreload.value();
    md.target[valhall_target::kVaryingInstructions] = second->instructions;
  }
  if (third) {
    const Optional<uint16_t> ppreload = abi::valhall_preload_mask(stage, third->preloads);
    if (!ppreload.has_value()) [[unlikely]] return fail(ShaderError::Unsupported, "internal: a preload out of range");
    md.target[valhall_target::kNoPointSizeProgramOffset] =
        static_cast<uint32_t>(first.bytes.count() + (second ? second->bytes.count() : 0));
    md.target[valhall_target::kNoPointSizeRegisterAllocation] = abi::valhall_register_allocation(third->used);
    md.target[valhall_target::kNoPointSizePreloadMask] = ppreload.value();
    md.target[valhall_target::kNoPointSizeInstructions] = third->instructions;
  }

  if (!out_.uniforms.reserve(constant_rows_ * 4)) [[unlikely]] return oom();
  for (uint32_t w = 0; w < constant_rows_ * 4; ++w) {
    gpu::ShaderUniform u;
    u.kind = gpu::ShaderUniform::Kind::Constant;
    u.index = static_cast<uint16_t>(w / 4);
    u.component = static_cast<uint8_t>(w % 4);
    if (!out_.uniforms.push_back(u)) [[unlikely]] return oom();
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

  Variant first(allocator_), second(allocator_), third(allocator_);
  bool has_second = false;
  const bool has_point_size = (flags_ & valhall_target::kFlagPointSize) != 0;
  if (s_.fragment) {
    if (!build_variant(0, first)) [[unlikely]] return error_;
  } else {
    if (!build_variant(kStoreVarying, first)) [[unlikely]] return error_;
    for (const MInst& m : insts_) has_second |= (m.flags & kStoreVarying) != 0;
    if (has_second && !build_variant(kStorePosition, second)) [[unlikely]] return error_;
    // The position program without the point-size store, after the others (the driver picks it for draws that are not points).
    if (has_point_size && !build_variant(kStoreVarying | kStorePointSize, third)) [[unlikely]] return error_;
  }
  if (!out_.code.append(ConstByteView(first.bytes.view().data(), first.bytes.count())) ||
      (has_second && !out_.code.append(ConstByteView(second.bytes.view().data(), second.bytes.count()))) ||
      (has_point_size && !out_.code.append(ConstByteView(third.bytes.view().data(), third.bytes.count()))))
    [[unlikely]] {
    (void)oom();
    return error_;
  }
  if (options_.max_code_bytes != 0 && out_.code.size() > options_.max_code_bytes) [[unlikely]] {
    (void)fail(ShaderError::TooLarge, "more code than ShaderOptions::max_code_bytes");
    return error_;
  }
  if (!metadata(first, has_second ? &second : nullptr, has_point_size ? &third : nullptr)) [[unlikely]] return error_;
  return ShaderError::None;
}

}  // namespace

const char* MaliIsaValhallBackend::name() const { return "Mali Valhall (v9 to v14)"; }

bool MaliIsaValhallBackend::supports(gpu::ShaderBackendStage stage) const {
  const bool valhall = arch_ >= 0x90 && arch_ <= 0xEF;
  return valhall && (stage == gpu::ShaderBackendStage::Vertex || stage == gpu::ShaderBackendStage::Fragment);
}

gpu::ShaderError MaliIsaValhallBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  out.code.clear();
  out.uniforms.clear();
  out.metadata = gpu::ShaderMetadata{};
  out.message = "";
  out.line = 0;
  const uint32_t arch = options.target_revision != 0 ? options.target_revision : arch_;
  if (arch < 0x90 || arch > 0xEF) [[unlikely]] {
    out.message = "not a Valhall architecture (v9 to v14)";
    return ShaderError::BadArgument;
  }
  if (source.stage != gpu::ShaderBackendStage::Vertex && source.stage != gpu::ShaderBackendStage::Fragment) [[unlikely]] {
    out.message = "the Valhall back end compiles vertex and fragment programs (TGSI has no compute programs)";
    return ShaderError::BadArgument;
  }
  if (!options.standalone && source.stage == gpu::ShaderBackendStage::Fragment) [[unlikely]] {
    // A fragment program ends in its blend calls (the last one a tail call), so it cannot be a piece another program is appended to.
    out.message = "a Valhall fragment program cannot be compiled without its end";
    return ShaderError::Unsupported;
  }
  gcn::TgsiShader storage(allocator_);
  ShaderError error = ShaderError::None;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]] return error;
  // A successful parse stores its null error pointer in `out.message`: keep the field the static text the interface promises.
  out.message = "";
  Compiler compiler(allocator_, static_cast<uint8_t>(arch), *program, options, out);
  const ShaderError result = compiler.run();
  if (result != ShaderError::None) [[unlikely]] {
    out.code.clear();
    out.uniforms.clear();
  }
  return result;
}

}  // namespace hardware::mali_isa

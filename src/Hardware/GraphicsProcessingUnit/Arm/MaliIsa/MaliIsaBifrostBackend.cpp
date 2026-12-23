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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostClause.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaCodec.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaGpuId.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMathSequences.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaText.hpp"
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
using table::Unit;

Optional<uint32_t> bifrost_varying_record(TgsiSemantic semantic, uint32_t index) {
  switch (semantic) {
    case TgsiSemantic::Generic:
      if (index < 32) return Optional<uint32_t>(bifrost_link::kFirstLinkedRecord + index);
      return {};
    case TgsiSemantic::Color:
      if (index < 2) return Optional<uint32_t>(bifrost_link::kFirstLinkedRecord + 32 + index);
      return {};
    case TgsiSemantic::Fog:
      if (index == 0) return Optional<uint32_t>(bifrost_link::kFirstLinkedRecord + 34);
      return {};
    default:
      return {};
  }
}

namespace {

constexpr uint16_t kNoVreg = 0xFFFF;
constexpr uint32_t kNoLabel = 0xFFFFFFFF;
constexpr uint32_t kPoolRegisters = 48;        // r0 to r47 (r48 is the BLEND return register, the preloads sit above)
constexpr uint32_t kBlendClobbered = 16;       // a blend shader clobbers r0 to r15 (and r48)
constexpr uint32_t kMaxPushRows = abi::kMaxPushWords / 4;
constexpr uint32_t kFloatOne = 0x3F800000u, kFloatMinusOne = 0xBF800000u, kFloatHalf = 0x3F000000u, kFloat2Pow24 = 0x4B800000u;
constexpr uint8_t kRegVertexId = bifrost_link::kVertexIdRegister, kRegInstanceId = bifrost_link::kInstanceIdRegister;
constexpr uint8_t kRegCoverage = 60, kRegPrimitiveFlags = 58, kRegPixelPosition = 59;
constexpr uint32_t kMaxImmAttribute = 15;      // LD_ATTR_IMM and LEA_ATTR_IMM attribute_index: 4 bits
constexpr uint32_t kMaxImmVarying = 19;        // LD_VAR_IMM and LD_VAR_FLAT_IMM index: max 19
constexpr uint32_t kBuildTuples = 7;           // tuples a clause gets while it is filled: one is kept for the first-tuple fix (section 8.4)
constexpr uint32_t kTextBytes = 128;
constexpr uint32_t kFloat16 = 0x41800000u, kFloat256 = 0x43800000u;
constexpr uint32_t kTexcLodExplicit = bifrost_texc::kLodExplicit, kTexcLodBias = bifrost_texc::kLodBias, kTexcLodZero = bifrost_texc::kLodZero,
                   kTexcLodComputed = bifrost_texc::kLodComputed;

// The bits of an immediate component. TgsiParse keeps immediates as `float` (the integers' bits for UINT32 / INT32); the AArch64 kernel is built
// without floating point, so the four 4-byte values are read as bytes within the object's own size. TgsiImmediate is a trivially copyable array of
// four 4-byte values without padding (the static_assert), and every target is little-endian.
uint32_t immediate_bits(const gcn::TgsiImmediate& imm, uint32_t component) {
  static_assert(sizeof(gcn::TgsiImmediate) == 16, "four 32-bit values");
  const ConstByteView bytes(reinterpret_cast<const uint8_t*>(&imm), sizeof(imm));
  const ConstByteView v = bytes.subview((component & 3) * 4, 4);
  return static_cast<uint32_t>(v[0]) | static_cast<uint32_t>(v[1]) << 8 | static_cast<uint32_t>(v[2]) << 16 | static_cast<uint32_t>(v[3]) << 24;
}

// Constants a clause of `tuples` tuples holds (EC0 plus two per constant quadword, at most six), and the smaller of that and the next count: a
// clause that is still filled may grow by one tuple (the first-tuple fix), and 8 tuples hold fewer than 7.
uint32_t constant_capacity(uint32_t tuples) {
  const uint32_t c = (bifrost::carries_ec0(tuples) ? 1u : 0u) + 2 * bifrost::constant_word_limit(tuples);
  return c > bifrost::kMaxConstants ? bifrost::kMaxConstants : c;
}
uint32_t building_capacity(uint32_t tuples) {
  const uint32_t a = constant_capacity(tuples), b = constant_capacity(tuples + 1);
  return a < b ? a : b;
}

// ---- the machine operations the lowering produces

enum class Kind : uint8_t { None, Vreg, Fixed, Uniform, Const, Special };

struct Opnd {
  Kind kind = Kind::None;
  uint8_t comp = 0;       // Vreg: the register within the virtual register's block; Special: 0 the low word (ul), 1 the high word (uh)
  bool neg = false, abs = false;
  uint16_t index = 0;     // Vreg: the virtual register; Fixed: the register; Uniform: the 32-bit FAU word; Special: the special value
  uint32_t bits = 0;      // Const
};

enum class Op : uint8_t {
  // register result
  FAdd, Fma, FMin, FMax, FRcp, FRsq, FRound, FExp, F2S, F2U, S2F, U2F, PixelToF, Csel, Mov, IAdd, ISub, IMul, IAbs, And, AndNot, Or, Xor, Not, Lsh,
  Rsh, Ars,
  // no result
  Discard, Branch,
  // messages: `sr` is the staging range
  LdAttr, LeaAttr, StCvt, LdVar, LdVarFlat, LdVarSpecial, Atest, ZsEmit, Blend, Texc,
};

enum class CselType : uint8_t { F32, U32, S32, I32 };
enum Cmp : uint8_t { kEq, kGt, kGe, kNe, kLt, kLe };
constexpr const char* kCmpNames[] = {"eq", "gt", "ge", "ne", "lt", "le"};
enum Round : uint8_t { kRoundNone, kRoundUp, kRoundDown, kRoundZero };
constexpr const char* kRoundNames[] = {"", ".round_up", ".round_down", ".round_zero"};

constexpr uint8_t kBranchUniform = 1;    // ELSE: always taken (src0 is the low word of the offset constant, zero)
constexpr uint8_t kNoUnit = 0xFF;

struct MInst {
  Op op = Op::Mov;
  CselType type = CselType::F32;
  uint8_t cmp = kEq;
  uint8_t round = kRoundNone;
  bool clamp = false;
  uint8_t flags = 0;
  uint8_t count = 0;      // sources
  uint8_t unit = kNoUnit; // the half it runs in (set by push)
  bool no_t = false;      // its sources take no passthrough (the message table's "No T sources")
  bool message = false;   // a message instruction or DISCARD.f32: ends its clause
  uint8_t message_type = 0;
  uint32_t label = kNoLabel;
  Opnd dst;
  Opnd sr;                // the staging range (messages)
  Opnd src[4];
  uint32_t imm = 0;
};

struct OpInfo {
  uint8_t mods;           // bit s: source s takes abs/neg
  bool clamp;
  bool alu;               // legalized: at most one 64-bit FAU value and three registers
};
constexpr OpInfo info(Op op) {
  switch (op) {
    case Op::FAdd: return {3, true, true};
    case Op::Fma: return {7, true, true};
    case Op::FMin: case Op::FMax: return {3, true, true};
    case Op::FRcp: case Op::FRsq: case Op::FRound: return {1, false, true};
    case Op::FExp: case Op::F2S: case Op::F2U: case Op::Discard: case Op::PixelToF: case Op::Csel: case Op::Mov: case Op::IAdd: case Op::ISub:
    case Op::IMul: case Op::IAbs: case Op::And: case Op::AndNot: case Op::Or: case Op::Xor: case Op::Not: case Op::Lsh: case Op::Rsh: case Op::Ars:
    case Op::S2F: case Op::U2F:
      return {0, false, true};
    default: return {0, false, false};
  }
}
constexpr bool side_effect(Op op) {
  return op == Op::StCvt || op == Op::Discard || op == Op::Branch || op == Op::Atest || op == Op::ZsEmit || op == Op::Blend;
}
constexpr bool float_op(Op op) {
  return op == Op::FAdd || op == Op::Fma || op == Op::FMin || op == Op::FMax || op == Op::FRcp || op == Op::FRsq || op == Op::FRound ||
         op == Op::FExp || op == Op::F2S || op == Op::F2U || op == Op::Discard;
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
Opnd special(uint8_t value, uint8_t half = 0) {
  Opnd o;
  o.kind = Kind::Special;
  o.index = value;
  o.comp = half;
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
bool is_fau(const Opnd& o) { return o.kind == Kind::Uniform || o.kind == Kind::Const || o.kind == Kind::Special; }
Opnd toggled(Opnd o) {
  o.neg = !o.neg;
  return o;
}
bool same_register(const Opnd& a, const Opnd& b) { return a.kind == b.kind && a.index == b.index && (a.kind != Kind::Vreg || a.comp == b.comp); }

// The one 64-bit FAU value a tuple reads (section 8.5): a uniform slot, a special value, or one embedded constant holding up to two 32-bit values.
struct FauGroup {
  uint8_t kind = 0;   // 0 none, 1 uniform, 2 special, 3 constants
  uint16_t key = 0;
  uint32_t values[2] = {};
  uint8_t count = 0;
  bool take(const Opnd& o) {
    if (o.kind == Kind::Uniform || o.kind == Kind::Special) {
      const uint8_t k = o.kind == Kind::Uniform ? 1 : 2;
      const uint16_t key_of = o.kind == Kind::Uniform ? static_cast<uint16_t>(o.index / 2) : o.index;
      if (kind == 0) {
        kind = k;
        key = key_of;
        return true;
      }
      return kind == k && key == key_of;
    }
    if (kind == 0) kind = 3;
    if (kind != 3) return false;
    for (uint32_t i = 0; i < count; ++i)
      if (values[i] == o.bits) return true;
    if (count == 2) return false;
    values[count++] = o.bits;
    return true;
  }
};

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

// The source selectors of one instruction as text: s0 to s2, zr, ul, uh, pf, pa (or src2 for ATEST's datum).
struct Sels {
  const char* s[4] = {"s0", "s1", "s2", "s2"};
};

// ---- the clauses being built

struct Pool {
  bifrost::LogicalConstant c[bifrost::kMaxConstants];
  bool hi_used[bifrost::kMaxConstants] = {};
  uint8_t count = 0;
};

struct Slot {
  int32_t inst = -1;                  // -1: a NOP tuple
  uint32_t fma = 0, add = 0;          // the two halves
  uint8_t read[3] = {bifrost::kNoRegister, bifrost::kNoRegister, bifrost::kNoRegister};
  uint8_t fau_idx = 0;
  uint8_t result = bifrost::kNoRegister;   // the register the tuple's result goes to (through the next tuple's block)
  uint8_t result_unit = 0;            // 0 FMA, 1 ADD
};

struct SClause {
  Slot slots[bifrost::kMaxTuples];
  uint8_t count = 0;
  Pool pool;
  uint8_t writer[bifrost::kRegisters];   // the tuple that last wrote each register in this clause (0xFF: none)
  bool message = false, discard = false, block_end = false, blend = false, atest = false;
  uint8_t message_type = 0;
  uint8_t staging = 0;
  uint8_t sr_count = 0;
  uint32_t branch_label = kNoLabel;
  int8_t branch_constant = -1;
  uint32_t target = 0;                // the clause a branch goes to
  SClause() {
    for (uint8_t& w : writer) w = 0xFF;
  }
};

class Compiler {
 public:
  Compiler(allocators::IAllocator& allocator, uint32_t raw_id, const GpuId& gpu, const TgsiShader& shader, const gpu::ShaderOptions& options,
           gpu::ShaderBinary& out)
      : allocator_(allocator), codec_(table::kBifrostTables), raw_id_(raw_id), gpu_(gpu), arch_(gpu.table_arch), s_(shader), options_(options), out_(out),
        vregs_(allocator), insts_(allocator), labels_(allocator), ifs_(allocator), temps_(allocator), clauses_(allocator), bytes_(allocator) {}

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
  bool internal(const char* message) { return fail(ShaderError::Unsupported, message); }

  // ---- building
  uint16_t vreg(uint8_t size);
  bool fresh(Opnd* o) {
    const uint16_t v = vreg(1);
    if (v == kNoVreg) [[unlikely]] return false;
    *o = reg(v);
    return true;
  }
  bool choose_unit(MInst& m);
  bool push(MInst m) {
    if (m.unit == kNoUnit && !choose_unit(m)) [[unlikely]] return false;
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
  bool csel(CselType type, uint8_t cmp, Opnd d, Opnd a, Opnd b, Opnd t, Opnd f, bool sat = false);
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
  bool fplain(Opnd* o);
  bool iplain(Opnd* o);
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
  bool texture(const TgsiInst& i);
  bool lod_fixed_point(Opnd d, Opnd a);
  bool control(const TgsiInst& i);
  bool epilogue();
  bool vertex_epilogue();
  bool fragment_epilogue();
  bool transcendental_allowed() {
    if ((gpu_.quirks & quirk::kNoFp32Transcendentals) == 0) return true;
    return fail(ShaderError::Unsupported,
                "RCP, RSQ, SQRT, DIV, EX2, LG2 and POW on Mali-G71 (it has no FP32 FRCP/FRSQ/FEXP and the replacement sequences are not described)");
  }

  // ---- code
  bool allocate(ArrayView<const uint8_t> live, List<Interval>& intervals);
  uint8_t phys(const Opnd& o, const List<Interval>& iv) const {
    return o.kind == Kind::Vreg ? static_cast<uint8_t>(iv[o.index].phys + o.comp) : static_cast<uint8_t>(o.index);
  }
  bool format(const MInst& m, const Sels& sels, TextWriter& t) const;
  bool assemble(const MInst& m, const Sels& sels, uint8_t unit, uint32_t* word);
  bool plan_fau(const MInst& m, Pool& pool, uint32_t limit, uint8_t* fau_idx, Sels& sels, int8_t* branch_constant, bool* room);
  bool schedule(ArrayView<const uint8_t> live, const List<Interval>& iv);
  bool place_inst(uint32_t k, const List<Interval>& iv, bool* placed);
  bool new_clause() {
    if (!clauses_.push_back(SClause{})) [[unlikely]] return oom();
    return true;
  }
  bool finish_clause(SClause& c);
  bool build_clause(const SClause& c, bifrost::Clause* out, const uint32_t* offsets, uint32_t index);
  bool build_program(List<bifrost::Clause>& built);
  bool metadata(uint64_t used, uint64_t preloads, uint32_t tuples, uint8_t first_waits);

  allocators::IAllocator& allocator_;
  const Codec codec_;
  const uint32_t raw_id_;
  const GpuId gpu_;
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
  List<SClause> clauses_;
  List<uint8_t> bytes_;
  uint16_t in_[TgsiShader::kMaxInputs] = {};
  uint16_t out_regs_[TgsiShader::kMaxOutputs] = {};
  bool in_used_[TgsiShader::kMaxInputs] = {};
  uint32_t constant_rows_ = 0;
  uint32_t attributes_used_ = 0;
  uint32_t attribute_count_ = 0;
  uint32_t samplers_used_ = 0;
  uint32_t varying_records_ = 0;
  uint32_t flags_ = 0;
  uint32_t color_outputs_ = 0;
  bool ended_ = false;
  struct CacheEntry {
    Kind kind;
    uint32_t key;
    uint16_t vreg;
  };
  static constexpr uint32_t kCacheEntries = 16;
  CacheEntry cache_[kCacheEntries] = {};
  uint32_t cached_ = 0;
  uint32_t nop_fma_ = 0, nop_add_ = 0;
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

// ---- text and words

bool Compiler::format(const MInst& m, const Sels& sels, TextWriter& t) const {
  auto name = [&](const char* text) { t.put(StringView(text)); };
  // FMA.f32 has one negation for the product (MaliShaderIsa.Bifrost.md: neg0 and neg1 encode as one): it goes on source 0.
  const bool fma_neg = m.op == Op::Fma && (m.src[0].neg != m.src[1].neg);
  auto source = [&](uint32_t s) {
    t.put(StringView(sels.s[s]));
    const Opnd& o = m.src[s];
    const bool neg = m.op == Op::Fma && s < 2 ? (s == 0 && fma_neg) : o.neg;
    if (o.abs) t.put(StringView(".abs"));
    if (neg) t.put(StringView(".neg"));
  };
  auto sources = [&](uint32_t from) {
    for (uint32_t s = from; s < m.count; ++s) {
      t.put(StringView(s == from ? " " : ", "));
      source(s);
    }
  };
  auto staged = [&](uint32_t from) {
    t.put(StringView(" @sr"));
    for (uint32_t s = from; s < m.count; ++s) {
      t.put(StringView(", "));
      source(s);
    }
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
    case Op::FRound: name("FROUND.f32"); name(kRoundNames[m.round & 3]); break;
    case Op::FExp: name("FEXP.f32"); break;
    case Op::F2S: name("F32_TO_S32"); name(kRoundNames[m.round & 3]); break;
    case Op::F2U: name("F32_TO_U32"); name(kRoundNames[m.round & 3]); break;
    case Op::S2F: name("S32_TO_F32"); break;
    case Op::U2F: name("U32_TO_F32"); break;
    case Op::PixelToF:
      name("U16_TO_F32 ");
      t.put(StringView(sels.s[0]));
      t.put(m.imm ? StringView(".h1") : StringView(".h0"));
      return !t.overflow();
    case Op::Csel:
      name(m.type == CselType::F32 ? "CSEL.f32." : m.type == CselType::U32 ? "CSEL.u32." : m.type == CselType::S32 ? "CSEL.s32." : "CSEL.i32.");
      name(kCmpNames[m.cmp % 6]);
      break;
    case Op::Mov: name("MOV.i32"); break;
    case Op::IAdd: name("IADD.i32"); break;
    case Op::ISub: name("ISUB.i32"); break;
    case Op::IMul: name("IMUL.i32"); break;
    case Op::IAbs: name("IABS.s32"); break;
    case Op::And: name("AND.i32"); break;
    case Op::AndNot:
      name("AND.i32 ");
      t.put(StringView(sels.s[0]));
      t.put(StringView(", "));
      t.put(StringView(sels.s[1]));
      t.put(StringView(".not"));
      return !t.overflow();
    case Op::Or: name("OR.i32"); break;
    case Op::Xor: name("XOR.i32"); break;
    case Op::Not: name("NOT.i32"); break;
    case Op::Lsh: name("LSHIFT.i32"); break;
    case Op::Rsh: name("RSHIFT.i32"); break;
    case Op::Ars: name("ARSHIFT.i32"); break;
    case Op::Discard:
      name("DISCARD.f32.");
      name(kCmpNames[m.cmp % 6]);
      break;
    case Op::Branch:
      name("BRANCHZ.i32.eq ");
      t.put(StringView(sels.s[0]));
      t.put(StringView(", uh"));
      return !t.overflow();
    case Op::LdAttr:
      name("LD_ATTR_IMM.v4.f32");
      staged(0);
      number(m.imm);
      return !t.overflow();
    case Op::LeaAttr:
      name(m.count == 3 ? "LEA_ATTR.auto" : "LEA_ATTR_IMM.auto");
      staged(0);
      if (m.count == 2) number(m.imm);
      return !t.overflow();
    case Op::StCvt:
      name(m.imm == 4 ? "ST_CVT.v4" : "ST_CVT");
      staged(0);
      return !t.overflow();
    case Op::LdVar:
      name(m.count == 2 ? "LD_VAR.v4.f32.center.store" : "LD_VAR_IMM.v4.f32.center.store");
      staged(0);
      if (m.count == 1) number(m.imm);
      return !t.overflow();
    case Op::LdVarFlat:
      name(m.count == 1 ? "LD_VAR_FLAT.v4.auto" : "LD_VAR_FLAT_IMM.v4.auto");
      staged(0);
      if (m.count == 0) number(m.imm);
      return !t.overflow();
    case Op::LdVarSpecial:
      name(m.imm == 3 ? "LD_VAR_SPECIAL.f32.frag_z.center.clobber" : "LD_VAR_SPECIAL.f32.frag_w.center.clobber");
      staged(0);
      return !t.overflow();
    case Op::Atest:
      // The ATEST datum is read through the tuple's FAU index; the syntax names the operand src2 (no selector).
      name("ATEST @sr, ");
      source(0);
      t.put(StringView(", "));
      source(1);
      t.put(StringView(", src2"));
      return !t.overflow();
    case Op::ZsEmit:
      name("ZS_EMIT.z");
      staged(0);
      return !t.overflow();
    case Op::Blend:
      name("BLEND");
      staged(0);
      return !t.overflow();
    case Op::Texc:
      // The coordinates x and y, then the texture operation descriptor (section 8.8) from the FAU.
      name("TEXC");
      staged(0);
      return !t.overflow();
  }
  sources(0);
  return !t.overflow();
}

bool Compiler::assemble(const MInst& m, const Sels& sels, uint8_t unit, uint32_t* word) {
  char buffer[kTextBytes];
  TextWriter t(ArrayView<char>(buffer, sizeof(buffer)));
  if (!format(m, sels, t)) [[unlikely]] return internal("internal: an instruction has no text form");
  const ParsedInstruction p = parse_instruction(codec_, arch_, Optional<Unit>(unit == 0 ? Unit::Fma : Unit::Add), t.text());
  if (p.error != ParseError::None || !bifrost::instruction_allowed(codec_, gpu_, p.index)) [[unlikely]]
    return internal("internal: a Bifrost instruction does not assemble");
  *word = static_cast<uint32_t>(p.word);
  return true;
}

// The half an operation runs in: the FMA unit when the instruction exists there on this chip, else the ADD unit (section 8.4). The message
// properties come from the table of MaliShaderIsa.BifrostMessages.md.
bool Compiler::choose_unit(MInst& m) {
  char buffer[kTextBytes];
  TextWriter t(ArrayView<char>(buffer, sizeof(buffer)));
  const Sels probe;
  if (!format(m, probe, t)) [[unlikely]] return internal("internal: an instruction has no text form");
  for (uint8_t unit = 0; unit < 2; ++unit) {
    const ParsedInstruction p = parse_instruction(codec_, arch_, Optional<Unit>(unit == 0 ? Unit::Fma : Unit::Add), t.text());
    if (p.error != ParseError::None || !bifrost::instruction_allowed(codec_, gpu_, p.index)) continue;
    m.unit = unit;
    const bifrost::MessageRow* row = bifrost::row_of(codec_, p.index);
    m.no_t = row != nullptr && row->no_t_sources;
    m.message = row != nullptr && bifrost::is_message(*row);
    m.message_type = row != nullptr && row->message_type != bifrost::kScheduleAsMessage && m.message ? row->message_type : 0;
    return true;
  }
  return internal("internal: no unit of this chip runs an instruction the back end emits");
}

// A source that is not a register goes into one: MOV.i32 of the FAU value. Its modifiers stay on the operand.
bool Compiler::materialize(Opnd* o) {
  const uint32_t key = o->kind == Kind::Const ? o->bits : (uint32_t{o->index} << 1 | o->comp);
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
  m.op = Op::Mov;
  m.dst = t;
  m.src[0] = *o;
  m.src[0].neg = m.src[0].abs = false;
  m.count = 1;
  if (!push(m)) [[unlikely]] return false;
  t.neg = o->neg;
  t.abs = o->abs;
  *o = t;
  return true;
}

// Section 8.5: a tuple reads one 64-bit FAU value and the three ports of its register block. Sources that break the FAU rule go into a register
// (in source order, the first FAU source decides the kind); zero is the FMA unit's own source. Float modifiers on a source that takes none are
// applied first. A CSEL that ends up with four registers becomes a mask and three logic operations.
bool Compiler::emit(MInst m) {
  if (!info(m.op).alu) return push(m);
  const uint8_t mods = info(m.op).mods;
  for (uint32_t s = 0; s < m.count; ++s) {
    Opnd& o = m.src[s];
    if ((o.neg || o.abs) && !(mods >> s & 1) && float_op(m.op)) {
      if (!fplain(&o)) [[unlikely]] return false;
    }
  }
  if (!choose_unit(m)) [[unlikely]] return false;
  FauGroup group;
  for (uint32_t s = 0; s < m.count; ++s) {
    Opnd& o = m.src[s];
    if (!is_fau(o)) continue;
    if (o.kind == Kind::Const && o.bits == 0 && m.unit == 0) continue;   // zr
    if (!group.take(o) && !materialize(&o)) [[unlikely]] return false;
  }
  Opnd regs[4];
  uint32_t distinct = 0;
  for (uint32_t s = 0; s < m.count; ++s) {
    if (!is_register(m.src[s])) continue;
    bool seen = false;
    for (uint32_t k = 0; k < distinct; ++k) seen = seen || same_register(regs[k], m.src[s]);
    if (!seen) regs[distinct++] = m.src[s];
  }
  if (distinct > 3) {
    if (m.op != Op::Csel) [[unlikely]] return internal("internal: an operation with four register sources");
    // mask = a cmp b ? ~0 : 0; result = (t & mask) | (f & ~mask)
    Opnd mask, x, y;
    if (!fresh(&mask) || !fresh(&x) || !fresh(&y) || !csel(m.type, m.cmp, mask, m.src[0], m.src[1], constant(~0u), constant(0)) ||
        !emit2(Op::And, x, m.src[2], mask) || !emit2(Op::AndNot, y, m.src[3], mask))
      [[unlikely]] return false;
    return emit2(Op::Or, m.dst, x, y);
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

// CSEL with the comparisons the encodings have (MaliShaderIsa.Bifrost.md): f32 eq, gt, ge; s32 and u32 gt, ge; i32 eq. The others swap the
// compared values (lt, le) or the selected ones (ne); integer equality is i32.
bool Compiler::csel(CselType type, uint8_t cmp, Opnd d, Opnd a, Opnd b, Opnd t, Opnd f, bool sat) {
  auto swap = [](Opnd& x, Opnd& y) {
    const Opnd z = x;
    x = y;
    y = z;
  };
  if (type != CselType::F32 && (cmp == kEq || cmp == kNe)) type = CselType::I32;
  if (cmp == kLt) {
    swap(a, b);
    cmp = kGt;
  } else if (cmp == kLe) {
    swap(a, b);
    cmp = kGe;
  } else if (cmp == kNe) {
    swap(t, f);
    cmp = kEq;
  }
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
      return fail(ShaderError::BadArgument, "a source register file the Bifrost back end does not read");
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
  return fail(ShaderError::BadArgument, "a destination register file the Bifrost back end does not write");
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
  const ParsedInstruction f = parse_instruction(codec_, arch_, Optional<Unit>(Unit::Fma), StringView("NOP.i32"));
  const ParsedInstruction a = parse_instruction(codec_, arch_, Optional<Unit>(Unit::Add), StringView("NOP.i32"));
  if (f.error != ParseError::None || a.error != ParseError::None) [[unlikely]] return internal("internal: NOP does not assemble");
  nop_fma_ = static_cast<uint32_t>(f.word);
  nop_add_ = static_cast<uint32_t>(a.word);
  return true;
}

bool Compiler::prologue() {
  for (uint32_t k = 0; k < s_.inputs; ++k) {
    if (!in_used_[k]) continue;
    const TgsiSemantic sem = s_.input_semantic[k];
    if (!s_.fragment) {
      if (sem == TgsiSemantic::VertexId || sem == TgsiSemantic::Instance) continue;
      if (k > kMaxImmAttribute) [[unlikely]] return fail(ShaderError::TooLarge, "more than 16 vertex attributes");
      in_[k] = vreg(4);
      if (in_[k] == kNoVreg) [[unlikely]] return false;
      MInst m;
      m.op = Op::LdAttr;
      m.sr = reg(in_[k]);
      m.dst = m.sr;
      m.src[0] = fixed(kRegVertexId);
      m.src[1] = fixed(kRegInstanceId);
      m.count = 2;
      m.imm = k;
      if (!push(m)) [[unlikely]] return false;
      attributes_used_ |= 1u << k;
      attribute_count_ = attribute_count_ > k + 1 ? attribute_count_ : k + 1;
      continue;
    }
    in_[k] = vreg(4);
    if (in_[k] == kNoVreg) [[unlikely]] return false;
    const uint16_t v = in_[k];
    if (sem == TgsiSemantic::Position) {
      // gl_FragCoord: the pixel position (two 16-bit integers in r59) plus 0.5, then the hardware's z and w.
      flags_ |= bifrost_target::kFlagFragCoord;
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
        m.sr = reg(v, static_cast<uint8_t>(c));
        m.dst = m.sr;
        m.src[0] = constant(0);   // the sample position source: zero for .center
        m.count = 1;
        m.imm = c == 2 ? 3 : 2;   // varying_name_m: frag_z 3, frag_w 2
        if (!push(m)) [[unlikely]] return false;
      }
      continue;
    }
    if (sem == TgsiSemantic::Face) {
      // r58 bit 0 is set for a back-facing primitive (section 11.1).
      flags_ |= bifrost_target::kFlagFrontFacing;
      Opnd t;
      if (!fresh(&t) || !emit2(Op::And, t, fixed(kRegPrimitiveFlags), constant(1)) ||
          !csel(CselType::U32, kEq, reg(v, 0), t, constant(0), constant(kFloatOne), constant(kFloatMinusOne)))
        [[unlikely]] return false;
      for (uint8_t c = 1; c < 4; ++c)
        if (!emit1(Op::Mov, reg(v, c), constant(0))) [[unlikely]] return false;
      continue;
    }
    const Optional<uint32_t> record = bifrost_varying_record(sem, s_.input_semantic_index[k]);
    if (!record.has_value()) [[unlikely]] {
      line_ = 0;
      return fail(ShaderError::Unsupported, "a fragment input the Bifrost back end does not link (GENERIC[0..31], COLOR[0..1], FOG, POSITION, FACE)");
    }
    const bool flat = s_.input_flat[k];
    MInst m;
    m.sr = reg(v);
    m.dst = m.sr;
    m.imm = record.value();
    if (flat) {
      flags_ |= bifrost_target::kFlagFlatVaryings;
      m.op = Op::LdVarFlat;
      if (record.value() > kMaxImmVarying) {
        m.src[0] = constant(record.value());
        m.count = 1;
      }
    } else {
      m.op = Op::LdVar;
      m.src[0] = constant(0);   // the sample position source: zero for .center
      m.count = 1;
      if (record.value() > kMaxImmVarying) {
        m.src[1] = constant(record.value());
        m.count = 2;
      }
    }
    varying_records_ = varying_records_ > record.value() + 1 ? varying_records_ : record.value() + 1;
    if (!push(m)) [[unlikely]] return false;
  }
  return true;
}

bool Compiler::vertex_epilogue() {
  int32_t position = -1;
  bool records[bifrost_link::kRecords] = {};
  for (uint32_t k = 0; k < s_.outputs; ++k) {
    const TgsiSemantic sem = s_.output_semantic[k];
    uint32_t record = 0;
    if (sem == TgsiSemantic::Position) {
      if (position >= 0) [[unlikely]] return fail(ShaderError::BadArgument, "two POSITION outputs");
      position = static_cast<int32_t>(k);
      record = bifrost_link::kPositionRecord;
    } else if (sem == TgsiSemantic::PointSize) {
      record = bifrost_link::kPointSizeRecord;
    } else {
      const Optional<uint32_t> r = bifrost_varying_record(sem, s_.output_semantic_index[k]);
      if (!r.has_value()) [[unlikely]]
        return fail(ShaderError::Unsupported, "a vertex output the Bifrost back end does not link (POSITION, PSIZE, GENERIC[0..31], COLOR[0..1], FOG)");
      record = r.value();
    }
    if (records[record]) [[unlikely]] return fail(ShaderError::BadArgument, "two outputs with one semantic");
    records[record] = true;
  }
  if (position < 0) [[unlikely]] return fail(ShaderError::BadArgument, "a vertex program without a POSITION output");

  // Each output: LEA_ATTR of its record (vertex ID r61, instance ID r62) gives the address and the conversion descriptor in three registers;
  // ST_CVT stores the value through them (section 11.3).
  for (uint32_t record = 0; record < bifrost_link::kRecords; ++record) {
    if (!records[record]) continue;
    uint32_t k = 0;
    for (uint32_t j = 0; j < s_.outputs; ++j) {
      const TgsiSemantic sem = s_.output_semantic[j];
      const Optional<uint32_t> r = bifrost_varying_record(sem, s_.output_semantic_index[j]);
      const uint32_t of = sem == TgsiSemantic::Position ? bifrost_link::kPositionRecord
                          : sem == TgsiSemantic::PointSize ? bifrost_link::kPointSizeRecord
                          : r.has_value() ? r.value() : 0xFFFFFFFFu;
      if (of == record) k = j;
    }
    const uint16_t address = vreg(4);
    if (address == kNoVreg) [[unlikely]] return false;
    MInst lea;
    lea.op = Op::LeaAttr;
    lea.sr = reg(address);
    lea.dst = lea.sr;
    lea.src[0] = fixed(kRegVertexId);
    lea.src[1] = fixed(kRegInstanceId);
    lea.count = 2;
    lea.imm = record;
    if (record > kMaxImmAttribute) {
      lea.src[2] = constant(record);
      lea.count = 3;
    }
    MInst store;
    store.op = Op::StCvt;
    store.sr = reg(out_regs_[k]);
    store.src[0] = reg(address, 0);
    store.src[1] = reg(address, 1);
    store.src[2] = reg(address, 2);
    store.count = 3;
    store.imm = record == bifrost_link::kPointSizeRecord ? 1 : 4;
    if (!push(lea) || !push(store)) [[unlikely]] return false;
    varying_records_ = varying_records_ > record + 1 ? varying_records_ : record + 1;
    if (record == bifrost_link::kPointSizeRecord) flags_ |= bifrost_target::kFlagPointSize;
  }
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
      return fail(ShaderError::Unsupported, "a fragment output the Bifrost back end does not write (COLOR[0..7], POSITION)");
    }
  }

  // ATEST: the coverage r60, the alpha of render target 0 and the ATEST datum (sections 8.7 and 8.9); its result is the coverage BLEND takes.
  const uint16_t coverage = vreg(1);
  if (coverage == kNoVreg) [[unlikely]] return false;
  Opnd alpha = colour[0] >= 0 ? reg(out_regs_[colour[0]], 3) : constant(kFloatOne);
  if (!as_register(&alpha)) [[unlikely]] return false;
  MInst atest;
  atest.op = Op::Atest;
  atest.sr = reg(coverage);
  atest.dst = atest.sr;
  atest.src[0] = fixed(kRegCoverage);
  atest.src[1] = alpha;
  atest.src[2] = special(bifrost::special::kAtestDatum);
  atest.count = 3;
  if (!push(atest)) [[unlikely]] return false;
  Opnd cov = reg(coverage);

  if (depth >= 0) {
    // ZS_EMIT.z: the depth, a stencil value (not written: zero), the coverage; the updated coverage comes back in the staging register.
    const uint16_t updated = vreg(1);
    if (updated == kNoVreg) [[unlikely]] return false;
    MInst zs;
    zs.op = Op::ZsEmit;
    zs.sr = reg(updated);
    zs.dst = zs.sr;
    zs.src[0] = reg(out_regs_[depth], 2);
    zs.src[1] = constant(0);
    zs.src[2] = cov;
    zs.count = 3;
    if (!push(zs)) [[unlikely]] return false;
    cov = reg(updated);
    flags_ |= bifrost_target::kFlagWritesDepth;
  }

  const uint32_t targets = options_.color_targets < 8 ? options_.color_targets : 8;
  for (uint32_t rt = 0; rt < targets; ++rt) {
    const int32_t k = s_.color0_writes_all_cbufs ? colour[0] : colour[rt];
    if (k < 0) continue;
    MInst blend;
    blend.op = Op::Blend;
    blend.sr = reg(out_regs_[k]);
    blend.dst = fixed(abi::kBlendReturn);
    blend.src[0] = cov;
    blend.src[1] = special(static_cast<uint8_t>(bifrost::special::kBlendDescriptor0 + rt), 0);
    blend.src[2] = special(static_cast<uint8_t>(bifrost::special::kBlendDescriptor0 + rt), 1);
    blend.count = 3;
    blend.imm = rt;
    if (!push(blend)) [[unlikely]] return false;
    color_outputs_ |= 1u << rt;
    flags_ |= bifrost_target::kFlagBlend;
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
        alias |= (i.dst.mask >> l & 1) && comp < l && (i.dst.mask >> comp & 1);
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
  auto three = [&](Op op, Opnd x, Opnd y, Opnd z) {
    m.op = op;
    m.src[0] = x;
    m.src[1] = y;
    m.src[2] = z;
    m.count = 3;
    return result(m, d, sat);
  };
  switch (i.op) {
    case TgsiOp::Mov:
      if (a.neg || a.abs || sat) return two(Op::FAdd, a, negative_zero());
      return one(Op::Mov, a);
    case TgsiOp::Add: return two(Op::FAdd, a, b);
    case TgsiOp::Sub: return two(Op::FAdd, a, toggled(b));
    case TgsiOp::Mul: return three(Op::Fma, a, b, negative_zero());
    case TgsiOp::Mad: return three(Op::Fma, a, b, e);
    case TgsiOp::Div: {
      if (!transcendental_allowed()) [[unlikely]] return false;
      Opnd r;
      if (!fresh(&r) || !emit1(Op::FRcp, r, b)) [[unlikely]] return false;
      return three(Op::Fma, a, r, negative_zero());
    }
    case TgsiOp::Lrp: {   // a * b + (1 - a) * c = a * (b - c) + c
      Opnd t;
      if (!fresh(&t) || !emit2(Op::FAdd, t, b, toggled(e))) [[unlikely]] return false;
      return three(Op::Fma, a, t, e);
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
      return fail(ShaderError::Unsupported, "an instruction the Bifrost back end does not know");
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

// EX2 (`a` any operand): FEXP.f32 takes the argument as 8:24 fixed point and as a float (for the special cases): the operand meaning is from
// Mesa's description of the instruction (see the status file).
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

// log2(a) from the bits of `a` and the atanh series of MaliIsaMathSequences.hpp; no table instruction (FLOG_TABLE and FLOGD return values the
// document does not give). Needs FRCP.f32, so not on Mali-G71 (the caller checks).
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

// sin(a) or cos(a) by the range reduction and Taylor series of MaliIsaMathSequences.hpp; no table instruction (FSIN_TABLE/FCOS_TABLE are not
// described beyond their encodings). Arithmetic only, so Mali-G71 runs it too.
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
  if (i.op != TgsiOp::Sin && i.op != TgsiOp::Cos && !transcendental_allowed()) [[unlikely]] return false;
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
    case TgsiOp::Sqrt: {
      // Bifrost has no FSQRT.f32: 1 / (1 / sqrt(a)), right for 0 (1 / inf), infinity (1 / 0), -0 (1 / -inf) and negative values (NaN).
      Opnd r;
      if (!fresh(&r) || !emit1(Op::FRsq, r, a) || !emit1(Op::FRcp, s, r)) [[unlikely]] return false;
      break;
    }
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
      return fail(ShaderError::Unsupported, "an instruction the Bifrost back end does not know");
  }
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(i.dst.mask >> c & 1)) continue;
    Opnd d;
    if (!dst(i.dst, c, &d) || !copy(d, s, i.dst.saturate)) [[unlikely]] return false;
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

// A LOD or bias as the signed 8.8 fixed-point number of section 8.8 in the low 16 bits (the high 16 bits zero: no lower clamp for a bias),
// clamped to [-16, 16] first (GL's largest LOD bias; the 8.8 range itself is [-128, 128)), truncated toward zero.
bool Compiler::lod_fixed_point(Opnd d, Opnd a) {
  Opnd lo, hi, scaled, fixed_point;
  if (!fresh(&lo) || !fresh(&hi) || !fresh(&scaled) || !fresh(&fixed_point) || !emit2(Op::FMin, lo, a, constant(kFloat16)) ||
      !emit2(Op::FMax, hi, lo, constant(kFloat16, true)) || !emit3(Op::Fma, scaled, hi, constant(kFloat256), negative_zero()))
    [[unlikely]] return false;
  MInst f;
  f.op = Op::F2S;
  f.round = kRoundZero;
  f.src[0] = scaled;
  f.count = 1;
  f.dst = fixed_point;
  return emit(f) && emit2(Op::And, d, fixed_point, constant(0xFFFF));
}

// TEX, TXB, TXL of 1D, 2D, 3D, 1D array and 2D array textures: TEXC (section 8.8). Source 0 is x, source 1 y (zero for 1D targets), source 2 the
// 32-bit texture operation descriptor from an embedded constant: immediate indices (sampler and texture n for SAMP[n]), op 7 (sample), the
// dimension, the LOD mode (7 computed for a fragment TEX, 6 zero for a vertex TEX, 4 explicit for TXL, 5 bias for TXB), result format 4 (f32)
// and write mask 0xF. The staging registers hold, in this order and only when present, the z coordinate (3D), the 8.8 LOD or bias, and the
// array index (an unsigned integer: the layer rounded to the nearest, ties to even, as OpenGL ES 3.2 section 8.14.2 asks; negative layers
// become 0, the upper clamp is the texture descriptor's); the four results replace them in the same range. Cube textures are refused: the
// cube-map coordinate transform TEXC expects (dimension 0) is not described in MaliShaderIsa.md.
bool Compiler::texture(const TgsiInst& i) {
  if (i.op == TgsiOp::Txb && !s_.fragment) [[unlikely]] return fail(ShaderError::Unsupported, "TXB in a vertex shader (no implicit LOD to bias)");
  if (i.sampler >= TgsiShader::kMaxSamplers || i.sampler >= s_.samplers) [[unlikely]] return fail(ShaderError::BadArgument, "a SAMP that is not declared");
  uint32_t coords = 2, dimension = 2;
  int32_t layer = -1;
  switch (s_.sampler_target[i.sampler]) {
    case TgsiShader::kTarget1D: coords = 1; dimension = 1; break;
    case TgsiShader::kTarget2D: break;
    case TgsiShader::kTarget3D: coords = 3; dimension = 3; break;
    case TgsiShader::kTarget1DArray: coords = 1; dimension = 1; layer = 1; break;
    case TgsiShader::kTarget2DArray: layer = 2; break;
    default:
      return fail(ShaderError::Unsupported, "a cube texture (the cube-map coordinate transform TEXC takes is not in MaliShaderIsa.md)");
  }
  const uint32_t lod = i.op == TgsiOp::Txb ? kTexcLodBias : i.op == TgsiOp::Txl ? kTexcLodExplicit : s_.fragment ? kTexcLodComputed : kTexcLodZero;
  const bool lod_register = lod == kTexcLodBias || lod == kTexcLodExplicit;
  const uint16_t staging = vreg(4);
  if (staging == kNoVreg) [[unlikely]] return false;
  uint8_t inputs = 0;
  if (coords == 3) {
    Opnd z;
    if (!read(i.src[0], 2, &z) || !fplain(&z) || !copy(reg(staging, inputs++), z, false)) [[unlikely]] return false;
  }
  if (lod_register) {
    Opnd w;
    if (!read(i.src[0], 3, &w) || !lod_fixed_point(reg(staging, inputs++), w)) [[unlikely]] return false;
  }
  if (layer >= 0) {
    Opnd l;
    if (!read(i.src[0], static_cast<uint32_t>(layer), &l)) [[unlikely]] return false;
    MInst f;
    f.op = Op::F2U;
    f.round = kRoundNone;
    f.src[0] = l;
    f.count = 1;
    f.dst = reg(staging, inputs++);
    if (!emit(f)) [[unlikely]] return false;
  }
  Opnd x, y = constant(0);
  if (!read(i.src[0], 0, &x) || !fplain(&x) || !as_register(&x)) [[unlikely]] return false;
  if (coords > 1 && (!read(i.src[0], 1, &y) || !fplain(&y) || !as_register(&y))) [[unlikely]] return false;
  MInst t;
  t.op = Op::Texc;
  t.sr = reg(staging);
  t.dst = t.sr;
  t.src[0] = x;
  t.src[1] = y;
  t.src[2] = constant(bifrost_texc_descriptor(i.sampler, dimension, lod, layer >= 0));
  t.count = 3;
  t.imm = inputs;
  if (!push(t)) [[unlikely]] return false;
  samplers_used_ |= 1u << i.sampler;
  flags_ |= bifrost_target::kFlagTextures;
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(i.dst.mask >> c & 1)) continue;
    Opnd d;
    if (!dst(i.dst, c, &d) || !copy(d, reg(staging, static_cast<uint8_t>(c)), i.dst.saturate)) [[unlikely]] return false;
  }
  return true;
}

bool Compiler::kill(const TgsiInst& i) {
  if (!s_.fragment) [[unlikely]] return fail(ShaderError::BadArgument, "KILL in a vertex program");
  flags_ |= bifrost_target::kFlagDiscards;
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
        if (!iplain(&cond) || !as_register(&cond)) [[unlikely]] return false;
      }
      IfFrame frame;
      frame.else_label = new_label();
      if (frame.else_label == kNoLabel) [[unlikely]] return false;
      if (!ifs_.push_back(frame)) [[unlikely]] return oom();
      branch.src[0] = cond;          // BRANCHZ.eq: taken when the condition is zero
      branch.count = 1;
      branch.label = frame.else_label;
      if (!push(branch)) [[unlikely]] return false;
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
      branch.count = 0;              // always taken: src0 is the zero low word of the offset constant
      branch.flags = kBranchUniform;
      branch.label = endif;
      if (!push(branch)) [[unlikely]] return false;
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
      return fail(ShaderError::Unsupported, "an instruction the Bifrost back end does not know");
  }
}

// ---- register allocation

bool Compiler::allocate(ArrayView<const uint8_t> live, List<Interval>& iv) {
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
    mention(m.sr);
    for (uint32_t s = 0; s < m.count; ++s) mention(m.src[s]);
    if (m.op == Op::Blend && !blends.push_back(p)) [[unlikely]] return oom();
    ++p;
  }
  // A value live across a BLEND (its interval reaches past it) must survive a blend shader call: not in r0 to r15.
  for (Interval& x : iv)
    for (const int32_t b : blends) x.avoid_low |= x.start >= 0 && x.start < b && x.end > b;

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

// ---- scheduling (section 8)

// The FAU value of one tuple: its index and the selectors of the operation's FAU sources. Embedded constants are shared within the clause: a 32-bit
// value is found by its upper 28 bits (the low nibble comes from the FAU index) or as a high word. `*room` is false when the clause holds no more
// constants (limit), so the operation goes into the next clause.
bool Compiler::plan_fau(const MInst& m, Pool& pool, uint32_t limit, uint8_t* fau_idx, Sels& sels, int8_t* branch_constant, bool* room) {
  *room = true;
  *fau_idx = 0;
  auto encode = [&](const bifrost::FauRef& ref) {
    const Optional<uint8_t> e = bifrost::encode_fau(ref);
    if (!e.has_value()) [[unlikely]] return internal("internal: an FAU reference does not encode");
    *fau_idx = e.value();
    return true;
  };
  if (m.op == Op::Branch) {
    // The offset: the high word of a PC-relative constant (patched once the clauses are laid out); its low word is zero.
    if (pool.count >= limit) {
      *room = false;
      return true;
    }
    const uint8_t k = pool.count++;
    pool.c[k].value = 0;
    pool.c[k].pc_relative = true;
    pool.hi_used[k] = true;
    *branch_constant = static_cast<int8_t>(k);
    if (m.flags & kBranchUniform) sels.s[0] = "ul";
    return encode(bifrost::FauRef{bifrost::FauKind::Constant, k, 0});
  }
  uint32_t values[2] = {};
  uint32_t nvalues = 0;
  bool any = false;
  for (uint32_t s = 0; s < m.count; ++s) {
    const Opnd& o = m.src[s];
    if (o.kind == Kind::Uniform) {
      sels.s[s] = o.index & 1 ? "uh" : "ul";
      if (!encode(bifrost::FauRef{bifrost::FauKind::Uniform, static_cast<uint8_t>(o.index / 2), 0})) [[unlikely]] return false;
    } else if (o.kind == Kind::Special) {
      sels.s[s] = m.op == Op::Atest ? "src2" : o.comp ? "uh" : "ul";
      if (!encode(bifrost::FauRef{bifrost::FauKind::Special, static_cast<uint8_t>(o.index), 0})) [[unlikely]] return false;
    } else if (o.kind == Kind::Const) {
      if (o.bits == 0 && m.unit == 0) {
        sels.s[s] = "zr";
        continue;
      }
      any = true;
      bool seen = false;
      for (uint32_t k = 0; k < nvalues; ++k) seen = seen || values[k] == o.bits;
      if (!seen) {
        if (nvalues == 2) [[unlikely]] return internal("internal: three constants in one operation");
        values[nvalues++] = o.bits;
      }
    }
  }
  if (!any) return true;
  if (nvalues == 1 && values[0] == 0) {
    // Zero on the ADD unit: the special FAU value 0.
    for (uint32_t s = 0; s < m.count; ++s)
      if (m.src[s].kind == Kind::Const) sels.s[s] = "ul";
    return encode(bifrost::FauRef{bifrost::FauKind::Special, bifrost::special::kZero, 0});
  }
  auto lo_matches = [&](uint32_t k, uint32_t v) { return !pool.c[k].pc_relative && (static_cast<uint32_t>(pool.c[k].value) & ~15u) == (v & ~15u); };
  auto hi_of = [&](uint32_t k) { return static_cast<uint32_t>(pool.c[k].value >> 32); };
  // Constant k: the sources equal to `lo` read ul (the FAU index supplies its low nibble), the others uh (the high word).
  auto set = [&](uint32_t k, bool use_lo, uint32_t lo) {
    for (uint32_t s = 0; s < m.count; ++s) {
      const Opnd& o = m.src[s];
      if (o.kind != Kind::Const || (o.bits == 0 && m.unit == 0)) continue;
      sels.s[s] = use_lo && o.bits == lo ? "ul" : "uh";
    }
    return encode(bifrost::FauRef{bifrost::FauKind::Constant, static_cast<uint8_t>(k), static_cast<uint8_t>(use_lo ? lo & 15 : 0)});
  };
  if (nvalues == 1) {
    const uint32_t a = values[0];
    for (uint32_t k = 0; k < pool.count; ++k) {
      if (lo_matches(k, a)) return set(k, true, a);
      if (!pool.c[k].pc_relative && pool.hi_used[k] && hi_of(k) == a) return set(k, false, 0);
    }
    if (pool.count >= limit) {
      *room = false;
      return true;
    }
    const uint32_t k = pool.count++;
    pool.c[k].value = a & ~15u;
    pool.c[k].pc_relative = false;
    pool.hi_used[k] = false;
    return set(k, true, a);
  }
  for (uint32_t pass = 0; pass < 2; ++pass) {
    const uint32_t lo = values[pass], hi = values[1 - pass];
    for (uint32_t k = 0; k < pool.count; ++k) {
      if (!lo_matches(k, lo)) continue;
      if (pool.hi_used[k] && hi_of(k) != hi) continue;
      pool.c[k].value = (uint64_t{hi} << 32) | (pool.c[k].value & 0xFFFFFFFFu);
      pool.hi_used[k] = true;
      return set(k, true, lo);
    }
  }
  if (pool.count >= limit) {
    *room = false;
    return true;
  }
  const uint32_t k = pool.count++;
  pool.c[k].value = (uint64_t{values[1]} << 32) | (values[0] & ~15u);
  pool.c[k].pc_relative = false;
  pool.hi_used[k] = true;
  return set(k, true, values[0]);
}

// Puts instruction k into the current clause (a NOP tuple first where a source cannot come from the previous tuple), or reports that it does
// not fit (tuples or constants) so that the caller starts a new clause.
bool Compiler::place_inst(uint32_t k, const List<Interval>& iv, bool* placed) {
  *placed = false;
  SClause& c = clauses_[clauses_.count() - 1];
  const MInst& m = insts_[k];
  const uint32_t t = c.count;
  bool need_nop = false;
  bool through[4] = {};
  for (uint32_t s = 0; s < m.count; ++s) {
    if (!is_register(m.src[s])) continue;
    const uint8_t r = phys(m.src[s], iv);
    if (t == 0 || c.writer[r] != t - 1) continue;
    if (m.no_t) need_nop = true;
    else through[s] = true;
  }
  if (m.sr.kind != Kind::None && t > 0) {
    // The staging registers a message reads must not be written by its own tuple's block (the previous tuple's result).
    const uint8_t first = phys(m.sr, iv);
    const uint8_t n = m.op == Op::Blend ? 4 : m.op == Op::StCvt || m.op == Op::Texc ? static_cast<uint8_t>(m.imm) : 0;
    for (uint8_t r = first; r < first + n && r < bifrost::kRegisters; ++r) need_nop = need_nop || c.writer[r] == t - 1;
  }
  if (need_nop)
    for (bool& b : through) b = false;
  const uint32_t position = t + (need_nop ? 1 : 0);
  if (position + 1 > kBuildTuples) return true;

  Pool pool = c.pool;
  Sels sels;
  uint8_t fau_idx = 0;
  int8_t branch_constant = -1;
  bool room = true;
  if (!plan_fau(m, pool, building_capacity(position + 1), &fau_idx, sels, &branch_constant, &room)) [[unlikely]] return false;
  if (!room) return true;

  // Ports (section 8.4): FMA sources 0 and 1 read ports 0 and 1 only; two reads go in ascending order; the third takes port 2.
  uint8_t regs[4];
  bool restricted[4] = {};
  uint32_t n = 0;
  for (uint32_t s = 0; s < m.count; ++s) {
    if (!is_register(m.src[s]) || through[s]) continue;
    const uint8_t r = phys(m.src[s], iv);
    uint32_t at = n;
    for (uint32_t j = 0; j < n; ++j)
      if (regs[j] == r) at = j;
    if (at == n) regs[n++] = r;
    restricted[at] = restricted[at] || (m.unit == 0 && s < 2);
  }
  if (n > 3) [[unlikely]] return internal("internal: four register reads in one tuple");
  Slot slot;
  if (n == 3) {
    uint32_t third = 3;
    for (uint32_t j = 0; j < 3; ++j)
      if (!restricted[j]) third = j;
    if (third == 3) [[unlikely]] return internal("internal: three FMA-port reads in one tuple");
    slot.read[2] = regs[third];
    uint8_t rest[2];
    uint32_t r = 0;
    for (uint32_t j = 0; j < 3; ++j)
      if (j != third) rest[r++] = regs[j];
    slot.read[0] = rest[0] < rest[1] ? rest[0] : rest[1];
    slot.read[1] = rest[0] < rest[1] ? rest[1] : rest[0];
  } else if (n == 2) {
    slot.read[0] = regs[0] < regs[1] ? regs[0] : regs[1];
    slot.read[1] = regs[0] < regs[1] ? regs[1] : regs[0];
  } else if (n == 1) {
    slot.read[0] = regs[0];
  }
  for (uint32_t s = 0; s < m.count; ++s) {
    if (!is_register(m.src[s])) continue;
    const uint8_t r = phys(m.src[s], iv);
    if (through[s]) {
      sels.s[s] = c.slots[t - 1].result_unit == 0 ? "pf" : "pa";
      continue;
    }
    for (uint32_t p = 0; p < 3; ++p)
      if (slot.read[p] == r) sels.s[s] = p == 0 ? "s0" : p == 1 ? "s1" : "s2";
  }
  uint32_t word = 0;
  if (!assemble(m, sels, m.unit, &word)) [[unlikely]] return false;
  slot.inst = static_cast<int32_t>(k);
  slot.fma = m.unit == 0 ? word : nop_fma_;
  slot.add = m.unit == 1 ? word : nop_add_;
  slot.fau_idx = fau_idx;
  if (m.op == Op::Blend) {
    slot.result = abi::kBlendReturn;
  } else if (m.op == Op::Atest || info(m.op).alu) {
    slot.result = m.dst.kind != Kind::None ? phys(m.dst, iv) : bifrost::kNoRegister;
  }
  slot.result_unit = m.unit;

  if (need_nop) {
    Slot nop;
    nop.fma = nop_fma_;
    nop.add = nop_add_;
    c.slots[c.count++] = nop;
  }
  c.pool = pool;
  if (slot.result != bifrost::kNoRegister && m.op != Op::Blend && m.op != Op::Atest) c.writer[slot.result] = static_cast<uint8_t>(c.count);
  c.slots[c.count++] = slot;
  if (m.op == Op::Branch) {
    c.branch_label = m.label;
    c.branch_constant = branch_constant;
  }
  if (m.message) {
    c.message = true;
    c.message_type = m.message_type;
    c.discard = m.op == Op::Discard;
    c.atest = m.op == Op::Atest;
    c.blend = m.op == Op::Blend;
    c.staging = m.sr.kind != Kind::None ? phys(m.sr, iv) : 0;
    c.sr_count = m.op == Op::Blend || m.op == Op::Texc ? 4 : 0;
  }
  *placed = true;
  return true;
}

// The first tuple's block also writes the last tuple's result: with a port 2 read there the two must name one register (section 8.4,
// FirstTupleSlots). Otherwise a NOP tuple goes at the end (or, when the last tuple is a message, at the start).
bool Compiler::finish_clause(SClause& c) {
  if (c.count == 0) return true;
  const Slot& last = c.slots[c.count - 1];
  if (c.slots[0].read[2] == bifrost::kNoRegister || last.result == bifrost::kNoRegister) return true;
  bifrost::RegisterBlock b;
  for (uint32_t p = 0; p < 3; ++p) b.read[p] = c.slots[0].read[p];
  (last.result_unit == 0 ? b.fma : b.add) = bifrost::RegisterWrite{last.result, bifrost::Part::Full};
  uint64_t bits = 0;
  if (bifrost::encode_block(b, true, &bits) == bifrost::BlockError::None) return true;
  if (c.count >= bifrost::kMaxTuples) [[unlikely]] return internal("internal: no room for the first-tuple fix");
  Slot nop;
  nop.fma = nop_fma_;
  nop.add = nop_add_;
  if (c.message) {
    for (uint32_t i = c.count; i > 0; --i) c.slots[i] = c.slots[i - 1];
    c.slots[0] = nop;
  } else {
    c.slots[c.count] = nop;
  }
  ++c.count;
  return true;
}

bool Compiler::schedule(ArrayView<const uint8_t> live, const List<Interval>& iv) {
  const uint64_t n = insts_.count();
  List<uint8_t> block_start(allocator_);
  List<uint32_t> clause_of(allocator_);
  if (!block_start.reserve(n + 1) || !clause_of.reserve(n + 1)) [[unlikely]] return oom();
  for (uint64_t k = 0; k <= n; ++k)
    if (!block_start.push_back(0) || !clause_of.push_back(0)) [[unlikely]] return oom();
  for (const uint32_t l : labels_)
    if (l <= n) block_start[l] = 1;

  if (!new_clause()) [[unlikely]] return false;
  bool pending_start = false;
  for (uint64_t k = 0; k < n; ++k) {
    pending_start = pending_start || block_start[k];
    if (!live[k]) continue;
    if (pending_start && clauses_[clauses_.count() - 1].count != 0) {
      clauses_[clauses_.count() - 1].block_end = true;
      if (!finish_clause(clauses_[clauses_.count() - 1]) || !new_clause()) [[unlikely]] return false;
    }
    pending_start = false;
    bool placed = false;
    if (!place_inst(static_cast<uint32_t>(k), iv, &placed)) [[unlikely]] return false;
    if (!placed) {
      if (clauses_[clauses_.count() - 1].count == 0) [[unlikely]] return internal("internal: an operation does not fit an empty clause");
      if (!finish_clause(clauses_[clauses_.count() - 1]) || !new_clause() || !place_inst(static_cast<uint32_t>(k), iv, &placed)) [[unlikely]]
        return false;
      if (!placed) [[unlikely]] return internal("internal: an operation does not fit an empty clause");
    }
    clause_of[k] = static_cast<uint32_t>(clauses_.count() - 1);
    const MInst& m = insts_[k];
    if (m.message || m.op == Op::Branch) {
      SClause& c = clauses_[clauses_.count() - 1];
      c.block_end = c.block_end || m.op == Op::Branch;
      if (!finish_clause(c) || !new_clause()) [[unlikely]] return false;
    }
  }
  // The clause after the last live instruction: empty unless a branch goes there (then it is a NOP clause that ends the program).
  bool target_end = pending_start;
  for (uint64_t k = 0; k < n; ++k) {
    if (!live[k] || insts_[k].op != Op::Branch) continue;
    const uint32_t l = insts_[k].label;
    if (l >= labels_.count() || labels_[l] > n) [[unlikely]] return internal("internal: a branch without a target");
    uint64_t j = labels_[l];
    while (j < n && !live[j]) ++j;
    target_end = target_end || j == n;
  }
  SClause& tail = clauses_[clauses_.count() - 1];
  if (tail.count == 0 && !target_end) {
    (void)clauses_.remove_at(clauses_.count() - 1);
  } else {
    if (tail.count == 0) {
      Slot nop;
      nop.fma = nop_fma_;
      nop.add = nop_add_;
      tail.slots[tail.count++] = nop;
    }
    if (!finish_clause(tail)) [[unlikely]] return false;
  }
  if (clauses_.count() == 0) [[unlikely]] return internal("internal: a program without clauses");
  const uint32_t end_clause = static_cast<uint32_t>(clauses_.count() - 1);
  // Branch targets: the clause of the first live instruction at or after the label.
  clause_of[n] = end_clause;
  for (uint64_t k = n; k > 0; --k)
    if (!live[k - 1]) clause_of[k - 1] = clause_of[k];
  for (SClause& c : clauses_) {
    if (c.branch_label == kNoLabel) continue;
    c.target = clause_of[labels_[c.branch_label]];
  }
  return true;
}

bool Compiler::build_clause(const SClause& c, bifrost::Clause* out, const uint32_t* offsets, uint32_t index) {
  bifrost::Clause cl;
  cl.tuple_count = c.count;
  for (uint32_t i = 0; i < c.count; ++i) {
    const Slot& s = c.slots[i];
    const Slot& prev = c.slots[i == 0 ? c.count - 1 : i - 1];
    bifrost::RegisterBlock b;
    for (uint32_t p = 0; p < 3; ++p) b.read[p] = s.read[p];
    b.fau_idx = s.fau_idx;
    if (prev.result != bifrost::kNoRegister) (prev.result_unit == 0 ? b.fma : b.add) = bifrost::RegisterWrite{prev.result, bifrost::Part::Full};
    uint64_t bits = 0;
    if (bifrost::encode_block(b, i == 0, &bits) != bifrost::BlockError::None) [[unlikely]] return internal("internal: a register block does not encode");
    cl.tuples[i] = bifrost::Tuple{bits, s.fma, s.add};
  }
  bifrost::LogicalConstant constants[bifrost::kMaxConstants];
  for (uint32_t k = 0; k < c.pool.count; ++k) constants[k] = c.pool.c[k];
  if (c.branch_constant >= 0 && offsets) {
    const int64_t delta = int64_t{offsets[c.target]} - int64_t{offsets[index]};
    if (delta < 0 || delta >= (int64_t{1} << 27)) [[unlikely]] return fail(ShaderError::TooLarge, "a branch farther than the 28-bit offset reaches");
    constants[c.branch_constant].value = static_cast<uint64_t>(delta) << 32;
  }
  const bifrost::ClauseError e = bifrost::arrange_constants(cl, ArrayView<const bifrost::LogicalConstant>(constants, c.pool.count));
  if (e != bifrost::ClauseError::None) [[unlikely]] return internal("internal: the clause constants do not arrange");
  cl.header = bifrost::ClauseHeader{};
  *out = cl;
  return true;
}

bool Compiler::build_program(List<bifrost::Clause>& built) {
  const uint32_t n = static_cast<uint32_t>(clauses_.count());
  // Waits: a message clause makes the next clause wait for its slot (0); ATEST waits on slot 6 and BLEND on 6 and 7 from every predecessor.
  auto needs = [&](uint32_t i) -> uint8_t { return i < n ? (clauses_[i].blend ? 0xC0 : clauses_[i].atest ? 0x40 : 0) : 0; };
  List<uint32_t> offsets(allocator_);
  if (!offsets.reserve(n + 1) || !built.reserve(n)) [[unlikely]] return oom();
  for (uint32_t i = 0; i <= n; ++i)
    if (!offsets.push_back(0)) [[unlikely]] return oom();
  for (uint32_t pass = 0; pass < 2; ++pass) {
    built.clear();
    uint32_t at = 0;
    for (uint32_t i = 0; i < n; ++i) {
      const SClause& c = clauses_[i];
      bifrost::Clause cl;
      if (!build_clause(c, &cl, pass == 0 ? nullptr : offsets.view().data(), i)) [[unlikely]] return false;
      bifrost::ClauseHeader& h = cl.header;
      uint8_t wait = needs(i + 1);
      if (c.branch_label != kNoLabel) wait |= needs(c.target);
      if (c.message && !c.discard) wait |= 1;
      h.dependency_wait = i + 1 < n ? wait : 0;
      h.dependency_slot = 0;
      h.message_type = c.message_type;
      h.staging_register = c.message && !c.discard ? c.staging : 0;
      h.next_message_type = i + 1 < n ? clauses_[i + 1].message_type : 0;
      h.flow_control = i + 1 == n ? bifrost::flow::kEnd : c.block_end ? bifrost::flow::kReconverge : bifrost::flow::kContinue;
      bifrost::Quadword q[bifrost::kMaxQuadwords];
      uint32_t quadwords = 0;
      if (bifrost::pack_clause(cl, q, &quadwords) != bifrost::ClauseError::None) [[unlikely]] return internal("internal: a clause does not pack");
      if (pass == 1 && offsets[i] != at) [[unlikely]] return internal("internal: a clause changed size with its branch offset");
      offsets[i] = at;
      at += quadwords * 16;
      if (!built.push_back(cl)) [[unlikely]] return oom();
    }
    offsets[n] = at;
  }
  return true;
}

bool Compiler::metadata(uint64_t used, uint64_t preloads, uint32_t tuples, uint8_t first_waits) {
  gpu::ShaderMetadata& md = out_.metadata;
  const abi::Stage stage = s_.fragment ? abi::Stage::Fragment : abi::Stage::Vertex;
  md.stage = s_.fragment ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  md.code_alignment = 128;
  md.code_bytes = static_cast<uint32_t>(out_.code.size());
  md.input_count = s_.inputs;
  for (uint32_t k = 0; k < s_.inputs; ++k) {
    gpu::ShaderLink& link = md.inputs[k];
    link.semantic = s_.input_semantic[k];
    link.semantic_index = s_.input_semantic_index[k];
    link.flat = s_.input_flat[k];
    if (s_.fragment) {
      const Optional<uint32_t> record = bifrost_varying_record(link.semantic, link.semantic_index);
      if (record.has_value()) link.location = static_cast<uint16_t>(record.value());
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
    } else if (link.semantic == TgsiSemantic::PointSize) {
      link.location = bifrost_link::kPointSizeRecord;
    } else if (link.semantic == TgsiSemantic::Position) {
      link.location = bifrost_link::kPositionRecord;
    } else {
      const Optional<uint32_t> record = bifrost_varying_record(link.semantic, link.semantic_index);
      if (record.has_value()) link.location = static_cast<uint16_t>(record.value());
    }
  }
  md.attributes_used = attributes_used_;
  md.samplers_used = samplers_used_;
  md.color_outputs = color_outputs_;
  md.constant_rows = constant_rows_;
  md.uniform_count = constant_rows_ * 4;
  md.discards = (flags_ & bifrost_target::kFlagDiscards) != 0;
  md.writes_depth = (flags_ & bifrost_target::kFlagWritesDepth) != 0;
  md.scalar_registers = 0;
  md.vector_registers = used ? 64u - static_cast<uint32_t>(__builtin_clzll(used)) : 0;

  const Optional<uint32_t> preload = abi::bifrost_preload_bits(stage, preloads);
  const Optional<uint32_t> slots = abi::fau_uniform_slots(constant_rows_ * 4);
  if (!preload.has_value() || !slots.has_value()) [[unlikely]] return internal("internal: a preload or uniform count out of range");
  uint32_t flags = flags_;
  if (abi::has_register_allocation(arch_) && abi::fits_32_registers(used)) flags |= bifrost_target::kFlag32Registers;
  uint32_t wait_bits = 0;
  if ((arch_ >> 4) == 7) {
    const Optional<uint32_t> w = bifrost::renderer_state_wait_bits(arch_, first_waits);
    if (!w.has_value()) [[unlikely]] return internal("internal: the first-clause waits do not encode");
    wait_bits = w.value();
  }
  md.target[bifrost_target::kGpuId] = raw_id_;
  md.target[bifrost_target::kArchitecture] = arch_;
  md.target[bifrost_target::kPreloadBits] = preload.value();
  md.target[bifrost_target::kFauSlots] = slots.value();
  md.target[bifrost_target::kRegistersUsed] = static_cast<uint32_t>(used);
  md.target[bifrost_target::kRegistersUsedHigh] = static_cast<uint32_t>(used >> 32);
  md.target[bifrost_target::kFlags] = flags;
  md.target[bifrost_target::kFirstClauseWaits] = first_waits;
  md.target[bifrost_target::kRendererStateWaitBits] = wait_bits;
  md.target[bifrost_target::kVaryingRecords] = varying_records_;
  md.target[bifrost_target::kAttributeCount] = attribute_count_;
  md.target[bifrost_target::kClauses] = static_cast<uint32_t>(clauses_.count());
  md.target[bifrost_target::kTuples] = tuples;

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

  // Dead code: an instruction stays when it has an effect or writes a register something that stays reads (the registers are not SSA, so every
  // write of a needed register stays). Repeated until nothing changes.
  const uint64_t n = insts_.count();
  List<uint8_t> live(allocator_), needed(allocator_);
  if (!live.reserve(n) || !needed.reserve(vregs_.count())) [[unlikely]] return oom(), error_;
  for (uint64_t k = 0; k < n; ++k)
    if (!live.push_back(0)) [[unlikely]] return oom(), error_;
  for (uint64_t k = 0; k < vregs_.count(); ++k)
    if (!needed.push_back(0)) [[unlikely]] return oom(), error_;
  for (bool changed = true; changed;) {
    changed = false;
    for (uint64_t k = n; k > 0; --k) {
      const MInst& m = insts_[k - 1];
      if (live[k - 1]) continue;
      const bool writes_needed = (m.dst.kind == Kind::Vreg && needed[m.dst.index]) || (m.sr.kind == Kind::Vreg && m.sr.index != m.dst.index && needed[m.sr.index]);
      if (!side_effect(m.op) && !writes_needed) continue;
      live[k - 1] = 1;
      changed = true;
      for (uint32_t s = 0; s < m.count; ++s)
        if (m.src[s].kind == Kind::Vreg) needed[m.src[s].index] = 1;
      if (m.sr.kind == Kind::Vreg) needed[m.sr.index] = 1;
      if (m.dst.kind == Kind::Vreg) needed[m.dst.index] = 1;
    }
  }

  List<Interval> iv(allocator_);
  if (!allocate(live.view(), iv)) [[unlikely]] return error_;
  uint64_t used = 0, preloads = 0;
  for (uint64_t k = 0; k < n; ++k) {
    if (!live[k]) continue;
    const MInst& m = insts_[k];
    for (uint32_t s = 0; s < m.count; ++s)
      if (m.src[s].kind == Kind::Fixed) preloads |= uint64_t{1} << m.src[s].index;
    if (m.op == Op::Blend) used |= uint64_t{1} << abi::kBlendReturn;
  }
  for (uint64_t k = 0; k < iv.count(); ++k)
    if (iv[k].start >= 0) used |= ((uint64_t{1} << vregs_[k].size) - 1) << iv[k].phys;
  used |= preloads;

  if (!schedule(live.view(), iv)) [[unlikely]] return error_;
  // v6 has no renderer-state bits for slot 6/7 waits before the first clause: a NOP clause in front waits instead (section 8.3).
  if ((arch_ >> 4) == 6 && (clauses_[0].atest || clauses_[0].blend)) {
    SClause nop;
    Slot s;
    s.fma = nop_fma_;
    s.add = nop_add_;
    nop.slots[nop.count++] = s;
    if (!clauses_.insert(0, nop)) [[unlikely]] return oom(), error_;
    for (SClause& c : clauses_)
      if (c.branch_label != kNoLabel) ++c.target;
  }
  List<bifrost::Clause> built(allocator_);
  if (!build_program(built)) [[unlikely]] return error_;
  uint32_t tuples = 0;
  for (const bifrost::Clause& c : built) tuples += c.tuple_count;
  const uint8_t first_waits = (arch_ >> 4) == 7 ? bifrost::first_clause_waits(codec_, arch_, built.view()) : 0;

  List<uint8_t> sr_counts(allocator_);
  if (!sr_counts.reserve(clauses_.count())) [[unlikely]] return oom(), error_;
  for (const SClause& c : clauses_)
    if (!sr_counts.push_back(c.sr_count)) [[unlikely]] return oom(), error_;
  bifrost::ValidateOptions vo;
  vo.quirks = gpu_.quirks;
  vo.first_clause_waits = first_waits;
  vo.sr_counts = sr_counts.view();
  const bifrost::ScheduleCheck check = bifrost::validate_program(codec_, arch_, built.view(), vo);
  if (check.error != bifrost::ScheduleError::None) [[unlikely]] {
    (void)internal(bifrost::schedule_error_name(check.error));
    return error_;
  }
  bifrost::ClauseError ce = bifrost::ClauseError::None;
  const bifrost::ProgramStatus laid = bifrost::layout_program(built.view(), bytes_, &ce);
  if (laid == bifrost::ProgramStatus::OutOfMemory) [[unlikely]] return oom(), error_;
  if (laid == bifrost::ProgramStatus::TooLarge) [[unlikely]] return fail(ShaderError::TooLarge, "the program does not fit"), error_;
  if (laid != bifrost::ProgramStatus::Ok) [[unlikely]] return internal("internal: the program does not lay out"), error_;
  if (!out_.code.append(ConstByteView(bytes_.view().data(), bytes_.count()))) [[unlikely]] return oom(), error_;
  if (options_.max_code_bytes != 0 && out_.code.size() > options_.max_code_bytes) [[unlikely]] {
    (void)fail(ShaderError::TooLarge, "more code than ShaderOptions::max_code_bytes");
    return error_;
  }
  if (!metadata(used, preloads, tuples, first_waits)) [[unlikely]] return error_;
  return ShaderError::None;
}

}  // namespace

uint32_t bifrost_texc_descriptor(uint32_t sampler, uint32_t dimension, uint32_t lod_mode, bool array) {
  return (sampler & 15) | (sampler & 0x7F) << 4 | 1u << 11 | bifrost_texc::kOpSample << 12 | (array ? 1u : 0u) << 17 | (dimension & 3) << 18 |
         (lod_mode & 7) << 20 | bifrost_texc::kFormatF32 << 24 | 0xFu << 28;
}

const char* MaliIsaBifrostBackend::name() const { return "Mali Bifrost (v6, v7)"; }

bool MaliIsaBifrostBackend::supports(gpu::ShaderBackendStage stage) const {
  const GpuId gpu = decode_gpu_id(gpu_id_);
  const bool bifrost = gpu.known_product && gpu.isa == Isa::Bifrost;
  return bifrost && (stage == gpu::ShaderBackendStage::Vertex || stage == gpu::ShaderBackendStage::Fragment);
}

gpu::ShaderError MaliIsaBifrostBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  out.code.clear();
  out.uniforms.clear();
  out.metadata = gpu::ShaderMetadata{};
  out.message = "";
  out.line = 0;
  const uint32_t raw = options.target_revision != 0 ? options.target_revision : gpu_id_;
  const GpuId gpu = decode_gpu_id(raw);
  if (!gpu.known_product || gpu.isa != Isa::Bifrost) [[unlikely]] {
    out.message = "not the GPU_ID of a Bifrost chip (Mali-G71, G72, G51, G31, G76, G52)";
    return ShaderError::BadArgument;
  }
  if (source.stage != gpu::ShaderBackendStage::Vertex && source.stage != gpu::ShaderBackendStage::Fragment) [[unlikely]] {
    out.message = "the Bifrost back end compiles vertex and fragment programs (TGSI has no compute programs)";
    return ShaderError::BadArgument;
  }
  if (!options.standalone) [[unlikely]] {
    // The last clause ends the program (flow 0) and a fragment program ends in its BLEND clauses, so neither can be a piece another program is
    // appended to.
    out.message = "a Bifrost program cannot be compiled without its end";
    return ShaderError::Unsupported;
  }
  gcn::TgsiShader storage(allocator_);
  ShaderError error = ShaderError::None;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]] return error;
  // A successful parse stores its null error pointer in `out.message`: keep the field the static text the interface promises.
  out.message = "";
  Compiler compiler(allocator_, raw, gpu, *program, options, out);
  const ShaderError result = compiler.run();
  if (result != ShaderError::None) [[unlikely]] {
    out.code.clear();
    out.uniforms.clear();
  }
  return result;
}

}  // namespace hardware::mali_isa

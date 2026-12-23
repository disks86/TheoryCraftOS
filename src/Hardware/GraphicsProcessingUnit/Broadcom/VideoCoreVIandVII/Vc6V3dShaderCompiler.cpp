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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dShaderCompiler.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vc6_v3d {

namespace {

using gcn::TgsiDst;
using gcn::TgsiFile;
using gcn::TgsiInst;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gcn::TgsiShader;
using gcn::TgsiSrc;
using gpu::ShaderError;
using gpu::ShaderUniform;
using qpu::AddOp;
using qpu::Cond;
using qpu::MulOp;
using qpu::PushFlag;
using qpu::Unpack;

constexpr uint32_t kFloatMinusOne = 0xBF800000u, kSignBit = 0x80000000u, kInvPi = 0x3EA2F983u;
// Small-immediate indices (Small immediates table).
constexpr uint8_t kImmZero = 0, kImmShift16 = 16 /* -16: the low five bits are 16 */, kImmAllOnes = 31, kImmHalf = 39,
                  kImmFloatOne = 40, kImmFloatTwo = 41;
constexpr uint32_t kMaxInstructions = 65536;
constexpr uint32_t kMaxIfDepth = 32;

// The bits of an immediate component. TgsiParse keeps immediates as `float` (the integers' bits for UINT32 / INT32); the AArch64 kernel is built
// without floating point, so the four 4-byte values are read as bytes within the object's own size. TgsiImmediate is a trivially copyable array
// of four 4-byte values without padding (the static_assert), and every target is little-endian.
uint32_t immediate_bits(const gcn::TgsiImmediate& imm, uint32_t component) {
  static_assert(sizeof(gcn::TgsiImmediate) == 16, "four 32-bit values");
  const ConstByteView bytes(reinterpret_cast<const uint8_t*>(&imm), sizeof(imm));
  const ConstByteView v = bytes.subview((component & 3) * 4, 4);
  return static_cast<uint32_t>(v[0]) | static_cast<uint32_t>(v[1]) << 8 | static_cast<uint32_t>(v[2]) << 16 | static_cast<uint32_t>(v[3]) << 24;
}

// ---- operands and the emitter

struct Opnd {
  enum class K : uint8_t { Reg, Imm, R4, R5 };
  K k = K::Reg;
  uint8_t i = 0;
};
Opnd reg(uint8_t r) { return Opnd{Opnd::K::Reg, r}; }
Opnd imm(uint8_t index) { return Opnd{Opnd::K::Imm, index}; }

struct Dst {
  bool magic = true;
  uint8_t addr = qpu::kWaddrNop;
};
Dst rf(uint8_t r) { return Dst{false, r}; }
Dst magic(uint8_t a) { return Dst{true, a}; }
constexpr Dst kNop{};

ShaderUniform literal(uint32_t bits) {
  ShaderUniform u;
  u.kind = ShaderUniform::Kind::Literal;
  u.bits = bits;
  return u;
}

// Emits one ALU operation or one signal per instruction and waits (with nops) until what it reads has arrived: ALU results one instruction later,
// signal loads two later (ldunif is one in the document; two is the safe side for the destination forms), SFU results two later (r4 on 4.2), the
// C coefficient of ldvary three later, and the next SFU no earlier than two after the last.
class Emitter {
 public:
  Emitter(qpu::Version version, List<uint64_t>& code, List<ShaderUniform>& uniforms) : v_(version), code_(code), uniforms_(uniforms) {}

  bool ok() const { return error_ == ShaderError::None; }
  ShaderError error() const { return error_; }
  const char* message() const { return message_; }
  uint32_t now() const { return static_cast<uint32_t>(code_.count()); }

  void fail(ShaderError e, const char* why) {
    if (error_ == ShaderError::None) {
      error_ = e;
      message_ = why;
    }
  }

  void add(AddOp op, Dst d, Opnd a = {}, Opnd b = {}, Cond c = Cond::None, PushFlag pf = PushFlag::None) {
    qpu::Instruction ins;
    ins.add.op = op;
    ins.add.waddr = d.addr;
    ins.add.magic = d.magic;
    ins.ac = c;
    ins.apf = pf;
    const uint8_t n = qpu::kAddOpInfo[static_cast<uint8_t>(op)].operands;
    if (!place(ins, false, a, b, n)) [[unlikely]] return fail(ShaderError::Unsupported, "internal: operands do not fit one instruction");
    const bool sfu = op == AddOp::Recip || op == AddOp::Rsqrt || op == AddOp::Exp || op == AddOp::Log || op == AddOp::Sin;
    // a VPM read is a load: treated like the signal loads (two instructions)
    const bool load = op == AddOp::LdvpmvIn || op == AddOp::LdvpmdIn || op == AddOp::LdvpmgIn;
    issue(ins, a, b, n, d, sfu, load);
  }

  void mul(MulOp op, Dst d, Opnd a = {}, Opnd b = {}, Cond c = Cond::None, PushFlag pf = PushFlag::None, Unpack au = Unpack::None) {
    qpu::Instruction ins;
    ins.mul.op = op;
    ins.mul.waddr = d.addr;
    ins.mul.magic = d.magic;
    ins.mul.a_unpack = au;
    ins.mc = c;
    ins.mpf = pf;
    const uint8_t n = qpu::kMulOpInfo[static_cast<uint8_t>(op)].operands;
    if (!place(ins, true, a, b, n)) [[unlikely]] return fail(ShaderError::Unsupported, "internal: operands do not fit one instruction");
    const bool sfu = v_ == qpu::Version::V42 && d.magic && qpu::magic_is_sfu(d.addr);
    issue(ins, a, b, n, d, sfu, false);
  }

  // A signal on an otherwise empty instruction. Destination signals land two instructions later.
  void signal(uint32_t sig, uint8_t dest_reg = 0) {
    qpu::Instruction ins;
    ins.sig = sig;
    Dst d = kNop;
    if (qpu::sig_writes_address(sig)) {
      ins.sig_addr = dest_reg;
      d = rf(dest_reg);
    }
    issue(ins, {}, {}, 0, d, false, true);
  }

  void ldunif(uint8_t r, const ShaderUniform& u) {
    if (!take_uniform(u)) return;
    signal(qpu::kSigLdunifrf, r);
  }
  void wrtmuc(const ShaderUniform& u) {
    if (!take_uniform(u)) return;
    signal(qpu::kSigWrtmuc);
  }
  // A move to a magic address that consumes a uniform (tlbu).
  void mov_consuming(uint8_t waddr, Opnd value, const ShaderUniform& u) {
    if (!take_uniform(u)) return;
    mul(MulOp::Mov, magic(waddr), value);
  }

  // ldvary into `r`; its C coefficient is readable through c_coefficient() three instructions later.
  void ldvary(uint8_t r) {
    signal(qpu::kSigLdvary, r);
    if (v_ == qpu::Version::V42) r5_ready_ = now() + 2;
    else ready_[0] = now() + 2;
  }
  Opnd c_coefficient() const { return v_ == qpu::Version::V42 ? Opnd{Opnd::K::R5, 5} : reg(0); }

  // An SFU operation whose result ends in register `r`.
  void sfu(uint8_t which, uint8_t r, Opnd src) {
    if (v_ == qpu::Version::V42) {
      mul(MulOp::Mov, magic(which), src);
      mul(MulOp::Mov, rf(r), Opnd{Opnd::K::R4, 4});
      return;
    }
    AddOp op = AddOp::Recip;
    switch (which) {
      case qpu::kWaddrRsqrt: op = AddOp::Rsqrt; break;
      case qpu::kWaddrExp: op = AddOp::Exp; break;
      case qpu::kWaddrLog: op = AddOp::Log; break;
      case qpu::kWaddrSin: op = AddOp::Sin; break;
      default: break;
    }
    add(op, rf(r), src);
  }

  // Waits for everything in flight, then the thread end: thrsw and its two delay slots (nops, which write no register).
  void thread_end() {
    uint32_t until = now();
    for (const uint32_t r : ready_) until = r > until ? r : until;
    until = r4_ready_ > until ? r4_ready_ : until;
    until = r5_ready_ > until ? r5_ready_ : until;
    while (now() < until && ok()) nop();
    signal(qpu::kSigThrsw);
    nop();
    nop();
  }

  void nop() {
    qpu::Instruction ins;
    push(ins);
  }

  uint32_t uniforms_taken() const { return static_cast<uint32_t>(uniforms_.count()); }

 private:
  bool take_uniform(const ShaderUniform& u) {
    if (uniforms_.count() >= gpu::ShaderMetadata::kMaxUniforms) [[unlikely]] {
      fail(ShaderError::TooLarge, "more uniforms than the stream allows");
      return false;
    }
    if (!uniforms_.push_back(u)) [[unlikely]] {
      fail(ShaderError::OutOfMemory, "out of memory");
      return false;
    }
    return true;
  }

  // Puts the operands of one ALU in the instruction's read fields.
  bool place(qpu::Instruction& ins, bool mul_side, Opnd a, Opnd b, uint8_t count) {
    const Opnd ops[2] = {a, b};
    bool a_used_ = false, b_used_ = false, b_imm_ = false;
    if (v_ == qpu::Version::V42) {
      qpu::Mux mux[2] = {qpu::Mux::R0, qpu::Mux::R0};
      for (uint32_t j = 0; j < count; ++j) {
        const Opnd o = ops[j];
        switch (o.k) {
          case Opnd::K::R4: mux[j] = qpu::Mux::R4; break;
          case Opnd::K::R5: mux[j] = qpu::Mux::R5; break;
          case Opnd::K::Reg:
            if (!a_used_ || ins.raddr[0] == o.i) {
              ins.raddr[0] = o.i;
              a_used_ = true;
              mux[j] = qpu::Mux::A;
            } else if (!b_used_ || (!b_imm_ && ins.raddr[1] == o.i)) {
              ins.raddr[1] = o.i;
              b_used_ = true;
              mux[j] = qpu::Mux::B;
            } else {
              return false;
            }
            break;
          case Opnd::K::Imm:
            if (!b_used_ || (b_imm_ && ins.raddr[1] == o.i)) {
              ins.raddr[1] = o.i;
              b_used_ = b_imm_ = true;
              ins.sig |= qpu::kSigSmallImmB;
              mux[j] = qpu::Mux::B;
            } else {
              return false;
            }
            break;
        }
      }
      if (mul_side) {
        ins.mul.a = mux[0];
        ins.mul.b = mux[1];
      } else {
        ins.add.a = mux[0];
        ins.add.b = mux[1];
      }
      return true;
    }
    const uint32_t base = mul_side ? 2 : 0;
    const uint32_t imm_sig[4] = {qpu::kSigSmallImmA, qpu::kSigSmallImmB, qpu::kSigSmallImmC, qpu::kSigSmallImmD};
    for (uint32_t j = 0; j < count; ++j) {
      const Opnd o = ops[j];
      if (o.k == Opnd::K::R4) return false;
      ins.raddr[base + j] = o.k == Opnd::K::R5 ? 0 : o.i;
      if (o.k == Opnd::K::Imm) {
        if (ins.sig & (qpu::kSigSmallImmA | qpu::kSigSmallImmB | qpu::kSigSmallImmC | qpu::kSigSmallImmD)) return false;
        ins.sig |= imm_sig[base + j];
      }
    }
    return true;
  }

  uint32_t ready_of(Opnd o) const {
    switch (o.k) {
      case Opnd::K::Reg: return ready_[o.i & 63];
      case Opnd::K::R4: return r4_ready_;
      case Opnd::K::R5: return v_ == qpu::Version::V42 ? r5_ready_ : ready_[0];
      default: return 0;
    }
  }

  void issue(qpu::Instruction& ins, Opnd a, Opnd b, uint8_t count, Dst d, bool sfu, bool signal_load) {
    if (!ok()) return;
    uint32_t earliest = now();
    const Opnd ops[2] = {a, b};
    for (uint32_t j = 0; j < count; ++j) {
      const uint32_t r = ready_of(ops[j]);
      earliest = r > earliest ? r : earliest;
    }
    if (!d.magic) earliest = ready_[d.addr & 63] > earliest ? ready_[d.addr & 63] : earliest;   // the previous write has landed
    if (sfu && last_sfu_ >= 0) {
      const uint32_t next = static_cast<uint32_t>(last_sfu_) + 2;
      earliest = next > earliest ? next : earliest;
    }
    while (now() < earliest && ok()) nop();
    if (!ok()) return;
    const uint32_t at = now();
    push(ins);
    if (!d.magic) ready_[d.addr & 63] = at + (signal_load || (sfu && v_ == qpu::Version::V71) ? 2 : 1);
    if (sfu) {
      last_sfu_ = at;
      if (v_ == qpu::Version::V42) r4_ready_ = at + 2;
    }
  }

  void push(const qpu::Instruction& ins) {
    if (!ok()) return;
    if (code_.count() >= kMaxInstructions) [[unlikely]] return fail(ShaderError::TooLarge, "too many instructions");
    uint64_t word = 0;
    if (qpu::encode(v_, ins, &word) != qpu::EncodeError::None) [[unlikely]] return fail(ShaderError::Unsupported, "internal: an instruction did not encode");
    if (!code_.push_back(word)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
  }

  qpu::Version v_;
  List<uint64_t>& code_;
  List<ShaderUniform>& uniforms_;
  ShaderError error_ = ShaderError::None;
  const char* message_ = "";
  uint32_t ready_[64] = {};
  uint32_t r4_ready_ = 0, r5_ready_ = 0;
  int64_t last_sfu_ = -1;
};

// ---- the compiler

constexpr uint32_t kVarTemp = 0, kVarOut = TgsiShader::kMaxTemps * 4, kVarIn = kVarOut + TgsiShader::kMaxOutputs * 4,
                   kVarMask = kVarIn + TgsiShader::kMaxInputs * 4, kVarCount = kVarMask + 64;
constexpr uint8_t kNoReg = 0xFF;

struct Var {
  int32_t start = INT32_MAX;
  int32_t end = -1;
  uint8_t reg = kNoReg;
};

bool semantic_less(const Vc6V3dVarying& a, const Vc6V3dVarying& b) {
  if (a.semantic != b.semantic) return static_cast<uint8_t>(a.semantic) < static_cast<uint8_t>(b.semantic);
  return a.index < b.index;
}

bool is_varying(TgsiSemantic s) {
  return s != TgsiSemantic::Position && s != TgsiSemantic::PointSize && s != TgsiSemantic::Face && s != TgsiSemantic::Instance &&
         s != TgsiSemantic::VertexId;
}

bool integer_op(TgsiOp op) {
  switch (op) {
    case TgsiOp::Uadd: case TgsiOp::Umul: case TgsiOp::UmulHi: case TgsiOp::Umad: case TgsiOp::Ineg: case TgsiOp::Imax: case TgsiOp::Imin:
    case TgsiOp::Umax: case TgsiOp::Umin: case TgsiOp::And: case TgsiOp::Or: case TgsiOp::Xor: case TgsiOp::Not: case TgsiOp::Shl:
    case TgsiOp::Ushr: case TgsiOp::Ishr: case TgsiOp::I2f: case TgsiOp::U2f: case TgsiOp::Useq: case TgsiOp::Usne: case TgsiOp::Uslt:
    case TgsiOp::Usge: case TgsiOp::Islt: case TgsiOp::Isge: case TgsiOp::Ucmp: case TgsiOp::Uif:
      return true;
    default:
      return false;
  }
}

// Ops whose result is a float (saturation applies).
bool float_result(TgsiOp op) {
  switch (op) {
    case TgsiOp::Fseq: case TgsiOp::Fsne: case TgsiOp::Fslt: case TgsiOp::Fsge: case TgsiOp::F2i: case TgsiOp::F2u: case TgsiOp::Ucmp:
      return false;
    default:
      return !integer_op(op) || op == TgsiOp::I2f || op == TgsiOp::U2f;
  }
}

class Compiler {
 public:
  enum class Mode : uint8_t { Vertex, Coordinate, Fragment };

  Compiler(allocators::IAllocator& allocator, qpu::Version version, const TgsiShader& program, const Vc6V3dShaderKey& key, Mode mode,
           List<uint64_t>& code, List<ShaderUniform>& uniforms, gpu::ShaderMetadata& md)
      : v_(version), p_(program), key_(key), mode_(mode), md_(md), em_(version, code, uniforms), vars_(allocator) {}

  ShaderError run(const char** message, uint32_t* line);

 private:
  // variables
  uint32_t var_of(TgsiFile file, uint32_t index, uint32_t comp) const {
    switch (file) {
      case TgsiFile::Temp: return index < TgsiShader::kMaxTemps ? kVarTemp + index * 4 + (comp & 3) : kVarCount;
      case TgsiFile::Out: return index < TgsiShader::kMaxOutputs ? kVarOut + index * 4 + (comp & 3) : kVarCount;
      case TgsiFile::In: return index < TgsiShader::kMaxInputs ? kVarIn + index * 4 + (comp & 3) : kVarCount;
      default: return kVarCount;
    }
  }
  // The register of a variable (kNoReg when it has none, or the index is out of range).
  uint8_t reg_of(uint32_t var) const { return var < kVarCount ? vars_[var].reg : kNoReg; }
  bool var_file(TgsiFile f) const { return f == TgsiFile::Temp || f == TgsiFile::Out || (f == TgsiFile::In && mode_ == Mode::Fragment); }
  void touch(uint32_t var, int32_t at) {
    if (var >= kVarCount) return;
    Var& x = vars_[var];
    x.start = at < x.start ? at : x.start;
    x.end = at > x.end ? at : x.end;
  }

  bool fail(ShaderError e, const char* why) {
    em_.fail(e, why);
    return false;
  }

  bool layout();
  bool intervals();
  bool allocate();
  void begin(int32_t at);
  bool scratch(uint8_t* r);
  Opnd scratch_or_fail();

  // operands
  Opnd load_literal(uint32_t bits);
  Opnd constant(uint32_t bits);
  Opnd source(const TgsiInst& inst, uint32_t slot, uint32_t channel);
  Opnd raw_source(const TgsiSrc& s, uint32_t comp);
  Opnd vpm_row(uint32_t row);

  // ALU helpers: the result in a fresh scratch register.
  Opnd op2(AddOp op, Opnd a, Opnd b);
  Opnd op1(AddOp op, Opnd a);
  Opnd op0(AddOp op);
  Opnd mop2(MulOp op, Opnd a, Opnd b);
  Opnd fmul(Opnd a, Opnd b) { return mop2(MulOp::Fmul, a, b); }
  Opnd fmov_abs(Opnd a);
  Opnd mov(Opnd a);
  Opnd sfu(uint8_t which, Opnd a);
  Opnd umul32(Opnd a, Opnd b);
  void fit(Opnd* a, Opnd* b);
  // a value chosen by the A flag: cond ? t : f
  Opnd select(Cond cond, Opnd t, Opnd f);
  bool compare(TgsiOp op, Opnd a, Opnd b, Cond* cond);

  bool instruction(const TgsiInst& inst, int32_t at);
  bool write(const TgsiDst& d, const Opnd res[4], bool saturate_ok);
  bool tex(const TgsiInst& inst, Opnd res[4]);
  bool kill(const TgsiInst& inst);
  bool control(const TgsiInst& inst, int32_t at);
  Opnd sincos(Opnd a, bool cos);

  bool prologue();
  bool vertex_epilogue();
  bool fragment_epilogue();
  void push_mask_flags();

  qpu::Version v_;
  const TgsiShader& p_;
  const Vc6V3dShaderKey& key_;
  Mode mode_;
  gpu::ShaderMetadata& md_;
  Emitter em_;
  List<Var> vars_;
  uint64_t allocatable_ = 0;
  uint64_t scratch_free_ = 0;

  // varying layout
  uint32_t slot_count_ = 0;
  Vc6V3dVarying slots_[kMaxVaryingSlots];
  // vertex inputs
  uint32_t vpm_iid_ = 0xFFFFFFFFu, vpm_vid_ = 0xFFFFFFFFu, vpm_attr_base_ = 0;
  uint8_t attr_rank_[TgsiShader::kMaxInputs] = {};
  // predication
  uint32_t mask_var_[kMaxIfDepth] = {};
  uint32_t depth_ = 0;
  uint32_t if_count_ = 0;
  bool discards_ = false;
  uint8_t payload_w_ = 0;
};

bool Compiler::layout() {
  // The varying slots both stages agree on.
  if (key_.varying_count) {
    if (key_.varying_count > kMaxVaryingSlots) [[unlikely]] return fail(ShaderError::TooLarge, "more varyings than the 64 words");
    slot_count_ = key_.varying_count;
    for (uint32_t i = 0; i < slot_count_; ++i) slots_[i] = key_.varyings[i];
    return true;
  }
  const bool fragment = mode_ == Mode::Fragment;
  const uint32_t count = fragment ? p_.inputs : p_.outputs;
  for (uint32_t i = 0; i < count; ++i) {
    const TgsiSemantic s = fragment ? p_.input_semantic[i] : p_.output_semantic[i];
    if (!is_varying(s)) continue;
    Vc6V3dVarying v;
    v.semantic = s == TgsiSemantic::None ? TgsiSemantic::Generic : s;
    v.index = fragment ? p_.input_semantic_index[i] : p_.output_semantic_index[i];
    if (s == TgsiSemantic::None) v.index = static_cast<uint8_t>(i);
    if (slot_count_ >= kMaxVaryingSlots) [[unlikely]] return fail(ShaderError::TooLarge, "more varyings than the 64 words");
    // insertion in sorted order
    uint32_t at = slot_count_;
    while (at > 0 && semantic_less(v, slots_[at - 1])) {
      slots_[at] = slots_[at - 1];
      --at;
    }
    slots_[at] = v;
    ++slot_count_;
  }
  return true;
}

bool Compiler::intervals() {
  if (!vars_.resize(kVarCount)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
  const int32_t n = static_cast<int32_t>(p_.instructions.count());
  uint32_t open[kMaxIfDepth];
  bool had_else[kMaxIfDepth] = {};
  uint32_t depth = 0, ifs = 0;
  for (int32_t k = 0; k < n; ++k) {
    const TgsiInst& inst = p_.instructions[static_cast<uint64_t>(k)];
    const int32_t at = k + 1;
    for (uint32_t j = 0; j < inst.src_count && j < 3; ++j) {
      const TgsiSrc& s = inst.src[j];
      if (!var_file(s.file)) continue;
      for (uint32_t c = 0; c < 4; ++c) touch(var_of(s.file, s.index, s.swizzle[c]), at);
    }
    if (var_file(inst.dst.file) && inst.dst.file != TgsiFile::In)
      for (uint32_t c = 0; c < 4; ++c)
        if (inst.dst.mask >> c & 1) touch(var_of(inst.dst.file, inst.dst.index, c), at);
    if (inst.op == TgsiOp::If || inst.op == TgsiOp::Uif) {
      if (depth >= kMaxIfDepth || ifs >= 64) [[unlikely]] return fail(ShaderError::TooLarge, "IF nested or repeated too often");
      had_else[depth] = false;
      open[depth++] = kVarMask + ifs;
      touch(kVarMask + ifs, at);
      ++ifs;
    } else if (inst.op == TgsiOp::Else) {
      if (depth == 0 || had_else[depth - 1]) [[unlikely]] return fail(ShaderError::Parse, "ELSE without IF");
      had_else[depth - 1] = true;
      touch(open[depth - 1], at);
    } else if (inst.op == TgsiOp::EndIf) {
      if (depth == 0) [[unlikely]] return fail(ShaderError::Parse, "ENDIF without IF");
      touch(open[--depth], at);
    }
  }
  if (depth != 0) [[unlikely]] return fail(ShaderError::Parse, "IF without ENDIF");
  // Fragment inputs are defined by the prologue; outputs are read by the epilogue.
  for (uint32_t v = kVarIn; v < kVarMask; ++v)
    if (vars_[v].end >= 0) touch(v, 0);
  for (uint32_t o = 0; o < p_.outputs; ++o)
    for (uint32_t c = 0; c < 4; ++c) {
      const uint32_t v = var_of(TgsiFile::Out, o, c);
      if (vars_[v].end >= 0) touch(v, n + 1);
    }
  return true;
}

bool Compiler::allocate() {
  // Registers the program may use: not the fragment payload (4.2: rf0-2; 7.1: rf1-3) and, on 7.1, not rf0 (ldvary's C coefficient).
  allocatable_ = ~0ull;
  if (mode_ == Mode::Fragment) allocatable_ &= v_ == qpu::Version::V42 ? ~0x7ull : ~0xEull;
  if (v_ == qpu::Version::V71) allocatable_ &= ~1ull;
  // Greedy colouring in order of start (optimal for intervals): each variable takes the lowest register whose last holder ended before it starts.
  int32_t busy_until[64];
  for (int32_t& b : busy_until) b = -1;
  for (;;) {
    // the next unallocated variable by start
    uint32_t pick = kVarCount;
    for (uint32_t v = 0; v < kVarCount; ++v) {
      const Var& x = vars_[v];
      if (x.end < 0 || x.reg != kNoReg) continue;
      if (pick == kVarCount || x.start < vars_[pick].start) pick = v;
    }
    if (pick == kVarCount) return true;
    Var& x = vars_[pick];
    bool placed = false;
    for (uint32_t r = 0; r < 64; ++r) {
      if (!(allocatable_ >> r & 1) || busy_until[r] >= x.start) continue;
      x.reg = static_cast<uint8_t>(r);
      busy_until[r] = x.end;
      placed = true;
      break;
    }
    if (!placed) [[unlikely]] return fail(ShaderError::TooLarge, "more live values than the 64 registers hold");
  }
}

void Compiler::begin(int32_t at) {
  uint64_t busy = 0;
  for (const Var& x : vars_)
    if (x.reg != kNoReg && x.start <= at && at <= x.end) busy |= 1ull << x.reg;
  scratch_free_ = allocatable_ & ~busy;
}

bool Compiler::scratch(uint8_t* r) {
  if (scratch_free_ == 0) [[unlikely]] return fail(ShaderError::TooLarge, "no register left for a temporary value");
  const uint32_t i = static_cast<uint32_t>(__builtin_ctzll(scratch_free_));
  scratch_free_ &= scratch_free_ - 1;
  *r = static_cast<uint8_t>(i);
  return true;
}

Opnd Compiler::scratch_or_fail() {
  uint8_t r = 0;
  (void)scratch(&r);
  return reg(r);
}

Opnd Compiler::load_literal(uint32_t bits) {
  const Opnd r = scratch_or_fail();
  em_.ldunif(r.i, literal(bits));
  return r;
}

Opnd Compiler::constant(uint32_t bits) {
  uint8_t index = 0;
  if (qpu::small_immediate_index(bits, &index)) return imm(index);
  return load_literal(bits);
}

Opnd Compiler::vpm_row(uint32_t row) { return row < 16 ? imm(static_cast<uint8_t>(row)) : load_literal(row); }

void Compiler::fit(Opnd* a, Opnd* b) {
  // Two different small immediates (any two on 7.1) cannot share an instruction: move one into a register first.
  if (a->k == Opnd::K::Imm && b->k == Opnd::K::Imm && (v_ == qpu::Version::V71 || a->i != b->i)) *a = mov(*a);
}

Opnd Compiler::op2(AddOp op, Opnd a, Opnd b) {
  fit(&a, &b);
  const Opnd r = scratch_or_fail();
  em_.add(op, rf(r.i), a, b);
  return r;
}
Opnd Compiler::op1(AddOp op, Opnd a) {
  const Opnd r = scratch_or_fail();
  em_.add(op, rf(r.i), a);
  return r;
}
Opnd Compiler::op0(AddOp op) {
  const Opnd r = scratch_or_fail();
  em_.add(op, rf(r.i));
  return r;
}
Opnd Compiler::mop2(MulOp op, Opnd a, Opnd b) {
  fit(&a, &b);
  const Opnd r = scratch_or_fail();
  em_.mul(op, rf(r.i), a, b);
  return r;
}
Opnd Compiler::mov(Opnd a) {
  const Opnd r = scratch_or_fail();
  em_.mul(MulOp::Mov, rf(r.i), a);
  return r;
}
Opnd Compiler::fmov_abs(Opnd a) {
  const Opnd r = scratch_or_fail();
  em_.mul(MulOp::Fmov, rf(r.i), a, {}, Cond::None, PushFlag::None, Unpack::Abs);
  return r;
}
Opnd Compiler::sfu(uint8_t which, Opnd a) {
  const Opnd r = scratch_or_fail();
  em_.sfu(which, r.i, a);
  return r;
}

// The low 32 bits of a * b: multop then umul24 (the pair Mesa uses; restriction 9 keeps them in one thread section, which holds without thrsw).
Opnd Compiler::umul32(Opnd a, Opnd b) {
  fit(&a, &b);
  em_.mul(MulOp::Multop, kNop, a, b);
  const Opnd r = scratch_or_fail();
  em_.mul(MulOp::Umul24, rf(r.i), a, b);
  return r;
}

Opnd Compiler::select(Cond cond, Opnd t, Opnd f) {
  const Opnd r = scratch_or_fail();
  em_.mul(MulOp::Mov, rf(r.i), f);
  em_.mul(MulOp::Mov, rf(r.i), t, {}, cond);
  return r;
}

// Pushes the A flag for a comparison and gives the condition under which it holds.
bool Compiler::compare(TgsiOp op, Opnd a, Opnd b, Cond* cond) {
  fit(&a, &b);
  switch (op) {
    case TgsiOp::Seq: case TgsiOp::Fseq: em_.add(AddOp::Fcmp, kNop, a, b, Cond::None, PushFlag::Z); *cond = Cond::Ifa; return true;
    case TgsiOp::Sne: case TgsiOp::Fsne: em_.add(AddOp::Fcmp, kNop, a, b, Cond::None, PushFlag::Z); *cond = Cond::Ifna; return true;
    case TgsiOp::Slt: case TgsiOp::Fslt: em_.add(AddOp::Fcmp, kNop, a, b, Cond::None, PushFlag::N); *cond = Cond::Ifa; return true;
    case TgsiOp::Sge: case TgsiOp::Fsge: em_.add(AddOp::Fcmp, kNop, b, a, Cond::None, PushFlag::C); *cond = Cond::Ifa; return true;
    case TgsiOp::Sgt: em_.add(AddOp::Fcmp, kNop, b, a, Cond::None, PushFlag::N); *cond = Cond::Ifa; return true;
    case TgsiOp::Sle: em_.add(AddOp::Fcmp, kNop, a, b, Cond::None, PushFlag::C); *cond = Cond::Ifa; return true;
    case TgsiOp::Useq: em_.add(AddOp::Xor, kNop, a, b, Cond::None, PushFlag::Z); *cond = Cond::Ifa; return true;
    case TgsiOp::Usne: em_.add(AddOp::Xor, kNop, a, b, Cond::None, PushFlag::Z); *cond = Cond::Ifna; return true;
    case TgsiOp::Uslt: em_.add(AddOp::Sub, kNop, a, b, Cond::None, PushFlag::C); *cond = Cond::Ifa; return true;
    case TgsiOp::Usge: em_.add(AddOp::Sub, kNop, a, b, Cond::None, PushFlag::C); *cond = Cond::Ifna; return true;
    case TgsiOp::Islt: em_.add(AddOp::Min, kNop, b, a, Cond::None, PushFlag::C); *cond = Cond::Ifa; return true;
    case TgsiOp::Isge: em_.add(AddOp::Min, kNop, b, a, Cond::None, PushFlag::C); *cond = Cond::Ifna; return true;
    default: return fail(ShaderError::Unsupported, "internal: not a comparison");
  }
}

Opnd Compiler::raw_source(const TgsiSrc& s, uint32_t comp) {
  switch (s.file) {
    case TgsiFile::Temp:
    case TgsiFile::Out: {
      const uint8_t r = reg_of(var_of(s.file, s.index, comp));
      if (r == kNoReg) [[unlikely]] {
        fail(ShaderError::Parse, "a register index out of range");
        return reg(0);
      }
      return reg(r);
    }
    case TgsiFile::In:
      if (mode_ == Mode::Fragment) {
        const uint8_t r = reg_of(var_of(s.file, s.index, comp));
        if (r == kNoReg) [[unlikely]] {
          fail(ShaderError::Parse, "an input index out of range");
          return reg(0);
        }
        return reg(r);
      }
      if (s.index >= TgsiShader::kMaxInputs) [[unlikely]] {
        fail(ShaderError::Parse, "an input index out of range");
        return reg(0);
      }
      {
        const TgsiSemantic sem = s.index < TgsiShader::kMaxInputs ? p_.input_semantic[s.index] : TgsiSemantic::None;
        uint32_t row;
        if (sem == TgsiSemantic::Instance) row = vpm_iid_;
        else if (sem == TgsiSemantic::VertexId) row = vpm_vid_;
        else row = vpm_attr_base_ + attr_rank_[s.index & 15] * 4u + (comp & 3);
        const Opnd index = vpm_row(row);
        const Opnd r = scratch_or_fail();
        em_.add(AddOp::LdvpmvIn, Dst{false, r.i}, index);
        return r;
      }
    case TgsiFile::Const: {
      if (s.index >= p_.consts && s.index >= TgsiShader::kMaxConsts) [[unlikely]] {
        fail(ShaderError::Parse, "CONST index out of range");
        return reg(0);
      }
      const uint32_t rows = static_cast<uint32_t>(s.index) + 1;
      md_.constant_rows = rows > md_.constant_rows ? rows : md_.constant_rows;
      ShaderUniform u;
      u.kind = ShaderUniform::Kind::Constant;
      u.index = s.index;
      u.component = static_cast<uint8_t>(comp & 3);
      const Opnd r = scratch_or_fail();
      em_.ldunif(r.i, u);
      return r;
    }
    case TgsiFile::Imm: {
      const gcn::TgsiImmediate* im = p_.immediates.get(s.index);
      if (!im) [[unlikely]] {
        fail(ShaderError::Parse, "IMM index out of range");
        return reg(0);
      }
      return constant(immediate_bits(*im, comp));
    }
    default:
      fail(ShaderError::Parse, "a source of no register file");
      return reg(0);
  }
}

// Source `slot` of the instruction for result channel `channel` (the swizzle applied), with its modifiers.
Opnd Compiler::source(const TgsiInst& inst, uint32_t slot, uint32_t channel) {
  const TgsiSrc& s = inst.src[slot];
  Opnd v = raw_source(s, s.swizzle[channel & 3]);
  if (!s.absolute && !s.negate) return v;
  if (integer_op(inst.op)) {
    if (s.absolute) {
      const Opnd n = op1(AddOp::Neg, v);
      v = op2(AddOp::Max, v, n);
    }
    if (s.negate) v = op1(AddOp::Neg, v);
    return v;
  }
  if (s.absolute) v = fmov_abs(v);
  if (s.negate) v = op2(AddOp::Xor, v, load_literal(kSignBit));
  return v;
}

// Before a predicated write: the A flag set where the current execution mask is zero (the lane is off), so writes use ifna.
void Compiler::push_mask_flags() {
  const Var& m = vars_[mask_var_[depth_ - 1]];
  em_.mul(MulOp::Mov, kNop, reg(m.reg), {}, Cond::None, PushFlag::Z);
}

bool Compiler::write(const TgsiDst& d, const Opnd res[4], bool saturate_ok) {
  if (d.file != TgsiFile::Temp && d.file != TgsiFile::Out) [[unlikely]] return fail(ShaderError::Parse, "a destination of no writable file");
  Opnd value[4];
  for (uint32_t c = 0; c < 4; ++c) {
    value[c] = res[c];
    if (!(d.mask >> c & 1)) continue;
    if (d.saturate && saturate_ok) {
      const Opnd t = op2(AddOp::Fmax, value[c], imm(kImmZero));
      value[c] = op2(AddOp::Fmin, t, imm(kImmFloatOne));
    }
  }
  uint8_t dst_reg[4] = {kNoReg, kNoReg, kNoReg, kNoReg};
  uint64_t dst_regs = 0;
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(d.mask >> c & 1)) continue;
    dst_reg[c] = reg_of(var_of(d.file, d.index, c));
    if (dst_reg[c] == kNoReg) [[unlikely]] return fail(ShaderError::Parse, "a destination index out of range");
    dst_regs |= 1ull << dst_reg[c];
  }
  // A value that sits in another component's destination would be overwritten before it is moved (MOV TEMP[0].xy, TEMP[0].yx): copy it first.
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(d.mask >> c & 1) || value[c].k != Opnd::K::Reg) continue;
    if ((dst_regs >> value[c].i & 1) && value[c].i != dst_reg[c]) value[c] = mov(value[c]);
  }
  const bool predicated = depth_ > 0;
  if (predicated) push_mask_flags();
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(d.mask >> c & 1)) continue;
    const uint8_t r = dst_reg[c];
    if (value[c].k == Opnd::K::Reg && value[c].i == r) continue;
    em_.mul(MulOp::Mov, rf(r), value[c], {}, predicated ? Cond::Ifna : Cond::None);
  }
  return em_.ok();
}

// sin(x) and cos(x) from the SFU's sin, which takes x / pi on [-0.5, 0.5]: x / pi (+ 0.5 for cos) minus the nearest integer n, and the sign
// flipped when n is odd (n << 31 XORed in).
Opnd Compiler::sincos(Opnd a, bool cos) {
  Opnd input = fmul(a, load_literal(kInvPi));
  if (cos) input = op2(AddOp::Fadd, input, imm(kImmHalf));
  const Opnd periods = op1(AddOp::Fround, input);
  const Opnd s = sfu(qpu::kWaddrSin, op2(AddOp::Fsub, input, periods));
  const Opnd n = op1(AddOp::Ftoin, periods);
  return op2(AddOp::Xor, s, op2(AddOp::Shl, n, imm(kImmAllOnes)));
}

bool Compiler::tex(const TgsiInst& inst, Opnd res[4]) {
  const uint32_t sampler = inst.sampler;
  if (sampler >= TgsiShader::kMaxSamplers) [[unlikely]] return fail(ShaderError::Parse, "SAMP index out of range");
  const uint8_t target = p_.sampler_target[sampler];
  md_.samplers_used |= 1u << sampler;
  // Coordinates first (they may load uniforms of their own), the configuration words right before the TMU writes.
  Opnd s = source(inst, 0, 0), t{}, r{}, layer{}, extra{};
  bool has_t = false, has_r = false, has_layer = false;
  switch (target) {
    case TgsiShader::kTarget2D: t = source(inst, 0, 1); has_t = true; break;
    case TgsiShader::kTarget3D: case TgsiShader::kTargetCube:
      t = source(inst, 0, 1); r = source(inst, 0, 2); has_t = has_r = true; break;
    case TgsiShader::kTarget2DArray:
      t = source(inst, 0, 1); layer = op1(AddOp::Ftoin, source(inst, 0, 2)); has_t = has_layer = true; break;
    case TgsiShader::kTarget1D: break;
    case TgsiShader::kTarget1DArray: layer = op1(AddOp::Ftoin, source(inst, 0, 1)); has_layer = true; break;
    case TgsiShader::kTargetCubeArray:
      if (inst.op != TgsiOp::Tex) [[unlikely]] return fail(ShaderError::Unsupported, "TXB/TXL on a cube array: .w holds both the layer and the LOD");
      t = source(inst, 0, 1); r = source(inst, 0, 2); layer = op1(AddOp::Ftoin, source(inst, 0, 3)); has_t = has_r = has_layer = true; break;
    default: return fail(ShaderError::Unsupported, "an unknown texture target");
  }
  const bool lod = inst.op == TgsiOp::Txl, bias = inst.op == TgsiOp::Txb;
  if (lod || bias) extra = source(inst, 0, 3);
  ShaderUniform p0;
  p0.kind = ShaderUniform::Kind::Target;
  p0.bits = static_cast<uint32_t>(Vc6V3dUniform::TextureP0) | sampler << 8;
  p0.component = 0xF;   // four return words
  ShaderUniform p1 = p0;
  p1.bits = static_cast<uint32_t>(Vc6V3dUniform::TextureP1) | sampler << 8;
  p1.component = 1;     // output type 32-bit
  em_.wrtmuc(p0);
  em_.wrtmuc(p1);
  if (lod) em_.wrtmuc(literal(15u << 20 | 1u << 1));   // P2: Op regular, Disable AutoLOD (TMUB is then the LOD)
  if (has_t) em_.mul(MulOp::Mov, magic(qpu::kWaddrTmut), t);
  if (has_r) em_.mul(MulOp::Mov, magic(qpu::kWaddrTmur), r);
  if (has_layer) em_.mul(MulOp::Mov, magic(qpu::kWaddrTmui), layer);
  if (lod || bias) em_.mul(MulOp::Mov, magic(qpu::kWaddrTmub), extra);
  em_.mul(MulOp::Mov, magic(target == TgsiShader::kTargetCube || target == TgsiShader::kTargetCubeArray ? qpu::kWaddrTmuscm : qpu::kWaddrTmus), s);
  for (uint32_t c = 0; c < 4; ++c) {
    const Opnd d = scratch_or_fail();
    em_.signal(qpu::kSigLdtmu, d.i);
    res[c] = d;
  }
  return em_.ok();
}

bool Compiler::kill(const TgsiInst& inst) {
  if (mode_ != Mode::Fragment) [[unlikely]] return fail(ShaderError::BadArgument, "KILL in a vertex program");
  discards_ = true;
  md_.discards = true;
  if (inst.op == TgsiOp::Kill) {
    if (depth_ > 0) {
      push_mask_flags();
      em_.add(AddOp::Setmsf, kNop, imm(kImmZero), {}, Cond::Ifna);
    } else {
      em_.add(AddOp::Setmsf, kNop, imm(kImmZero));
    }
    return em_.ok();
  }
  // KILL_IF: discard the lanes where any component is below zero (within the execution mask).
  uint32_t seen = 0;
  for (uint32_t c = 0; c < 4; ++c) {
    const uint32_t comp = inst.src[0].swizzle[c] & 3u;
    if (seen >> comp & 1) continue;
    seen |= 1u << comp;
    const Opnd x = source(inst, 0, c);
    em_.add(AddOp::Fcmp, kNop, x, imm(kImmZero), Cond::None, PushFlag::N);
    const Opnd on = depth_ > 0 ? reg(vars_[mask_var_[depth_ - 1]].reg) : imm(kImmAllOnes);
    const Opnd t = select(Cond::Ifa, on, imm(kImmZero));
    em_.mul(MulOp::Mov, kNop, t, {}, Cond::None, PushFlag::Z);
    em_.add(AddOp::Setmsf, kNop, imm(kImmZero), {}, Cond::Ifna);
  }
  return em_.ok();
}

bool Compiler::control(const TgsiInst& inst, int32_t at) {
  (void)at;
  switch (inst.op) {
    case TgsiOp::If:
    case TgsiOp::Uif: {
      if (depth_ >= kMaxIfDepth) [[unlikely]] return fail(ShaderError::TooLarge, "IF nested too deeply");
      const Opnd x = source(inst, 0, 0);
      if (inst.op == TgsiOp::If) em_.add(AddOp::Fcmp, kNop, x, imm(kImmZero), Cond::None, PushFlag::Z);   // A: x == 0.0 (both zeros)
      else em_.mul(MulOp::Mov, kNop, x, {}, Cond::None, PushFlag::Z);                                    // A: x == 0
      const Opnd parent = depth_ > 0 ? reg(vars_[mask_var_[depth_ - 1]].reg) : imm(kImmAllOnes);
      const uint32_t mv = kVarMask + if_count_++;
      const uint8_t m = vars_[mv].reg;
      em_.mul(MulOp::Mov, rf(m), imm(kImmZero));
      em_.mul(MulOp::Mov, rf(m), parent, {}, Cond::Ifna);
      mask_var_[depth_++] = mv;
      return em_.ok();
    }
    case TgsiOp::Else: {
      if (depth_ == 0) [[unlikely]] return fail(ShaderError::Parse, "ELSE without IF");
      const uint8_t m = vars_[mask_var_[depth_ - 1]].reg;
      // else-mask = parent & ~then-mask = parent ^ then-mask (the then-mask is within the parent)
      if (depth_ > 1) em_.add(AddOp::Xor, rf(m), reg(m), reg(vars_[mask_var_[depth_ - 2]].reg));
      else em_.add(AddOp::Not, rf(m), reg(m));
      return em_.ok();
    }
    case TgsiOp::EndIf:
      if (depth_ == 0) [[unlikely]] return fail(ShaderError::Parse, "ENDIF without IF");
      --depth_;
      return true;
    default:
      return fail(ShaderError::Unsupported, "internal: not control flow");
  }
}

bool Compiler::instruction(const TgsiInst& inst, int32_t at) {
  begin(at);
  Opnd res[4];
  const TgsiOp op = inst.op;
  // One result per written component; the temporaries of a component go back to the pool once its result is known.
  auto each = [&](auto&& f) {
    for (uint32_t c = 0; c < 4; ++c) {
      if (!(inst.dst.mask >> c & 1)) continue;
      const uint64_t before = scratch_free_;
      const Opnd r = f(c);
      const uint64_t keep = r.k == Opnd::K::Reg && (before >> r.i & 1) ? 1ull << r.i : 0;
      scratch_free_ = before & ~keep;
      res[c] = r;
    }
  };
  auto scalar = [&](Opnd v) {
    for (uint32_t c = 0; c < 4; ++c) res[c] = v;
  };
  switch (op) {
    case TgsiOp::End: return true;
    case TgsiOp::If: case TgsiOp::Uif: case TgsiOp::Else: case TgsiOp::EndIf: return control(inst, at);
    case TgsiOp::Kill: case TgsiOp::KillIf: return kill(inst);
    case TgsiOp::Mov: each([&](uint32_t c) { return source(inst, 0, c); }); break;
    case TgsiOp::Neg: each([&](uint32_t c) { return op2(AddOp::Xor, source(inst, 0, c), load_literal(kSignBit)); }); break;
    case TgsiOp::Abs: each([&](uint32_t c) { return fmov_abs(source(inst, 0, c)); }); break;
    case TgsiOp::Add: each([&](uint32_t c) { return op2(AddOp::Fadd, source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::Sub: each([&](uint32_t c) { return op2(AddOp::Fsub, source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::Mul: each([&](uint32_t c) { return fmul(source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::Mad: each([&](uint32_t c) { return op2(AddOp::Fadd, fmul(source(inst, 0, c), source(inst, 1, c)), source(inst, 2, c)); }); break;
    case TgsiOp::Div: each([&](uint32_t c) { return fmul(source(inst, 0, c), sfu(qpu::kWaddrRecip, source(inst, 1, c))); }); break;
    case TgsiOp::Lrp:   // s0 * (s1 - s2) + s2
      each([&](uint32_t c) {
        const Opnd s2 = source(inst, 2, c);
        return op2(AddOp::Fadd, fmul(source(inst, 0, c), op2(AddOp::Fsub, source(inst, 1, c), s2)), s2);
      });
      break;
    case TgsiOp::Max: each([&](uint32_t c) { return op2(AddOp::Fmax, source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::Min: each([&](uint32_t c) { return op2(AddOp::Fmin, source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::Frc: each([&](uint32_t c) { const Opnd a = source(inst, 0, c); return op2(AddOp::Fsub, a, op1(AddOp::Ffloor, a)); }); break;
    case TgsiOp::Flr: each([&](uint32_t c) { return op1(AddOp::Ffloor, source(inst, 0, c)); }); break;
    case TgsiOp::Ceil: each([&](uint32_t c) { return op1(AddOp::Fceil, source(inst, 0, c)); }); break;
    case TgsiOp::Trunc: each([&](uint32_t c) { return op1(AddOp::Ftrunc, source(inst, 0, c)); }); break;
    case TgsiOp::Round: each([&](uint32_t c) { return op1(AddOp::Fround, source(inst, 0, c)); }); break;
    case TgsiOp::Ssg:   // 0, then 1 where x != 0, then -1 where x < 0 (fmov flags read the float)
      each([&](uint32_t c) {
        const Opnd x = source(inst, 0, c);
        const Opnd minus_one = load_literal(kFloatMinusOne);
        const Opnd t = mov(imm(kImmZero));
        em_.mul(MulOp::Fmov, kNop, x, {}, Cond::None, PushFlag::Z);
        em_.mul(MulOp::Mov, rf(t.i), imm(kImmFloatOne), {}, Cond::Ifna);
        em_.mul(MulOp::Fmov, kNop, x, {}, Cond::None, PushFlag::N);
        em_.mul(MulOp::Mov, rf(t.i), minus_one, {}, Cond::Ifa);
        return t;
      });
      break;
    case TgsiOp::Rcp: scalar(sfu(qpu::kWaddrRecip, source(inst, 0, 0))); break;
    case TgsiOp::Rsq: scalar(sfu(qpu::kWaddrRsqrt, fmov_abs(source(inst, 0, 0)))); break;
    case TgsiOp::Sqrt: scalar(sfu(qpu::kWaddrRecip, sfu(qpu::kWaddrRsqrt, source(inst, 0, 0)))); break;
    case TgsiOp::Ex2: scalar(sfu(qpu::kWaddrExp, source(inst, 0, 0))); break;
    case TgsiOp::Lg2: scalar(sfu(qpu::kWaddrLog, source(inst, 0, 0))); break;
    case TgsiOp::Pow: scalar(sfu(qpu::kWaddrExp, fmul(source(inst, 1, 0), sfu(qpu::kWaddrLog, source(inst, 0, 0))))); break;
    case TgsiOp::Sin: scalar(sincos(source(inst, 0, 0), false)); break;
    case TgsiOp::Cos: scalar(sincos(source(inst, 0, 0), true)); break;
    case TgsiOp::Dp2: case TgsiOp::Dp3: case TgsiOp::Dp4: {
      const uint32_t n = op == TgsiOp::Dp2 ? 2 : op == TgsiOp::Dp3 ? 3 : 4;
      Opnd sum = fmul(source(inst, 0, 0), source(inst, 1, 0));
      for (uint32_t c = 1; c < n; ++c) sum = op2(AddOp::Fadd, sum, fmul(source(inst, 0, c), source(inst, 1, c)));
      scalar(sum);
      break;
    }
    case TgsiOp::Xpd: {
      const uint32_t a1[3] = {1, 2, 0}, a2[3] = {2, 0, 1};
      for (uint32_t c = 0; c < 3; ++c) {
        if (!(inst.dst.mask >> c & 1)) continue;
        res[c] = op2(AddOp::Fsub, fmul(source(inst, 0, a1[c]), source(inst, 1, a2[c])), fmul(source(inst, 0, a2[c]), source(inst, 1, a1[c])));
      }
      res[3] = imm(kImmFloatOne);
      break;
    }
    case TgsiOp::Cmp:   // s0 < 0 ? s1 : s2
      each([&](uint32_t c) {
        const Opnd s1 = source(inst, 1, c), s2 = source(inst, 2, c);
        em_.add(AddOp::Fcmp, kNop, source(inst, 0, c), imm(kImmZero), Cond::None, PushFlag::N);
        return select(Cond::Ifa, s1, s2);
      });
      break;
    case TgsiOp::Ucmp:  // s0 != 0 ? s1 : s2
      each([&](uint32_t c) {
        const Opnd s1 = source(inst, 1, c), s2 = source(inst, 2, c);
        em_.mul(MulOp::Mov, kNop, source(inst, 0, c), {}, Cond::None, PushFlag::Z);
        return select(Cond::Ifna, s1, s2);
      });
      break;
    case TgsiOp::Seq: case TgsiOp::Sne: case TgsiOp::Sge: case TgsiOp::Slt: case TgsiOp::Sgt: case TgsiOp::Sle:
    case TgsiOp::Fseq: case TgsiOp::Fsne: case TgsiOp::Fslt: case TgsiOp::Fsge: case TgsiOp::Useq: case TgsiOp::Usne: case TgsiOp::Uslt:
    case TgsiOp::Usge: case TgsiOp::Islt: case TgsiOp::Isge: {
      const bool mask_result = op != TgsiOp::Seq && op != TgsiOp::Sne && op != TgsiOp::Sge && op != TgsiOp::Slt && op != TgsiOp::Sgt && op != TgsiOp::Sle;
      each([&](uint32_t c) {
        const Opnd a = source(inst, 0, c), b = source(inst, 1, c);
        Cond cond = Cond::Ifa;
        if (!compare(op, a, b, &cond)) return reg(0);
        return select(cond, imm(mask_result ? kImmAllOnes : kImmFloatOne), imm(kImmZero));
      });
      break;
    }
    case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl:
      if (!tex(inst, res)) [[unlikely]] return false;
      break;
    case TgsiOp::Uadd: each([&](uint32_t c) { return op2(AddOp::Add, source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::Umul: each([&](uint32_t c) { return umul32(source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::Umad: each([&](uint32_t c) { return op2(AddOp::Add, umul32(source(inst, 0, c), source(inst, 1, c)), source(inst, 2, c)); }); break;
    case TgsiOp::UmulHi:
      // From 16-bit halves (umul24 of two 16-bit values is exact): hi = hh + (lh >> 16) + (hl >> 16) + (((ll >> 16) + (lh & 0xffff) + (hl & 0xffff)) >> 16)
      each([&](uint32_t c) {
        const Opnd a = source(inst, 0, c), b = source(inst, 1, c);
        const Opnd low = load_literal(0xFFFFu);
        const Opnd al = op2(AddOp::And, a, low), ah = op2(AddOp::Shr, a, imm(kImmShift16));
        const Opnd bl = op2(AddOp::And, b, low), bh = op2(AddOp::Shr, b, imm(kImmShift16));
        const Opnd ll = mop2(MulOp::Umul24, al, bl), lh = mop2(MulOp::Umul24, al, bh), hl = mop2(MulOp::Umul24, ah, bl), hh = mop2(MulOp::Umul24, ah, bh);
        Opnd mid = op2(AddOp::Shr, ll, imm(kImmShift16));
        mid = op2(AddOp::Add, mid, op2(AddOp::And, lh, low));
        mid = op2(AddOp::Add, mid, op2(AddOp::And, hl, low));
        Opnd hi = op2(AddOp::Add, hh, op2(AddOp::Shr, lh, imm(kImmShift16)));
        hi = op2(AddOp::Add, hi, op2(AddOp::Shr, hl, imm(kImmShift16)));
        return op2(AddOp::Add, hi, op2(AddOp::Shr, mid, imm(kImmShift16)));
      });
      break;
    case TgsiOp::Ineg: each([&](uint32_t c) { return op1(AddOp::Neg, source(inst, 0, c)); }); break;
    case TgsiOp::Imax: each([&](uint32_t c) { return op2(AddOp::Max, source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::Imin: each([&](uint32_t c) { return op2(AddOp::Min, source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::Umax: each([&](uint32_t c) { return op2(AddOp::Umax, source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::Umin: each([&](uint32_t c) { return op2(AddOp::Umin, source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::And: each([&](uint32_t c) { return op2(AddOp::And, source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::Or: each([&](uint32_t c) { return op2(AddOp::Or, source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::Xor: each([&](uint32_t c) { return op2(AddOp::Xor, source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::Not: each([&](uint32_t c) { return op1(AddOp::Not, source(inst, 0, c)); }); break;
    case TgsiOp::Shl: each([&](uint32_t c) { return op2(AddOp::Shl, source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::Ushr: each([&](uint32_t c) { return op2(AddOp::Shr, source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::Ishr: each([&](uint32_t c) { return op2(AddOp::Asr, source(inst, 0, c), source(inst, 1, c)); }); break;
    case TgsiOp::F2i: each([&](uint32_t c) { return op1(AddOp::Ftoiz, source(inst, 0, c)); }); break;
    case TgsiOp::F2u: each([&](uint32_t c) { return op1(AddOp::Ftouz, source(inst, 0, c)); }); break;
    case TgsiOp::I2f: each([&](uint32_t c) { return op1(AddOp::Itof, source(inst, 0, c)); }); break;
    case TgsiOp::U2f: each([&](uint32_t c) { return op1(AddOp::Utof, source(inst, 0, c)); }); break;
    default:
      return fail(ShaderError::Unsupported, "an instruction the V3D back end does not know");
  }
  if (!em_.ok()) return false;
  return write(inst.dst, res, float_result(op));
}

bool Compiler::prologue() {
  if (mode_ != Mode::Fragment) {
    // VPM input layout: instance ID, vertex ID, then four words per attribute.
    uint32_t row = 0;
    bool iid = false, vid = false;
    uint32_t attrs = 0;
    for (uint32_t i = 0; i < p_.inputs; ++i) {
      if (p_.input_semantic[i] == TgsiSemantic::Instance) iid = true;
      else if (p_.input_semantic[i] == TgsiSemantic::VertexId) vid = true;
    }
    if (iid) vpm_iid_ = row++;
    if (vid) vpm_vid_ = row++;
    vpm_attr_base_ = row;
    uint32_t links = 0;
    for (uint32_t i = 0; i < p_.inputs && i < TgsiShader::kMaxInputs; ++i) {
      const TgsiSemantic s = p_.input_semantic[i];
      gpu::ShaderLink& l = md_.inputs[links++];
      l.semantic = s;
      l.semantic_index = p_.input_semantic_index[i];
      if (s == TgsiSemantic::Instance || s == TgsiSemantic::VertexId) continue;
      attr_rank_[i] = static_cast<uint8_t>(attrs);
      l.location = static_cast<uint16_t>(attrs);
      md_.attributes_used |= 1u << i;
      ++attrs;
    }
    md_.input_count = links;
    md_.target[qpu_target::kVpmInputWords] = row + attrs * 4;
    md_.target[qpu_target::kVertexIdRead] = vid;
    md_.target[qpu_target::kInstanceIdRead] = iid;
    md_.target[qpu_target::kAttributeCount] = attrs;
    return true;
  }
  begin(0);
  payload_w_ = v_ == qpu::Version::V42 ? 0 : 3;
  // Varyings: every word of the slots up to the last one the program reads.
  int32_t slot_of[TgsiShader::kMaxInputs];
  uint32_t words = 0;
  uint32_t links = 0;
  for (uint32_t i = 0; i < p_.inputs && i < TgsiShader::kMaxInputs; ++i) {
    slot_of[i] = -1;
    const TgsiSemantic s = p_.input_semantic[i];
    gpu::ShaderLink& l = md_.inputs[links++];
    l.semantic = s;
    l.semantic_index = p_.input_semantic_index[i];
    l.flat = p_.input_flat[i];
    if (!is_varying(s)) continue;
    Vc6V3dVarying want;
    want.semantic = s == TgsiSemantic::None ? TgsiSemantic::Generic : s;
    want.index = s == TgsiSemantic::None ? static_cast<uint8_t>(i) : p_.input_semantic_index[i];
    for (uint32_t k = 0; k < slot_count_; ++k)
      if (slots_[k].semantic == want.semantic && slots_[k].index == want.index) slot_of[i] = static_cast<int32_t>(k);
    if (slot_of[i] < 0) [[unlikely]] return fail(ShaderError::Unsupported, "a fragment input that is not in the varying layout");
    l.location = static_cast<uint16_t>(slot_of[i]);
    bool used = false;
    for (uint32_t c = 0; c < 4; ++c) used |= vars_[var_of(TgsiFile::In, i, c)].end >= 0;
    if (used && (static_cast<uint32_t>(slot_of[i]) + 1) * 4 > words) words = (static_cast<uint32_t>(slot_of[i]) + 1) * 4;
  }
  md_.input_count = links;
  uint64_t flat = 0;
  for (uint32_t w = 0; w < words; ++w) {
    const uint32_t slot = w / 4, comp = w % 4;
    int32_t input = -1;
    for (uint32_t i = 0; i < p_.inputs && i < TgsiShader::kMaxInputs; ++i)
      if (slot_of[i] == static_cast<int32_t>(slot)) input = static_cast<int32_t>(i);
    uint8_t d = 0;
    bool keep = false;
    if (input >= 0) {
      const Var& x = vars_[var_of(TgsiFile::In, static_cast<uint32_t>(input), comp)];
      if (x.end >= 0) {
        d = x.reg;
        keep = true;
      }
    }
    if (!keep) {
      // a word nobody reads still has to be taken; any free register holds it (the scratch pool of position 0)
      begin(0);
      if (!scratch(&d)) [[unlikely]] return false;
    }
    em_.ldvary(d);
    const bool is_flat = input >= 0 && p_.input_flat[input];
    if (is_flat) {
      flat |= 1ull << w;
      em_.mul(MulOp::Mov, rf(d), em_.c_coefficient());
    } else {
      em_.mul(MulOp::Fmul, rf(d), reg(d), reg(payload_w_));
      em_.add(AddOp::Fadd, rf(d), reg(d), em_.c_coefficient());
    }
  }
  md_.target[qpu_target::kVaryingWords] = words;
  md_.target[qpu_target::kFlatMask0] = static_cast<uint32_t>(flat);
  md_.target[qpu_target::kFlatMask1] = static_cast<uint32_t>(flat >> 32);
  // The other fragment inputs.
  for (uint32_t i = 0; i < p_.inputs && i < TgsiShader::kMaxInputs; ++i) {
    const TgsiSemantic s = p_.input_semantic[i];
    if (s != TgsiSemantic::Position && s != TgsiSemantic::Face) continue;
    begin(0);
    Opnd value[4];
    if (s == TgsiSemantic::Position) {
      value[0] = op0(AddOp::Fxcd);
      value[1] = op0(AddOp::Fycd);
      value[2] = reg(2);
      value[3] = sfu(qpu::kWaddrRecip, reg(payload_w_));
    } else {
      // FACE: +1 front, -1 back; revf is 0 for front faces, 1 for back faces.
      const Opnd f = op1(AddOp::Itof, op0(AddOp::Revf));
      const Opnd face = op2(AddOp::Fsub, imm(kImmFloatOne), fmul(f, imm(kImmFloatTwo)));
      for (Opnd& v : value) v = face;
    }
    for (uint32_t c = 0; c < 4; ++c) {
      const Var& x = vars_[var_of(TgsiFile::In, i, c)];
      if (x.end >= 0) em_.mul(MulOp::Mov, rf(x.reg), value[c]);
    }
  }
  return em_.ok();
}

bool Compiler::vertex_epilogue() {
  const int32_t at = static_cast<int32_t>(p_.instructions.count()) + 1;
  begin(at);
  int32_t pos = -1, psize = -1;
  for (uint32_t o = 0; o < p_.outputs; ++o) {
    if (p_.output_semantic[o] == TgsiSemantic::Position) pos = static_cast<int32_t>(o);
    if (p_.output_semantic[o] == TgsiSemantic::PointSize) psize = static_cast<int32_t>(o);
  }
  if (pos < 0) [[unlikely]] return fail(ShaderError::Unsupported, "a vertex program without a position output");
  auto out_reg = [&](uint32_t o, uint32_t c) -> Opnd {
    const Var& x = vars_[var_of(TgsiFile::Out, o, c)];
    if (x.reg == kNoReg) return imm(kImmZero);   // never written: zero
    return reg(x.reg);
  };
  const Opnd px = out_reg(static_cast<uint32_t>(pos), 0), py = out_reg(static_cast<uint32_t>(pos), 1);
  const Opnd pz = out_reg(static_cast<uint32_t>(pos), 2), pw = out_reg(static_cast<uint32_t>(pos), 3);
  uint32_t row = 0;
  auto store = [&](Opnd value) {
    const uint64_t before = scratch_free_;
    const Opnd index = vpm_row(row++);
    Opnd v = value;
    if (index.k == Opnd::K::Imm && v.k == Opnd::K::Imm) v = mov(v);
    em_.add(AddOp::Stvpmv, kNop, index, v);
    scratch_free_ = before;
  };
  const Opnd rcp_wc = sfu(qpu::kWaddrRecip, pw);
  if (mode_ == Mode::Coordinate) {
    store(px);
    store(py);
    store(pz);
    store(pw);
  }
  // Screen X and Y: clip * scale * 1/Wc in 1/256 (4.2, floored) or 1/64 (7.1, rounded to nearest even) pixel.
  for (uint32_t axis = 0; axis < 2; ++axis) {
    ShaderUniform u;
    u.kind = ShaderUniform::Kind::Target;
    u.bits = static_cast<uint32_t>(axis == 0 ? Vc6V3dUniform::ViewportXScale : Vc6V3dUniform::ViewportYScale);
    const Opnd scale = scratch_or_fail();
    em_.ldunif(scale.i, u);
    Opnd v = fmul(fmul(axis == 0 ? px : py, scale), rcp_wc);
    v = v_ == qpu::Version::V42 ? op1(AddOp::Ftoiz, op1(AddOp::Ffloor, v)) : op1(AddOp::Ftoin, v);
    store(v);
  }
  if (mode_ == Mode::Vertex) {
    ShaderUniform zs;
    zs.kind = ShaderUniform::Kind::Target;
    zs.bits = static_cast<uint32_t>(Vc6V3dUniform::ViewportZScale);
    ShaderUniform zo = zs;
    zo.bits = static_cast<uint32_t>(Vc6V3dUniform::ViewportZOffset);
    const Opnd zscale = scratch_or_fail();
    em_.ldunif(zscale.i, zs);
    const Opnd z = fmul(fmul(pz, zscale), rcp_wc);
    const Opnd zoffset = scratch_or_fail();
    em_.ldunif(zoffset.i, zo);
    store(op2(AddOp::Fadd, z, zoffset));
    store(rcp_wc);
  }
  if (psize >= 0) store(out_reg(static_cast<uint32_t>(psize), 0));
  md_.target[qpu_target::kPointSizeWritten] = psize >= 0;
  // Varyings in slot order (zero for a slot this program does not write).
  uint32_t links = 0;
  for (uint32_t o = 0; o < p_.outputs && o < TgsiShader::kMaxOutputs; ++o) {
    gpu::ShaderLink& l = md_.outputs[links++];
    l.semantic = p_.output_semantic[o];
    l.semantic_index = p_.output_semantic_index[o];
  }
  md_.output_count = links;
  uint32_t varying_words = 0;
  if (mode_ == Mode::Vertex) {
    for (uint32_t s = 0; s < slot_count_; ++s) {
      int32_t src = -1;
      for (uint32_t o = 0; o < p_.outputs; ++o) {
        const TgsiSemantic sem = p_.output_semantic[o] == TgsiSemantic::None ? TgsiSemantic::Generic : p_.output_semantic[o];
        const uint8_t index = p_.output_semantic[o] == TgsiSemantic::None ? static_cast<uint8_t>(o) : p_.output_semantic_index[o];
        if (is_varying(p_.output_semantic[o]) && sem == slots_[s].semantic && index == slots_[s].index) src = static_cast<int32_t>(o);
      }
      if (src >= 0) md_.outputs[src].location = static_cast<uint16_t>(s);
      for (uint32_t c = 0; c < 4; ++c) store(src >= 0 ? out_reg(static_cast<uint32_t>(src), c) : imm(kImmZero));
      varying_words += 4;
    }
  }
  md_.target[qpu_target::kVaryingWords] = varying_words;
  md_.target[mode_ == Mode::Coordinate ? qpu_target::kCoordVpmOutputWords : qpu_target::kVpmOutputWords] = row;
  if (v_ == qpu::Version::V42) em_.add(AddOp::Vpmwt, kNop);   // GFXH-1684
  return em_.ok();
}

bool Compiler::fragment_epilogue() {
  const int32_t at = static_cast<int32_t>(p_.instructions.count()) + 1;
  begin(at);
  int32_t depth_out = -1;
  int32_t color[8];
  for (int32_t& c : color) c = -1;
  uint32_t links = 0;
  for (uint32_t o = 0; o < p_.outputs && o < TgsiShader::kMaxOutputs; ++o) {
    const TgsiSemantic s = p_.output_semantic[o];
    gpu::ShaderLink& l = md_.outputs[links++];
    l.semantic = s;
    l.semantic_index = p_.output_semantic_index[o];
    if (s == TgsiSemantic::Position) depth_out = static_cast<int32_t>(o);
    else if (s == TgsiSemantic::Color && p_.output_semantic_index[o] < 8) {
      color[p_.output_semantic_index[o]] = static_cast<int32_t>(o);
      l.location = p_.output_semantic_index[o];
    }
  }
  md_.output_count = links;
  const uint32_t targets = key_.color_targets > 8 ? 8 : key_.color_targets;
  bool any_color = false;
  for (uint32_t rt = 0; rt < targets; ++rt) {
    const int32_t o = p_.color0_writes_all_cbufs ? color[0] : color[rt];
    if (o >= 0) any_color = true;
  }
  uint32_t tlb_writes = 0;
  const bool explicit_depth = depth_out >= 0;
  const bool write_z = explicit_depth || discards_ || key_.write_depth || !any_color;
  if (write_z) {
    // Depth (bits 7:6 = 2, 5:4 = 0 depth, bit 3 = the shader supplies it, bit 2 = per pixel).
    const uint32_t spec = explicit_depth ? 0x8Cu : 0x84u;
    Opnd z = reg(2);
    if (explicit_depth) {
      const Var& x = vars_[var_of(TgsiFile::Out, static_cast<uint32_t>(depth_out), 2)];
      z = x.reg == kNoReg ? imm(kImmZero) : reg(x.reg);
    }
    em_.mov_consuming(qpu::kWaddrTlbu, z, literal(0xFFFFFF00u | spec));
    ++tlb_writes;
  }
  for (uint32_t rt = 0; rt < targets; ++rt) {
    const int32_t o = p_.color0_writes_all_cbufs ? color[0] : color[rt];
    if (o < 0) continue;
    md_.color_outputs |= 1u << rt;
    Opnd ch[4];
    for (uint32_t c = 0; c < 4; ++c) {
      const Var& x = vars_[var_of(TgsiFile::Out, static_cast<uint32_t>(o), c)];
      ch[c] = x.reg == kNoReg ? imm(c == 3 ? kImmFloatOne : kImmZero) : reg(x.reg);
    }
    const bool f32 = key_.f32_color_targets >> rt & 1, integer = key_.int_color_targets >> rt & 1;
    if (f32 || integer) {
      // bits 7:6 = 0 (float32) or 1 (int32), 5:3 = 7 - rt, bit 2 per pixel, 1:0 = four components - 1
      const uint32_t spec = (integer ? 0x40u : 0u) | (7u - rt) << 3 | 4u | 3u;
      em_.mov_consuming(qpu::kWaddrTlbu, ch[0], literal(0xFFFFFF00u | spec));
      for (uint32_t c = 1; c < 4; ++c) em_.mul(MulOp::Mov, magic(qpu::kWaddrTlb), ch[c]);
      tlb_writes += 4;
    } else {
      // float16: bits 7:6 = 3, 5:3 = 7 - rt, bit 2 per pixel, bit 1 the half swap (as in the default 0xff), bit 0 four components
      const uint32_t spec = 0xC0u | (7u - rt) << 3 | 4u | 2u | 1u;
      Opnd a = ch[0], b = ch[1];
      fit(&a, &b);
      const Opnd rg = op2(AddOp::Vfpack, a, b);
      Opnd c2 = ch[2], c3 = ch[3];
      fit(&c2, &c3);
      const Opnd ba = op2(AddOp::Vfpack, c2, c3);
      if (spec == 0xFFu) em_.mul(MulOp::Mov, magic(qpu::kWaddrTlb), rg);
      else em_.mov_consuming(qpu::kWaddrTlbu, rg, literal(0xFFFFFF00u | spec));
      em_.mul(MulOp::Mov, magic(qpu::kWaddrTlb), ba);
      tlb_writes += 2;
    }
  }
  md_.writes_depth = explicit_depth;
  md_.target[qpu_target::kWritesZ] = write_z;
  md_.target[qpu_target::kDisablesEarlyZ] = explicit_depth || discards_;
  md_.target[qpu_target::kTlbWrites] = tlb_writes;
  return em_.ok();
}

ShaderError Compiler::run(const char** message, uint32_t* line) {
  *message = "";
  *line = 0;
  if (!layout() || !intervals() || !allocate() || !prologue()) {
    *message = em_.message();
    return em_.error();
  }
  const uint64_t n = p_.instructions.count();
  for (uint64_t k = 0; k < n; ++k) {
    const TgsiInst& inst = p_.instructions[k];
    if (!instruction(inst, static_cast<int32_t>(k) + 1) || !em_.ok()) {
      *message = em_.message();
      *line = inst.line;
      return em_.error() == ShaderError::None ? ShaderError::Unsupported : em_.error();
    }
    if (inst.op == TgsiOp::End) break;
  }
  const bool ok = mode_ == Mode::Fragment ? fragment_epilogue() : vertex_epilogue();
  if (!ok) {
    *message = em_.message();
    return em_.error();
  }
  if (key_.standalone) em_.thread_end();
  if (!em_.ok()) {
    *message = em_.message();
    return em_.error();
  }
  return ShaderError::None;
}

ShaderError compile_one(allocators::IAllocator& allocator, qpu::Version version, const TgsiShader& program, const Vc6V3dShaderKey& key,
                        Compiler::Mode mode, List<uint64_t>& code, List<ShaderUniform>& uniforms, gpu::ShaderMetadata& md, gpu::ShaderBinary& out) {
  Compiler compiler(allocator, version, program, key, mode, code, uniforms, md);
  const ShaderError e = compiler.run(&out.message, &out.line);
  if (e != ShaderError::None) return e;
  if (key.standalone) {
    qpu::ValidateOptions vo;
    vo.stage = mode == Compiler::Mode::Fragment ? qpu::ProgramStage::Fragment
             : mode == Compiler::Mode::Coordinate ? qpu::ProgramStage::Coordinate
                                                   : qpu::ProgramStage::Vertex;
    vo.fragment_writes_z = md.target[qpu_target::kWritesZ] != 0;
    const qpu::ValidateResult r = qpu::validate(version, code.view(), vo);
    if (r.error != qpu::ValidateError::None) [[unlikely]] {
      out.message = "internal: the generated code breaks a QPU restriction";
      return ShaderError::Unsupported;
    }
  }
  return ShaderError::None;
}

}  // namespace

ShaderError Vc6V3dShaderBackend::compile_program(const TgsiShader& program, const Vc6V3dShaderKey& key, gpu::ShaderBinary& out) const {
  out.message = "";
  out.line = 0;
  if (version_ != 42 && version_ != 71) [[unlikely]] {
    out.message = "V3D 4.2 and 7.1 only (3.3 and 4.1 encodings are not in the document)";
    return ShaderError::BadArgument;
  }
  if (!supports(key.stage)) [[unlikely]] {
    out.message = "the V3D back end compiles vertex and fragment programs";
    return ShaderError::BadArgument;
  }
  const bool fragment = key.stage == gpu::ShaderBackendStage::Fragment;
  if (program.fragment != fragment) [[unlikely]] {
    out.message = "the program is of another stage";
    return ShaderError::BadArgument;
  }
  const qpu::Version version = version_ == 71 ? qpu::Version::V71 : qpu::Version::V42;
  gpu::ShaderMetadata& md = out.metadata;
  md = gpu::ShaderMetadata{};
  md.stage = key.stage;
  md.code_alignment = 8;
  md.target[qpu_target::kRevision] = version_;
  md.target[qpu_target::kThreads] = 1;
  md.target[qpu_target::kFourThread] = 0;
  md.target[qpu_target::kStartInFinalThreadSection] = 1;
  out.uniforms.clear();
  List<uint64_t> code(allocator_);
  ShaderError e = compile_one(allocator_, version, program, key, fragment ? Compiler::Mode::Fragment : Compiler::Mode::Vertex, code, out.uniforms, md, out);
  if (e != ShaderError::None) return e;
  md.target[qpu_target::kInstructions] = static_cast<uint32_t>(code.count());
  md.target[qpu_target::kUniformCount] = static_cast<uint32_t>(out.uniforms.count());
  if (!fragment) {
    // The coordinate shader after the vertex shader, its uniforms after the vertex shader's.
    List<uint64_t> coord(allocator_);
    List<ShaderUniform> coord_uniforms(allocator_);
    gpu::ShaderMetadata coord_md = md;
    e = compile_one(allocator_, version, program, key, Compiler::Mode::Coordinate, coord, coord_uniforms, coord_md, out);
    if (e != ShaderError::None) return e;
    md.target[qpu_target::kCoordOffset] = static_cast<uint32_t>(code.count() * 8);
    md.target[qpu_target::kCoordBytes] = static_cast<uint32_t>(coord.count() * 8);
    md.target[qpu_target::kCoordUniformStart] = static_cast<uint32_t>(out.uniforms.count());
    md.target[qpu_target::kCoordUniformCount] = static_cast<uint32_t>(coord_uniforms.count());
    md.target[qpu_target::kCoordVpmOutputWords] = coord_md.target[qpu_target::kCoordVpmOutputWords];
    if (out.uniforms.count() + coord_uniforms.count() > gpu::ShaderMetadata::kMaxUniforms) [[unlikely]] {
      out.message = "more uniforms than the stream allows";
      return ShaderError::TooLarge;
    }
    if (!out.uniforms.append(coord_uniforms.view()) || !code.append(coord.view())) [[unlikely]] {
      out.message = "out of memory";
      return ShaderError::OutOfMemory;
    }
  }
  md.uniform_count = static_cast<uint32_t>(out.uniforms.count());
  const uint64_t bytes = code.count() * 8;
  if ((key.max_code_bytes && bytes > key.max_code_bytes) || bytes > 0xFFFFFFFFull) [[unlikely]] {
    out.message = "the code is larger than allowed";
    return ShaderError::TooLarge;
  }
  md.code_bytes = static_cast<uint32_t>(bytes);
  out.code.clear();
  if (!gpu::shader_append_words(out.code, code.view())) [[unlikely]] {
    out.message = "out of memory";
    return ShaderError::OutOfMemory;
  }
  return ShaderError::None;
}

ShaderError Vc6V3dShaderBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  if (options.target_revision != 0 && options.target_revision != version_) [[unlikely]] {
    out.message = "a target revision this back end does not encode";
    return ShaderError::BadArgument;
  }
  if (!supports(source.stage)) [[unlikely]] {
    out.message = "the V3D back end compiles vertex and fragment programs";
    return ShaderError::BadArgument;
  }
  gcn::TgsiShader storage(allocator_);
  ShaderError error = ShaderError::None;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]] return error;
  Vc6V3dShaderKey key;
  key.stage = source.stage;
  key.color_targets = options.color_targets;
  key.write_depth = options.write_depth;
  key.standalone = options.standalone;
  key.max_code_bytes = options.max_code_bytes;
  return compile_program(*program, key, out);
}

}  // namespace hardware::vc6_v3d

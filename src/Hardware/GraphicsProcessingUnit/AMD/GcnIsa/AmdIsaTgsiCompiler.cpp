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

// The TGSI compiler on the unit's assembler (AmdIsaTgsiCompiler.hpp). Three stages:
//   1. Lowering: each TGSI instruction becomes machine instructions (MInst) on the level's opcodes, one component at a time, with the
//      operands legalised for the level (one scalar value per VALU instruction, literals in VOP3 only from GFX10, VOP2 forms where the
//      operands allow them), the TGSI registers in VGPRs (four per register), constants and descriptors in SGPRs.
//   2. Scheduling: every MInst is described as a SchedInstr; compute_waits() gives the waits, which become instructions of the list;
//      compute_hazards() runs on that list.
//   3. Assembly: the list with the hazard fixes in front of each instruction; branches are patched to the first word in front of their
//      target. GFX10/10.3 code then goes through fix_branch_offset_bug().
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaTgsiCompiler.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaAssembler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaLaunchState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaPixelState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaSchedule.hpp"

namespace hardware::amd_isa {

using gcn::TgsiFile;
using gcn::TgsiInst;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gcn::TgsiShader;
using gcn::TgsiSrc;

namespace {

// f32 bit patterns the lowering needs (no floating point is computed here).
constexpr uint32_t kF32Zero = 0x00000000u, kF32One = 0x3F800000u, kF32MinusOne = 0xBF800000u, kF32OneAndHalf = 0x3FC00000u;
constexpr uint32_t kF32Eight = 0x41000000u, kF32InvTwoPi = 0x3E22F983u;   // 1 / (2 pi), rounded to nearest
constexpr uint32_t kSignBit = 0x80000000u;

constexpr uint32_t kScratchVgprs = 8;    // intermediate values of one instruction
constexpr uint32_t kStageVgprs = 4;      // the staged result of an instruction that reads its own destination
constexpr uint32_t kOwnAttributes = 8, kOwnSamplers = 4;   // descriptors kept in SGPRs of their own; more share one set
constexpr uint32_t kMaxVgprs = 256;
constexpr uint8_t kNoParam = 0xFF;

uint32_t popcount4(uint32_t m) { return (m & 1u) + ((m >> 1) & 1u) + ((m >> 2) & 1u) + ((m >> 3) & 1u); }

// ---------------------------------------------------------------- machine instructions

enum class MKind : uint8_t { Sop1, Sop2, Sopc, Sopp, Branch, Smem, Vop1, Vop2, Vopc, Vop3, Mubuf, Mimg, Exp, Vintrp, VintrpMov, Ldsdir, Vinterp, Wait };

struct MInst {
  MKind kind = MKind::Sopp;
  bool wide = false;          // SALU: a 64-bit operation (register operands are pairs); VALU masks: a wave64 lane mask
  bool store = false;         // Mubuf: a store (src[2] is the data)
  bool trans = false;         // VALU: a transcendental instruction
  uint16_t op = 0;            // the opcode enumeration value of the format
  Vop3Opcode vop3;            // Vop3
  Operand dst, sdst;
  Operand src[3];
  Vop3Mods mods;
  uint32_t imm = 0;           // Sopp simm16; Smem byte offset; Mubuf offset; Vintrp / Ldsdir attribute
  uint32_t chan = 0;          // Vintrp / Ldsdir channel; VintrpMov: the vertex in `imm2`
  uint32_t imm2 = 0;
  uint32_t target = 0;        // Branch: the instruction index it goes to
  uint8_t dwords = 0;         // Smem: dwords loaded
  uint8_t addr_count = 0;     // Mimg: address VGPRs (consecutive from src[0])
  uint8_t dim = 0;            // Mimg: GFX10+ dim
  bool da = false;            // Mimg: GFX6-9 array
  uint32_t srsrc = 0, ssamp = 0;
  bool idxen = false;
  CachePolicy cache;
  ExportArgs exp;
  WaitCounts wait;
};

// One VALU source: an operand and its float input modifiers.
struct Val {
  Operand op;
  bool neg = false, abs = false;
};

bool is_vgpr(const Val& v) { return v.op.kind == OperandKind::Vgpr; }
bool is_scalar_register(OperandKind k) {
  return k == OperandKind::Sgpr || k == OperandKind::VccLo || k == OperandKind::VccHi || k == OperandKind::ExecLo || k == OperandKind::ExecHi ||
         k == OperandKind::M0;
}
bool has_mods(const Val& v) { return v.neg || v.abs; }
// Two operands that read the same scalar value (they count once against the constant bus).
bool same_scalar(const Operand& a, const Operand& b) {
  if (a.kind != b.kind) return false;
  if (a.kind == OperandKind::Literal) return a.value == b.value;
  return a.index == b.index;
}

bool transcendental(Vop1 op) {
  return op == Vop1::v_rcp_f32 || op == Vop1::v_rsq_f32 || op == Vop1::v_sqrt_f32 || op == Vop1::v_exp_f32 || op == Vop1::v_log_f32 ||
         op == Vop1::v_sin_f32 || op == Vop1::v_cos_f32;
}

// Whether a TGSI opcode reads its sources as integers (negate and absolute value are then integer operations).
bool integer_sources(TgsiOp op) {
  switch (op) {
    case TgsiOp::Useq: case TgsiOp::Usne: case TgsiOp::Uslt: case TgsiOp::Usge: case TgsiOp::Islt: case TgsiOp::Isge:
    case TgsiOp::Uadd: case TgsiOp::Umul: case TgsiOp::UmulHi: case TgsiOp::Umad: case TgsiOp::Ineg: case TgsiOp::Imax:
    case TgsiOp::Imin: case TgsiOp::Umax: case TgsiOp::Umin: case TgsiOp::And: case TgsiOp::Or: case TgsiOp::Xor: case TgsiOp::Not:
    case TgsiOp::Shl: case TgsiOp::Ushr: case TgsiOp::Ishr: case TgsiOp::I2f: case TgsiOp::U2f: case TgsiOp::Ucmp: case TgsiOp::Uif:
      return true;
    default: return false;
  }
}

// ---------------------------------------------------------------- the scheduling description of an MInst

// The register range of an operand in the scheduling model; false when the operand is not a register (a constant, NULL, SCC).
bool reg_of(const Operand& o, uint8_t count, RegRange* out) {
  switch (o.kind) {
    case OperandKind::Sgpr: *out = RegRange{o.index, count, RegFile::Sgpr, RegRole::Plain}; return true;
    case OperandKind::Vgpr: *out = RegRange{o.index, count, RegFile::Vgpr, RegRole::Plain}; return true;
    case OperandKind::VccLo: *out = RegRange{sched_reg::kVcc, count, RegFile::Sgpr, RegRole::Plain}; return true;
    case OperandKind::VccHi: *out = RegRange{static_cast<uint16_t>(sched_reg::kVcc + 1), 1, RegFile::Sgpr, RegRole::Plain}; return true;
    case OperandKind::ExecLo: *out = RegRange{sched_reg::kExec, count, RegFile::Sgpr, RegRole::Plain}; return true;
    case OperandKind::ExecHi: *out = RegRange{static_cast<uint16_t>(sched_reg::kExec + 1), 1, RegFile::Sgpr, RegRole::Plain}; return true;
    case OperandKind::M0: *out = RegRange{sched_reg::kM0, 1, RegFile::Sgpr, RegRole::Plain}; return true;
    default: return false;
  }
}

[[nodiscard]] bool add_def(SchedInstr& s, const Operand& o, uint8_t count, RegRole role = RegRole::Plain) {
  RegRange r;
  if (!reg_of(o, count, &r)) return true;
  return s.add_def(r.file, r.first, r.count, role);
}
[[nodiscard]] bool add_use(SchedInstr& s, const Operand& o, uint8_t count, RegRole role = RegRole::Plain) {
  RegRange r;
  if (!reg_of(o, count, &r)) return true;
  return s.add_use(r.file, r.first, r.count, role);
}

class Describer {
 public:
  explicit Describer(bool wave64) : mask_(wave64 ? 2 : 1) {}

  [[nodiscard]] bool describe(const MInst& m, SchedInstr* s) const {
    *s = SchedInstr();
    const uint8_t w = m.wide ? 2 : 1;
    bool ok = true;
    switch (m.kind) {
      case MKind::Sop1: {
        s->cls = InstrClass::Salu;
        const Sop1 op = static_cast<Sop1>(m.op);
        const bool saveexec = op == Sop1::s_and_saveexec_b64 || op == Sop1::s_and_saveexec_b32;
        ok = add_def(*s, m.dst, w) && add_use(*s, m.src[0], w);
        if (saveexec) ok = ok && add_def(*s, exec(), w) && add_use(*s, exec(), w);
        break;
      }
      case MKind::Sop2:
        s->cls = InstrClass::Salu;
        ok = add_def(*s, m.dst, w) && add_use(*s, m.src[0], w) && add_use(*s, m.src[1], w);
        break;
      case MKind::Sopc:
        s->cls = InstrClass::Salu;
        ok = add_use(*s, m.src[0], 1) && add_use(*s, m.src[1], 1);
        break;
      case MKind::Sopp: {
        const Sopp op = static_cast<Sopp>(m.op);
        if (op == Sopp::s_nop) {
          s->cls = InstrClass::Nop;
          s->nop_states = static_cast<uint8_t>((m.imm & 0xF) + 1);
        } else {
          s->cls = InstrClass::Sopp;
          if (op == Sopp::s_endpgm) s->flags |= sched_flag::kEndpgm;
          if (op == Sopp::s_sendmsg) {
            s->flags |= sched_flag::kSendmsg;
            ok = add_use(*s, m0(), 1);
          }
        }
        break;
      }
      case MKind::Branch: {
        s->cls = InstrClass::Sopp;
        const Sopp op = static_cast<Sopp>(m.op);
        s->flags |= op == Sopp::s_branch ? sched_flag::kJump : sched_flag::kCondBranch;
        s->branch_target = m.target;
        if (op == Sopp::s_cbranch_execz || op == Sopp::s_cbranch_execnz) ok = add_use(*s, exec(), mask_);
        if (op == Sopp::s_cbranch_vccz || op == Sopp::s_cbranch_vccnz) ok = add_use(*s, vcc(), mask_);
        break;
      }
      case MKind::Smem:
        s->cls = InstrClass::Smem;
        s->flags |= sched_flag::kLoad;
        ok = add_def(*s, m.dst, m.dwords) && add_use(*s, m.src[0], 2, RegRole::Address);
        break;
      case MKind::Vop1:
      case MKind::Vop2:
      case MKind::Vopc:
      case MKind::Vop3:
        s->cls = InstrClass::Valu;
        if (m.trans) s->flags |= sched_flag::kTrans;
        ok = describe_valu(m, s);
        break;
      case MKind::Mubuf:
        s->cls = InstrClass::Vmem;
        s->flags |= m.store ? sched_flag::kStore : sched_flag::kLoad;
        s->offset = m.imm;
        if (m.store) ok = add_use(*s, m.src[2], 4, RegRole::Data);
        else ok = add_def(*s, m.dst, 4);
        ok = ok && add_use(*s, m.src[0], 1) && s->add_use(RegFile::Sgpr, static_cast<uint16_t>(m.srsrc), 4, RegRole::Address) &&
             add_use(*s, m.src[1], 1);
        break;
      case MKind::Mimg:
        s->cls = InstrClass::Vmem;
        s->flags |= sched_flag::kLoad | sched_flag::kSample;
        ok = add_def(*s, m.dst, 4) && add_use(*s, m.src[0], m.addr_count) &&
             s->add_use(RegFile::Sgpr, static_cast<uint16_t>(m.srsrc), 8, RegRole::Address) &&
             s->add_use(RegFile::Sgpr, static_cast<uint16_t>(m.ssamp), 4, RegRole::Address);
        break;
      case MKind::Exp:
        s->cls = InstrClass::Export;
        for (const Operand& o : m.exp.src) ok = ok && add_use(*s, o, 1, RegRole::Data);
        break;
      case MKind::Vintrp:
        s->cls = InstrClass::Vintrp;
        ok = add_def(*s, m.dst, 1) && add_use(*s, m.src[0], 1) && add_use(*s, m0(), 1);
        // v_interp_p2_f32 adds to the value already in its destination
        if (static_cast<Vintrp>(m.op) == Vintrp::v_interp_p2_f32) ok = ok && add_use(*s, m.dst, 1);
        break;
      case MKind::VintrpMov:
        s->cls = InstrClass::Vintrp;
        ok = add_def(*s, m.dst, 1) && add_use(*s, m0(), 1);
        break;
      case MKind::Ldsdir:
        s->cls = InstrClass::Ldsdir;
        s->flags |= sched_flag::kLoad;
        ok = add_def(*s, m.dst, 1) && add_use(*s, m0(), 1);
        break;
      case MKind::Vinterp:
        s->cls = InstrClass::Vinterp;
        ok = add_def(*s, m.dst, 1) && add_use(*s, m.src[0], 1) && add_use(*s, m.src[1], 1) && add_use(*s, m.src[2], 1);
        break;
      case MKind::Wait:
        s->cls = InstrClass::Wait;
        s->wait = m.wait;
        break;
    }
    return ok;
  }

 private:
  [[nodiscard]] bool describe_valu(const MInst& m, SchedInstr* s) const {
    bool ok = true;
    if (m.kind == MKind::Vopc) return add_def(*s, vcc(), mask_) && add_use(*s, m.src[0], 1) && add_use(*s, m.src[1], 1);
    const bool vop3_compare = m.kind == MKind::Vop3 && m.vop3.format == Format::Vopc;
    ok = add_def(*s, m.dst, vop3_compare ? mask_ : 1);
    if (m.sdst.kind != OperandKind::None) ok = ok && add_def(*s, m.sdst, mask_);
    // v_cndmask_b32 reads VCC (VOP2) or its third operand (VOP3) as a lane mask; the GFX6-8 carry-out adds write VCC (VOP2).
    bool cndmask = false, carry = false;
    if (m.kind == MKind::Vop2) {
      cndmask = static_cast<Vop2>(m.op) == Vop2::v_cndmask_b32;
      carry = static_cast<Vop2>(m.op) == Vop2::v_add_co_u32 || static_cast<Vop2>(m.op) == Vop2::v_sub_co_u32;
    } else if (m.kind == MKind::Vop3 && m.vop3.format == Format::Vop2) {
      cndmask = static_cast<Vop2>(m.vop3.index) == Vop2::v_cndmask_b32;
    }
    if (m.kind == MKind::Vop2 && cndmask) ok = ok && add_use(*s, vcc(), mask_, RegRole::LaneMask);
    if (carry) ok = ok && add_def(*s, vcc(), mask_);
    const uint32_t sources = m.kind == MKind::Vop1 ? 1u : m.kind == MKind::Vop2 ? 2u : 3u;
    for (uint32_t i = 0; i < sources && ok; ++i) {
      const bool mask_source = cndmask && m.kind == MKind::Vop3 && i == 2;
      ok = add_use(*s, m.src[i], mask_source ? mask_ : 1, mask_source ? RegRole::LaneMask : RegRole::Plain);
    }
    return ok;
  }

  uint8_t mask_;
};

// ---------------------------------------------------------------- the compiler

class Compiler {
 public:
  Compiler(allocators::IAllocator& allocator, const IsaTarget& target, const TgsiShader& shader, const TgsiCompileOptions& options,
           TgsiProgramInfo* info)
      : allocator_(allocator), t_(target), s_(shader), options_(options), info_(info), list_(allocator) {
    abi_ = tgsi_abi_for(target);
    wave64_ = abi_ == TgsiAbi::Legacy;
    gfx10_ = at_least(target, GfxLevel::Gfx10);
    gfx12_ = at_least(target, GfxLevel::Gfx12);
    // Addressable SGPRs below VCC: s0-s103 on GFX6/7, s0-s101 on GFX8/9 (102-105 are FLAT_SCRATCH and XNACK_MASK), s0-s105 from GFX10.
    sgpr_limit_ = below(target, GfxLevel::Gfx8) ? 104u : below(target, GfxLevel::Gfx10) ? 102u : 106u;
    const IsaLimits lim = limits(target);
    if (lim.max_sgprs_per_wave != 0 && lim.max_sgprs_per_wave < sgpr_limit_) sgpr_limit_ = lim.max_sgprs_per_wave;
  }

  TgsiCompileResult run(List<uint32_t>& code);

 private:
  // ---- errors
  bool fail(TgsiCompileStatus status, const char* why) {
    if (status_ == TgsiCompileStatus::Ok) {
      status_ = status;
      message_ = why;
      line_ = current_line_;
    }
    return false;
  }
  bool unsupported(const char* why) { return fail(TgsiCompileStatus::Unsupported, why); }
  bool ok() const { return status_ == TgsiCompileStatus::Ok; }

  // ---- registers
  uint32_t temp_reg(uint32_t index, uint32_t comp) const { return temp_base_ + 4 * temp_slot_[index] + comp; }
  uint32_t in_reg(uint32_t index, uint32_t comp) const { return in_base_ + 4 * index + comp; }
  uint32_t out_reg(uint32_t index, uint32_t comp) const { return out_base_ + 4 * index + comp; }
  uint32_t scratch() {
    if (scratch_used_ >= kScratchVgprs) [[unlikely]] {
      fail(TgsiCompileStatus::TooLarge, "an instruction needs too many intermediate registers");
      return scratch_base_;
    }
    return scratch_base_ + scratch_used_++;
  }
  bool alloc_sgpr(uint32_t count, uint32_t align, uint32_t* out) {
    sgpr_next_ = (sgpr_next_ + align - 1) / align * align;
    if (count > sgpr_limit_ || sgpr_next_ > sgpr_limit_ - count) [[unlikely]] return fail(TgsiCompileStatus::TooLarge, "out of scalar registers");
    *out = sgpr_next_;
    sgpr_next_ += count;
    return true;
  }
  bool alloc_mask(uint32_t* out) { return alloc_sgpr(wave64_ ? 2 : 1, wave64_ ? 2 : 1, out); }

  // ---- the instruction list
  uint32_t here() const { return static_cast<uint32_t>(list_.count()); }
  void push(const MInst& m) {
    if (!ok()) return;
    if (!list_.push_back(m)) [[unlikely]] fail(TgsiCompileStatus::OutOfMemory, "out of memory");
  }
  void sop1(Sop1 op, const Operand& d, const Operand& a, bool wide = false) {
    MInst m;
    m.kind = MKind::Sop1;
    m.op = static_cast<uint16_t>(op);
    m.dst = d;
    m.src[0] = a;
    m.wide = wide;
    push(m);
  }
  void sop2(Sop2 op, const Operand& d, const Operand& a, const Operand& b, bool wide = false) {
    MInst m;
    m.kind = MKind::Sop2;
    m.op = static_cast<uint16_t>(op);
    m.dst = d;
    m.src[0] = a;
    m.src[1] = b;
    m.wide = wide;
    push(m);
  }
  void sopc(Sopc op, const Operand& a, const Operand& b) {
    MInst m;
    m.kind = MKind::Sopc;
    m.op = static_cast<uint16_t>(op);
    m.src[0] = a;
    m.src[1] = b;
    push(m);
  }
  void sopp(Sopp op, uint32_t imm = 0) {
    MInst m;
    m.kind = MKind::Sopp;
    m.op = static_cast<uint16_t>(op);
    m.imm = imm;
    push(m);
  }
  // A forward branch: patch() sets its target to the next instruction pushed.
  uint32_t branch(Sopp op) {
    MInst m;
    m.kind = MKind::Branch;
    m.op = static_cast<uint16_t>(op);
    const uint32_t at = here();
    push(m);
    return at;
  }
  void patch(uint32_t at) {
    if (MInst* m = list_.get(at)) m->target = here();
  }
  void wait(const WaitCounts& counts) {
    MInst m;
    m.kind = MKind::Wait;
    m.wait = counts;
    push(m);
  }
  void smem_load(uint32_t dwords, uint32_t sdst, uint32_t sbase, uint32_t offset) {
    MInst m;
    m.kind = MKind::Smem;
    m.op = static_cast<uint16_t>(dwords == 8 ? Smem::s_load_dwordx8 : Smem::s_load_dwordx4);
    m.dwords = static_cast<uint8_t>(dwords);
    m.dst = sgpr(sdst);
    m.src[0] = sgpr(sbase);
    m.imm = offset;
    push(m);
  }

  // lane masks: the _b64 forms on the EXEC pair in wave64, the _b32 forms on EXEC_LO in wave32 (6.3)
  void mask_mov(const Operand& d, const Operand& a) { sop1(wave64_ ? Sop1::s_mov_b64 : Sop1::s_mov_b32, d, a, wave64_); }
  void mask_wqm(const Operand& d, const Operand& a) { sop1(wave64_ ? Sop1::s_wqm_b64 : Sop1::s_wqm_b32, d, a, wave64_); }
  void mask_saveexec(const Operand& d, const Operand& a) { sop1(wave64_ ? Sop1::s_and_saveexec_b64 : Sop1::s_and_saveexec_b32, d, a, wave64_); }
  void mask_and(const Operand& d, const Operand& a, const Operand& b) { sop2(wave64_ ? Sop2::s_and_b64 : Sop2::s_and_b32, d, a, b, wave64_); }
  void mask_or(const Operand& d, const Operand& a, const Operand& b) { sop2(wave64_ ? Sop2::s_or_b64 : Sop2::s_or_b32, d, a, b, wave64_); }
  void mask_andn2(const Operand& d, const Operand& a, const Operand& b) {
    sop2(wave64_ ? Sop2::s_andn2_b64 : Sop2::s_andn2_b32, d, a, b, wave64_);
  }

  // ---- VALU emitters
  Val constant(uint32_t bits, bool float_op) const {
    Val v;
    const Optional<Operand> c = inline_constant(t_, bits, OperandSize::Bits32, float_op);
    v.op = c.has_value() ? *c : literal(bits);
    return v;
  }
  static Val vreg(uint32_t r) {
    Val v;
    v.op = vgpr(r);
    return v;
  }
  void raw_vop1(Vop1 op, uint32_t d, const Operand& a) {
    MInst m;
    m.kind = MKind::Vop1;
    m.op = static_cast<uint16_t>(op);
    m.dst = vgpr(d);
    m.src[0] = a;
    m.trans = transcendental(op);
    push(m);
  }
  void raw_vop2(Vop2 op, uint32_t d, const Operand& a, const Operand& b) {
    MInst m;
    m.kind = MKind::Vop2;
    m.op = static_cast<uint16_t>(op);
    m.dst = vgpr(d);
    m.src[0] = a;
    m.src[1] = b;
    push(m);
  }
  void raw_vop3(Vop3Opcode op, const Operand& d, const Val* srcs, uint32_t n, bool clamp, const Operand& sdst = Operand(), bool trans = false) {
    MInst m;
    m.kind = MKind::Vop3;
    m.vop3 = op;
    m.dst = d;
    m.sdst = sdst;
    m.trans = trans;
    for (uint32_t i = 0; i < n; ++i) {
      m.src[i] = srcs[i].op;
      if (srcs[i].neg) m.mods.neg = static_cast<uint8_t>(m.mods.neg | (1u << i));
      if (srcs[i].abs) m.mods.abs = static_cast<uint8_t>(m.mods.abs | (1u << i));
    }
    m.mods.clamp = clamp;
    push(m);
  }
  // A VGPR holding the value of `v` (its modifiers stay with it).
  void to_vgpr(Val* v) {
    const uint32_t r = scratch();
    raw_vop1(Vop1::v_mov_b32, r, v->op);
    v->op = vgpr(r);
  }
  // The operands of one VOP3 instruction made legal: at most one scalar value (an SGPR or a literal; the constant-bus limit is not in the
  // document, so the strictest one is kept on every level), and no literal before GFX10 (5.2.3). `bus` is a scalar the instruction
  // already reads (the lane mask of v_cndmask), or None.
  void legalize(Val* v, uint32_t n, const Operand& bus = Operand()) {
    Operand used = bus;
    bool have = bus.kind != OperandKind::None;
    for (uint32_t i = 0; i < n; ++i) {
      const OperandKind k = v[i].op.kind;
      const bool literal = k == OperandKind::Literal;
      if (!literal && !is_scalar_register(k)) continue;
      bool move = literal && !gfx10_;
      if (!move) {
        if (!have) {
          used = v[i].op;
          have = true;
        } else if (!same_scalar(used, v[i].op)) {
          move = true;
        }
      }
      if (move) to_vgpr(&v[i]);
    }
  }
  void vop1(Vop1 op, uint32_t d, Val a) {
    if (!has_mods(a)) {
      raw_vop1(op, d, a.op);
      return;
    }
    legalize(&a, 1);
    raw_vop3(vop3_op(op), vgpr(d), &a, 1, false, Operand(), transcendental(op));
  }
  void vop2(Vop2 op, uint32_t d, Val a, Val b, bool commutative) {
    if (!has_mods(a) && !has_mods(b)) {
      if (is_vgpr(b)) {
        raw_vop2(op, d, a.op, b.op);
        return;
      }
      if (commutative && is_vgpr(a)) {
        raw_vop2(op, d, b.op, a.op);
        return;
      }
    }
    Val v[2] = {a, b};
    legalize(v, 2);
    raw_vop3(vop3_op(op), vgpr(d), v, 2, false);
  }
  void vop3(Vop3 op, uint32_t d, Val a, Val b, Val c) {
    Val v[3] = {a, b, c};
    legalize(v, 3);
    raw_vop3(vop3_op(op), vgpr(d), v, 3, false);
  }
  void vop3_two(Vop3 op, uint32_t d, Val a, Val b) {
    Val v[2] = {a, b};
    legalize(v, 2);
    raw_vop3(vop3_op(op), vgpr(d), v, 2, false);
  }
  // A comparison into the lane mask `mask` (VCC or an SGPR / pair).
  void compare(Vopc op, const Operand& mask, Val a, Val b) {
    if (mask.kind == OperandKind::VccLo && !has_mods(a) && !has_mods(b) && is_vgpr(b)) {
      MInst m;
      m.kind = MKind::Vopc;
      m.op = static_cast<uint16_t>(op);
      m.src[0] = a.op;
      m.src[1] = b.op;
      push(m);
      return;
    }
    Val v[2] = {a, b};
    legalize(v, 2);
    raw_vop3(vop3_op(op), mask, v, 2, false);
  }
  // d = mask ? if_true : if_false
  void select(uint32_t d, Val if_false, Val if_true, const Operand& mask) {
    if (mask.kind == OperandKind::VccLo && !has_mods(if_false) && !has_mods(if_true) && is_vgpr(if_true)) {
      raw_vop2(Vop2::v_cndmask_b32, d, if_false.op, if_true.op);
      return;
    }
    Val v[3] = {if_false, if_true, Val()};
    // (the mask takes the constant bus: both values must be VGPRs or inline constants)
    for (uint32_t i = 0; i < 2; ++i) {
      const OperandKind k = v[i].op.kind;
      if (k == OperandKind::Literal || is_scalar_register(k)) to_vgpr(&v[i]);
    }
    v[2].op = mask;
    raw_vop3(vop3_op(Vop2::v_cndmask_b32), vgpr(d), v, 3, false);
  }
  void set_bool(uint32_t d, Vopc op, Val a, Val b) {
    compare(op, vcc(), a, b);
    select(d, constant(kF32Zero, true), constant(kF32One, true), vcc());
  }
  void set_mask(uint32_t d, Vopc op, Val a, Val b) {
    compare(op, vcc(), a, b);
    select(d, constant(0, false), constant(0xFFFFFFFFu, false), vcc());
  }
  // v_mov with modifiers: max(x, x) applies them (as the in-tree compilers do)
  void move(uint32_t d, Val a) {
    if (!has_mods(a)) {
      raw_vop1(Vop1::v_mov_b32, d, a.op);
      return;
    }
    Val v[2] = {a, a};
    legalize(v, 2);
    raw_vop3(vop3_op(Vop2::v_max_f32), vgpr(d), v, 2, false);
  }
  void clamp01(uint32_t d) {
    const Val v[2] = {vreg(d), vreg(d)};
    raw_vop3(vop3_op(Vop2::v_max_f32), vgpr(d), v, 2, true);
  }
  Vop3 mad() const { return abi_ == TgsiAbi::Legacy ? Vop3::v_mad_f32 : Vop3::v_fma_f32; }
  // Integer addition and subtraction: GFX6-8 have only the carry-out forms (VCC, or the VOP3b scalar destination), GFX9+ the plain ones.
  bool carry_adds() const { return below(t_, GfxLevel::Gfx9); }
  void iadd(uint32_t d, Val a, Val b) {
    const Vop2 op = carry_adds() ? Vop2::v_add_co_u32 : Vop2::v_add_u32;
    if (is_vgpr(b)) return raw_vop2(op, d, a.op, b.op);
    if (is_vgpr(a)) return raw_vop2(op, d, b.op, a.op);
    Val v[2] = {a, b};
    legalize(v, 2);
    raw_vop3(vop3_op(op), vgpr(d), v, 2, false, carry_adds() ? vcc() : Operand());
  }
  void isub(uint32_t d, Val a, Val b) {
    const Vop2 op = carry_adds() ? Vop2::v_sub_co_u32 : Vop2::v_sub_u32;
    if (is_vgpr(b)) return raw_vop2(op, d, a.op, b.op);
    Val v[2] = {a, b};
    legalize(v, 2);
    raw_vop3(vop3_op(op), vgpr(d), v, 2, false, carry_adds() ? vcc() : Operand());
  }

  // ---- TGSI operands
  uint32_t imm_bits(uint32_t index, uint32_t comp) const {
    // (the parsed form keeps immediates as floats; their bytes are read, never their values)
    struct Bits {
      uint32_t word[4];
    };
    static_assert(sizeof(Bits) == sizeof(gcn::TgsiImmediate), "an immediate is four 32-bit words");
    const gcn::TgsiImmediate* imm = s_.immediates.get(index);
    if (imm == nullptr) [[unlikely]] return 0;
    return __builtin_bit_cast(Bits, *imm).word[comp & 3];
  }
  // Source `s`, component `comp`. Float sources keep negate / abs as modifiers (folded into an immediate's sign bit); integer sources
  // get the integer operations (0 - x, max(x, 0 - x)) applied.
  Val operand(const TgsiSrc& s, uint32_t comp, bool float_op) {
    const uint32_t sw = s.swizzle[comp & 3] & 3u;
    Val v;
    switch (s.file) {
      case TgsiFile::Temp: v.op = vgpr(temp_reg(s.index, sw)); break;
      case TgsiFile::In: v.op = vgpr(in_reg(s.index, sw)); break;
      case TgsiFile::Const: v.op = sgpr(const_sgpr_[s.index] + sw); break;
      case TgsiFile::Imm: {
        uint32_t bits = imm_bits(s.index, sw);
        if (float_op) {
          if (s.absolute) bits &= ~kSignBit;
          if (s.negate) bits ^= kSignBit;
        } else {
          if (s.absolute && (bits & kSignBit) != 0) bits = 0u - bits;
          if (s.negate) bits = 0u - bits;
        }
        return constant(bits, float_op);
      }
      default:
        unsupported("a source that is not a register");
        return v;
    }
    if (float_op) {
      v.neg = s.negate;
      v.abs = s.absolute;
      return v;
    }
    if (s.absolute) {
      const uint32_t n = scratch(), r = scratch();
      isub(n, constant(0, false), v);
      vop2(Vop2::v_max_i32, r, v, vreg(n), true);
      v.op = vgpr(r);
    }
    if (s.negate) {
      const uint32_t r = scratch();
      isub(r, constant(0, false), v);
      v.op = vgpr(r);
    }
    return v;
  }

  // ---- destinations
  void begin_dest(const TgsiInst& i) {
    staged_ = false;
    if (popcount4(i.dst.mask) < 2) return;
    for (uint32_t k = 0; k < i.src_count; ++k)
      if (i.src[k].file == i.dst.file && i.src[k].index == i.dst.index) staged_ = true;
  }
  uint32_t final_reg(const TgsiInst& i, uint32_t comp) const {
    return i.dst.file == TgsiFile::Out ? out_reg(i.dst.index, comp) : temp_reg(i.dst.index, comp);
  }
  uint32_t dreg(const TgsiInst& i, uint32_t comp) const { return staged_ ? stage_base_ + comp : final_reg(i, comp); }
  void finish_dest(const TgsiInst& i) {
    for (uint32_t comp = 0; comp < 4; ++comp) {
      if (((i.dst.mask >> comp) & 1u) == 0) continue;
      if (i.dst.saturate) clamp01(dreg(i, comp));
      if (staged_) raw_vop1(Vop1::v_mov_b32, final_reg(i, comp), vgpr(dreg(i, comp)));
    }
    staged_ = false;
  }

  // ---- WQM and the live mask of a pixel shader
  void exec_to_live_quads() {
    mask_wqm(sgpr(mask_b_), sgpr(live_));
    mask_and(exec(), exec(), sgpr(mask_b_));
  }

  WaitCounts vmem_loads_done() const {
    WaitCounts w;
    if (gfx12_) {
      w.load = 0;
      w.sample = 0;
    } else {
      w.vm = 0;
    }
    return w;
  }
  WaitCounts stores_done() const {
    WaitCounts w;
    if (gfx12_) w.store = 0;
    else if (gfx10_) w.vs = 0;
    else w.vm = 0;
    return w;
  }

  bool analyze();
  bool layout();
  bool prologue_vertex();
  bool prologue_ngg();
  bool prologue_fragment();
  bool body();
  bool instruction(const TgsiInst& i);
  bool componentwise(const TgsiInst& i);
  bool scalar(const TgsiInst& i);
  bool dot(const TgsiInst& i, uint32_t n);
  bool cross(const TgsiInst& i);
  bool tex(const TgsiInst& i);
  bool kill(const TgsiInst& i);
  bool control(const TgsiInst& i);
  bool epilogue_vertex();
  bool epilogue_fragment();
  void export_priority_after();
  bool schedule_and_assemble(List<uint32_t>& code);

  allocators::IAllocator& allocator_;
  IsaTarget t_;
  const TgsiShader& s_;
  TgsiCompileOptions options_;
  TgsiProgramInfo* info_;
  List<MInst> list_;
  TgsiCompileStatus status_ = TgsiCompileStatus::Ok;
  const char* message_ = "";
  uint32_t line_ = 0, current_line_ = 0;

  TgsiAbi abi_ = TgsiAbi::Legacy;
  bool wave64_ = true, gfx10_ = false, gfx12_ = false;
  uint32_t sgpr_limit_ = 102;

  // analysis
  bool in_used_[TgsiShader::kMaxInputs] = {};
  bool temp_used_[TgsiShader::kMaxTemps] = {};
  uint32_t temp_slot_[TgsiShader::kMaxTemps] = {};
  uint32_t temps_used_ = 0;
  bool const_used_[TgsiShader::kMaxConsts] = {};
  bool sampler_used_[TgsiShader::kMaxSamplers] = {};
  bool uses_kill_ = false, wqm_body_ = false, shared_descriptors_ = false;
  uint32_t max_depth_ = 0;
  // inputs that are system values
  bool vs_vertex_id_ = false, vs_instance_id_ = false, ps_position_ = false, ps_face_ = false;

  // registers
  uint32_t sgpr_next_ = 0;
  uint32_t const_base_ = 0, table_base_ = 0;
  uint32_t const_sgpr_[TgsiShader::kMaxConsts] = {};
  uint32_t vbuf_sgpr_[TgsiShader::kMaxInputs] = {};
  uint32_t image_sgpr_[TgsiShader::kMaxSamplers] = {}, sampler_sgpr_[TgsiShader::kMaxSamplers] = {};
  uint32_t mask_a_ = 0, mask_b_ = 0, live_ = 0;
  uint32_t cf_save_[tgsi_abi::kMaxIfDepth] = {}, cf_then_[tgsi_abi::kMaxIfDepth] = {};
  uint32_t ngg_all_ = 0, ngg_es_ = 0, ngg_tmp_ = 0;
  uint32_t in_base_ = 0, temp_base_ = 0, out_base_ = 0, scratch_base_ = 0, stage_base_ = 0, vgpr_total_ = 0;
  uint32_t scratch_used_ = 0;
  bool staged_ = false;
  // system VGPRs
  uint32_t vertex_id_vgpr_ = 0, instance_id_vgpr_ = 0, lane_vgpr_ = 0, index_vgpr_ = 0, prim_vgpr_ = 0;
  uint32_t ps_pos_vgpr_ = 0, ps_face_vgpr_ = 0;
  uint32_t skip_es_ = 0;

  struct Branch {
    uint32_t if_branch = 0, else_branch = 0, save = 0, then = 0;
    bool has_else = false;
  };
  Branch stack_[tgsi_abi::kMaxIfDepth] = {};
  uint32_t depth_ = 0;
};

// ---------------------------------------------------------------- analysis and register layout

bool Compiler::analyze() {
  if (s_.temps > TgsiShader::kMaxTemps || s_.inputs > TgsiShader::kMaxInputs || s_.outputs > TgsiShader::kMaxOutputs) [[unlikely]]
    return unsupported("more registers declared than the parsed form allows");
  uint32_t depth = 0;
  for (const TgsiInst& i : s_.instructions) {
    current_line_ = i.line;
    if (i.src_count > 3) [[unlikely]] return unsupported("an instruction with more than three sources");
    for (uint32_t k = 0; k < i.src_count; ++k) {
      const TgsiSrc& src = i.src[k];
      switch (src.file) {
        case TgsiFile::In:
          if (src.index >= s_.inputs) [[unlikely]] return unsupported("an input that is not declared");
          in_used_[src.index] = true;
          break;
        case TgsiFile::Const:
          if (src.index >= TgsiShader::kMaxConsts) [[unlikely]] return unsupported("a constant row out of range");
          const_used_[src.index] = true;
          if (static_cast<uint32_t>(src.index) + 1u > info_->const_rows) info_->const_rows = static_cast<uint32_t>(src.index) + 1u;
          break;
        case TgsiFile::Temp:
          if (src.index >= s_.temps) [[unlikely]] return unsupported("a temporary that is not declared");
          temp_used_[src.index] = true;
          break;
        case TgsiFile::Imm:
          if (src.index >= s_.immediates.count()) [[unlikely]] return unsupported("an immediate that is not declared");
          break;
        case TgsiFile::Out:
          [[unlikely]] return unsupported("an output read as a source");
        case TgsiFile::None:
          [[unlikely]] return unsupported("a source that is not a register");
      }
    }
    const bool writes = i.op != TgsiOp::Kill && i.op != TgsiOp::KillIf && i.op != TgsiOp::If && i.op != TgsiOp::Uif && i.op != TgsiOp::Else &&
                        i.op != TgsiOp::EndIf && i.op != TgsiOp::End;
    if (writes) {
      if (i.dst.file == TgsiFile::Temp) {
        if (i.dst.index >= s_.temps) [[unlikely]] return unsupported("a temporary that is not declared");
        temp_used_[i.dst.index] = true;
      } else if (i.dst.file == TgsiFile::Out) {
        if (i.dst.index >= s_.outputs) [[unlikely]] return unsupported("an output that is not declared");
      } else [[unlikely]] {
        return unsupported("a destination that is not a temporary or an output");
      }
    }
    switch (i.op) {
      case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl:
        if (!s_.fragment) [[unlikely]] return unsupported("texture sampling in a vertex shader (no derivatives there)");
        if (i.sampler >= tgsi_abi::kMaxSamplers) [[unlikely]] return unsupported("a sampler index out of range");
        if (s_.sampler_target[i.sampler] == TgsiShader::kTargetCubeArray && i.op != TgsiOp::Tex) [[unlikely]]
          return unsupported("a cube array takes TEX only (its layer is the fourth coordinate: no room for a bias or lod)");
        sampler_used_[i.sampler] = true;
        break;
      case TgsiOp::Kill: case TgsiOp::KillIf:
        if (!s_.fragment) [[unlikely]] return unsupported("discard in a vertex shader");
        uses_kill_ = true;
        break;
      case TgsiOp::If: case TgsiOp::Uif:
        if (++depth > tgsi_abi::kMaxIfDepth) [[unlikely]] return unsupported("IF nested too deeply");
        if (depth > max_depth_) max_depth_ = depth;
        break;
      case TgsiOp::EndIf:
        if (depth == 0) [[unlikely]] return unsupported("ENDIF without IF");
        --depth;
        break;
      default: break;
    }
  }
  current_line_ = 0;
  if (depth != 0) [[unlikely]] return unsupported("IF without ENDIF");
  for (uint32_t k = 0; k < s_.inputs; ++k) {
    if (!in_used_[k]) continue;
    const TgsiSemantic sem = s_.input_semantic[k];
    if (s_.fragment) {
      if (sem == TgsiSemantic::Position) ps_position_ = true;
      else if (sem == TgsiSemantic::Face) ps_face_ = true;
      else if (sem == TgsiSemantic::VertexId || sem == TgsiSemantic::Instance) [[unlikely]]
        return unsupported("a vertex ID or instance ID input in a pixel shader");
    } else {
      if (sem == TgsiSemantic::VertexId) vs_vertex_id_ = true;
      else if (sem == TgsiSemantic::Instance) vs_instance_id_ = true;
      else if (k >= tgsi_abi::kMaxAttributes) [[unlikely]] return fail(TgsiCompileStatus::TooLarge, "more than 16 vertex attributes");
    }
  }
  for (uint32_t k = 0; k < s_.temps; ++k)
    if (temp_used_[k]) temp_slot_[k] = temps_used_++;
  return true;
}

bool Compiler::layout() {
  info_->abi = abi_;
  info_->fragment = s_.fragment;
  info_->wave_size = wave64_ ? 64 : 32;
  const bool ngg_vs = abi_ == TgsiAbi::Ngg && !s_.fragment;
  // Scalar registers: the ABI's, then the constants, the descriptors and the masks.
  if (abi_ == TgsiAbi::Legacy) {
    const_base_ = tgsi_abi::kLegacyConstSgpr;
    table_base_ = tgsi_abi::kLegacyTableSgpr;
    info_->user_sgprs = tgsi_abi::kLegacyUserSgprs;
    sgpr_next_ = s_.fragment ? tgsi_abi::kLegacyPrimMaskSgpr + 1 : tgsi_abi::kLegacyUserSgprs;
  } else if (ngg_vs) {
    const_base_ = tgsi_abi::kNggVsConstSgpr;
    table_base_ = tgsi_abi::kNggVsTableSgpr;
    info_->user_sgprs = tgsi_abi::kNggVsUserSgprs;
    sgpr_next_ = tgsi_abi::kNggVsAttrRingSgpr + 4;
  } else {
    const_base_ = tgsi_abi::kNggPsConstSgpr;
    table_base_ = tgsi_abi::kNggPsTableSgpr;
    info_->user_sgprs = tgsi_abi::kNggPsUserSgprs;
    sgpr_next_ = tgsi_abi::kNggPsPrimMaskSgpr + 1;
  }
  // (the launch tables of the unit agree with the ABI: checked once here rather than assumed)
  {
    SgprLayout sl;
    LaunchOptions lo;
    lo.user_sgprs = static_cast<uint8_t>(info_->user_sgprs);
    const LaunchStage stage = s_.fragment ? LaunchStage::Ps : ngg_vs ? LaunchStage::MergedGs : LaunchStage::LegacyVs;
    if (launch_sgprs(t_, stage, lo, &sl) != ProgramStatus::Ok) [[unlikely]] return unsupported("the level has no such shader stage");
    if (s_.fragment) {
      const Optional<uint8_t> pm = sl.find(SysSgpr::PrimMask);
      if (!pm.has_value() || *pm != (abi_ == TgsiAbi::Legacy ? tgsi_abi::kLegacyPrimMaskSgpr : tgsi_abi::kNggPsPrimMaskSgpr)) [[unlikely]]
        return unsupported("the pixel shader's primitive mask is not where the ABI expects it");
    } else if (ngg_vs) {
      const Optional<uint8_t> tg = sl.find(SysSgpr::GsTgInfo), wi = sl.find(SysSgpr::MergedWaveInfo), ao = sl.find(SysSgpr::AttrRingOffset);
      if (!tg.has_value() || !wi.has_value() || !ao.has_value() || *tg != tgsi_abi::kNggVsGsTgInfoSgpr || *wi != tgsi_abi::kNggVsWaveInfoSgpr ||
          *ao != tgsi_abi::kNggVsAttrOffsetSgpr || sl.user_base != tgsi_abi::kNggVsConstSgpr) [[unlikely]]
        return unsupported("the NGG system SGPRs are not where the ABI expects them");
    }
  }
  for (uint32_t r = 0; r < TgsiShader::kMaxConsts; ++r)
    if (const_used_[r] && !alloc_sgpr(4, 4, &const_sgpr_[r])) [[unlikely]] return false;
  if (!s_.fragment) {
    uint32_t used = 0, shared = 0;
    for (uint32_t k = 0; k < s_.inputs; ++k) used += (in_used_[k] && s_.input_semantic[k] != TgsiSemantic::VertexId && s_.input_semantic[k] != TgsiSemantic::Instance) ? 1u : 0u;
    shared_descriptors_ = used > kOwnAttributes;
    if (shared_descriptors_ && !alloc_sgpr(4, 4, &shared)) [[unlikely]] return false;
    for (uint32_t k = 0; k < s_.inputs; ++k) {
      if (!in_used_[k] || s_.input_semantic[k] == TgsiSemantic::VertexId || s_.input_semantic[k] == TgsiSemantic::Instance) continue;
      if (shared_descriptors_) vbuf_sgpr_[k] = shared;
      else if (!alloc_sgpr(4, 4, &vbuf_sgpr_[k])) [[unlikely]] return false;
      info_->attributes_used |= 1u << k;
    }
    if (ngg_vs && (!alloc_sgpr(1, 1, &ngg_all_) || !alloc_sgpr(1, 1, &ngg_es_) || !alloc_sgpr(2, 1, &ngg_tmp_))) [[unlikely]] return false;
  } else {
    uint32_t used = 0, shared_image = 0, shared_sampler = 0;
    for (const bool u : sampler_used_) used += u ? 1u : 0u;
    shared_descriptors_ = used > kOwnSamplers;
    if (shared_descriptors_ && (!alloc_sgpr(8, 4, &shared_image) || !alloc_sgpr(4, 4, &shared_sampler))) [[unlikely]] return false;
    for (uint32_t k = 0; k < tgsi_abi::kMaxSamplers; ++k) {
      if (!sampler_used_[k]) continue;
      if (shared_descriptors_) {
        image_sgpr_[k] = shared_image;
        sampler_sgpr_[k] = shared_sampler;
      } else if (!alloc_sgpr(8, 4, &image_sgpr_[k]) || !alloc_sgpr(4, 4, &sampler_sgpr_[k])) [[unlikely]] {
        return false;
      }
      info_->samplers_used |= 1u << k;
    }
    wqm_body_ = info_->samplers_used != 0;
    if ((uses_kill_ || wqm_body_) && !alloc_mask(&live_)) [[unlikely]] return false;
  }
  if (!alloc_mask(&mask_a_) || !alloc_mask(&mask_b_)) [[unlikely]] return false;
  for (uint32_t d = 0; d < max_depth_; ++d)
    if (!alloc_mask(&cf_save_[d]) || !alloc_mask(&cf_then_[d])) [[unlikely]] return false;

  // Vector registers: the hardware's (11.2), then the TGSI registers, then scratch.
  uint32_t at = 0;
  if (s_.fragment) {
    uint32_t ena = tgsi_abi::kPsInputPerspCenter;
    at = 2;   // i, j at the pixel centre
    if (ps_position_) {
      ena |= tgsi_abi::kPsInputPosX | tgsi_abi::kPsInputPosY | tgsi_abi::kPsInputPosZ | tgsi_abi::kPsInputPosW;
      ps_pos_vgpr_ = at;
      at += 4;
    }
    if (ps_face_) {
      ena |= tgsi_abi::kPsInputFrontFace;
      ps_face_vgpr_ = at;
      at += 1;
    }
    info_->ps_input_ena = ena;
  } else {
    VgprOptions vo;
    vo.hw = ngg_vs ? HwStage::Gs : HwStage::Vs;
    vo.ngg = ngg_vs;
    // (the whole row of the stage: the largest VGPR_COMP_CNT it takes; the program states the one it needs in vgpr_comp_cnt)
    VgprLayout layout;
    bool have_layout = false;
    for (uint32_t cnt = 4; cnt-- > 0 && !have_layout;) {
      vo.comp_cnt = static_cast<uint8_t>(cnt);
      const Optional<VgprLayout> row = launch_vgprs(t_, VgprStage::Vertex, vo);
      if (row.has_value()) {
        layout = *row;
        have_layout = true;
      }
    }
    if (!have_layout) [[unlikely]] return unsupported("the level has no vertex stage for this ABI");
    const VgprLayout* lv = &layout;
    bool found_vertex = false, found_instance = false;
    uint32_t last = 0;
    for (uint32_t k = 0; k < lv->count && k < 8; ++k) {
      if (lv->v[k] == SysVgpr::VertexId) {
        vertex_id_vgpr_ = lv->base + k;
        found_vertex = true;
      } else if (lv->v[k] == SysVgpr::InstanceId) {
        instance_id_vgpr_ = lv->base + k;
        found_instance = true;
        if (vs_instance_id_) last = k;
      }
    }
    if (!found_vertex || (vs_instance_id_ && !found_instance)) [[unlikely]] return unsupported("the level's vertex stage lacks the vertex or instance ID");
    info_->vgpr_comp_cnt = last;
    at = lv->base + lv->count;
    if (ngg_vs) {
      if (gfx12_) {
        VgprOptions go;
        go.hw = HwStage::Gs;
        go.comp_cnt = 0;
        const Optional<VgprLayout> gv = launch_vgprs(t_, VgprStage::Gs, go);
        if (!gv.has_value() || gv->v[0] != SysVgpr::VtxOffsets012) [[unlikely]] return unsupported("the GFX12 GS inputs are not as the ABI expects");
      } else {
        VgprOptions go;
        go.hw = HwStage::Gs;
        go.ngg_passthrough = true;
        go.comp_cnt = 0;
        const Optional<VgprLayout> gv = launch_vgprs(t_, VgprStage::Gs, go);
        if (!gv.has_value() || gv->v[0] != SysVgpr::NggPrimExport) [[unlikely]] return unsupported("the level has no NGG passthrough");
      }
      lane_vgpr_ = at++;
      index_vgpr_ = at++;
      prim_vgpr_ = at++;
    }
  }
  in_base_ = at;
  at += 4 * s_.inputs;
  temp_base_ = at;
  at += 4 * temps_used_;
  out_base_ = at;
  at += 4 * s_.outputs;
  scratch_base_ = at;
  at += kScratchVgprs;
  stage_base_ = at;
  at += kStageVgprs;
  vgpr_total_ = at;
  if (vgpr_total_ > kMaxVgprs) [[unlikely]] return fail(TgsiCompileStatus::TooLarge, "out of vector registers");
  return true;
}

// ---------------------------------------------------------------- prologues

bool Compiler::prologue_vertex() {
  bool loaded = false;
  for (uint32_t r = 0; r < TgsiShader::kMaxConsts; ++r)
    if (const_used_[r]) smem_load(4, const_sgpr_[r], const_base_, r * 16);
  for (uint32_t k = 0; k < s_.inputs; ++k) {
    if ((info_->attributes_used >> k & 1u) == 0) continue;
    if (shared_descriptors_) {   // (the one set of registers: this input's descriptor, its fetch, done before the next replaces it)
      smem_load(4, vbuf_sgpr_[k], table_base_, k * tgsi_abi::kVertexBufferBytes);
    } else if (!loaded) {
      for (uint32_t j = 0; j < s_.inputs; ++j)
        if ((info_->attributes_used >> j & 1u) != 0) smem_load(4, vbuf_sgpr_[j], table_base_, j * tgsi_abi::kVertexBufferBytes);
      loaded = true;
    }
    MInst m;
    m.kind = MKind::Mubuf;
    m.op = static_cast<uint16_t>(Mubuf::buffer_load_format_xyzw);
    m.dst = vgpr(in_reg(k, 0));
    m.src[0] = vgpr(vertex_id_vgpr_);
    m.srsrc = vbuf_sgpr_[k];
    m.idxen = true;
    push(m);
    if (shared_descriptors_) wait(vmem_loads_done());
  }
  // the system-value inputs: the ID in every component
  for (uint32_t k = 0; k < s_.inputs; ++k) {
    if (!in_used_[k]) continue;
    const TgsiSemantic sem = s_.input_semantic[k];
    if (sem != TgsiSemantic::VertexId && sem != TgsiSemantic::Instance) continue;
    const uint32_t from = sem == TgsiSemantic::VertexId ? vertex_id_vgpr_ : instance_id_vgpr_;
    for (uint32_t c = 0; c < 4; ++c) raw_vop1(Vop1::v_mov_b32, in_reg(k, c), vgpr(from));
  }
  return ok();
}

// The NGG part in front of the vertex shader (11.6): GS_ALLOC_REQ from the subgroup's first wave, the primitive export by the lanes below
// the primitive count, then only the ES lanes (below the vertex count) go on; a wave without any skips to the end.
bool Compiler::prologue_ngg() {
  using namespace tgsi_abi;
  if (export_priority_required(t_)) sopp(Sopp::s_setprio, 2);
  // The hardware does not set EXEC for an NGG wave (the in-tree GFX11 compiler saw it start with one lane): every lane starts, the
  // counts in merged_wave_info choose.
  sop1(Sop1::s_mov_b32, exec(), inline_int(-1));
  sop1(Sop1::s_mov_b32, sgpr(ngg_all_), exec());
  // GS_ALLOC_REQ (5.5, 11.6): the first wave of the subgroup (merged_wave_info [27:24] = 0) sends the subgroup's vertex and primitive
  // counts from gs_tg_info ([20:12], [30:22]) in M0 ([10:0], [22:12]).
  const Optional<uint16_t> alloc = sendmsg_imm(t_, static_cast<uint32_t>(Message::GsAllocReq));
  if (!alloc.has_value()) [[unlikely]] return unsupported("the level has no GS_ALLOC_REQ message");
  sop2(Sop2::s_bfe_u32, sgpr(ngg_tmp_), sgpr(kNggVsWaveInfoSgpr), literal(4u << 16 | 24u));
  sopc(Sopc::s_cmp_eq_u32, sgpr(ngg_tmp_), inline_int(0));
  const uint32_t not_first = branch(Sopp::s_cbranch_scc0);
  sop2(Sop2::s_bfe_u32, sgpr(ngg_tmp_), sgpr(kNggVsGsTgInfoSgpr), literal(9u << 16 | 12u));
  sop2(Sop2::s_bfe_u32, sgpr(ngg_tmp_ + 1), sgpr(kNggVsGsTgInfoSgpr), literal(9u << 16 | 22u));
  sop2(Sop2::s_lshl_b32, sgpr(ngg_tmp_ + 1), sgpr(ngg_tmp_ + 1), inline_int(12));
  sop2(Sop2::s_or_b32, m0(), sgpr(ngg_tmp_), sgpr(ngg_tmp_ + 1));
  sopp(Sopp::s_sendmsg, *alloc);
  patch(not_first);
  info_->gs_alloc_req = true;
  // the lane number, then the primitive lanes (merged_wave_info [15:8])
  {
    const Val v[2] = {constant(0xFFFFFFFFu, false), constant(0, false)};
    raw_vop3(vop3_op(Vop3::v_mbcnt_lo_u32_b32), vgpr(lane_vgpr_), v, 2, false);
  }
  sop2(Sop2::s_bfe_u32, sgpr(ngg_tmp_), sgpr(kNggVsWaveInfoSgpr), literal(8u << 16 | 8u));
  compare(Vopc::v_cmp_gt_u32, vcc(), Val{sgpr(ngg_tmp_)}, vreg(lane_vgpr_));
  sop2(Sop2::s_and_b32, exec(), sgpr(ngg_all_), vcc());
  const uint32_t no_prim = branch(Sopp::s_cbranch_execz);
  uint32_t prim = 0;
  if (gfx12_) {
    // GFX12: v0 holds the three vertex indices at the PRIM word's positions and the invocation ID in [31:27] (11.2); the index bits alone
    // are the PRIM export word of a visible primitive without edge flags (11.6).
    raw_vop2(Vop2::v_and_b32, prim_vgpr_, literal(kGfx12PrimIndexMask), vgpr(0));
    prim = prim_vgpr_;
  }
  {
    MInst m;
    m.kind = MKind::Exp;
    m.exp.target = exp_target::kPrim;
    m.exp.enable = 1;
    m.exp.src[0] = vgpr(prim);
    m.exp.done = true;
    push(m);
  }
  export_priority_after();
  patch(no_prim);
  // every lane again for the vertex count's compare (a VOPC leaves lanes outside EXEC at 0)
  sop1(Sop1::s_mov_b32, exec(), sgpr(ngg_all_));
  sop2(Sop2::s_and_b32, sgpr(ngg_tmp_), sgpr(kNggVsWaveInfoSgpr), literal(0xFFu));
  compare(Vopc::v_cmp_gt_u32, vcc(), Val{sgpr(ngg_tmp_)}, vreg(lane_vgpr_));
  sop2(Sop2::s_and_b32, exec(), sgpr(ngg_all_), vcc());
  sop1(Sop1::s_mov_b32, sgpr(ngg_es_), exec());
  skip_es_ = branch(Sopp::s_cbranch_execz);
  return prologue_vertex();
}

bool Compiler::prologue_fragment() {
  using namespace tgsi_abi;
  if (export_priority_required(t_)) sopp(Sopp::s_setprio, 2);   // (16: NGG and PS waves on GFX11.5)
  for (uint32_t r = 0; r < TgsiShader::kMaxConsts; ++r)
    if (const_used_[r]) smem_load(4, const_sgpr_[r], const_base_, r * 16);
  if (!shared_descriptors_) {
    for (uint32_t k = 0; k < kMaxSamplers; ++k) {
      if (!sampler_used_[k]) continue;
      smem_load(8, image_sgpr_[k], table_base_, kImageOffset + k * kImageBytes);
      smem_load(4, sampler_sgpr_[k], table_base_, kSamplerOffset + k * kSamplerBytes);
    }
  }
  const uint32_t prim_mask = abi_ == TgsiAbi::Legacy ? kLegacyPrimMaskSgpr : kNggPsPrimMaskSgpr;
  // Whole quad mode for the interpolation when the body runs in it (the helper lanes need their inputs for derivatives) and always for
  // lds_param_load (6.4: its result is spread over the quad's lanes).
  uint32_t param = 0;
  bool any = false;
  for (uint32_t k = 0; k < s_.inputs; ++k) {
    info_->input_param[k] = kNoParam;
    if (!in_used_[k]) continue;
    const TgsiSemantic sem = s_.input_semantic[k];
    if (sem == TgsiSemantic::Position || sem == TgsiSemantic::Face) continue;
    if (param >= kMaxParams) [[unlikely]] return fail(TgsiCompileStatus::TooLarge, "more than 32 interpolated inputs");
    info_->input_param[k] = static_cast<uint8_t>(param);
    if (!any) {
      sop1(Sop1::s_mov_b32, m0(), sgpr(prim_mask));
      mask_mov(sgpr(mask_a_), exec());
      if (abi_ == TgsiAbi::Ngg || wqm_body_) mask_wqm(exec(), exec());
      any = true;
    }
    for (uint32_t ch = 0; ch < 4; ++ch) {
      const uint32_t d = in_reg(k, ch);
      if (abi_ == TgsiAbi::Legacy) {
        MInst m;
        m.dst = vgpr(d);
        m.imm = param;
        m.chan = ch;
        if (s_.input_flat[k]) {
          m.kind = MKind::VintrpMov;
          m.imm2 = 2;   // P0: the provoking vertex's value
          push(m);
        } else {
          m.kind = MKind::Vintrp;
          m.op = static_cast<uint16_t>(Vintrp::v_interp_p1_f32);
          m.src[0] = vgpr(0);   // i
          push(m);
          m.op = static_cast<uint16_t>(Vintrp::v_interp_p2_f32);
          m.src[0] = vgpr(1);   // j
          push(m);
        }
      } else {
        // lds_param_load gives quad lanes 0, 1, 2 the primitive's P0, P10, P20; v_interp_p10 then p2 make P0 + i P10 + j P20, and a flat
        // input is P0 (p10 with i = 0).
        const uint32_t loaded = scratch_base_, partial = scratch_base_ + 1, zero = scratch_base_ + 2;
        if (ch == 0 && param == 0) raw_vop1(Vop1::v_mov_b32, zero, inline_int(0));
        MInst l;
        l.kind = MKind::Ldsdir;
        l.op = static_cast<uint16_t>(Ldsdir::lds_param_load);
        l.dst = vgpr(loaded);
        l.imm = param;
        l.chan = ch;
        push(l);
        MInst v;
        v.kind = MKind::Vinterp;
        if (s_.input_flat[k]) {
          v.op = static_cast<uint16_t>(Vinterp::v_interp_p10_f32_inreg);
          v.dst = vgpr(d);
          v.src[0] = vgpr(loaded);
          v.src[1] = vgpr(zero);
          v.src[2] = vgpr(loaded);
          push(v);
        } else {
          v.op = static_cast<uint16_t>(Vinterp::v_interp_p10_f32_inreg);
          v.dst = vgpr(partial);
          v.src[0] = vgpr(loaded);
          v.src[1] = vgpr(0);
          v.src[2] = vgpr(loaded);
          push(v);
          v.op = static_cast<uint16_t>(Vinterp::v_interp_p2_f32_inreg);
          v.dst = vgpr(d);
          v.src[0] = vgpr(loaded);
          v.src[1] = vgpr(1);
          v.src[2] = vgpr(partial);
          push(v);
        }
      }
    }
    ++param;
  }
  info_->ps_inputs = param;
  // The system-value inputs. POSITION: x, y, z as the hardware gives them, w = 1 / w (TGSI's fragment position has 1/w in w; the
  // hardware's POS_W_FLOAT is w). FACE: 1.0 for a front face (the hardware's value is > 0 there), -1.0 for a back face; y, z 0, w 1.
  for (uint32_t k = 0; k < s_.inputs; ++k) {
    if (!in_used_[k]) continue;
    const TgsiSemantic sem = s_.input_semantic[k];
    if (sem == TgsiSemantic::Position) {
      for (uint32_t c = 0; c < 3; ++c) raw_vop1(Vop1::v_mov_b32, in_reg(k, c), vgpr(ps_pos_vgpr_ + c));
      raw_vop1(Vop1::v_rcp_f32, in_reg(k, 3), vgpr(ps_pos_vgpr_ + 3));
    } else if (sem == TgsiSemantic::Face) {
      scratch_used_ = 0;
      compare(Vopc::v_cmp_lt_f32, vcc(), constant(kF32Zero, true), vreg(ps_face_vgpr_));
      select(in_reg(k, 0), constant(kF32MinusOne, true), constant(kF32One, true), vcc());
      raw_vop1(Vop1::v_mov_b32, in_reg(k, 1), inline_int(0));
      raw_vop1(Vop1::v_mov_b32, in_reg(k, 2), inline_int(0));
      raw_vop1(Vop1::v_mov_b32, in_reg(k, 3), constant(kF32One, true).op);
    }
  }
  scratch_used_ = 0;
  if (wqm_body_) {
    // (the body stays in whole quad mode; the exact lanes are kept)
    if (any) {
      mask_mov(sgpr(live_), sgpr(mask_a_));
    } else {
      mask_mov(sgpr(live_), exec());
      mask_wqm(exec(), exec());
    }
  } else if (any && abi_ == TgsiAbi::Ngg) {
    mask_mov(exec(), sgpr(mask_a_));
  }
  if (uses_kill_ && !wqm_body_) mask_mov(sgpr(live_), exec());
  return ok();
}

// ---------------------------------------------------------------- the body

bool Compiler::body() {
  for (const TgsiInst& i : s_.instructions) {
    current_line_ = i.line;
    scratch_used_ = 0;
    if (!instruction(i)) return false;
    if (!ok()) return false;
  }
  current_line_ = 0;
  return ok();
}

bool Compiler::instruction(const TgsiInst& i) {
  switch (i.op) {
    case TgsiOp::Dp2: return dot(i, 2);
    case TgsiOp::Dp3: return dot(i, 3);
    case TgsiOp::Dp4: return dot(i, 4);
    case TgsiOp::Xpd: return cross(i);
    case TgsiOp::Rcp: case TgsiOp::Rsq: case TgsiOp::Sqrt: case TgsiOp::Ex2: case TgsiOp::Lg2: case TgsiOp::Sin: case TgsiOp::Cos:
    case TgsiOp::Pow:
      return scalar(i);
    case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl: return tex(i);
    case TgsiOp::Kill: case TgsiOp::KillIf: return kill(i);
    case TgsiOp::If: case TgsiOp::Uif: case TgsiOp::Else: case TgsiOp::EndIf: return control(i);
    case TgsiOp::End: return true;
    default: return componentwise(i);
  }
}

bool Compiler::componentwise(const TgsiInst& i) {
  const bool int_src = integer_sources(i.op);
  begin_dest(i);
  for (uint32_t comp = 0; comp < 4 && ok(); ++comp) {
    if (((i.dst.mask >> comp) & 1u) == 0) continue;
    scratch_used_ = 0;
    const uint32_t d = dreg(i, comp);
    const bool fl = !int_src;
    const Val a = i.src_count > 0 ? operand(i.src[0], comp, fl) : Val();
    // UCMP selects between its second and third sources' bits: they are read like integers (no float modifiers)
    const Val b = i.src_count > 1 ? operand(i.src[1], comp, fl) : Val();
    const Val c = i.src_count > 2 ? operand(i.src[2], comp, fl) : Val();
    const Val f0 = constant(kF32Zero, true);
    switch (i.op) {
      case TgsiOp::Mov: move(d, a); break;
      case TgsiOp::Abs: { Val t = a; t.abs = true; t.neg = false; move(d, t); break; }
      case TgsiOp::Neg: { Val t = a; t.neg = !t.neg; move(d, t); break; }
      case TgsiOp::Add: vop2(Vop2::v_add_f32, d, a, b, true); break;
      case TgsiOp::Sub: vop2(Vop2::v_sub_f32, d, a, b, false); break;
      case TgsiOp::Mul: vop2(Vop2::v_mul_f32, d, a, b, true); break;
      case TgsiOp::Mad: vop3(mad(), d, a, b, c); break;
      case TgsiOp::Max: vop2(Vop2::v_max_f32, d, a, b, true); break;
      case TgsiOp::Min: vop2(Vop2::v_min_f32, d, a, b, true); break;
      case TgsiOp::Div: {
        const uint32_t t = scratch();
        vop1(Vop1::v_rcp_f32, t, b);
        vop2(Vop2::v_mul_f32, d, a, vreg(t), true);
        break;
      }
      case TgsiOp::Lrp: {   // a * b + (1 - a) * c = a * (b - c) + c
        const uint32_t t = scratch();
        vop2(Vop2::v_sub_f32, t, b, c, false);
        vop3(mad(), d, a, vreg(t), c);
        break;
      }
      case TgsiOp::Frc: vop1(Vop1::v_fract_f32, d, a); break;
      case TgsiOp::Flr: vop1(Vop1::v_floor_f32, d, a); break;
      case TgsiOp::Ceil: vop1(Vop1::v_ceil_f32, d, a); break;
      case TgsiOp::Trunc: vop1(Vop1::v_trunc_f32, d, a); break;
      case TgsiOp::Round: vop1(Vop1::v_rndne_f32, d, a); break;
      case TgsiOp::Ssg: {   // (a > 0) - (a < 0)
        const uint32_t t0 = scratch(), t1 = scratch();
        set_bool(t0, Vopc::v_cmp_gt_f32, a, f0);
        set_bool(t1, Vopc::v_cmp_lt_f32, a, f0);
        vop2(Vop2::v_sub_f32, d, vreg(t0), vreg(t1), false);
        break;
      }
      case TgsiOp::Cmp:   // a < 0 ? b : c
        compare(Vopc::v_cmp_gt_f32, vcc(), f0, a);
        select(d, c, b, vcc());
        break;
      case TgsiOp::Seq: set_bool(d, Vopc::v_cmp_eq_f32, a, b); break;
      case TgsiOp::Sne: set_bool(d, Vopc::v_cmp_neq_f32, a, b); break;
      case TgsiOp::Sge: set_bool(d, Vopc::v_cmp_ge_f32, a, b); break;
      case TgsiOp::Slt: set_bool(d, Vopc::v_cmp_lt_f32, a, b); break;
      case TgsiOp::Sgt: set_bool(d, Vopc::v_cmp_gt_f32, a, b); break;
      case TgsiOp::Sle: set_bool(d, Vopc::v_cmp_le_f32, a, b); break;
      case TgsiOp::Fseq: set_mask(d, Vopc::v_cmp_eq_f32, a, b); break;
      case TgsiOp::Fsne: set_mask(d, Vopc::v_cmp_neq_f32, a, b); break;
      case TgsiOp::Fslt: set_mask(d, Vopc::v_cmp_lt_f32, a, b); break;
      case TgsiOp::Fsge: set_mask(d, Vopc::v_cmp_ge_f32, a, b); break;
      case TgsiOp::Useq: set_mask(d, Vopc::v_cmp_eq_u32, a, b); break;
      case TgsiOp::Usne: set_mask(d, Vopc::v_cmp_lg_u32, a, b); break;
      case TgsiOp::Uslt: set_mask(d, Vopc::v_cmp_lt_u32, a, b); break;
      case TgsiOp::Usge: set_mask(d, Vopc::v_cmp_ge_u32, a, b); break;
      case TgsiOp::Islt: set_mask(d, Vopc::v_cmp_lt_i32, a, b); break;
      case TgsiOp::Isge: set_mask(d, Vopc::v_cmp_ge_i32, a, b); break;
      case TgsiOp::Uadd: iadd(d, a, b); break;
      case TgsiOp::Umul: vop3_two(Vop3::v_mul_lo_u32, d, a, b); break;
      case TgsiOp::UmulHi: vop3_two(Vop3::v_mul_hi_u32, d, a, b); break;
      case TgsiOp::Umad: {
        const uint32_t t = scratch();
        vop3_two(Vop3::v_mul_lo_u32, t, a, b);
        iadd(d, vreg(t), c);
        break;
      }
      case TgsiOp::Ineg: isub(d, constant(0, false), a); break;
      case TgsiOp::Imax: vop2(Vop2::v_max_i32, d, a, b, true); break;
      case TgsiOp::Imin: vop2(Vop2::v_min_i32, d, a, b, true); break;
      case TgsiOp::Umax: vop2(Vop2::v_max_u32, d, a, b, true); break;
      case TgsiOp::Umin: vop2(Vop2::v_min_u32, d, a, b, true); break;
      case TgsiOp::And: vop2(Vop2::v_and_b32, d, a, b, true); break;
      case TgsiOp::Or: vop2(Vop2::v_or_b32, d, a, b, true); break;
      case TgsiOp::Xor: vop2(Vop2::v_xor_b32, d, a, b, true); break;
      case TgsiOp::Not: vop1(Vop1::v_not_b32, d, a); break;
      // the reversed shifts take the count first (the low five bits are used)
      case TgsiOp::Shl: vop2(Vop2::v_lshlrev_b32, d, b, a, false); break;
      case TgsiOp::Ushr: vop2(Vop2::v_lshrrev_b32, d, b, a, false); break;
      case TgsiOp::Ishr: vop2(Vop2::v_ashrrev_i32, d, b, a, false); break;
      case TgsiOp::F2i: vop1(Vop1::v_cvt_i32_f32, d, a); break;
      case TgsiOp::F2u: vop1(Vop1::v_cvt_u32_f32, d, a); break;
      case TgsiOp::I2f: vop1(Vop1::v_cvt_f32_i32, d, a); break;
      case TgsiOp::U2f: vop1(Vop1::v_cvt_f32_u32, d, a); break;
      case TgsiOp::Ucmp:   // a != 0 ? b : c
        compare(Vopc::v_cmp_lg_u32, vcc(), a, constant(0, false));
        select(d, c, b, vcc());
        break;
      default: return unsupported("an instruction the compiler does not know");
    }
  }
  finish_dest(i);
  return ok();
}

// RCP, RSQ, SQRT, EX2, LG2, SIN, COS, POW: the x component, the result in every written component.
bool Compiler::scalar(const TgsiInst& i) {
  begin_dest(i);
  scratch_used_ = 0;
  const uint32_t t = scratch();
  const Val a = operand(i.src[0], 0, true);
  switch (i.op) {
    case TgsiOp::Rcp: vop1(Vop1::v_rcp_f32, t, a); break;
    case TgsiOp::Rsq: { Val m = a; m.abs = true; m.neg = false; vop1(Vop1::v_rsq_f32, t, m); break; }
    case TgsiOp::Sqrt: vop1(Vop1::v_sqrt_f32, t, a); break;
    case TgsiOp::Ex2: vop1(Vop1::v_exp_f32, t, a); break;
    case TgsiOp::Lg2: vop1(Vop1::v_log_f32, t, a); break;
    case TgsiOp::Sin: case TgsiOp::Cos: {   // v_sin / v_cos take turns (1.0 = 2 pi)
      const uint32_t turns = scratch();
      vop2(Vop2::v_mul_f32, turns, a, constant(kF32InvTwoPi, true), true);
      vop1(i.op == TgsiOp::Sin ? Vop1::v_sin_f32 : Vop1::v_cos_f32, t, vreg(turns));
      break;
    }
    case TgsiOp::Pow: {   // exp2(b * log2(a))
      const Val b = operand(i.src[1], 0, true);
      const uint32_t l = scratch();
      vop1(Vop1::v_log_f32, l, a);
      vop2(Vop2::v_mul_f32, l, vreg(l), b, true);
      vop1(Vop1::v_exp_f32, t, vreg(l));
      break;
    }
    default: return unsupported("an instruction the compiler does not know");
  }
  for (uint32_t comp = 0; comp < 4; ++comp)
    if (((i.dst.mask >> comp) & 1u) != 0) raw_vop1(Vop1::v_mov_b32, dreg(i, comp), vgpr(t));
  finish_dest(i);
  return ok();
}

// DP2, DP3, DP4: the dot product of the first n components, in every written component.
bool Compiler::dot(const TgsiInst& i, uint32_t n) {
  begin_dest(i);
  scratch_used_ = 0;
  const uint32_t acc = scratch();
  vop2(Vop2::v_mul_f32, acc, operand(i.src[0], 0, true), operand(i.src[1], 0, true), true);
  for (uint32_t k = 1; k < n; ++k) {
    const uint32_t mark = scratch_used_;
    vop3(mad(), acc, operand(i.src[0], k, true), operand(i.src[1], k, true), vreg(acc));
    scratch_used_ = mark;
  }
  for (uint32_t comp = 0; comp < 4; ++comp)
    if (((i.dst.mask >> comp) & 1u) != 0) raw_vop1(Vop1::v_mov_b32, dreg(i, comp), vgpr(acc));
  finish_dest(i);
  return ok();
}

// XPD: x = a.y b.z - a.z b.y, y = a.z b.x - a.x b.z, z = a.x b.y - a.y b.x, w = 1.
bool Compiler::cross(const TgsiInst& i) {
  begin_dest(i);
  constexpr uint8_t kNext[3] = {1, 2, 0}, kNext2[3] = {2, 0, 1};
  for (uint32_t comp = 0; comp < 3; ++comp) {
    if (((i.dst.mask >> comp) & 1u) == 0) continue;
    scratch_used_ = 0;
    const uint32_t t = scratch();
    const uint32_t p = kNext[comp], q = kNext2[comp];
    vop2(Vop2::v_mul_f32, t, operand(i.src[0], p, true), operand(i.src[1], q, true), true);
    Val na = operand(i.src[0], q, true);
    na.neg = !na.neg;
    vop3(mad(), dreg(i, comp), na, operand(i.src[1], p, true), vreg(t));
  }
  if ((i.dst.mask & 8u) != 0) raw_vop1(Vop1::v_mov_b32, dreg(i, 3), constant(kF32One, true).op);
  finish_dest(i);
  return ok();
}

bool Compiler::tex(const TgsiInst& i) {
  using namespace tgsi_abi;
  // The address in consecutive scratch registers: image_sample_b [bias, coordinates], image_sample_l [coordinates, lod], image_sample
  // [coordinates]; 2D x, y; 3D and 2D array x, y, z (the layer last); 1D x; 1D array x, layer; cube the face coordinates and the face
  // from v_cubesc / v_cubetc / v_cubema / v_cubeid ((sc / |ma|) + 1.5, as the hardware's cube addressing wants; a cube array adds 8 per
  // layer to the face). The result lands in base + 4 .. base + 7.
  scratch_used_ = kScratchVgprs;   // (all intermediate registers are the address and the result)
  const uint32_t base = scratch_base_;
  uint32_t at = base;
  const bool bias = i.op == TgsiOp::Txb, lod = i.op == TgsiOp::Txl;
  const uint8_t target = s_.sampler_target[i.sampler];
  Mimg op = Mimg::image_sample;
  // (whole quad mode from here to the sample when the body does not run in it already: it always does when a texture is sampled)
  if (bias) {
    move(at++, operand(i.src[0], 3, true));
    op = Mimg::image_sample_b;
  }
  const bool cube = target == TgsiShader::kTargetCube || target == TgsiShader::kTargetCubeArray;
  if (cube) {
    const uint32_t sc = at, tc = at + 1, face = at + 2;
    move(base + 5, operand(i.src[0], 0, true));
    move(base + 6, operand(i.src[0], 1, true));
    move(base + 7, operand(i.src[0], 2, true));
    const Val x = vreg(base + 5), y = vreg(base + 6), z = vreg(base + 7);
    vop3(Vop3::v_cubeid_f32, face, x, y, z);
    vop3(Vop3::v_cubesc_f32, sc, x, y, z);
    vop3(Vop3::v_cubetc_f32, tc, x, y, z);
    vop3(Vop3::v_cubema_f32, base + 4, x, y, z);
    Val ma = vreg(base + 4);
    ma.abs = true;
    vop1(Vop1::v_rcp_f32, base + 4, ma);
    raw_vop1(Vop1::v_mov_b32, base + 5, constant(kF32OneAndHalf, true).op);
    vop3(mad(), sc, vreg(sc), vreg(base + 4), vreg(base + 5));
    vop3(mad(), tc, vreg(tc), vreg(base + 4), vreg(base + 5));
    if (target == TgsiShader::kTargetCubeArray) {
      move(base + 5, operand(i.src[0], 3, true));
      raw_vop1(Vop1::v_mov_b32, base + 6, constant(kF32Eight, true).op);
      vop3(mad(), face, vreg(base + 5), vreg(base + 6), vreg(face));
    }
    at += 3;
  } else if (target == TgsiShader::kTarget1D) {
    move(at++, operand(i.src[0], 0, true));
  } else if (target == TgsiShader::kTarget1DArray) {
    move(at++, operand(i.src[0], 0, true));
    move(at++, operand(i.src[0], 1, true));
  } else {
    move(at++, operand(i.src[0], 0, true));
    move(at++, operand(i.src[0], 1, true));
    if (target != TgsiShader::kTarget2D) move(at++, operand(i.src[0], 2, true));
  }
  if (lod) {
    move(at++, operand(i.src[0], 3, true));
    op = Mimg::image_sample_l;
  }
  if (shared_descriptors_) {   // (the one set of registers holds this lookup's texture and sampler)
    smem_load(8, image_sgpr_[i.sampler], table_base_, kImageOffset + i.sampler * kImageBytes);
    smem_load(4, sampler_sgpr_[i.sampler], table_base_, kSamplerOffset + i.sampler * kSamplerBytes);
  }
  uint8_t dim = 1;   // GFX10+ dim: 0 1D, 1 2D, 2 3D, 3 cube, 4 1D array, 5 2D array
  bool da = false;   // GFX6-9: arrays and cubes
  switch (target) {
    case TgsiShader::kTarget3D: dim = 2; break;
    case TgsiShader::kTargetCube: case TgsiShader::kTargetCubeArray: dim = 3; da = true; break;
    case TgsiShader::kTarget2DArray: dim = 5; da = true; break;
    case TgsiShader::kTarget1D: dim = 0; break;
    case TgsiShader::kTarget1DArray: dim = 4; da = true; break;
    default: break;
  }
  MInst m;
  m.kind = MKind::Mimg;
  m.op = static_cast<uint16_t>(op);
  m.dst = vgpr(base + 4);
  m.src[0] = vgpr(base);
  m.addr_count = static_cast<uint8_t>(at - base);
  m.srsrc = image_sgpr_[i.sampler];
  m.ssamp = sampler_sgpr_[i.sampler];
  m.dim = dim;
  m.da = da;
  push(m);
  begin_dest(i);
  staged_ = false;   // (the result is in scratch already: the destination may be written directly)
  for (uint32_t comp = 0; comp < 4; ++comp)
    if (((i.dst.mask >> comp) & 1u) != 0) raw_vop1(Vop1::v_mov_b32, final_reg(i, comp), vgpr(base + 4 + comp));
  if (i.dst.saturate)
    for (uint32_t comp = 0; comp < 4; ++comp)
      if (((i.dst.mask >> comp) & 1u) != 0) clamp01(final_reg(i, comp));
  return ok();
}

bool Compiler::kill(const TgsiInst& i) {
  if (i.op == TgsiOp::Kill) {
    mask_andn2(sgpr(live_), sgpr(live_), exec());
  } else {
    // the lanes where any component read is negative
    bool first = true;
    uint8_t done = 0;
    for (uint32_t comp = 0; comp < 4; ++comp) {
      const uint32_t sw = i.src[0].swizzle[comp] & 3u;
      if (((done >> sw) & 1u) != 0) continue;
      done = static_cast<uint8_t>(done | (1u << sw));
      scratch_used_ = 0;
      compare(Vopc::v_cmp_gt_f32, sgpr(first ? mask_a_ : mask_b_), constant(kF32Zero, true), operand(i.src[0], comp, true));
      if (!first) mask_or(sgpr(mask_a_), sgpr(mask_a_), sgpr(mask_b_));
      first = false;
    }
    mask_andn2(sgpr(live_), sgpr(live_), sgpr(mask_a_));
  }
  if (wqm_body_) exec_to_live_quads();   // (a quad stays while any of its pixels lives: the others are its helpers)
  else mask_and(exec(), exec(), sgpr(live_));
  return ok();
}

// IF / ELSE / ENDIF on the execution mask (6.3): the then lanes are those whose condition (x, not zero; UIF: any bit set) holds.
bool Compiler::control(const TgsiInst& i) {
  if (i.op == TgsiOp::If || i.op == TgsiOp::Uif) {
    if (depth_ >= tgsi_abi::kMaxIfDepth) [[unlikely]] return unsupported("IF nested too deeply");
    Branch& b = stack_[depth_];
    b.save = cf_save_[depth_];
    b.then = cf_then_[depth_];
    b.has_else = false;
    scratch_used_ = 0;
    if (i.op == TgsiOp::Uif) compare(Vopc::v_cmp_lg_u32, sgpr(b.then), operand(i.src[0], 0, false), constant(0, false));
    else compare(Vopc::v_cmp_neq_f32, sgpr(b.then), operand(i.src[0], 0, true), constant(kF32Zero, true));
    mask_saveexec(sgpr(b.save), sgpr(b.then));
    b.if_branch = branch(Sopp::s_cbranch_execz);
    ++depth_;
    return ok();
  }
  if (depth_ == 0) [[unlikely]] return unsupported("ELSE or ENDIF without IF");
  Branch& b = stack_[depth_ - 1];
  if (i.op == TgsiOp::Else) {
    if (b.has_else) [[unlikely]] return unsupported("two ELSE in one IF");
    b.has_else = true;
    // the then part ends by jumping over the else part when no else lane is left: the else lanes are computed on both paths
    patch(b.if_branch);
    mask_andn2(exec(), sgpr(b.save), sgpr(b.then));
    if (uses_kill_ && wqm_body_) exec_to_live_quads();
    else if (uses_kill_) mask_and(exec(), exec(), sgpr(live_));
    b.else_branch = branch(Sopp::s_cbranch_execz);
    return ok();
  }
  patch(b.has_else ? b.else_branch : b.if_branch);
  if (uses_kill_ && !wqm_body_) mask_and(exec(), sgpr(b.save), sgpr(live_));
  else mask_mov(exec(), sgpr(b.save));
  if (uses_kill_ && wqm_body_) exec_to_live_quads();
  --depth_;
  return ok();
}

// ---------------------------------------------------------------- epilogues

// GFX11.5 export priority (16): after the last export of a sequence, s_setprio 0, wait expcnt 0, two s_nop, s_setprio 2.
void Compiler::export_priority_after() {
  if (!export_priority_required(t_)) return;
  sopp(Sopp::s_setprio, 0);
  WaitCounts w;
  w.exp = 0;
  wait(w);
  sopp(Sopp::s_nop, 0);
  sopp(Sopp::s_nop, 0);
  sopp(Sopp::s_setprio, 2);
}

bool Compiler::epilogue_vertex() {
  using namespace tgsi_abi;
  int position = -1;
  for (uint32_t k = 0; k < s_.outputs; ++k) {
    info_->output_param[k] = kNoParam;
    if (s_.output_semantic[k] == TgsiSemantic::Position) {
      if (position >= 0) [[unlikely]] return unsupported("two position outputs");
      position = static_cast<int>(k);
    }
  }
  if (position < 0) [[unlikely]] return unsupported("no position output");
  uint32_t params = 0;
  for (uint32_t k = 0; k < s_.outputs; ++k) {
    const TgsiSemantic sem = s_.output_semantic[k];
    // (PSIZE goes to the misc vector of POS1, whose channel layout the document does not give: it is not exported, as before)
    if (sem == TgsiSemantic::Position || sem == TgsiSemantic::PointSize) continue;
    if (params >= kMaxParams) [[unlikely]] return fail(TgsiCompileStatus::TooLarge, "more than 32 parameter outputs");
    info_->output_param[k] = static_cast<uint8_t>(params++);
  }
  info_->param_exports = params;
  const uint32_t pos = out_reg(static_cast<uint32_t>(position), 0);
  if (abi_ == TgsiAbi::Legacy) {
    // the parameters, then the position with done (the rasteriser may start at the done position export, 16)
    for (uint32_t k = 0; k < s_.outputs; ++k) {
      if (info_->output_param[k] == kNoParam) continue;
      MInst m;
      m.kind = MKind::Exp;
      m.exp.target = static_cast<uint8_t>(exp_target::kParam0 + info_->output_param[k]);
      m.exp.enable = 0xF;
      for (uint32_t c = 0; c < 4; ++c) m.exp.src[c] = vgpr(out_reg(k, c));
      push(m);
    }
  } else if (params != 0) {
    // The parameters to the attribute ring by the lanes below the ES count rounded up to eight (whole groups of stores, as Mesa
    // does), at index = the lane's place in the subgroup (wave index merged_wave_info [27:24] * 32 + lane), at the wave's offset
    // gs_attr_offset [14:0] * 512 bytes; then, once the stores have landed (16), the position by the ES lanes.
    sop2(Sop2::s_and_b32, sgpr(ngg_tmp_), sgpr(kNggVsWaveInfoSgpr), literal(0xFFu));
    sop2(Sop2::s_add_u32, sgpr(ngg_tmp_), sgpr(ngg_tmp_), inline_int(7));
    sop2(Sop2::s_and_b32, sgpr(ngg_tmp_), sgpr(ngg_tmp_), inline_int(-8));
    sop1(Sop1::s_mov_b32, exec(), sgpr(ngg_all_));
    compare(Vopc::v_cmp_gt_u32, vcc(), Val{sgpr(ngg_tmp_)}, vreg(lane_vgpr_));
    sop2(Sop2::s_and_b32, exec(), sgpr(ngg_all_), vcc());
    sop2(Sop2::s_bfe_u32, sgpr(ngg_tmp_), sgpr(kNggVsAttrOffsetSgpr), literal(15u << 16));
    sop2(Sop2::s_lshl_b32, sgpr(ngg_tmp_), sgpr(ngg_tmp_), inline_int(9));
    sop2(Sop2::s_bfe_u32, sgpr(ngg_tmp_ + 1), sgpr(kNggVsWaveInfoSgpr), literal(4u << 16 | 24u));
    sop2(Sop2::s_lshl_b32, sgpr(ngg_tmp_ + 1), sgpr(ngg_tmp_ + 1), inline_int(5));
    raw_vop2(Vop2::v_add_u32, index_vgpr_, sgpr(ngg_tmp_ + 1), vgpr(lane_vgpr_));
    const Optional<CachePolicy> cache = cache_policy(t_, MemAccess::Store, MemScope::Device);
    if (!cache.has_value()) [[unlikely]] return unsupported("the level has no coherent store");
    for (uint32_t k = 0; k < s_.outputs; ++k) {
      if (info_->output_param[k] == kNoParam) continue;
      MInst m;
      m.kind = MKind::Mubuf;
      m.store = true;
      m.op = static_cast<uint16_t>(Mubuf::buffer_store_dwordx4);
      m.src[2] = vgpr(out_reg(k, 0));
      m.src[0] = vgpr(index_vgpr_);
      m.src[1] = sgpr(ngg_tmp_);
      m.srsrc = kNggVsAttrRingSgpr;
      m.imm = 16u * info_->output_param[k];
      m.idxen = true;
      m.cache = *cache;
      push(m);
    }
    wait(stores_done());
    sop1(Sop1::s_mov_b32, exec(), sgpr(ngg_es_));
  }
  MInst m;
  m.kind = MKind::Exp;
  m.exp.target = exp_target::kPos0;
  m.exp.enable = 0xF;
  for (uint32_t c = 0; c < 4; ++c) m.exp.src[c] = vgpr(pos + c);
  m.exp.done = true;
  push(m);
  export_priority_after();
  if (abi_ == TgsiAbi::Ngg) patch(skip_es_);
  sopp(Sopp::s_endpgm);
  return ok();
}

bool Compiler::epilogue_fragment() {
  using namespace tgsi_abi;
  int color[kMaxColorExports];
  for (int& c : color) c = -1;
  int depth = -1;
  uint32_t colors = 0;
  for (uint32_t k = 0; k < s_.outputs; ++k) {
    const TgsiSemantic sem = s_.output_semantic[k];
    if (sem == TgsiSemantic::Color) {
      const uint32_t index = s_.output_semantic_index[k];
      if (index >= kMaxColorExports || color[index] >= 0) [[unlikely]] return unsupported("a colour output beyond COLOR[7], or declared twice");
      color[index] = static_cast<int>(k);
      if (index + 1 > colors) colors = index + 1;
    } else if (sem == TgsiSemantic::Position) {
      if (depth >= 0) [[unlikely]] return unsupported("two depth outputs");
      depth = static_cast<int>(k);
    }
  }
  for (uint32_t n = 0; n < colors; ++n)
    if (color[n] < 0) [[unlikely]] return unsupported("a colour output is missing between COLOR[0] and the highest");
  if (s_.color0_writes_all_cbufs) {
    if (colors > 1) [[unlikely]] return unsupported("FS_COLOR0_WRITES_ALL_CBUFS with a colour output other than COLOR[0]");
    if (colors == 1) {
      for (uint32_t n = 1; n < options_.color_targets; ++n) color[n] = color[0];
      colors = options_.color_targets;
      info_->color0_broadcast = true;
    }
  }
  if (wqm_body_) mask_and(exec(), exec(), sgpr(live_));   // (the helper lanes stop here: only the exact, live lanes export)
  const bool legacy = abi_ == TgsiAbi::Legacy;
  const SpiExportFormat format = legacy ? SpiExportFormat::Abgr32 : SpiExportFormat::Fp16Abgr;
  if (!legacy) {
    // FP16_ABGR (what an 8-bit target needs on the GFX11+ parts with RB+, as the in-tree GFX11 compiler found): each output packed in
    // place, r g into its first register, b a into its second (round toward zero), all before the first export.
    bool packed[TgsiShader::kMaxOutputs] = {};
    for (uint32_t n = 0; n < colors; ++n) {
      const uint32_t k = static_cast<uint32_t>(color[n]);
      if (packed[k]) continue;
      packed[k] = true;
      const uint32_t reg = out_reg(k, 0);
      raw_vop2(Vop2::v_cvt_pkrtz_f16_f32, reg, vgpr(reg), vgpr(reg + 1));
      raw_vop2(Vop2::v_cvt_pkrtz_f16_f32, reg + 1, vgpr(reg + 2), vgpr(reg + 3));
    }
  }
  struct Pending {
    ExportArgs args;
  };
  Pending list[kMaxColorExports + 1];
  uint32_t count = 0;
  if (depth >= 0) {
    ExportArgs e;
    e.target = exp_target::kMrtz;
    e.enable = 1;   // 32_R: the depth in R
    e.src[0] = vgpr(out_reg(static_cast<uint32_t>(depth), 2));
    list[count++].args = e;
    info_->writes_depth = true;
    info_->z_format = static_cast<uint32_t>(SpiExportFormat::R32);
  }
  for (uint32_t n = 0; n < colors; ++n) {
    const uint32_t reg = out_reg(static_cast<uint32_t>(color[n]), 0);
    ExportArgs e;
    e.target = static_cast<uint8_t>(exp_target::kMrt0 + n);
    if (legacy) {
      e.enable = export_channel_mask(t_, format);
      for (uint32_t c = 0; c < 4; ++c) e.src[c] = vgpr(reg + c);
    } else {
      e.enable = 0x3;
      e.src[0] = vgpr(reg);
      e.src[1] = vgpr(reg + 1);
    }
    list[count++].args = e;
    info_->col_format |= static_cast<uint32_t>(format) << (4 * n);
  }
  info_->color_outputs = colors;
  if (count == 0) {
    PsExportNeeds needs;
    needs.discard = uses_kill_;
    const Optional<ExportArgs> empty = empty_ps_export(t_, needs);
    if (empty.has_value()) list[count++].args = *empty;
  }
  for (uint32_t n = 0; n < count; ++n) {
    MInst m;
    m.kind = MKind::Exp;
    m.exp = list[n].args;
    if (n + 1 == count) {
      m.exp.done = true;
      m.exp.vm = legacy;
    }
    push(m);
  }
  if (count != 0) export_priority_after();
  sopp(Sopp::s_endpgm);
  return ok();
}

// ---------------------------------------------------------------- scheduling and assembly

bool Compiler::schedule_and_assemble(List<uint32_t>& code) {
  const Describer describer(wave64_);
  const uint64_t n = list_.count();
  // 1. waits
  List<SchedInstr> first(allocator_);
  if (!first.resize(n)) [[unlikely]] return fail(TgsiCompileStatus::OutOfMemory, "out of memory");
  for (uint64_t i = 0; i < n; ++i)
    if (!describer.describe(list_[i], &first[i])) [[unlikely]] return unsupported("an instruction the scheduling model cannot describe");
  List<WaitCounts> waits(allocator_);
  if (!waits.resize(n)) [[unlikely]] return fail(TgsiCompileStatus::OutOfMemory, "out of memory");
  const SchedStatus ws = compute_waits(allocator_, t_, first.view(), waits.view());
  if (ws == SchedStatus::OutOfMemory) [[unlikely]] return fail(TgsiCompileStatus::OutOfMemory, "out of memory");
  if (ws != SchedStatus::Ok) [[unlikely]] return unsupported("the wait-counter tracker refused the program");
  // 2. the list with the waits in it (a branch goes to the first instruction in front of its target)
  auto any_wait = [](const WaitCounts& w) {
    return w.vm != kNoWait || w.exp != kNoWait || w.lgkm != kNoWait || w.vs != kNoWait || w.load != kNoWait || w.store != kNoWait ||
           w.sample != kNoWait || w.bvh != kNoWait || w.ds != kNoWait || w.km != kNoWait || w.x != kNoWait || w.async != kNoWait ||
           w.tensor != kNoWait;
  };
  List<uint32_t> remap(allocator_);
  if (!remap.resize(n + 1)) [[unlikely]] return fail(TgsiCompileStatus::OutOfMemory, "out of memory");
  List<MInst> second(allocator_);
  if (!second.reserve(n)) [[unlikely]] return fail(TgsiCompileStatus::OutOfMemory, "out of memory");
  for (uint64_t i = 0; i < n; ++i) {
    remap[i] = static_cast<uint32_t>(second.count());
    if (any_wait(waits[i])) {
      MInst w;
      w.kind = MKind::Wait;
      w.wait = waits[i];
      if (!second.push_back(w)) [[unlikely]] return fail(TgsiCompileStatus::OutOfMemory, "out of memory");
      ++info_->waits_inserted;
    }
    if (!second.push_back(list_[i])) [[unlikely]] return fail(TgsiCompileStatus::OutOfMemory, "out of memory");
  }
  remap[n] = static_cast<uint32_t>(second.count());
  for (MInst& m : second)
    if (m.kind == MKind::Branch) m.target = remap[m.target <= n ? m.target : n];
  // 3. hazards
  const uint64_t n2 = second.count();
  List<SchedInstr> sched(allocator_);
  if (!sched.resize(n2)) [[unlikely]] return fail(TgsiCompileStatus::OutOfMemory, "out of memory");
  for (uint64_t i = 0; i < n2; ++i)
    if (!describer.describe(second[i], &sched[i])) [[unlikely]] return unsupported("an instruction the scheduling model cannot describe");
  List<HazardFix> fixes(allocator_);
  if (!fixes.resize(n2)) [[unlikely]] return fail(TgsiCompileStatus::OutOfMemory, "out of memory");
  HazardOptions ho;
  ho.wave64 = wave64_;
  const SchedStatus hs = compute_hazards(allocator_, t_, ho, sched.view(), fixes.view());
  if (hs == SchedStatus::OutOfMemory) [[unlikely]] return fail(TgsiCompileStatus::OutOfMemory, "out of memory");
  if (hs != SchedStatus::Ok) [[unlikely]] return unsupported("the hazard pass refused the program");
  // 4. assembly
  AmdIsaAssembler a(allocator_, t_);
  List<uint32_t> start(allocator_), branch_at(allocator_);
  if (!start.resize(n2 + 1) || !branch_at.resize(n2)) [[unlikely]] return fail(TgsiCompileStatus::OutOfMemory, "out of memory");
  for (uint64_t i = 0; i < n2; ++i) {
    const MInst& m = second[i];
    const HazardFix& fix = fixes[i];
    start[i] = a.size();
    if (!fix.empty()) {
      ++info_->hazard_fixes;
      emit_hazard_fix(a, fix);
    }
    switch (m.kind) {
      case MKind::Sop1: a.sop1(static_cast<Sop1>(m.op), m.dst, m.src[0]); break;
      case MKind::Sop2: a.sop2(static_cast<Sop2>(m.op), m.dst, m.src[0], m.src[1]); break;
      case MKind::Sopc: a.sopc(static_cast<Sopc>(m.op), m.src[0], m.src[1]); break;
      case MKind::Sopp: a.sopp(static_cast<Sopp>(m.op), static_cast<uint16_t>(m.imm)); break;
      case MKind::Branch: branch_at[i] = a.branch_forward(static_cast<Sopp>(m.op)); break;
      case MKind::Smem: {
        SmemArgs s;
        s.sdata = m.dst;
        s.sbase = m.src[0].index;
        s.offset = static_cast<int32_t>(m.imm);
        a.smem(static_cast<Smem>(m.op), s);
        break;
      }
      case MKind::Vop1: a.vop1(static_cast<Vop1>(m.op), m.dst, m.src[0]); break;
      case MKind::Vop2: a.vop2(static_cast<Vop2>(m.op), m.dst, m.src[0], m.src[1]); break;
      case MKind::Vopc: a.vopc(static_cast<Vopc>(m.op), m.src[0], m.src[1]); break;
      case MKind::Vop3: a.vop3(m.vop3, m.dst, m.src[0], m.src[1], m.src[2], m.mods, m.sdst); break;
      case MKind::Mubuf: {
        BufferArgs b;
        b.vdata = m.store ? m.src[2] : m.dst;
        b.vaddr = m.src[0];
        b.srsrc = m.srsrc;
        b.soffset = m.src[1];
        b.offset = m.imm;
        b.idxen = m.idxen;
        b.cache = m.cache;
        a.mubuf(static_cast<Mubuf>(m.op), b);
        break;
      }
      case MKind::Mimg: {
        Operand addr[5];
        for (uint32_t k = 0; k < m.addr_count && k < 5; ++k) addr[k] = vgpr(m.src[0].index + k);
        ImageArgs im;
        im.vdata = m.dst;
        im.vaddr = ArrayView<const Operand>(addr, m.addr_count < 5 ? m.addr_count : 5);
        im.srsrc = m.srsrc;
        im.ssamp = m.ssamp;
        im.dmask = 0xF;
        if (gfx10_) im.dim = m.dim;
        else im.da = m.da;
        a.mimg(static_cast<Mimg>(m.op), im);
        break;
      }
      case MKind::Exp: a.exp(m.exp); break;
      case MKind::Vintrp: a.vintrp(static_cast<Vintrp>(m.op), m.dst, m.src[0], m.imm, m.chan); break;
      case MKind::VintrpMov: a.vintrp_mov(m.dst, m.imm2, m.imm, m.chan); break;
      case MKind::Ldsdir: a.ldsdir(static_cast<Ldsdir>(m.op), m.dst, m.imm, m.chan, 0, fix.ldsdir_wait_vsrc); break;
      case MKind::Vinterp: a.vinterp(static_cast<Vinterp>(m.op), m.dst, m.src[0], m.src[1], m.src[2]); break;
      case MKind::Wait: emit_wait(a, m.wait); break;
    }
    if (a.status() != EncodeStatus::Ok) [[unlikely]] break;
  }
  start[n2] = a.size();
  for (uint64_t i = 0; i < n2 && a.status() == EncodeStatus::Ok; ++i)
    if (second[i].kind == MKind::Branch) a.patch_branch(branch_at[i], start[second[i].target]);
  const EncodeStatus es = a.finish();
  if (es == EncodeStatus::OutOfMemory) [[unlikely]] return fail(TgsiCompileStatus::OutOfMemory, "out of memory");
  if (es != EncodeStatus::Ok) [[unlikely]] return unsupported("the assembler refused an instruction of the lowered program");
  info_->instructions = static_cast<uint32_t>(n2);
  code.clear();
  // GFX10 / GFX10.3: no branch may encode the offset 0x3F (16); elsewhere a plain copy.
  const SchedStatus bs = fix_branch_offset_bug(t_, a.words(), code);
  if (bs == SchedStatus::OutOfMemory) [[unlikely]] return fail(TgsiCompileStatus::OutOfMemory, "out of memory");
  if (bs != SchedStatus::Ok) [[unlikely]] return unsupported("the branch offset fix refused the program");
  return true;
}

TgsiCompileResult Compiler::run(List<uint32_t>& code) {
  TgsiCompileResult r;
  bool done = analyze() && layout();
  if (done) {
    if (s_.fragment) done = prologue_fragment();
    else done = abi_ == TgsiAbi::Ngg ? prologue_ngg() : prologue_vertex();
  }
  done = done && body();
  if (done && depth_ != 0) [[unlikely]] done = unsupported("IF without ENDIF");
  done = done && (s_.fragment ? epilogue_fragment() : epilogue_vertex());
  done = done && schedule_and_assemble(code);
  if (!done || !ok()) {
    r.status = status_ == TgsiCompileStatus::Ok ? TgsiCompileStatus::OutOfMemory : status_;
    r.message = status_ == TgsiCompileStatus::Ok ? "out of memory" : message_;
    r.line = line_;
    code.clear();
    return r;
  }
  info_->vgprs = vgpr_total_;
  info_->sgprs = sgpr_next_;
  info_->kills = uses_kill_;
  return r;
}

}  // namespace

bool tgsi_compiler_serves(const IsaTarget& t) {
  if (t.cdna != Cdna::None) return false;
  return t.level != GfxLevel::Gfx12_5 && t.level != GfxLevel::Gfx13;
}

TgsiAbi tgsi_abi_for(const IsaTarget& t) { return below(t, GfxLevel::Gfx11) ? TgsiAbi::Legacy : TgsiAbi::Ngg; }

TgsiCompileResult compile_tgsi_program(allocators::IAllocator& allocator, const IsaTarget& target, const TgsiShader& shader,
                                       const TgsiCompileOptions& options, List<uint32_t>& code, TgsiProgramInfo* info) {
  TgsiCompileResult r;
  code.clear();
  if (!tgsi_compiler_serves(target)) [[unlikely]] {
    r.status = TgsiCompileStatus::BadArgument;
    r.message = target.level == GfxLevel::Gfx12_5 ? "GFX12.5 has no graphics stages (5.9.1)"
              : target.cdna != Cdna::None     ? "the CDNA cores have no graphics stages"
                                              : "the document gives no GFX13 shader launch state";
    return r;
  }
  if (options.color_targets == 0 || options.color_targets > tgsi_abi::kMaxColorExports) [[unlikely]] {
    r.status = TgsiCompileStatus::BadArgument;
    r.message = "color_targets must be 1 to 8";
    return r;
  }
  TgsiProgramInfo local;
  TgsiProgramInfo* out = info != nullptr ? info : &local;
  *out = TgsiProgramInfo();
  Compiler compiler(allocator, target, shader, options, out);
  return compiler.run(code);
}

}  // namespace hardware::amd_isa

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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Isa.hpp"

namespace hardware::amd_r600 {

namespace {

namespace r6 = isa_r6;
namespace r7 = isa_r7;

// Cycle of source 0, 1, 2 for each bank swizzle code (11.10).
constexpr uint8_t kVecCycles[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 2, 0}, {1, 0, 2}, {2, 0, 1}, {2, 1, 0}};
constexpr uint8_t kSclCycles[4][3] = {{2, 1, 0}, {1, 2, 2}, {2, 1, 2}, {2, 2, 1}};

constexpr uint32_t kTransSlot = 4;

bool is_kcache(const AmdR600AluSrc& s) { return s.kind == AmdR600SrcKind::Constant; }
// Constants for the trans-slot rule: kcache, literal and inline constants.
bool is_trans_constant(const AmdR600AluSrc& s) {
  return s.kind == AmdR600SrcKind::Constant || s.kind == AmdR600SrcKind::Literal || s.kind == AmdR600SrcKind::Inline;
}

uint32_t alu_clause_cf(AmdR600AluClauseKind kind) {
  // Companion section 5: ALU, ALU_PUSH_BEFORE, ALU_POP_AFTER, ALU_POP2_AFTER, ALU_CONTINUE, ALU_BREAK, ALU_ELSE_AFTER.
  constexpr uint8_t kValues[7] = {0x08, 0x09, 0x0A, 0x0B, 0x0D, 0x0E, 0x0F};
  return kValues[static_cast<uint32_t>(kind) % 7];
}
AmdR600CfOp alu_clause_op(AmdR600AluClauseKind kind) {
  constexpr AmdR600CfOp kOps[7] = {AmdR600CfOp::Alu, AmdR600CfOp::AluPushBefore, AmdR600CfOp::AluPopAfter,
                                   AmdR600CfOp::AluPop2After, AmdR600CfOp::AluContinue, AmdR600CfOp::AluBreak,
                                   AmdR600CfOp::AluElseAfter};
  return kOps[static_cast<uint32_t>(kind) % 7];
}
AmdR600AluClauseKind alu_clause_kind(AmdR600CfOp op) {
  switch (op) {
    case AmdR600CfOp::AluPushBefore: return AmdR600AluClauseKind::PushBefore;
    case AmdR600CfOp::AluPopAfter: return AmdR600AluClauseKind::PopAfter;
    case AmdR600CfOp::AluPop2After: return AmdR600AluClauseKind::Pop2After;
    case AmdR600CfOp::AluContinue: return AmdR600AluClauseKind::Continue;
    case AmdR600CfOp::AluBreak: return AmdR600AluClauseKind::Break;
    case AmdR600CfOp::AluElseAfter: return AmdR600AluClauseKind::ElseAfter;
    default: return AmdR600AluClauseKind::Alu;
  }
}

// The resolved select of a non-kcache source (kcache selects are patched at finish()).
uint32_t plain_select(const AmdR600AluSrc& s) {
  switch (s.kind) {
    case AmdR600SrcKind::Gpr: return s.index;
    case AmdR600SrcKind::Literal: return kSelLiteral;
    case AmdR600SrcKind::Inline: return s.index;
    case AmdR600SrcKind::PreviousVector: return kSelPv;
    case AmdR600SrcKind::PreviousScalar: return kSelPs;
    case AmdR600SrcKind::Param: return kSelParam + s.index;
    case AmdR600SrcKind::Constant: return kSelKcache0;
    case AmdR600SrcKind::None: return 0;
  }
  return 0;
}

bool valid_source(const AmdR600AluSrc& s, bool three_source_form) {
  if (s.abs && three_source_form) [[unlikely]] return false;
  if (s.chan > 3) [[unlikely]] return false;
  if (s.rel && s.kind != AmdR600SrcKind::Gpr) [[unlikely]] return false;   // relative constants (LOCK_LOOP_INDEX) are not offered
  switch (s.kind) {
    case AmdR600SrcKind::Gpr: return s.index < kGprCount;
    case AmdR600SrcKind::Constant: return s.bank < 16 && s.index < 4096;
    case AmdR600SrcKind::Inline: return s.index >= kSelZero && s.index <= kSelHalf;
    case AmdR600SrcKind::Param: return s.index < 64;
    case AmdR600SrcKind::Literal:
    case AmdR600SrcKind::PreviousVector:
    case AmdR600SrcKind::PreviousScalar: return true;
    case AmdR600SrcKind::None: return false;
  }
  return false;
}

}  // namespace

const char* asm_status_name(AmdR600AsmStatus status) {
  switch (status) {
    case AmdR600AsmStatus::Ok: return "Ok";
    case AmdR600AsmStatus::BadOperand: return "BadOperand";
    case AmdR600AsmStatus::NotOnThisChip: return "NotOnThisChip";
    case AmdR600AsmStatus::BadSlot: return "BadSlot";
    case AmdR600AsmStatus::SlotTaken: return "SlotTaken";
    case AmdR600AsmStatus::TooManyLiterals: return "TooManyLiterals";
    case AmdR600AsmStatus::ConstantReads: return "ConstantReads";
    case AmdR600AsmStatus::KcacheLines: return "KcacheLines";
    case AmdR600AsmStatus::BankSwizzle: return "BankSwizzle";
    case AmdR600AsmStatus::NoAddressRegister: return "NoAddressRegister";
    case AmdR600AsmStatus::PreviousResult: return "PreviousResult";
    case AmdR600AsmStatus::StackUnbalanced: return "StackUnbalanced";
    case AmdR600AsmStatus::BadTarget: return "BadTarget";
    case AmdR600AsmStatus::MissingExport: return "MissingExport";
    case AmdR600AsmStatus::TooLarge: return "TooLarge";
    case AmdR600AsmStatus::OutOfMemory: return "OutOfMemory";
  }
  return "?";
}

const AmdR600AluOpInfo& alu_op_info(AmdR600AluOp op) {
  const uint32_t i = static_cast<uint32_t>(op);
  return kAluOps[i < kAluOpCount ? i : 0];
}
const AmdR600FetchOpInfo& fetch_op_info(AmdR600FetchOp op) {
  const uint32_t i = static_cast<uint32_t>(op);
  return kFetchOps[i < kFetchOpCount ? i : 0];
}
const AmdR600CfOpInfo& cf_op_info(AmdR600CfOp op) {
  const uint32_t i = static_cast<uint32_t>(op);
  return kCfOps[i < kCfOpCount ? i : 0];
}
AmdR600Slots alu_op_slots(AmdR600AluOp op, AmdR600Generation generation) {
  if (static_cast<uint32_t>(op) >= kAluOpCount) [[unlikely]] return AmdR600Slots::None;
  const AmdR600AluOpInfo& info = alu_op_info(op);
  return generation == AmdR600Generation::R7xx ? info.r7xx : info.r6xx;
}
bool cf_op_value(AmdR600CfOp op, AmdR600Generation generation, uint32_t* out) {
  if (static_cast<uint32_t>(op) >= kCfOpCount) [[unlikely]] return false;
  const AmdR600CfOpInfo& info = cf_op_info(op);
  const int32_t v = generation == AmdR600Generation::R7xx ? info.r7xx : info.r6xx;
  if (v < 0) [[unlikely]] return false;
  *out = static_cast<uint32_t>(v);
  return true;
}
bool fetch_op_value(AmdR600FetchOp op, AmdR600Generation generation, uint32_t* out) {
  if (static_cast<uint32_t>(op) >= kFetchOpCount) [[unlikely]] return false;
  const AmdR600FetchOpInfo& info = fetch_op_info(op);
  const int32_t v = generation == AmdR600Generation::R7xx ? info.r7xx : info.r6xx;
  if (v < 0) [[unlikely]] return false;
  *out = static_cast<uint32_t>(v);
  return true;
}

bool encode_alu(AmdR600Generation generation, const AmdR600AluInstr& instr, const uint32_t sel[3], uint32_t literal_chan[3],
                uint32_t bank_swizzle, bool last, AmdR600AluEncoded* out) {
  if (static_cast<uint32_t>(instr.op) >= kAluOpCount) [[unlikely]] return false;
  const AmdR600AluOpInfo& info = alu_op_info(instr.op);
  const bool three = info.sources == 3;
  const bool r7 = generation == AmdR600Generation::R7xx;
  auto chan = [&](uint32_t i) {
    return instr.src[i].kind == AmdR600SrcKind::Literal ? literal_chan[i] : static_cast<uint32_t>(instr.src[i].chan);
  };
  uint32_t w0 = 0;
  if (info.sources >= 1) {
    w0 |= r6::kSqAluWord0_Src0Sel.place(sel[0]) | r6::kSqAluWord0_Src0Rel.place(instr.src[0].rel) |
          r6::kSqAluWord0_Src0Chan.place(chan(0)) | r6::kSqAluWord0_Src0Neg.place(instr.src[0].neg);
  }
  if (info.sources >= 2) {
    w0 |= r6::kSqAluWord0_Src1Sel.place(sel[1]) | r6::kSqAluWord0_Src1Rel.place(instr.src[1].rel) |
          r6::kSqAluWord0_Src1Chan.place(chan(1)) | r6::kSqAluWord0_Src1Neg.place(instr.src[1].neg);
  }
  // 11.10: the R7xx assembler writes no INDEX_MODE (AR.x is the only index the R7xx word carries).
  w0 |= r6::kSqAluWord0_IndexMode.place(r7 ? 0u : instr.index_mode) | r6::kSqAluWord0_PredSel.place(instr.pred_sel) |
        r6::kSqAluWord0_Last.place(last);
  uint32_t w1 = r6::kSqAluWord1_BankSwizzle.place(bank_swizzle) | r6::kSqAluWord1_DstGpr.place(instr.dst_gpr) |
                r6::kSqAluWord1_DstRel.place(instr.dst_rel) | r6::kSqAluWord1_DstChan.place(instr.dst_chan) |
                r6::kSqAluWord1_Clamp.place(instr.clamp);
  if (three) {
    w1 |= r6::kSqAluWord1Op3_Src2Sel.place(sel[2]) | r6::kSqAluWord1Op3_Src2Rel.place(instr.src[2].rel) |
          r6::kSqAluWord1Op3_Src2Chan.place(chan(2)) | r6::kSqAluWord1Op3_Src2Neg.place(instr.src[2].neg) |
          r6::kSqAluWord1Op3_AluInst.place(info.opcode);
  } else {
    w1 |= r6::kSqAluWord1Op2_Src0Abs.place(instr.src[0].abs) | r6::kSqAluWord1Op2_Src1Abs.place(instr.src[1].abs) |
          r6::kSqAluWord1Op2_UpdateExecuteMask.place(instr.update_execute_mask) |
          r6::kSqAluWord1Op2_UpdatePred.place(instr.update_pred) | r6::kSqAluWord1Op2_WriteMask.place(instr.write);
    // R6xx: OMOD bits 7:6 and a 10-bit opcode at 17:8; R7xx: OMOD bits 6:5 and an 11-bit opcode at 17:7 (11.10).
    w1 |= r7 ? (r7::kSqAluWord1Op2_Omod.place(instr.omod) | r7::kSqAluWord1Op2_AluInst.place(info.opcode))
             : (r6::kSqAluWord1Op2_Omod.place(instr.omod) | r6::kSqAluWord1Op2_AluInst.place(info.opcode));
  }
  out->word0 = w0;
  out->word1 = w1;
  return true;
}

// --- Assembler -------------------------------------------------------------------------------------------------------------
AmdR600Assembler::AmdR600Assembler(const AmdR600Chip& chip, AmdR600ShaderStage stage, allocators::IAllocator& allocator)
    : chip_(chip),
      generation_(chip.generation()),
      stage_(stage),
      allocator_(allocator),
      cfs_(allocator),
      alu_words_(allocator),
      fetch_words_(allocator),
      patches_(allocator),
      push_kinds_(allocator) {}

AmdR600AsmStatus AmdR600Assembler::fail(AmdR600AsmStatus status) {
  if (status_ == AmdR600AsmStatus::Ok) status_ = status;
  return status;
}

// 11.10: MOVA_INT on R7xx and RV670/RS780/RS880, MOVA_GPR_INT (loop index mode, USES_WATERFALL) on the other R6xx chips.
bool AmdR600Assembler::uses_mova_gpr() const {
  return !r7xx() && !chip_.is(Family::RV670) && !chip_.is(Family::RS780) && !chip_.is(Family::RS880);
}
// Section 16: a NOP group after a DST_REL write on R6xx except RV670/RS780/RS880, and on every R7xx chip (sfn's rule).
bool AmdR600Assembler::needs_rel_nop() const { return r7xx() || uses_mova_gpr(); }

uint32_t AmdR600Assembler::next_cf_index() const { return static_cast<uint32_t>(cfs_.count()); }

AmdR600AsmStatus AmdR600Assembler::push_cf(const Cf& cf) {
  if (cfs_.count() >= (1u << 21)) [[unlikely]] return fail(AmdR600AsmStatus::TooLarge);
  if (!cfs_.push_back(cf)) [[unlikely]] return fail(AmdR600AsmStatus::OutOfMemory);
  fetch_cf_ = -1;
  return AmdR600AsmStatus::Ok;
}

AmdR600AsmStatus AmdR600Assembler::track_stack(AmdR600CfOp op, uint32_t pop_count, bool wqm) {
  const uint32_t flags = cf_op_info(op).flags;
  bool opens = false;
  bool opened_non_wqm_push = false;
  // Pops first (a POP_PUSH pops, then pushes).
  // Only the POP forms leave the construct in program order. The POP_COUNT of JUMP, ELSE, LOOP_BREAK and LOOP_CONTINUE applies when
  // the jump is taken (the code after them is still inside the construct), so it does not change the static nesting.
  const bool static_pop = op == AmdR600CfOp::Pop || op == AmdR600CfOp::PopJump || op == AmdR600CfOp::PopPush ||
                          op == AmdR600CfOp::PopPushElse;
  uint32_t pops = static_pop ? pop_count : 0;
  if (op == AmdR600CfOp::AluPopAfter) pops = 1;
  if (op == AmdR600CfOp::AluPop2After) pops = 2;
  if (op == AmdR600CfOp::Pop && pops == 0) pops = 1;
  if (pops) {
    flow_seen_ = true;
    for (uint32_t i = 0; i < pops; ++i) {
      if (push_kinds_.count() == 0) [[unlikely]] return fail(AmdR600AsmStatus::StackUnbalanced);
      const uint8_t kind = push_kinds_[push_kinds_.count() - 1];
      (void)push_kinds_.remove_at(push_kinds_.count() - 1);
      if (kind == 1) --wqm_pushes_;
      else --pushes_;
    }
  }
  if (op == AmdR600CfOp::Push || op == AmdR600CfOp::PushElse || op == AmdR600CfOp::PopPush || op == AmdR600CfOp::PopPushElse ||
      op == AmdR600CfOp::AluPushBefore) {
    if (!push_kinds_.push_back(wqm ? 1 : 0)) [[unlikely]] return fail(AmdR600AsmStatus::OutOfMemory);
    if (wqm) ++wqm_pushes_;
    else ++pushes_;
    opens = true;
    opened_non_wqm_push = !wqm;
  } else if (flags & kCfLoopStart) {
    ++loops_;
    opens = true;
  } else if (op == AmdR600CfOp::LoopEnd) {
    if (loops_ == 0) [[unlikely]] return fail(AmdR600AsmStatus::StackUnbalanced);
    --loops_;
    flow_seen_ = true;
  }
  if (opens) {
    flow_seen_ = true;
    // 11.10 steps 2 and 3: elements = (l + w) * E + p, plus 2 for a non-WQM push or p > 0; entries = ceil(elements / 4).
    uint32_t elements = (loops_ + wqm_pushes_) * chip_.stack_row_elements() + pushes_;
    elements += (opened_non_wqm_push || pushes_ > 0) ? 2u : 0u;
    const uint32_t entries = (elements + 3) / 4;
    max_entries_ = entries > max_entries_ ? entries : max_entries_;
  }
  return AmdR600AsmStatus::Ok;
}

AmdR600AsmStatus AmdR600Assembler::open_alu_clause(AmdR600AluClauseKind kind, bool wqm) {
  Cf cf{};
  cf.kind = CfKind::Alu;
  cf.op = alu_clause_op(kind);
  cf.first = static_cast<uint32_t>(alu_words_.count());
  cf.whole_quad_mode = wqm;
  // The stack effect of a push comes before the clause, of a pop after it; both are counted here (the order within one
  // instruction does not change the maximum except for a push, which is counted after its pops).
  const AmdR600AsmStatus s = track_stack(cf.op, 0, wqm);
  if (s != AmdR600AsmStatus::Ok) [[unlikely]] return s;
  const AmdR600AsmStatus p = push_cf(cf);
  if (p != AmdR600AsmStatus::Ok) [[unlikely]] return p;
  alu_cf_ = static_cast<int64_t>(cfs_.count() - 1);
  prev_slots_ = 0;
  ar_loaded_ = false;
  return AmdR600AsmStatus::Ok;
}

AmdR600AsmStatus AmdR600Assembler::begin_alu_clause(AmdR600AluClauseKind kind, bool whole_quad_mode) {
  if (status_ != AmdR600AsmStatus::Ok) [[unlikely]] return status_;
  if (static_cast<uint32_t>(kind) > static_cast<uint32_t>(AmdR600AluClauseKind::ElseAfter)) [[unlikely]] {
    return fail(AmdR600AsmStatus::BadOperand);
  }
  alu_cf_ = -1;
  fetch_cf_ = -1;
  next_kind_ = kind;
  next_wqm_ = whole_quad_mode;
  return AmdR600AsmStatus::Ok;
}

// A full clause or a kcache conflict: the open clause ends and a plain continuation starts. A push stays on the first part; a pop,
// else, continue or break moves to the part that ends the original clause.
AmdR600AsmStatus AmdR600Assembler::split_alu_clause() {
  Cf& old = cfs_[static_cast<uint64_t>(alu_cf_)];
  const AmdR600AluClauseKind kind = alu_clause_kind(old.op);
  const bool wqm = old.whole_quad_mode;
  AmdR600AluClauseKind next = AmdR600AluClauseKind::Alu;
  if (kind != AmdR600AluClauseKind::Alu && kind != AmdR600AluClauseKind::PushBefore) {
    // The pops of this kind were already counted when the clause opened; moving them to the second part keeps the count.
    old.op = AmdR600CfOp::Alu;
    next = kind;
  }
  const bool had_ar = ar_loaded_;
  Cf cf{};
  cf.kind = CfKind::Alu;
  cf.op = alu_clause_op(next);
  cf.first = static_cast<uint32_t>(alu_words_.count());
  cf.whole_quad_mode = wqm;
  const AmdR600AsmStatus p = push_cf(cf);
  if (p != AmdR600AsmStatus::Ok) [[unlikely]] return p;
  alu_cf_ = static_cast<int64_t>(cfs_.count() - 1);
  prev_slots_ = 0;
  ar_loaded_ = false;
  if (had_ar) {
    // 11.10: AR is loaded once per clause; the continuation loads it again from the same register.
    const AmdR600AsmStatus s = load_address_register(ar_gpr_, ar_chan_);
    if (s != AmdR600AsmStatus::Ok) [[unlikely]] return s;
  }
  return AmdR600AsmStatus::Ok;
}

AmdR600AsmStatus AmdR600Assembler::load_address_register(uint32_t gpr, uint32_t chan) {
  if (status_ != AmdR600AsmStatus::Ok) [[unlikely]] return status_;
  if (gpr >= kGprCount || chan > 3) [[unlikely]] return fail(AmdR600AsmStatus::BadOperand);
  AmdR600AluInstr mova;
  mova.src[0] = AmdR600AluSrc::gpr(gpr, chan);
  mova.write = false;
  if (uses_mova_gpr()) {
    mova.op = AmdR600AluOp::MovaGprInt;
    mova.index_mode = kIndexLoop;
  } else {
    mova.op = AmdR600AluOp::MovaInt;
    mova.dst_chan = 0;
  }
  ar_gpr_ = static_cast<uint8_t>(gpr);
  ar_chan_ = static_cast<uint8_t>(chan);
  ar_known_ = true;
  const AmdR600AsmStatus s = place_group(ArrayView<const AmdR600AluInstr>(&mova, 1), true);
  if (s != AmdR600AsmStatus::Ok) [[unlikely]] return s;
  ar_loaded_ = true;
  if (uses_mova_gpr()) cfs_[static_cast<uint64_t>(alu_cf_)].waterfall = true;
  return AmdR600AsmStatus::Ok;
}

AmdR600AsmStatus AmdR600Assembler::alu_group(ArrayView<const AmdR600AluInstr> group) {
  if (status_ != AmdR600AsmStatus::Ok) [[unlikely]] return status_;
  for (const AmdR600AluInstr& instr : group) {
    // The address register is loaded through load_address_register(), in a group of its own.
    if (static_cast<uint32_t>(instr.op) < kAluOpCount && (alu_op_info(instr.op).flags & kAluMova)) [[unlikely]] {
      return fail(AmdR600AsmStatus::BadSlot);
    }
  }
  return place_group(group, true);
}

AmdR600AsmStatus AmdR600Assembler::check_group(ArrayView<const AmdR600AluInstr> group) const {
  if (status_ != AmdR600AsmStatus::Ok) [[unlikely]] return status_;
  GroupPlan plan{};
  return plan_group(group, &plan);
}

// Steps 1 to 6 of placing a group (everything that depends on the group alone, not on the clause): pure.
AmdR600AsmStatus AmdR600Assembler::plan_group(ArrayView<const AmdR600AluInstr> group, GroupPlan* plan) const {
  if (group.size() == 0 || group.size() > 5) [[unlikely]] return AmdR600AsmStatus::BadSlot;
  // 1. Each instruction on its own.
  bool any_rel_read = false, any_ar_index = false, writes_rel = false, kills = false;
  for (const AmdR600AluInstr& in : group) {
    if (static_cast<uint32_t>(in.op) >= kAluOpCount) [[unlikely]] return AmdR600AsmStatus::BadOperand;
    const AmdR600AluOpInfo& info = alu_op_info(in.op);
    if (alu_op_slots(in.op, generation_) == AmdR600Slots::None) [[unlikely]] return AmdR600AsmStatus::NotOnThisChip;
    if (in.dst_gpr >= kGprCount || in.dst_chan > 3 || in.omod > 3 || in.pred_sel > 3 || in.pred_sel == 1 || in.index_mode > kIndexLoop)
        [[unlikely]] {
      return AmdR600AsmStatus::BadOperand;
    }
    if (info.sources == 3 && (in.omod != 0 || !in.write || in.update_pred || in.update_execute_mask)) [[unlikely]] {
      return AmdR600AsmStatus::BadOperand;   // the three-source form has none of these fields
    }
    bool rel = in.dst_rel;
    for (uint32_t i = 0; i < info.sources; ++i) {
      if (!valid_source(in.src[i], info.sources == 3)) [[unlikely]] return AmdR600AsmStatus::BadOperand;
      rel |= in.src[i].rel;
      any_rel_read |= in.src[i].rel;
    }
    if (rel) {
      if (r7xx() && in.index_mode != kIndexArX) [[unlikely]] return AmdR600AsmStatus::NotOnThisChip;
      any_ar_index |= in.index_mode != kIndexLoop;   // the loop index needs no AR load
    }
    writes_rel |= in.dst_rel && in.write;
    kills |= (info.flags & kAluKill) != 0;
  }
  (void)any_rel_read;

  // 2. Slots.
  int8_t slot_of[5] = {-1, -1, -1, -1, -1};
  uint8_t used = 0;
  uint32_t reductions = 0;
  for (uint32_t i = 0; i < group.size(); ++i) {
    const AmdR600AluInstr& in = group[i];
    const AmdR600Slots slots = alu_op_slots(in.op, generation_);
    const uint8_t vec = static_cast<uint8_t>(1u << in.dst_chan);
    int8_t slot = -1;
    if (slots == AmdR600Slots::Trans) {
      if (!(used & 0x10)) slot = static_cast<int8_t>(kTransSlot);
    } else if (slots == AmdR600Slots::Vector || slots == AmdR600Slots::Reduction) {
      if (!(used & vec)) slot = static_cast<int8_t>(in.dst_chan);
      reductions += slots == AmdR600Slots::Reduction;
    } else {
      if (!(used & vec)) slot = static_cast<int8_t>(in.dst_chan);
      else if (!(used & 0x10)) slot = static_cast<int8_t>(kTransSlot);
    }
    if (slot < 0) [[unlikely]] return AmdR600AsmStatus::SlotTaken;
    slot_of[i] = slot;
    used = static_cast<uint8_t>(used | (1u << slot));
  }
  if (reductions) {
    // 11.10: a reduction occupies all four vector slots with four copies of the same instruction.
    if (reductions != 4 || (used & 0xF) != 0xF) [[unlikely]] return AmdR600AsmStatus::BadSlot;
    AmdR600AluOp op = AmdR600AluOp::AluNop;
    for (uint32_t i = 0; i < group.size(); ++i) {
      if (slot_of[i] == static_cast<int8_t>(kTransSlot)) continue;
      if (op == AmdR600AluOp::AluNop) op = group[i].op;
      if (group[i].op != op || alu_op_slots(group[i].op, generation_) != AmdR600Slots::Reduction) [[unlikely]] {
        return AmdR600AsmStatus::BadSlot;
      }
    }
  }
  // Instruction index per slot.
  int8_t at[5] = {-1, -1, -1, -1, -1};
  for (uint32_t i = 0; i < group.size(); ++i) at[slot_of[i]] = static_cast<int8_t>(i);

  // 3. Literals: distinct values in slot order, at most 4.
  uint32_t literals[4] = {0, 0, 0, 0};
  uint32_t literal_count = 0;
  uint32_t literal_chan[5][3] = {};
  for (uint32_t s = 0; s < 5; ++s) {
    if (at[s] < 0) continue;
    const AmdR600AluInstr& in = group[static_cast<uint32_t>(at[s])];
    for (uint32_t k = 0; k < alu_op_info(in.op).sources; ++k) {
      if (in.src[k].kind != AmdR600SrcKind::Literal) continue;
      uint32_t found = literal_count;
      for (uint32_t j = 0; j < literal_count; ++j) found = (found == literal_count && literals[j] == in.src[k].literal) ? j : found;
      if (found == literal_count) {
        if (literal_count == 4) [[unlikely]] return AmdR600AsmStatus::TooManyLiterals;
        literals[literal_count++] = in.src[k].literal;
      }
      literal_chan[s][k] = found;
    }
  }

  // 4. Constant reads: R6xx at most 4 distinct (constant, channel), R7xx at most 2 distinct (constant, channel pair).
  {
    uint32_t keys[15];
    uint32_t key_count = 0;
    for (uint32_t s = 0; s < 5; ++s) {
      if (at[s] < 0) continue;
      const AmdR600AluInstr& in = group[static_cast<uint32_t>(at[s])];
      for (uint32_t k = 0; k < alu_op_info(in.op).sources; ++k) {
        const AmdR600AluSrc& src = in.src[k];
        if (!is_kcache(src)) continue;
        const uint32_t chan = r7xx() ? src.chan >> 1 : src.chan;
        const uint32_t key = (static_cast<uint32_t>(src.bank) << 16) | (static_cast<uint32_t>(src.index) << 2) | chan;
        bool seen = false;
        for (uint32_t j = 0; j < key_count; ++j) seen |= keys[j] == key;
        if (!seen) keys[key_count++] = key;
      }
    }
    if (key_count > (r7xx() ? 2u : 4u)) [[unlikely]] return AmdR600AsmStatus::ConstantReads;
  }

  // 5. PV/PS: only from a slot the previous group of the same clause wrote.
  bool uses_previous = false;
  for (uint32_t s = 0; s < 5; ++s) {
    if (at[s] < 0) continue;
    const AmdR600AluInstr& in = group[static_cast<uint32_t>(at[s])];
    for (uint32_t k = 0; k < alu_op_info(in.op).sources; ++k) {
      uses_previous |= in.src[k].kind == AmdR600SrcKind::PreviousVector || in.src[k].kind == AmdR600SrcKind::PreviousScalar;
    }
  }

  // 6. Bank swizzle: a cycle for every GPR read with no two different registers on one channel in one cycle.
  uint8_t swizzle[5] = {0, 0, 0, 0, 0};
  {
    // ports[cycle][chan]: register + 1, 0 = free.
    struct Search {
      const AmdR600AluInstr* instr[5];
      uint8_t* swizzle;
      uint16_t ports[3][4];
      bool run(uint32_t slot) {
        if (slot == 5) return true;
        if (!instr[slot]) return run(slot + 1);
        const AmdR600AluInstr& in = *instr[slot];
        const uint32_t sources = alu_op_info(in.op).sources;
        const bool trans = slot == kTransSlot;
        uint32_t constants = 0;
        if (trans) {
          for (uint32_t k = 0; k < sources; ++k) constants += is_trans_constant(in.src[k]);
          if (constants > 2) return false;
        }
        const uint32_t options = trans ? 4 : 6;
        for (uint32_t option = 0; option < options; ++option) {
          const uint8_t* cycles = trans ? kSclCycles[option] : kVecCycles[option];
          uint16_t saved[3][4];
          for (uint32_t c = 0; c < 3; ++c)
            for (uint32_t h = 0; h < 4; ++h) saved[c][h] = ports[c][h];
          bool ok = true;
          for (uint32_t k = 0; k < sources && ok; ++k) {
            const AmdR600AluSrc& src = in.src[k];
            const bool gpr = src.kind == AmdR600SrcKind::Gpr;
            const bool previous = src.kind == AmdR600SrcKind::PreviousVector || src.kind == AmdR600SrcKind::PreviousScalar;
            if (trans && (gpr || previous) && cycles[k] < constants) ok = false;
            if (!gpr || !ok) continue;
            uint16_t& port = ports[cycles[k]][src.chan];
            const uint16_t want = static_cast<uint16_t>(src.index + 1);
            ok = port == 0 || port == want;
            port = want;
          }
          if (ok && run(slot + 1)) {
            swizzle[slot] = static_cast<uint8_t>(option);
            return true;
          }
          for (uint32_t c = 0; c < 3; ++c)
            for (uint32_t h = 0; h < 4; ++h) ports[c][h] = saved[c][h];
        }
        return false;
      }
    } search{};
    for (uint32_t s = 0; s < 5; ++s) search.instr[s] = at[s] < 0 ? nullptr : &group[static_cast<uint32_t>(at[s])];
    search.swizzle = swizzle;
    if (!search.run(0)) [[unlikely]] return AmdR600AsmStatus::BankSwizzle;
  }

  // Group-alone kcache fit: the distinct constant lines must fit two sets of up to two consecutive lines in one bank each.
  {
    uint32_t lines[15];
    uint32_t line_count = 0;
    for (uint32_t s = 0; s < 5; ++s) {
      if (at[s] < 0) continue;
      const AmdR600AluInstr& in = group[static_cast<uint32_t>(at[s])];
      for (uint32_t k = 0; k < alu_op_info(in.op).sources; ++k) {
        if (!is_kcache(in.src[k])) continue;
        const uint32_t key = (static_cast<uint32_t>(in.src[k].bank) << 16) | (in.src[k].index / 16u);
        bool seen = false;
        for (uint32_t j = 0; j < line_count; ++j) seen |= lines[j] == key;
        if (!seen) lines[line_count++] = key;
      }
    }
    // Two sets: either at most two lines, or pairs of consecutive lines of one bank.
    uint32_t sets = 0;
    bool taken[15] = {};
    for (uint32_t i = 0; i < line_count; ++i) {
      if (taken[i]) continue;
      taken[i] = true;
      ++sets;
      for (uint32_t j = 0; j < line_count; ++j) {
        if (!taken[j] && (lines[j] == lines[i] + 1 || lines[j] + 1 == lines[i])) {
          taken[j] = true;
          break;
        }
      }
    }
    if (sets > 2) [[unlikely]] return AmdR600AsmStatus::KcacheLines;
  }

  for (uint32_t s = 0; s < 5; ++s) plan->at[s] = at[s];
  plan->used = used;
  for (uint32_t j = 0; j < 4; ++j) plan->literals[j] = literals[j];
  plan->literal_count = literal_count;
  for (uint32_t s = 0; s < 5; ++s)
    for (uint32_t k = 0; k < 3; ++k) plan->literal_chan[s][k] = literal_chan[s][k];
  for (uint32_t s = 0; s < 5; ++s) plan->swizzle[s] = swizzle[s];
  plan->any_ar_index = any_ar_index;
  plan->writes_rel = writes_rel;
  plan->kills = kills;
  plan->uses_previous = uses_previous;
  return AmdR600AsmStatus::Ok;
}

AmdR600AsmStatus AmdR600Assembler::place_group(ArrayView<const AmdR600AluInstr> group, bool allow_split) {
  GroupPlan plan{};
  const AmdR600AsmStatus planned = plan_group(group, &plan);
  if (planned != AmdR600AsmStatus::Ok) [[unlikely]] return fail(planned);
  const int8_t* at = plan.at;
  const uint8_t used = plan.used;
  const uint32_t* literals = plan.literals;
  const uint32_t literal_count = plan.literal_count;
  const uint32_t literal_words = (literal_count + 1) & ~1u;
  const bool any_ar_index = plan.any_ar_index, writes_rel = plan.writes_rel, kills = plan.kills, uses_previous = plan.uses_previous;

  // 7. The clause: open one if needed, then fit the kcache lines and the size, splitting once if allowed.
  if (alu_cf_ < 0) {
    const AmdR600AsmStatus s = open_alu_clause(next_kind_, next_wqm_);
    if (s != AmdR600AsmStatus::Ok) [[unlikely]] return s;
    next_kind_ = AmdR600AluClauseKind::Alu;
    next_wqm_ = false;
  }
  const uint32_t units = static_cast<uint32_t>(group.size()) + literal_words / 2;
  const bool rel_nop = writes_rel && needs_rel_nop();
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    Cf& cf = cfs_[static_cast<uint64_t>(alu_cf_)];
    Kcache k{{cf.kcache_mode[0], cf.kcache_mode[1]}, {cf.kcache_bank[0], cf.kcache_bank[1]}, {cf.kcache_addr[0], cf.kcache_addr[1]}};
    bool fits = cf.count + units + (rel_nop ? 1u : 0u) <= kMaxAluClauseSlots;
    for (uint32_t s = 0; s < 5 && fits; ++s) {
      if (at[s] < 0) continue;
      const AmdR600AluInstr& in = group[static_cast<uint32_t>(at[s])];
      for (uint32_t j = 0; j < alu_op_info(in.op).sources && fits; ++j) {
        const AmdR600AluSrc& src = in.src[j];
        if (!is_kcache(src)) continue;
        const uint32_t line = src.index / 16u;
        bool placed = false;
        for (uint32_t set = 0; set < 2 && !placed; ++set) {
          placed = k.mode[set] != 0 && k.bank[set] == src.bank && line >= k.addr[set] && line < k.addr[set] + k.mode[set];
        }
        for (uint32_t set = 0; set < 2 && !placed; ++set) {
          // Extend a one-line set upward.
          if (k.mode[set] == 1 && k.bank[set] == src.bank && line == k.addr[set] + 1u) {
            k.mode[set] = 2;
            placed = true;
          }
        }
        for (uint32_t set = 0; set < 2 && !placed; ++set) {
          if (k.mode[set] == 0) {
            k.mode[set] = 1;
            k.bank[set] = src.bank;
            k.addr[set] = static_cast<uint8_t>(line);
            placed = true;
          }
        }
        fits = placed;
      }
    }
    if (fits && uses_previous && cf.count == 0) [[unlikely]] return fail(AmdR600AsmStatus::PreviousResult);
    if (fits) {
      for (uint32_t s = 0; s < 5; ++s) {
        if (at[s] < 0) continue;
        const AmdR600AluInstr& in = group[static_cast<uint32_t>(at[s])];
        for (uint32_t j = 0; j < alu_op_info(in.op).sources; ++j) {
          const AmdR600AluSrc& src = in.src[j];
          if (src.kind == AmdR600SrcKind::PreviousVector && !(prev_slots_ & (1u << src.chan))) [[unlikely]] {
            return fail(AmdR600AsmStatus::PreviousResult);
          }
          if (src.kind == AmdR600SrcKind::PreviousScalar && !(prev_slots_ & 0x10)) [[unlikely]] {
            return fail(AmdR600AsmStatus::PreviousResult);
          }
        }
      }
      // A relative access needs AR in this clause (except MOVA_GPR_INT's own loop-index read).
      if (any_ar_index && !ar_loaded_) [[unlikely]] return fail(AmdR600AsmStatus::NoAddressRegister);
      // Encode.
      for (uint32_t s = 0; s < 5; ++s) {
        if (at[s] < 0) continue;
        const AmdR600AluInstr& in = group[static_cast<uint32_t>(at[s])];
        uint32_t sel[3] = {0, 0, 0};
        for (uint32_t j = 0; j < 3; ++j) sel[j] = plain_select(in.src[j]);
        bool last = true;
        for (uint32_t t = s + 1; t < 5; ++t) last &= at[t] < 0;
        AmdR600AluEncoded e{};
        if (!encode_alu(generation_, in, sel, plan.literal_chan[s], plan.swizzle[s], last, &e)) [[unlikely]] {
          return fail(AmdR600AsmStatus::BadOperand);
        }
        const uint32_t word0 = static_cast<uint32_t>(alu_words_.count());
        if (!alu_words_.push_back(e.word0) || !alu_words_.push_back(e.word1)) [[unlikely]] return fail(AmdR600AsmStatus::OutOfMemory);
        for (uint32_t j = 0; j < alu_op_info(in.op).sources; ++j) {
          if (!is_kcache(in.src[j])) continue;
          KcachePatch p{};
          p.word = j == 2 ? word0 + 1 : word0;
          p.shift = static_cast<uint8_t>(j == 0 ? 0 : j == 1 ? 13 : 0);
          p.index = in.src[j].index;
          p.cf = static_cast<uint32_t>(alu_cf_);
          const uint32_t line = in.src[j].index / 16u;
          for (uint32_t set = 0; set < 2; ++set) {
            if (k.mode[set] != 0 && k.bank[set] == in.src[j].bank && line >= k.addr[set] && line < k.addr[set] + k.mode[set]) {
              p.set = static_cast<uint8_t>(set);
              break;
            }
          }
          if (!patches_.push_back(p)) [[unlikely]] return fail(AmdR600AsmStatus::OutOfMemory);
        }
        // Writes: track the highest GPR (clause temporaries 124..127 are not counted) and the AR source.
        const bool writes = in.write || alu_op_info(in.op).sources == 3;
        if (writes && !in.dst_rel && in.dst_gpr < kGprCount - kClauseTempGprs) {
          max_gpr_ = in.dst_gpr + 1u > max_gpr_ ? in.dst_gpr + 1u : max_gpr_;
        }
        if (writes && ar_known_ && (in.dst_rel || (in.dst_gpr == ar_gpr_ && in.dst_chan == ar_chan_)) &&
            (alu_op_info(in.op).flags & kAluMova) == 0) {
          ar_known_ = false;   // the source of AR changed: a later split cannot reload it
        }
        for (uint32_t j = 0; j < alu_op_info(in.op).sources; ++j) {
          if (in.src[j].kind == AmdR600SrcKind::Gpr && in.src[j].index < kGprCount - kClauseTempGprs) {
            max_gpr_ = in.src[j].index + 1u > max_gpr_ ? in.src[j].index + 1u : max_gpr_;
          }
        }
      }
      for (uint32_t j = 0; j < literal_words; ++j) {
        if (!alu_words_.push_back(j < literal_count ? literals[j] : 0u)) [[unlikely]] return fail(AmdR600AsmStatus::OutOfMemory);
      }
      Cf& now = cfs_[static_cast<uint64_t>(alu_cf_)];
      now.count += units;
      for (uint32_t set = 0; set < 2; ++set) {
        now.kcache_mode[set] = k.mode[set];
        now.kcache_bank[set] = k.bank[set];
        now.kcache_addr[set] = k.addr[set];
      }
      prev_slots_ = used;
      kills_ |= kills;
      if (rel_nop) {
        // Section 16: the relative write is not visible to the next group: a group of one NOP follows.
        AmdR600AluInstr nop;
        nop.op = AmdR600AluOp::AluNop;
        nop.write = false;
        AmdR600AluEncoded e{};
        const uint32_t none[3] = {0, 0, 0};
        uint32_t chans[3] = {0, 0, 0};
        (void)encode_alu(generation_, nop, none, chans, 0, true, &e);
        if (!alu_words_.push_back(e.word0) || !alu_words_.push_back(e.word1)) [[unlikely]] return fail(AmdR600AsmStatus::OutOfMemory);
        now.count += 1;
        prev_slots_ = 0;
      }
      return AmdR600AsmStatus::Ok;
    }
    if (!allow_split || attempt == 1 || cf.count == 0) [[unlikely]] {
      // A group that alone does not fit a fresh clause.
      return fail(cf.count + units > kMaxAluClauseSlots ? AmdR600AsmStatus::TooLarge : AmdR600AsmStatus::KcacheLines);
    }
    if (uses_previous) [[unlikely]] return fail(AmdR600AsmStatus::PreviousResult);
    const AmdR600AsmStatus s = split_alu_clause();
    if (s != AmdR600AsmStatus::Ok) [[unlikely]] return s;
    if (any_ar_index && !ar_loaded_) [[unlikely]] return fail(AmdR600AsmStatus::NoAddressRegister);
  }
  return fail(AmdR600AsmStatus::KcacheLines);
}

AmdR600AsmStatus AmdR600Assembler::vertex_fetch(const AmdR600VtxInstr& v) {
  if (status_ != AmdR600AsmStatus::Ok) [[unlikely]] return status_;
  uint32_t inst = 0;
  if (!fetch_op_value(v.op, generation_, &inst)) [[unlikely]] return fail(AmdR600AsmStatus::NotOnThisChip);
  if ((fetch_op_info(v.op).flags & kFetchVtx) == 0 || (fetch_op_info(v.op).flags & kFetchMem)) [[unlikely]] {
    return fail(AmdR600AsmStatus::BadOperand);   // the memory reads use their own word layout, not offered here
  }
  if (v.fetch_type > 2 || v.src_gpr >= kGprCount || v.src_sel_x > 3 || v.dst_gpr >= kGprCount || v.mega_fetch_count > 63 ||
      v.data_format > 63 || v.num_format > 2 || v.endian_swap > 3) [[unlikely]] {
    return fail(AmdR600AsmStatus::BadOperand);
  }
  for (uint8_t s : v.dst_sel) {
    if (s > 7 || s == 6) [[unlikely]] return fail(AmdR600AsmStatus::BadOperand);
  }
  const uint32_t max = r7xx() ? 16u : 8u;
  if (fetch_cf_ < 0 || cfs_[static_cast<uint64_t>(fetch_cf_)].kind != CfKind::Vtx || cfs_[static_cast<uint64_t>(fetch_cf_)].count >= max) {
    Cf cf{};
    cf.kind = CfKind::Vtx;
    cf.op = AmdR600CfOp::Vtx;
    cf.first = static_cast<uint32_t>(fetch_words_.count() / 4);
    const AmdR600AsmStatus s = push_cf(cf);
    if (s != AmdR600AsmStatus::Ok) [[unlikely]] return s;
    fetch_cf_ = static_cast<int64_t>(cfs_.count() - 1);
    fetch_written_[0] = fetch_written_[1] = 0;
    alu_cf_ = -1;
  }
  const bool sem = v.op == AmdR600FetchOp::Semfetch;
  const uint32_t w0 = r6::kSqVtxWord0_VtxInst.place(inst) | r6::kSqVtxWord0_FetchType.place(v.fetch_type) |
                      r6::kSqVtxWord0_BufferId.place(v.buffer_id) | r6::kSqVtxWord0_SrcGpr.place(v.src_gpr) |
                      r6::kSqVtxWord0_SrcRel.place(v.src_rel) | r6::kSqVtxWord0_SrcSelX.place(v.src_sel_x) |
                      r6::kSqVtxWord0_MegaFetchCount.place(v.mega_fetch_count);
  uint32_t w1 = r6::kSqVtxWord1_DstSelX.place(v.dst_sel[0]) | r6::kSqVtxWord1_DstSelY.place(v.dst_sel[1]) |
                r6::kSqVtxWord1_DstSelZ.place(v.dst_sel[2]) | r6::kSqVtxWord1_DstSelW.place(v.dst_sel[3]) |
                r6::kSqVtxWord1_UseConstFields.place(v.use_const_fields) | r6::kSqVtxWord1_DataFormat.place(v.data_format) |
                r6::kSqVtxWord1_NumFormatAll.place(v.num_format) | r6::kSqVtxWord1_FormatCompAll.place(v.format_comp_signed) |
                r6::kSqVtxWord1_SrfModeAll.place(v.srf_mode_all);
  w1 |= sem ? r6::kSqVtxWord1Sem_SemanticId.place(v.semantic_id)
            : (r6::kSqVtxWord1Gpr_DstGpr.place(v.dst_gpr) | r6::kSqVtxWord1Gpr_DstRel.place(v.dst_rel));
  const uint32_t w2 = r6::kSqVtxWord2_Offset.place(v.offset) | r6::kSqVtxWord2_EndianSwap.place(v.endian_swap) |
                      r6::kSqVtxWord2_MegaFetch.place(v.mega_fetch);
  if (!fetch_words_.push_back(w0) || !fetch_words_.push_back(w1) || !fetch_words_.push_back(w2) || !fetch_words_.push_back(0))
      [[unlikely]] {
    return fail(AmdR600AsmStatus::OutOfMemory);
  }
  cfs_[static_cast<uint64_t>(fetch_cf_)].count += 1;
  if (!sem && !v.dst_rel && v.dst_gpr < kGprCount - kClauseTempGprs) max_gpr_ = v.dst_gpr + 1u > max_gpr_ ? v.dst_gpr + 1u : max_gpr_;
  if (v.src_gpr < kGprCount - kClauseTempGprs) max_gpr_ = v.src_gpr + 1u > max_gpr_ ? v.src_gpr + 1u : max_gpr_;
  if (!sem) fetch_written_[v.dst_gpr >> 6] |= 1ull << (v.dst_gpr & 63);
  return AmdR600AsmStatus::Ok;
}

AmdR600AsmStatus AmdR600Assembler::texture(const AmdR600TexInstr& t) {
  if (status_ != AmdR600AsmStatus::Ok) [[unlikely]] return status_;
  uint32_t inst = 0;
  if (!fetch_op_value(t.op, generation_, &inst)) [[unlikely]] return fail(AmdR600AsmStatus::NotOnThisChip);
  if (fetch_op_info(t.op).flags & (kFetchVtx | kFetchMem)) [[unlikely]] return fail(AmdR600AsmStatus::BadOperand);
  if (t.src_gpr >= kGprCount || t.dst_gpr >= kGprCount || t.sampler_id > 31 || t.lod_bias < -64 || t.lod_bias > 63) [[unlikely]] {
    return fail(AmdR600AsmStatus::BadOperand);
  }
  for (uint32_t i = 0; i < 4; ++i) {
    if (t.dst_sel[i] > 7 || t.dst_sel[i] == 6 || t.src_sel[i] > 5) [[unlikely]] return fail(AmdR600AsmStatus::BadOperand);
  }
  for (int8_t o : t.offset) {
    if (o < -16 || o > 15) [[unlikely]] return fail(AmdR600AsmStatus::BadOperand);
  }
  const uint32_t max = r7xx() ? 16u : 8u;
  // 11.10: results become visible at clause end, so reading a GPR the clause writes needs a new clause.
  const bool reads_written = (fetch_written_[t.src_gpr >> 6] >> (t.src_gpr & 63)) & 1;
  if (fetch_cf_ < 0 || cfs_[static_cast<uint64_t>(fetch_cf_)].kind != CfKind::Tex || cfs_[static_cast<uint64_t>(fetch_cf_)].count >= max ||
      reads_written || t.src_rel) {
    Cf cf{};
    cf.kind = CfKind::Tex;
    cf.op = AmdR600CfOp::Tex;
    cf.first = static_cast<uint32_t>(fetch_words_.count() / 4);
    const AmdR600AsmStatus s = push_cf(cf);
    if (s != AmdR600AsmStatus::Ok) [[unlikely]] return s;
    fetch_cf_ = static_cast<int64_t>(cfs_.count() - 1);
    fetch_written_[0] = fetch_written_[1] = 0;
    alu_cf_ = -1;
  }
  const uint32_t w0 = r6::kSqTexWord0_TexInst.place(inst) | r6::kSqTexWord0_FetchWholeQuad.place(t.fetch_whole_quad) |
                      r6::kSqTexWord0_ResourceId.place(t.resource_id) | r6::kSqTexWord0_SrcGpr.place(t.src_gpr) |
                      r6::kSqTexWord0_SrcRel.place(t.src_rel);
  const uint32_t w1 = r6::kSqTexWord1_DstGpr.place(t.dst_gpr) | r6::kSqTexWord1_DstRel.place(t.dst_rel) |
                      r6::kSqTexWord1_DstSelX.place(t.dst_sel[0]) | r6::kSqTexWord1_DstSelY.place(t.dst_sel[1]) |
                      r6::kSqTexWord1_DstSelZ.place(t.dst_sel[2]) | r6::kSqTexWord1_DstSelW.place(t.dst_sel[3]) |
                      r6::kSqTexWord1_LodBias.place(static_cast<uint32_t>(static_cast<int32_t>(t.lod_bias))) |
                      r6::kSqTexWord1_CoordTypeX.place(t.coord_normalized[0]) | r6::kSqTexWord1_CoordTypeY.place(t.coord_normalized[1]) |
                      r6::kSqTexWord1_CoordTypeZ.place(t.coord_normalized[2]) | r6::kSqTexWord1_CoordTypeW.place(t.coord_normalized[3]);
  const uint32_t w2 = r6::kSqTexWord2_OffsetX.place(static_cast<uint32_t>(static_cast<int32_t>(t.offset[0]))) |
                      r6::kSqTexWord2_OffsetY.place(static_cast<uint32_t>(static_cast<int32_t>(t.offset[1]))) |
                      r6::kSqTexWord2_OffsetZ.place(static_cast<uint32_t>(static_cast<int32_t>(t.offset[2]))) |
                      r6::kSqTexWord2_SamplerId.place(t.sampler_id) | r6::kSqTexWord2_SrcSelX.place(t.src_sel[0]) |
                      r6::kSqTexWord2_SrcSelY.place(t.src_sel[1]) | r6::kSqTexWord2_SrcSelZ.place(t.src_sel[2]) |
                      r6::kSqTexWord2_SrcSelW.place(t.src_sel[3]);
  if (!fetch_words_.push_back(w0) || !fetch_words_.push_back(w1) || !fetch_words_.push_back(w2) || !fetch_words_.push_back(0))
      [[unlikely]] {
    return fail(AmdR600AsmStatus::OutOfMemory);
  }
  cfs_[static_cast<uint64_t>(fetch_cf_)].count += 1;
  if (!t.dst_rel && t.dst_gpr < kGprCount - kClauseTempGprs) max_gpr_ = t.dst_gpr + 1u > max_gpr_ ? t.dst_gpr + 1u : max_gpr_;
  if (t.src_gpr < kGprCount - kClauseTempGprs) max_gpr_ = t.src_gpr + 1u > max_gpr_ ? t.src_gpr + 1u : max_gpr_;
  fetch_written_[t.dst_gpr >> 6] |= 1ull << (t.dst_gpr & 63);
  return AmdR600AsmStatus::Ok;
}

AmdR600AsmStatus AmdR600Assembler::export_(const AmdR600Export& e) {
  if (status_ != AmdR600AsmStatus::Ok) [[unlikely]] return status_;
  if (static_cast<uint32_t>(e.type) > 2 || e.array_base >= (1u << 13) || e.gpr >= kGprCount || e.burst == 0 || e.burst > 16 ||
      e.gpr + e.burst > kGprCount) [[unlikely]] {
    return fail(AmdR600AsmStatus::BadOperand);
  }
  for (uint8_t s : e.swizzle) {
    if (s > 7 || s == 6) [[unlikely]] return fail(AmdR600AsmStatus::BadOperand);
  }
  Cf cf{};
  cf.kind = CfKind::Export;
  cf.op = AmdR600CfOp::Export;
  cf.exp = e;
  alu_cf_ = -1;
  const uint32_t top = e.gpr + e.burst;
  if (top <= kGprCount - kClauseTempGprs && !e.rel) max_gpr_ = top > max_gpr_ ? top : max_gpr_;
  return push_cf(cf);
}

AmdR600AsmStatus AmdR600Assembler::mem_export(const AmdR600MemExport& m) {
  if (status_ != AmdR600AsmStatus::Ok) [[unlikely]] return status_;
  uint32_t value = 0;
  if (!cf_op_value(m.op, generation_, &value)) [[unlikely]] return fail(AmdR600AsmStatus::NotOnThisChip);
  if ((cf_op_info(m.op).flags & kCfMem) == 0 || m.type > 3 || m.array_base >= (1u << 13) || m.array_size >= (1u << 12) ||
      m.comp_mask > 0xF || m.gpr >= kGprCount || m.index_gpr >= kGprCount || m.elem_size > 3 || m.burst == 0 || m.burst > 16)
      [[unlikely]] {
    return fail(AmdR600AsmStatus::BadOperand);
  }
  Cf cf{};
  cf.kind = CfKind::Mem;
  cf.op = m.op;
  cf.mem = m;
  alu_cf_ = -1;
  const uint32_t top = static_cast<uint32_t>(m.gpr) + m.burst;
  if (top <= kGprCount - kClauseTempGprs && !m.rel) max_gpr_ = top > max_gpr_ ? top : max_gpr_;
  return push_cf(cf);
}

AmdR600AsmStatus AmdR600Assembler::flow(const AmdR600CfFlow& f, uint32_t* index) {
  if (status_ != AmdR600AsmStatus::Ok) [[unlikely]] return status_;
  uint32_t value = 0;
  if (!cf_op_value(f.op, generation_, &value)) [[unlikely]] return fail(AmdR600AsmStatus::NotOnThisChip);
  const uint32_t flags = cf_op_info(f.op).flags;
  if (flags & (kCfClause | kCfExp | kCfMem | kCfAlu)) [[unlikely]] return fail(AmdR600AsmStatus::BadOperand);
  if (f.pop_count > 7 || f.cf_const > 31 || f.cond > 3 || f.call_count > 63) [[unlikely]] return fail(AmdR600AsmStatus::BadOperand);
  if ((flags & kCfUncond) && f.cond != 0) [[unlikely]] return fail(AmdR600AsmStatus::BadOperand);
  const AmdR600AsmStatus s = track_stack(f.op, f.pop_count, f.whole_quad_mode);
  if (s != AmdR600AsmStatus::Ok) [[unlikely]] return s;
  Cf cf{};
  cf.kind = CfKind::Plain;
  cf.op = f.op;
  cf.flow = f;
  alu_cf_ = -1;
  if (index) *index = static_cast<uint32_t>(cfs_.count());
  return push_cf(cf);
}

AmdR600AsmStatus AmdR600Assembler::set_target(uint32_t cf_index, uint32_t target) {
  if (status_ != AmdR600AsmStatus::Ok) [[unlikely]] return status_;
  if (cf_index >= cfs_.count() || cfs_[cf_index].kind != CfKind::Plain) [[unlikely]] return fail(AmdR600AsmStatus::BadTarget);
  cfs_[cf_index].flow.target = target;
  return AmdR600AsmStatus::Ok;
}

uint32_t AmdR600Assembler::cf_value(AmdR600CfOp op) const {
  uint32_t v = 0;
  (void)cf_op_value(op, generation_, &v);
  return v;
}

AmdR600AsmStatus AmdR600Assembler::finish(List<uint32_t>& out, AmdR600ProgramInfo* info) {
  out.clear();
  if (status_ != AmdR600AsmStatus::Ok) [[unlikely]] return status_;
  if (pushes_ || wqm_pushes_ || loops_) [[unlikely]] return fail(AmdR600AsmStatus::StackUnbalanced);

  // The end: RET for the fetch shader, END_OF_PROGRAM on the last CF instruction otherwise (a NOP after an ALU clause).
  if (stage_ == AmdR600ShaderStage::Fetch) {
    if (cfs_.count() == 0 || cfs_[cfs_.count() - 1].kind != CfKind::Plain || cfs_[cfs_.count() - 1].op != AmdR600CfOp::Ret) {
      AmdR600CfFlow ret;
      ret.op = AmdR600CfOp::Ret;
      const AmdR600AsmStatus s = flow(ret);
      if (s != AmdR600AsmStatus::Ok) [[unlikely]] return s;
    }
  } else {
    if (cfs_.count() == 0 || cfs_[cfs_.count() - 1].kind == CfKind::Alu || cfs_[cfs_.count() - 1].kind == CfKind::Tex ||
        cfs_[cfs_.count() - 1].kind == CfKind::Vtx) {
      AmdR600CfFlow nop;
      nop.op = AmdR600CfOp::Nop;
      const AmdR600AsmStatus s = flow(nop);
      if (s != AmdR600AsmStatus::Ok) [[unlikely]] return s;
    }
    cfs_[cfs_.count() - 1].eop = true;
  }

  // Exports: the last of each type is EXPORT_DONE; required exports per stage.
  int64_t last_of[3] = {-1, -1, -1};
  uint8_t colours = 0;
  bool depth = false, position = false, parameter = false;
  for (uint64_t i = 0; i < cfs_.count(); ++i) {
    if (cfs_[i].kind != CfKind::Export) continue;
    const AmdR600Export& e = cfs_[i].exp;
    last_of[static_cast<uint32_t>(e.type)] = static_cast<int64_t>(i);
    if (e.type == AmdR600ExportType::Pixel) {
      if (e.array_base == 61) depth = true;
      else if (e.array_base < 8) {
        const uint32_t top = e.array_base + e.burst;
        colours = static_cast<uint8_t>(top > colours ? top : colours);
      }
    }
    position |= e.type == AmdR600ExportType::Position;
    parameter |= e.type == AmdR600ExportType::Parameter;
  }
  for (int64_t i : last_of) {
    if (i >= 0) cfs_[static_cast<uint64_t>(i)].done = true;
  }
  if (stage_ == AmdR600ShaderStage::Vertex && (!position || !parameter)) [[unlikely]] return fail(AmdR600AsmStatus::MissingExport);
  if (stage_ == AmdR600ShaderStage::Pixel && colours == 0 && !depth) [[unlikely]] return fail(AmdR600AsmStatus::MissingExport);

  for (uint64_t i = 0; i < cfs_.count(); ++i) {
    if (cfs_[i].kind == CfKind::Plain && (cf_op_info(cfs_[i].op).flags & (kCfBranch | kCfLoop | kCfCall)) &&
        cfs_[i].op != AmdR600CfOp::CallFs && cfs_[i].flow.target > cfs_.count()) [[unlikely]] {
      return fail(AmdR600AsmStatus::BadTarget);
    }
  }

  // Layout: CF words, then each clause in CF order (fetch clauses on a 4-word boundary).
  const uint64_t cf_words = cfs_.count() * 2;
  uint64_t cursor = cf_words;
  uint32_t alu_clauses = 0, fetch_clauses = 0;
  List<uint32_t> address(allocator_);
  if (!address.resize(cfs_.count())) [[unlikely]] return fail(AmdR600AsmStatus::OutOfMemory);
  for (uint64_t i = 0; i < cfs_.count(); ++i) {
    const Cf& cf = cfs_[i];
    if (cf.kind == CfKind::Alu) {
      address[i] = static_cast<uint32_t>(cursor / 2);
      cursor += static_cast<uint64_t>(cf.count) * 2;
      ++alu_clauses;
    } else if (cf.kind == CfKind::Tex || cf.kind == CfKind::Vtx) {
      cursor = (cursor + 3) & ~3ull;
      address[i] = static_cast<uint32_t>(cursor / 2);
      cursor += static_cast<uint64_t>(cf.count) * 4;
      ++fetch_clauses;
    }
  }
  if (cursor / 2 >= (1u << 22)) [[unlikely]] return fail(AmdR600AsmStatus::TooLarge);
  if (!out.resize(cursor)) [[unlikely]] return fail(AmdR600AsmStatus::OutOfMemory);
  for (uint64_t i = 0; i < cursor; ++i) out[i] = 0;

  // Kcache selects: 128 + 32 * set + (constant - 16 * line of the set).
  for (const KcachePatch& p : patches_.view()) {
    const Cf& cf = cfs_[p.cf];
    const uint32_t sel = kSelKcache0 + 32u * p.set + (p.index - 16u * cf.kcache_addr[p.set]);
    alu_words_[p.word] = (alu_words_[p.word] & ~(0x1FFu << p.shift)) | (sel << p.shift);
  }

  for (uint64_t i = 0; i < cfs_.count(); ++i) {
    const Cf& cf = cfs_[i];
    uint32_t w0 = 0, w1 = 0;
    switch (cf.kind) {
      case CfKind::Alu: {
        w0 = r6::kSqCfAluWord0_Addr.place(address[i]) | r6::kSqCfAluWord0_KcacheBank0.place(cf.kcache_bank[0]) |
             r6::kSqCfAluWord0_KcacheBank1.place(cf.kcache_bank[1]) | r6::kSqCfAluWord0_KcacheMode0.place(cf.kcache_mode[0]);
        w1 = r6::kSqCfAluWord1_KcacheMode1.place(cf.kcache_mode[1]) | r6::kSqCfAluWord1_KcacheAddr0.place(cf.kcache_addr[0]) |
             r6::kSqCfAluWord1_KcacheAddr1.place(cf.kcache_addr[1]) | r6::kSqCfAluWord1_Count.place(cf.count - 1) |
             r6::kSqCfAluWord1_UsesWaterfall.place(cf.waterfall && !r7xx()) |
             r6::kSqCfAluWord1_CfInst.place(alu_clause_cf(alu_clause_kind(cf.op))) |
             r6::kSqCfAluWord1_WholeQuadMode.place(cf.whole_quad_mode) | r6::kSqCfAluWord1_Barrier.place(1);
        for (uint32_t j = 0; j < cf.count * 2; ++j) out[static_cast<uint64_t>(address[i]) * 2 + j] = alu_words_[cf.first + j];
        break;
      }
      case CfKind::Tex:
      case CfKind::Vtx: {
        w0 = address[i];
        w1 = r6::kSqCfWord1_Count.place((cf.count - 1) & 7) | r6::kSqCfWord1_CfInst.place(cf_value(cf.op)) |
             r6::kSqCfWord1_Barrier.place(1);
        if (r7xx()) w1 |= r7::kSqCfWord1_Count_3.place((cf.count - 1) >> 3);
        for (uint32_t j = 0; j < cf.count * 4; ++j) out[static_cast<uint64_t>(address[i]) * 2 + j] = fetch_words_[cf.first * 4 + j];
        break;
      }
      case CfKind::Plain: {
        const bool has_target = (cf_op_info(cf.op).flags & (kCfBranch | kCfLoop | kCfCall)) && cf.op != AmdR600CfOp::CallFs;
        w0 = has_target ? cf.flow.target : 0;
        w1 = r6::kSqCfWord1_PopCount.place(cf.flow.pop_count) | r6::kSqCfWord1_CfConst.place(cf.flow.cf_const) |
             r6::kSqCfWord1_Cond.place(cf.flow.cond) | r6::kSqCfWord1_CallCount.place(cf.flow.call_count) |
             r6::kSqCfWord1_EndOfProgram.place(cf.eop) | r6::kSqCfWord1_ValidPixelMode.place(cf.flow.valid_pixel_mode) |
             r6::kSqCfWord1_CfInst.place(cf_value(cf.op)) | r6::kSqCfWord1_WholeQuadMode.place(cf.flow.whole_quad_mode) |
             r6::kSqCfWord1_Barrier.place(1);
        break;
      }
      case CfKind::Export: {
        const AmdR600Export& e = cf.exp;
        w0 = r6::kSqCfAllocExportWord0_ArrayBase.place(e.array_base) | r6::kSqCfAllocExportWord0_Type.place(static_cast<uint32_t>(e.type)) |
             r6::kSqCfAllocExportWord0_RwGpr.place(e.gpr) | r6::kSqCfAllocExportWord0_RwRel.place(e.rel);
        w1 = r6::kSqCfAllocExportWord1Swiz_SelX.place(e.swizzle[0]) | r6::kSqCfAllocExportWord1Swiz_SelY.place(e.swizzle[1]) |
             r6::kSqCfAllocExportWord1Swiz_SelZ.place(e.swizzle[2]) | r6::kSqCfAllocExportWord1Swiz_SelW.place(e.swizzle[3]) |
             r6::kSqCfAllocExportWord1_BurstCount.place(e.burst - 1u) | r6::kSqCfAllocExportWord1_EndOfProgram.place(cf.eop) |
             r6::kSqCfAllocExportWord1_CfInst.place(cf_value(cf.done ? AmdR600CfOp::ExportDone : AmdR600CfOp::Export)) |
             r6::kSqCfAllocExportWord1_Barrier.place(1);
        break;
      }
      case CfKind::Mem: {
        const AmdR600MemExport& m = cf.mem;
        w0 = r6::kSqCfAllocExportWord0_ArrayBase.place(m.array_base) | r6::kSqCfAllocExportWord0_Type.place(m.type) |
             r6::kSqCfAllocExportWord0_RwGpr.place(m.gpr) | r6::kSqCfAllocExportWord0_RwRel.place(m.rel) |
             r6::kSqCfAllocExportWord0_IndexGpr.place(m.index_gpr) | r6::kSqCfAllocExportWord0_ElemSize.place(m.elem_size);
        w1 = r6::kSqCfAllocExportWord1Buf_ArraySize.place(m.array_size) | r6::kSqCfAllocExportWord1Buf_CompMask.place(m.comp_mask) |
             r6::kSqCfAllocExportWord1_BurstCount.place(m.burst - 1u) | r6::kSqCfAllocExportWord1_EndOfProgram.place(cf.eop) |
             r6::kSqCfAllocExportWord1_CfInst.place(cf_value(cf.op)) | r6::kSqCfAllocExportWord1_Barrier.place(1);
        break;
      }
    }
    out[i * 2] = w0;
    out[i * 2 + 1] = w1;
  }

  // Stack (11.10 step 3; without flow control vertex-type stages get 1) and NUM_GPRS (at least 1).
  uint32_t stack = max_entries_;
  if (!flow_seen_) {
    stack = (stage_ == AmdR600ShaderStage::Vertex || stage_ == AmdR600ShaderStage::Export) ? 1u : 0u;
  }
  const uint32_t gprs = max_gpr_ ? max_gpr_ : 1u;
  if (info) {
    info->words = static_cast<uint32_t>(cursor);
    info->num_gprs = gprs;
    info->stack_size = stack;
    // SQ_PGM_RESOURCES_x: NUM_GPRS [7:0], STACK_SIZE [15:8], DX10_CLAMP [21], UNCACHED_FIRST_INST [28] (R600 pixel shader, 16).
    info->resources = (gprs & 0xFF) | (stack & 0xFF) << 8 | 1u << 21 |
                      ((stage_ == AmdR600ShaderStage::Pixel && chip_.is(Family::R600)) ? 1u << 28 : 0u);
    info->cf_count = static_cast<uint32_t>(cfs_.count());
    info->alu_clauses = alu_clauses;
    info->fetch_clauses = fetch_clauses;
    info->pixel_exports = colours;
    info->exports_depth = depth;
    info->kills = kills_;
  }
  return AmdR600AsmStatus::Ok;
}

}  // namespace hardware::amd_r600

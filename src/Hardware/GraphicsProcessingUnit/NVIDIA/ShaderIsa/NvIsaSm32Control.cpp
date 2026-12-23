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

// The SM 3.2 - 3.7 control instructions (NAK tables Bra, SSy, Sync, Brk, PBk, Cont, PCnt, Exit, Kill, Nop, Bar, TexDepBar and Vote of
// docs/Hardware/Nvidia/ShaderIsa.Sm32Kepler.md, and the GK110 codegen BAR table for the barrier forms NAK does not emit). The flow opcodes
// are checked against the codegen Flow helper, which has the same values.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm32Writer.hpp"

namespace hardware::nv_isa {

using sm32_writer::Writer;
using sm32_writer::kSrc0;
using sm32_writer::kSrc1;

namespace {

constexpr const char* kA = "always";
constexpr const char* kFlow = "Flow (shared field helper)";

// set_rel_offset: the 24-bit field at 46:23 the relative branches write (codegen: the low 9 bits at 23, the rest in word 1).
constexpr BitRange kRelOffset = sm32_field("Bra", kA, "set_rel_offset");
static_assert(kRelOffset.lo == 23 && kRelOffset.width == 24);
static_assert(sm32_field("SSy", kA, "set_rel_offset").lo == kRelOffset.lo && sm32_field("PBk", kA, "set_rel_offset").lo == kRelOffset.lo &&
              sm32_field("PCnt", kA, "set_rel_offset").lo == kRelOffset.lo);
static_assert(sm32_codegen_opcode(kFlow, "op is OP_EXIT") == sm32_opcode("Exit", kA) && sm32_codegen_opcode(kFlow, "op is OP_BREAK") == sm32_opcode("Brk", kA) &&
              sm32_codegen_opcode(kFlow, "op is OP_CONT") == sm32_opcode("Cont", kA) &&
              sm32_codegen_opcode(kFlow, "op is OP_DISCARD") == sm32_opcode("Kill", kA) &&
              sm32_codegen_opcode(kFlow, "op is OP_JOINAT") == sm32_opcode("SSy", kA) &&
              sm32_codegen_opcode(kFlow, "op is OP_PREBREAK") == sm32_opcode("PBk", kA) &&
              sm32_codegen_opcode(kFlow, "op is OP_PRECONT") == sm32_opcode("PCnt", kA));

// BAR (codegen): the sub-operation bits 35 (arrive), 36 (reduction) and 39:38 (its operation); the id 17:10 (immediate flag 47); the count
// 30:23 or a 12-bit immediate from 23 (flag 46); the predicate 44:42 with its invert at 45.
constexpr uint32_t kBarOpcode = sm32_codegen_opcode("BAR", kA);
static_assert(kBarOpcode == sm32_opcode("Bar", kA) && sm32_form_selector("Bar", kA) == 2);
constexpr uint64_t kBarIdImm = sm32_codegen_set_mask("BAR", "otherwise", "47");
constexpr uint64_t kBarCountImm = sm32_codegen_set_mask("BAR", "otherwise", "46");
constexpr uint32_t kBarCountBits = 12;   // 34:23, below the arrive bit 35
constexpr BitRange kBarPred = sm32_field("Bar", kA, "True: predicate");
constexpr BitRange kBarPredNot = sm32_field("Bar", kA, "True: invert");
static_assert(sm32_codegen_row("BAR", "otherwise", "44:42").lo == kBarPred.lo &&
              sm32_codegen_row("BAR", "if srcExists(2) && (predSrc != 2); if src2.mod == Modifier(NV50_IR_MOD_NOT)", "45").lo == kBarPredNot.lo &&
              sm32_codegen_set_mask("BAR", "subOp is BAR_ARRIVE", "35") == uint64_t{1} << (23 + kBarCountBits));

uint64_t bar_subop(Sm50BarOp op) {
  switch (op) {
    case Sm50BarOp::Sync: return 0;
    case Sm50BarOp::Arrive: return sm32_codegen_set_mask("BAR", "subOp is BAR_ARRIVE", "35");
    case Sm50BarOp::RedPopc: return sm32_codegen_set_mask("BAR", "subOp is BAR_RED_POPC", "36");
    case Sm50BarOp::RedAnd: return sm32_codegen_set_mask("BAR", "subOp is BAR_RED_AND", "36, 38");
    case Sm50BarOp::RedOr: return sm32_codegen_set_mask("BAR", "subOp is BAR_RED_OR", "36, 39");
  }
  return ~uint64_t{0};   // refused by the caller
}

constexpr uint32_t kBarriers = 16;   // named barriers per CTA (ShaderIsa.md 1.2 / 17: barrier count)

}  // namespace

Sm32Status Sm32Encoder::encode(const Sm32Branch& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  // The condition-code test "always" (0xf): BRA writes it at 5:2, the stack pushes at 7:2.
  switch (op.op) {
    case Sm50BranchOp::Bra:
      w.opcode(sm32_opcode("Bra", kA), sm32_form_selector("Bra", kA));
      w.field(sm32_field("Bra", kA, "0xf"), sm32_literal("Bra", kA, "5:2"));
      break;
    case Sm50BranchOp::Ssy:
      w.opcode(sm32_opcode("SSy", kA), sm32_form_selector("SSy", kA));
      w.field(sm32_field("SSy", kA, "0xf"), sm32_literal("SSy", kA, "7:2"));
      break;
    case Sm50BranchOp::PBk:
      w.opcode(sm32_opcode("PBk", kA), sm32_form_selector("PBk", kA));
      w.field(sm32_field("PBk", kA, "0xf"), sm32_literal("PBk", kA, "7:2"));
      break;
    case Sm50BranchOp::PCnt:
      w.opcode(sm32_opcode("PCnt", kA), sm32_form_selector("PCnt", kA));
      w.field(sm32_field("PCnt", kA, "0xf"), sm32_literal("PCnt", kA, "7:2"));
      break;
    default:
      w.fail(Sm70Status::OutOfRange);
      break;
  }
  // The stack pushes are not predicable (codegen's Flow writes no predicate for them): only PT.
  if (op.op != Sm50BranchOp::Bra && (op.guard.index != kSm70True || op.guard.invert)) [[unlikely]] w.fail(Sm70Status::BadOperand);
  if ((op.offset & 7) != 0) [[unlikely]] w.fail(Sm70Status::OutOfRange);
  w.signed_field(kRelOffset, op.offset);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Flow& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  switch (op.op) {
    case Sm50FlowOp::Sync:
      // SYNC is NOP's opcode with the condition at 13:10 and bit 22 set.
      w.opcode(sm32_opcode("Sync", kA), sm32_form_selector("Sync", kA));
      w.field(sm32_field("Sync", kA, "0xf"), sm32_literal("Sync", kA, "13:10"));
      w.flag(sm32_field("Sync", kA, "true"), true);
      break;
    case Sm50FlowOp::Brk:
      w.opcode(sm32_opcode("Brk", kA), sm32_form_selector("Brk", kA));
      w.field(sm32_field("Brk", kA, "0xf"), sm32_literal("Brk", kA, "7:2"));
      break;
    case Sm50FlowOp::Cont:
      w.opcode(sm32_opcode("Cont", kA), sm32_form_selector("Cont", kA));
      w.field(sm32_field("Cont", kA, "0xf"), sm32_literal("Cont", kA, "7:2"));
      break;
    case Sm50FlowOp::Exit:
      w.opcode(sm32_opcode("Exit", kA), sm32_form_selector("Exit", kA));
      w.field(sm32_field("Exit", kA, "0xf"), sm32_literal("Exit", kA, "7:2"));
      break;
    case Sm50FlowOp::Kill:
      w.opcode(sm32_opcode("Kill", kA), sm32_form_selector("Kill", kA));
      w.field(sm32_field("Kill", kA, "0xf"), sm32_literal("Kill", kA, "7:2"));
      break;
    default:
      w.fail(Sm70Status::OutOfRange);
      break;
  }
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Nop& op, InstructionBits* out) const {
  static_assert(sm32_codegen_opcode("NOP", kA) == sm32_opcode("Nop", kA));
  Writer w(generation_, op.guard);
  w.opcode(sm32_opcode("Nop", kA), sm32_form_selector("Nop", kA));
  w.field(sm32_field("Nop", kA, "0xf"), sm32_literal("Nop", kA, "13:10"));
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Bar& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  const bool red = op.op == Sm50BarOp::RedPopc || op.op == Sm50BarOp::RedAnd || op.op == Sm50BarOp::RedOr;
  const uint64_t subop = bar_subop(op.op);
  w.require(subop != ~uint64_t{0}, Sm70Status::OutOfRange);
  // Only a reduction reads a predicate.
  if (!red && (op.pred.index != kSm70True || op.pred.invert)) [[unlikely]] w.fail(Sm70Status::BadOperand);
  w.require(Writer::no_modifiers(op.id) && Writer::no_modifiers(op.count), Sm70Status::BadModifier);
  if (!w.good()) return w.finish(out);
  w.opcode(kBarOpcode, sm32_form_selector("Bar", kA));
  if (op.op == Sm50BarOp::Sync && op.id.kind == Sm70Src::Kind::Unused && op.count.kind == Sm70Src::Kind::Unused) {
    // NAK's form: BAR.SYNC on the barrier read from RZ (0), all threads (the count from RZ).
    w.gpr(sm32_field_at("Bar", kA, "17:10", "Zero: GPR").lo, Sm70Src::zero());
    w.gpr(sm32_field_at("Bar", kA, "30:23", "Zero: GPR").lo, Sm70Src::zero());
    w.field(sm32_field_at("Bar", kA, "37:35", "0"), sm32_literal("Bar", kA, "37:35"));
    w.field(sm32_field_at("Bar", kA, "39:38", "0"), sm32_literal("Bar", kA, "39:38"));
    w.pred_src(kBarPred, kBarPredNot, Sm70Pred::always());
    return w.finish(out);
  }
  // The sub-operation bits lie in 39:35.
  w.at(35, 5, subop >> 35);
  switch (op.id.kind) {
    case Sm70Src::Kind::Gpr:
    case Sm70Src::Kind::Zero:
      w.gpr(kSrc0, op.id);
      break;
    case Sm70Src::Kind::Imm32:
      w.require(op.id.imm < kBarriers, Sm70Status::OutOfRange);
      w.at(kSrc0, 8, op.id.imm & 0xff);
      w.at(47, 1, kBarIdImm >> 47);
      break;
    case Sm70Src::Kind::Unused:   // barrier 0 as an immediate
      w.at(kSrc0, 8, 0);
      w.at(47, 1, kBarIdImm >> 47);
      break;
    default:
      w.fail(Sm70Status::BadOperand);
      break;
  }
  switch (op.count.kind) {
    case Sm70Src::Kind::Gpr:
    case Sm70Src::Kind::Zero:
      w.gpr(kSrc1, op.count);
      break;
    case Sm70Src::Kind::Imm32:
      w.at(kSrc1, kBarCountBits, op.count.imm);   // refused (OutOfRange) above 12 bits
      w.at(46, 1, kBarCountImm >> 46);
      break;
    case Sm70Src::Kind::Unused:   // all threads: the count from RZ, as NAK's form
      w.gpr(kSrc1, Sm70Src::zero());
      break;
    default:
      w.fail(Sm70Status::BadOperand);
      break;
  }
  w.pred_src(kBarPred, kBarPredNot, red ? op.pred : Sm70Pred::always());
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32TexDepBar& op, InstructionBits* out) const {
  static_assert(sm32_field("TexDepBar", kA, "textures_left").width == 6);
  Writer w(generation_, op.guard);
  w.opcode(sm32_opcode("TexDepBar", kA), sm32_form_selector("TexDepBar", kA));
  w.field(sm32_field("TexDepBar", kA, "textures_left"), op.textures_left);   // 0-63: refused above
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Vote& op, InstructionBits* out) const {
  static_assert(sm32_value("Vote", kA, "op", "All") == uint32_t(Sm50VoteOp::All) && sm32_value("Vote", kA, "op", "Any") == uint32_t(Sm50VoteOp::Any) &&
                sm32_value("Vote", kA, "op", "Eq") == uint32_t(Sm50VoteOp::Eq));
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.op) <= 2, Sm70Status::OutOfRange);
  w.opcode(sm32_opcode("Vote", kA), sm32_form_selector("Vote", kA));
  w.dst(sm32_field("Vote", kA, "ballot").lo, op.ballot);
  w.pred_dst(sm32_field("Vote", kA, "vote"), op.vote);
  w.pred_src(sm32_field("Vote", kA, "pred: predicate"), sm32_field("Vote", kA, "pred: invert"), op.pred);
  w.field(sm32_field("Vote", kA, "op"), static_cast<uint32_t>(op.op));
  return w.finish(out);
}

}  // namespace hardware::nv_isa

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

// The SM 5.x / 6.x control instructions (NAK tables Bra, SSy, Sync, Brk, PBk, Cont, PCnt, Exit, Kill, Nop, Bar and Vote of
// docs/Hardware/Nvidia/ShaderIsa.Sm50Maxwell.md, and the GM107 codegen BAR table for the barrier forms NAK does not emit).
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm50Writer.hpp"

namespace hardware::nv_isa {

using sm50_writer::Writer;
using sm50_writer::codegen_field;
using sm50_writer::codegen_number;
using sm50_writer::codegen_opcode16;

namespace {

// set_rel_offset: the field the branch tables write (43:20) as a signed value.
constexpr BitRange kRelOffset = sm50_field("Bra", "always", "set_rel_offset");
static_assert(kRelOffset.lo == 20 && kRelOffset.width == 24);
static_assert(sm50_field("SSy", "always", "set_rel_offset").lo == kRelOffset.lo && sm50_field("PBk", "always", "set_rel_offset").lo == kRelOffset.lo &&
              sm50_field("PCnt", "always", "set_rel_offset").lo == kRelOffset.lo);
// The condition-code test "always" (CC.T) of the flow instructions: 0xf in 4:0 (EXIT writes it as 3:0).
constexpr BitRange kCc = sm50_field("Bra", "always", "0xF");

// BAR (codegen): the sub-operation at 39:32, the id 15:8 (immediate flag 43), the count 27:20 or 31:20 (immediate flag 44), the predicate.
constexpr uint32_t kBarOpcode = codegen_opcode16("BAR");
static_assert(kBarOpcode == sm50_opcode("Bar", "always"));
constexpr BitRange kBarSubop = codegen_field("BAR", "always", "39:32");
constexpr BitRange kBarIdImmFlag = codegen_field("BAR", "otherwise", "43");
constexpr BitRange kBarCountReg = codegen_field("BAR", "if src1.getFile() == FILE_GPR", "27:20");
constexpr BitRange kBarCountImm = codegen_field("BAR", "otherwise", "31:20");
constexpr BitRange kBarCountImmFlag = codegen_field("BAR", "otherwise", "44");
constexpr BitRange kBarPred = codegen_field("BAR", "if srcExists(2) && (predSrc != 2)", "41:39");
constexpr BitRange kBarPredNot = codegen_field("BAR", "if srcExists(2) && (predSrc != 2)", "42");
static_assert(codegen_field("BAR", "if src0.getFile() == FILE_GPR", "15:8").lo == 8 && codegen_field("BAR", "otherwise", "15:8").lo == 8);
static_assert(codegen_number("BAR", "otherwise", "43") == 1 && codegen_number("BAR", "otherwise", "44") == 1 &&
              codegen_number("BAR", "otherwise", "41:39") == 7);

uint32_t bar_subop(Sm50BarOp op) {
  switch (op) {
    case Sm50BarOp::Sync: return codegen_number("BAR", "subOp is default", "-");
    case Sm50BarOp::Arrive: return codegen_number("BAR", "subOp is BAR_ARRIVE", "-");
    case Sm50BarOp::RedPopc: return codegen_number("BAR", "subOp is BAR_RED_POPC", "-");
    case Sm50BarOp::RedAnd: return codegen_number("BAR", "subOp is BAR_RED_AND", "-");
    case Sm50BarOp::RedOr: return codegen_number("BAR", "subOp is BAR_RED_OR", "-");
  }
  return 0x100;   // out of range: refused by the caller
}

constexpr uint32_t kBarriers = 16;   // named barriers per CTA (ShaderIsa.md 1.2 / 17: barrier count)

}  // namespace

Sm50Status Sm50Encoder::encode(const Sm50Branch& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  uint32_t opcode = 0;
  switch (op.op) {
    case Sm50BranchOp::Bra: opcode = sm50_opcode("Bra", "always"); break;
    case Sm50BranchOp::Ssy: opcode = sm50_opcode("SSy", "always"); break;
    case Sm50BranchOp::PBk: opcode = sm50_opcode("PBk", "always"); break;
    case Sm50BranchOp::PCnt: opcode = sm50_opcode("PCnt", "always"); break;
    default: w.fail(Sm70Status::OutOfRange); break;
  }
  // The stack pushes have no predicate field (codegen: "no predicate field"): only PT.
  if (op.op != Sm50BranchOp::Bra && (op.guard.index != kSm70True || op.guard.invert)) [[unlikely]] w.fail(Sm70Status::BadOperand);
  if ((op.offset & 7) != 0) [[unlikely]] w.fail(Sm70Status::OutOfRange);
  if (!w.good()) return w.finish(out);
  w.opcode(opcode);
  if (!w.good()) return w.finish(out);
  InstructionBits probe(64);
  if (!probe.set_signed(kRelOffset.lo, kRelOffset.width, op.offset)) [[unlikely]] {
    w.fail(Sm70Status::OutOfRange);
    return w.finish(out);
  }
  w.field(kRelOffset, probe.get(kRelOffset.lo, kRelOffset.width));
  w.field(kCc, 0xf);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Flow& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  switch (op.op) {
    case Sm50FlowOp::Sync:
      w.opcode(sm50_opcode("Sync", "always"));
      w.field(sm50_field("Sync", "always", "0xF"), 0xf);
      break;
    case Sm50FlowOp::Brk:
      w.opcode(sm50_opcode("Brk", "always"));
      w.field(sm50_field("Brk", "always", "0xF"), 0xf);
      break;
    case Sm50FlowOp::Cont:
      w.opcode(sm50_opcode("Cont", "always"));
      w.field(sm50_field("Cont", "always", "0xF"), 0xf);
      break;
    case Sm50FlowOp::Exit:
      w.opcode(sm50_opcode("Exit", "always"));
      w.field(sm50_field("Exit", "always", "0xf"), 0xf);
      break;
    case Sm50FlowOp::Kill:
      w.opcode(sm50_opcode("Kill", "always"));
      w.field(sm50_field("Kill", "always", "0x0f"), 0xf);
      break;
    default:
      w.fail(Sm70Status::OutOfRange);
      break;
  }
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Nop& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.opcode(sm50_opcode("Nop", "always"));
  w.field(sm50_field("Nop", "always", "0xf"), 0xf);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Bar& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  const bool red = op.op == Sm50BarOp::RedPopc || op.op == Sm50BarOp::RedAnd || op.op == Sm50BarOp::RedOr;
  const uint32_t subop = bar_subop(op.op);
  w.require(subop <= 0xff, Sm70Status::OutOfRange);
  // Only a reduction reads a predicate.
  if (!red && (op.pred.index != kSm70True || op.pred.invert)) [[unlikely]] w.fail(Sm70Status::BadOperand);
  w.require(Writer::no_modifiers(op.id) && Writer::no_modifiers(op.count), Sm70Status::BadModifier);
  if (!w.good()) return w.finish(out);
  w.opcode(kBarOpcode);
  if (op.op == Sm50BarOp::Sync && op.id.kind == Sm70Src::Kind::Unused && op.count.kind == Sm70Src::Kind::Unused) {
    // NAK's form: BAR.SYNC on the barrier read from RZ (0), all threads.
    w.gpr(sm50_field("Bar", "always", "Zero: GPR").lo, Sm70Src::zero());
    w.field(sm50_field_at("Bar", "always", "36:35", "0"), 0);
    w.field(sm50_field_at("Bar", "always", "34:32", "0"), 0);
    w.pred_src(sm50_field("Bar", "always", "True: predicate"), sm50_field("Bar", "always", "True: invert"), Sm70Pred::always());
    return w.finish(out);
  }
  w.field(kBarSubop, subop);
  switch (op.id.kind) {
    case Sm70Src::Kind::Gpr:
    case Sm70Src::Kind::Zero:
      w.gpr(8, op.id);
      break;
    case Sm70Src::Kind::Imm32:
      w.require(op.id.imm < kBarriers, Sm70Status::OutOfRange);
      w.at(8, 8, op.id.imm & 0xff);
      w.field(kBarIdImmFlag, 1);
      break;
    case Sm70Src::Kind::Unused:   // barrier 0 as an immediate
      w.at(8, 8, 0);
      w.field(kBarIdImmFlag, 1);
      break;
    default:
      w.fail(Sm70Status::BadOperand);
      break;
  }
  switch (op.count.kind) {
    case Sm70Src::Kind::Gpr:
    case Sm70Src::Kind::Zero:
      w.gpr(kBarCountReg.lo, op.count);
      break;
    case Sm70Src::Kind::Imm32:
      w.field(kBarCountImm, op.count.imm);   // refused (OutOfRange) above 12 bits
      w.field(kBarCountImmFlag, 1);
      break;
    case Sm70Src::Kind::Unused:
      break;
    default:
      w.fail(Sm70Status::BadOperand);
      break;
  }
  // The predicate after the sub-operation (its 41:39 overrides bit 39 of 39:32, as codegen writes them).
  w.pred_src(kBarPred, kBarPredNot, red ? op.pred : Sm70Pred::always());
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Vote& op, InstructionBits* out) const {
  static_assert(sm50_value("Vote", "always", "op", "Any") == uint32_t(Sm50VoteOp::Any) &&
                sm50_value("Vote", "always", "op", "Eq") == uint32_t(Sm50VoteOp::Eq));
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.op) <= 2, Sm70Status::OutOfRange);
  w.opcode(sm50_opcode("Vote", "always"));
  w.dst(sm50_field("Vote", "always", "ballot").lo, op.ballot);
  w.pred_dst(sm50_field("Vote", "always", "vote"), op.vote);
  w.pred_src(sm50_field("Vote", "always", "pred: predicate"), sm50_field("Vote", "always", "pred: invert"), op.pred);
  w.field(sm50_field("Vote", "always", "op"), static_cast<uint32_t>(op.op));
  return w.finish(out);
}

}  // namespace hardware::nv_isa

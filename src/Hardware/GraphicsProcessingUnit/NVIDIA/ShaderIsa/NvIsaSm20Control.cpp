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

// The SM 2.x / 3.0 control instructions (NAK tables Bra, SSy, Sync, Brk, PBk, Cont, PCnt, Exit, Kill, Nop, Bar, TexDepBar and Vote of
// docs/Hardware/Nvidia/ShaderIsa.Sm20Fermi.md, and the NVC0 codegen BAR table for the barrier forms NAK does not emit). The flow opcodes
// are checked against the codegen Flow helper, which has the same values.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm20Writer.hpp"

namespace hardware::nv_isa {

using sm20_writer::Writer;
using sm20_writer::kDst;
using sm20_writer::kSrc0;
using sm20_writer::kSrc1;

namespace {

constexpr const char* kA = "always";
constexpr const char* kFlow = "Flow (shared field helper)";

// set_rel_offset: the 24-bit field at 49:26 (codegen: pcRel & 0x3f at 26, the rest in word 1 from bit 0).
constexpr BitRange kRelOffset = sm20_field("Bra", kA, "set_rel_offset");
static_assert(kRelOffset.lo == 26 && kRelOffset.width == 24);
static_assert(sm20_field("SSy", kA, "set_rel_offset").lo == kRelOffset.lo && sm20_field("PBk", kA, "set_rel_offset").lo == kRelOffset.lo &&
              sm20_field("PCnt", kA, "set_rel_offset").lo == kRelOffset.lo);
static_assert(sm20_codegen_opcode(kFlow, "op is OP_EXIT", "63:32") == sm20_opcode("Exit", kA) &&
              sm20_codegen_opcode(kFlow, "op is OP_BREAK", "63:32") == sm20_opcode("Brk", kA) &&
              sm20_codegen_opcode(kFlow, "op is OP_CONT", "63:32") == sm20_opcode("Cont", kA) &&
              sm20_codegen_opcode(kFlow, "op is OP_DISCARD", "63:32") == sm20_opcode("Kill", kA) &&
              sm20_codegen_opcode(kFlow, "op is OP_JOINAT", "63:32") == sm20_opcode("SSy", kA) &&
              sm20_codegen_opcode(kFlow, "op is OP_PREBREAK", "63:32") == sm20_opcode("PBk", kA) &&
              sm20_codegen_opcode(kFlow, "op is OP_PRECONT", "63:32") == sm20_opcode("PCnt", kA) &&
              (sm20_codegen_word(kFlow, kA, "31:0") & 7) == uint32_t(Sm20Unit::Exec) &&
              sm20_codegen_word(kFlow, "if mask & 1; if flagsSrc < 0", "8:5") == (sm20_literal("Bra", kA, "8:5") << 5));

// BAR (codegen): word 0 0x04 is the unit (Move); the sub-operation bits above it: arrive 0x80 (bit 7), the reductions AND 0x20 and OR
// 0x40 (6:5 = 1, 2), POPC and SYNC both 0 (a POPC is told apart by its GPR result). The id at 25:20 (immediate flag 47), the count at
// 31:26 or a 12-bit immediate from 26 (codegen: the low 6 bits at 26, the rest in word 1; flag 46), the predicate 51:49 with its invert at
// 52, the GPR result 19:14 and the predicate result 55:53.
constexpr uint32_t kBarOpcode = sm20_codegen_opcode("BAR", kA, "63:32");
static_assert(kBarOpcode == sm20_opcode("Bar", kA) && sm20_unit("Bar", kA) == Sm20Unit::Move &&
              (sm20_codegen_word("BAR", "subOp is default", "31:0") & 7) == uint32_t(Sm20Unit::Move));
consteval uint32_t bar_bits(const char* condition) { return sm20_codegen_word("BAR", condition, "31:0") & ~uint32_t{7}; }
constexpr uint32_t kBarArrive = bar_bits("subOp is BAR_ARRIVE");
constexpr uint32_t kBarRedAnd = bar_bits("subOp is BAR_RED_AND");
constexpr uint32_t kBarRedOr = bar_bits("subOp is BAR_RED_OR");
constexpr uint32_t kBarRedPopc = bar_bits("subOp is BAR_RED_POPC");
static_assert(kBarArrive == 0x80 && kBarRedAnd == 0x20 && kBarRedOr == 0x40 && kBarRedPopc == 0 && bar_bits("subOp is default") == 0);
constexpr BitRange kBarSubOp{5, 4};   // 8:5: NAK's two zero fields 6:5 and 8:7
static_assert(sm20_field_at("Bar", kA, "6:5", "0").lo == 5 && sm20_field_at("Bar", kA, "8:7", "0").lo == 7);
constexpr BitRange kBarIdImm{static_cast<uint8_t>(sm20_codegen_row("BAR", "otherwise", "47").lo), 1};
constexpr BitRange kBarCountImm{static_cast<uint8_t>(sm20_codegen_row("BAR", "otherwise", "46").lo), 1};
constexpr uint32_t kBarCountBits = 12;   // 37:26
constexpr BitRange kBarPred = sm20_field("Bar", kA, "true: predicate");
constexpr BitRange kBarPredNot = sm20_field("Bar", kA, "true: invert");
constexpr BitRange kBarPdst = sm20_field("Bar", kA, "unused: predicate dst");
static_assert(kBarIdImm.lo == sm20_field_at("Bar", kA, "47", "false").lo && kBarCountImm.lo == sm20_field_at("Bar", kA, "46", "false").lo &&
              sm20_codegen_row("BAR", "otherwise", "51:49").lo == kBarPred.lo &&
              sm20_codegen_row("BAR", "if srcExists(2) && (predSrc != 2); if src2.mod == Modifier(NV50_IR_MOD_NOT)", "52").lo == kBarPredNot.lo &&
              sm20_codegen_row("BAR", kA, "55:53").lo == kBarPdst.lo && sm20_codegen_row("BAR", "if pDef", "32 + 21").lo2 + 32 == kBarPdst.lo &&
              sm20_codegen_row("BAR", kA, "19:14").lo == kDst);
// The NAK form's id and count registers (RZ).
static_assert(sm20_field_at("Bar", kA, "25:20", "0: GPR").lo == kSrc0 && sm20_field_at("Bar", kA, "31:26", "0: GPR").lo == kSrc1);

uint32_t bar_subop(Sm50BarOp op) {
  switch (op) {
    case Sm50BarOp::Sync: return 0;
    case Sm50BarOp::Arrive: return kBarArrive;
    case Sm50BarOp::RedPopc: return kBarRedPopc;
    case Sm50BarOp::RedAnd: return kBarRedAnd;
    case Sm50BarOp::RedOr: return kBarRedOr;
  }
  return ~uint32_t{0};   // refused by the caller
}

constexpr uint32_t kBarriers = 16;    // named barriers per CTA (ShaderIsa.md 1.2 / 17: barrier count)
constexpr uint32_t kFirstKepler = 30;

bool is_always(const Sm70Pred& p) { return p.index == kSm70True && !p.invert; }

}  // namespace

Sm20Status Sm20Encoder::encode(const Sm20Branch& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  switch (op.op) {
    case Sm50BranchOp::Bra:
      // The condition-code test "always" (0xf at 8:5); not the whole warp (15), no limit (16).
      w.opcode(sm20_unit("Bra", kA), sm20_opcode("Bra", kA));
      w.field(sm20_field("Bra", kA, "0xf"), sm20_literal("Bra", kA, "8:5"));
      w.flag(sm20_field_at("Bra", kA, "15", "false"), false);
      w.flag(sm20_field_at("Bra", kA, "16", "false"), false);
      break;
    case Sm50BranchOp::Ssy:
      w.opcode(sm20_unit("SSy", kA), sm20_opcode("SSy", kA));
      break;
    case Sm50BranchOp::PBk:
      w.opcode(sm20_unit("PBk", kA), sm20_opcode("PBk", kA));
      break;
    case Sm50BranchOp::PCnt:
      w.opcode(sm20_unit("PCnt", kA), sm20_opcode("PCnt", kA));
      break;
    default:
      w.fail(Sm70Status::OutOfRange);
      break;
  }
  // The stack pushes are not predicable (codegen's Flow writes no predicate for them, NAK's rows none either): only PT.
  if (op.op != Sm50BranchOp::Bra && !is_always(op.guard)) [[unlikely]] w.fail(Sm70Status::BadOperand);
  if ((op.offset & 7) != 0) [[unlikely]] w.fail(Sm70Status::OutOfRange);
  w.signed_field(kRelOffset, op.offset);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Flow& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  switch (op.op) {
    case Sm50FlowOp::Sync:
      // SYNC is NOP's opcode (unit Move) with the condition at 8:5 and bit 4 set.
      static_assert(sm20_opcode("Sync", kA) == sm20_opcode("Nop", kA) && sm20_unit("Sync", kA) == sm20_unit("Nop", kA));
      w.opcode(sm20_unit("Sync", kA), sm20_opcode("Sync", kA));
      w.field(sm20_field("Sync", kA, "0xf"), sm20_literal("Sync", kA, "8:5"));
      w.flag(sm20_field("Sync", kA, "true"), true);
      break;
    case Sm50FlowOp::Brk:
      w.opcode(sm20_unit("Brk", kA), sm20_opcode("Brk", kA));
      w.field(sm20_field("Brk", kA, "0xf"), sm20_literal("Brk", kA, "8:5"));
      break;
    case Sm50FlowOp::Cont:
      w.opcode(sm20_unit("Cont", kA), sm20_opcode("Cont", kA));
      w.field(sm20_field("Cont", kA, "0xf"), sm20_literal("Cont", kA, "8:5"));
      break;
    case Sm50FlowOp::Exit:
      w.opcode(sm20_unit("Exit", kA), sm20_opcode("Exit", kA));
      w.field(sm20_field("Exit", kA, "0xf"), sm20_literal("Exit", kA, "8:5"));
      break;
    case Sm50FlowOp::Kill:
      w.opcode(sm20_unit("Kill", kA), sm20_opcode("Kill", kA));
      w.field(sm20_field("Kill", kA, "0xf"), sm20_literal("Kill", kA, "8:5"));
      break;
    default:
      w.fail(Sm70Status::OutOfRange);
      break;
  }
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Nop& op, InstructionBits* out) const {
  // codegen's NOP: word 0 0x1e4 (unit Move, 0xf at 8:5), word 1 0x40000000 (opcode 0x10).
  static_assert(sm20_codegen_opcode("NOP", kA, "63:32") == sm20_opcode("Nop", kA) &&
                sm20_codegen_word("NOP", kA, "31:0") == ((sm20_literal("Nop", kA, "8:5") << 5) | uint32_t(Sm20Unit::Move)));
  Writer w(generation_, op.guard);
  w.opcode(sm20_unit("Nop", kA), sm20_opcode("Nop", kA));
  w.field(sm20_field("Nop", kA, "0xf"), sm20_literal("Nop", kA, "8:5"));
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Bar& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  const bool red = op.op == Sm50BarOp::RedPopc || op.op == Sm50BarOp::RedAnd || op.op == Sm50BarOp::RedOr;
  const uint32_t subop = bar_subop(op.op);
  w.require(subop != ~uint32_t{0}, Sm70Status::OutOfRange);
  // Only a reduction reads a predicate; POPC returns a GPR (required: it is what tells it from SYNC), AND / OR a predicate.
  if (!red && !is_always(op.pred)) [[unlikely]] w.fail(Sm70Status::BadOperand);
  if (op.op == Sm50BarOp::RedPopc ? op.dst.none : !op.dst.none) [[unlikely]] w.fail(Sm70Status::BadOperand);
  const bool wants_pdst = op.op == Sm50BarOp::RedAnd || op.op == Sm50BarOp::RedOr;
  if (!wants_pdst && op.pdst != kSm70True) [[unlikely]] w.fail(Sm70Status::BadOperand);
  w.require(Writer::no_modifiers(op.id) && Writer::no_modifiers(op.count), Sm70Status::BadModifier);
  if (!w.good()) return w.finish(out);
  w.opcode(sm20_unit("Bar", kA), kBarOpcode);
  w.dst(kDst, op.dst);
  w.pred_dst(kBarPdst, op.pdst);
  if (op.op == Sm50BarOp::Sync && op.id.kind == Sm70Src::Kind::Unused && op.count.kind == Sm70Src::Kind::Unused) {
    // NAK's form: BAR.SYNC on the barrier read from RZ (0), all threads (the count from RZ).
    w.gpr(kSrc0, Sm70Src::zero());
    w.gpr(kSrc1, Sm70Src::zero());
    w.field(sm20_field_at("Bar", kA, "6:5", "0"), sm20_literal("Bar", kA, "6:5"));
    w.field(sm20_field_at("Bar", kA, "8:7", "0"), sm20_literal("Bar", kA, "8:7"));
    w.flag(sm20_field_at("Bar", kA, "46", "false"), false);
    w.flag(sm20_field_at("Bar", kA, "47", "false"), false);
    w.pred_src(kBarPred, kBarPredNot, Sm70Pred::always());
    return w.finish(out);
  }
  w.field(kBarSubOp, subop >> kBarSubOp.lo);
  switch (op.id.kind) {
    case Sm70Src::Kind::Gpr:
    case Sm70Src::Kind::Zero:
      w.gpr(kSrc0, op.id);
      break;
    case Sm70Src::Kind::Imm32:
      w.require(op.id.imm < kBarriers, Sm70Status::OutOfRange);
      w.at(kSrc0, 6, op.id.imm & 0x3f);
      w.flag(kBarIdImm, true);
      break;
    case Sm70Src::Kind::Unused:   // barrier 0 as an immediate
      w.at(kSrc0, 6, 0);
      w.flag(kBarIdImm, true);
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
      w.flag(kBarCountImm, true);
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

Sm20Status Sm20Encoder::encode(const Sm20TexDepBar& op, InstructionBits* out) const {
  static_assert(sm20_field("TexDepBar", kA, "textures_left").width == 6 && sm20_codegen_opcode("TEXBAR", kA, "63:32") == sm20_opcode("TexDepBar", kA));
  Writer w(generation_, op.guard);
  // Fermi interlocks texture results in hardware: TEXDEPBAR (codegen's TEXBAR) exists from SM 3.0 (GK104) on.
  if (generation_.sm < kFirstKepler) [[unlikely]] w.fail(Sm70Status::WrongGeneration);
  w.opcode(sm20_unit("TexDepBar", kA), sm20_opcode("TexDepBar", kA));
  w.field(sm20_field("TexDepBar", kA, "0xf"), sm20_literal("TexDepBar", kA, "8:5"));
  w.field(sm20_field("TexDepBar", kA, "textures_left"), op.textures_left);   // 0-63: refused above
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Vote& op, InstructionBits* out) const {
  static_assert(sm20_value("Vote", kA, "op", "All") == uint32_t(Sm50VoteOp::All) && sm20_value("Vote", kA, "op", "Any") == uint32_t(Sm50VoteOp::Any) &&
                sm20_value("Vote", kA, "op", "Eq") == uint32_t(Sm50VoteOp::Eq));
  static_assert(sm20_codegen_opcode("VOTE", kA, "63:32") == sm20_opcode("Vote", kA) &&
                sm20_codegen_row("VOTE", "if !(rp & 2)", "56:54").lo == sm20_field("Vote", kA, "vote").lo);
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.op) <= 2, Sm70Status::OutOfRange);
  w.opcode(sm20_unit("Vote", kA), sm20_opcode("Vote", kA));
  w.field(sm20_field("Vote", kA, "op"), static_cast<uint32_t>(op.op));
  w.dst(sm20_field("Vote", kA, "ballot").lo, op.ballot);
  w.pred_src(sm20_field("Vote", kA, "pred: predicate"), sm20_field("Vote", kA, "pred: invert"), op.pred);
  w.pred_dst(sm20_field("Vote", kA, "vote"), op.vote);
  return w.finish(out);
}

}  // namespace hardware::nv_isa

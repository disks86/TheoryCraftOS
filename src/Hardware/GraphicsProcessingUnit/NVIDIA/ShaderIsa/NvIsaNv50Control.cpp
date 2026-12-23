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

// NV50 encoder: flow control (ShaderIsa.Nv50Tesla.md Flow, BAR; ShaderIsa.md 6.1), the geometry output instructions (OUT), NOP and EXIT. The
// flow operation numbers (bits 31:28) and the values codegen does not write (BAR thread count, the indirect BRA, TRAP, BRKPT, QUADON, QUADPOP)
// are the envydis [c] entries.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Writer.hpp"

namespace hardware::nv_isa {

using namespace nv50_detail;

namespace {

constexpr uint64_t word64(uint32_t w0, uint32_t w1) { return uint64_t{w0} | (uint64_t{w1} << 32); }

// The flow word: bits 1:0 = 3 and the operation (codegen "0x00000003 | (flowOp << 28)").
constexpr uint64_t kFlowBase = word64(nv50_word("Flow (shared field helper)", "always", "31:0", 0), nv50_word("Flow (shared field helper)", "always", "63:32", 1));
static_assert(kFlowBase == 3);

constexpr uint64_t kDiscardOp = nv50_envydis_value("c", "[p] `discard`");
constexpr uint64_t kBraOp = nv50_envydis_value("c", "[p] `bra`");
constexpr uint64_t kCallOp = nv50_envydis_value("c", "IGNPRED `call`");
constexpr uint64_t kRetOp = nv50_envydis_value("c", "[p] `ret`");
constexpr uint64_t kPreBreakOp = nv50_envydis_value("c", "IGNPRED `breakaddr`");
constexpr uint64_t kBreakOp = nv50_envydis_value("c", "[p] `break`");
constexpr uint64_t kQuadOnOp = nv50_envydis_value("c", "IGNPRED `quadon`");
constexpr uint64_t kQuadPopOp = nv50_envydis_value("c", "IGNPRED `quadpop`");
constexpr uint64_t kBarOp = nv50_envydis_value("c", "IGNPRED `bar` [barinc] [barwait] BAR B");
constexpr uint64_t kBarAll = nv50_envydis_value("c", "IGNPRED `bar` [barinc] [barwait] BAR `all`") & ~kBarOp;
constexpr uint64_t kTrapOp = nv50_envydis_value("c", "IGNPRED `trap`");
constexpr uint64_t kJoinAtOp = nv50_envydis_value("c", "IGNPRED `joinat`");
constexpr uint64_t kBrkptOp = nv50_envydis_value("c", "[p] `brkpt`");
constexpr uint64_t kBraIndirectOp = nv50_envydis_value("c", "IGNPRED `bra` [lim] FCONST8");
constexpr uint64_t kPreRetOp = nv50_envydis_value("c", "IGNPRED `preret`");
constexpr uint64_t kLimit = nv50_envydis_value("lim", "`lim`");
constexpr uint64_t kBarInc = nv50_envydis_value("barinc", "`inc`");
constexpr uint64_t kBarWait = nv50_envydis_value("barwait", "`wait`");
// The codegen BAR word: the "all threads" form with inc and the barrier number at 24:21 (BAR_SYNC adds wait at 26).
static_assert(word64(nv50_word("BAR", "always", "31:0", 0), nv50_word("BAR", "always", "63:32", 1)) == (kFlowBase | kBarOp | kBarInc | kBarAll));
static_assert(nv50_bit("BAR", "if subOp == BAR_SYNC", "26") == 26 && kBarWait == (uint64_t{1} << 26));
static_assert(kLimit == (uint64_t{1} << 38));

Nv50Status flow(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  const auto& enc = e.encoder();
  uint64_t op = 0;
  bool predicated = false, target = false, limit_ok = false;
  switch (i.op) {
    case Nv50Op::Bra: op = kBraOp; predicated = target = true; break;
    case Nv50Op::Call: op = kCallOp; target = limit_ok = true; break;
    case Nv50Op::Ret: op = kRetOp; predicated = true; break;
    case Nv50Op::PreBreak: op = kPreBreakOp; target = true; break;
    case Nv50Op::Break: op = kBreakOp; predicated = true; break;
    case Nv50Op::QuadOn: op = kQuadOnOp; break;
    case Nv50Op::QuadPop: op = kQuadPopOp; break;
    case Nv50Op::Trap: op = kTrapOp; break;
    case Nv50Op::JoinAt: op = kJoinAtOp; target = true; break;
    case Nv50Op::Brkpt:
      if (!enc.sm11()) [[unlikely]] return Nv50Status::WrongGeneration;   // envydis: fmask SM11
      op = kBrkptOp;
      predicated = true;
      break;
    case Nv50Op::PreRet:
      // GT21x only (envydis: fmask D3D10_1); codegen emulates it on the others with CALL and BRA (PRERETEmu), left to the backend.
      if (!enc.d3d10_1()) [[unlikely]] return Nv50Status::WrongGeneration;
      op = kPreRetOp;
      target = limit_ok = true;
      break;
    case Nv50Op::Discard:
      if (e.type() != Nv50ProgramType::Fragment) [[unlikely]] return Nv50Status::BadOperand;   // envydis: ptype FP
      op = kDiscardOp;
      predicated = true;
      break;
    case Nv50Op::BraIndirect:
      if (!enc.d3d10_1()) [[unlikely]] return Nv50Status::WrongGeneration;
      op = kBraIndirectOp;
      limit_ok = true;
      break;
    default: return Nv50Status::BadOperand;
  }
  if (i.join || i.flags_write || i.carry_in || i.dst.file != Nv50File::None) [[unlikely]] return Nv50Status::BadOperand;
  if (!predicated && !i.guard.is_always()) [[unlikely]] return Nv50Status::BadOperand;   // IGNPRED: the guard field is not read
  if (i.limit && !limit_ok) [[unlikely]] return Nv50Status::BadModifier;
  const bool indirect = i.op == Nv50Op::BraIndirect;
  for (uint32_t s = indirect ? 1 : 0; s < 3; ++s) {
    if (i.src[s].file != Nv50File::None) [[unlikely]] return Nv50Status::BadOperand;
  }
  Writer w(64);
  w.preset(kFlowBase | op | (i.limit ? kLimit : 0));
  if (predicated) {
    const Nv50Status s = Encoding::flags_rd(i, w);
    if (s != Nv50Status::Ok) [[unlikely]] return s;
  }
  if (target) {
    if ((i.target & 3) != 0 || (i.target >> 2) >= (1u << 22)) [[unlikely]] return Nv50Status::OutOfRange;
    w.field(nv50_position("Flow (shared field helper)", "if hasTarg && f", "11+", "(pos >> 2)"), 16, (i.target >> 2) & 0xffffu);
    w.field(nv50_position("Flow (shared field helper)", "if hasTarg && f", "46+", "(pos >> 18)"), 6, i.target >> 18);
  } else if (i.target != 0) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  if (indirect) {
    // FCONST8: a byte offset into c0-c15 at 24:9 with the buffer at 57:54 and an optional $a index (27:26, 34).
    const Nv50Operand& c = i.src[0];
    if (c.file != Nv50File::Const || !Encoding::plain(c)) [[unlikely]] return Nv50Status::BadOperand;
    if (c.buffer > 15 || c.index > register_files(e.generation()).address_registers) [[unlikely]] return Nv50Status::BadRegister;
    if (c.offset < 0 || c.offset > 0xffff || (c.offset & 3) != 0) [[unlikely]] return Nv50Status::OutOfRange;
    w.field(9, 16, static_cast<uint32_t>(c.offset));
    w.field(54, 4, c.buffer);
    w.field(26, 2, c.index & 3u);
    w.flag(34, (c.index >> 2) != 0);
  }
  const Nv50Status s = finish(w);
  if (s != Nv50Status::Ok) [[unlikely]] return s;
  out->long_word = w.bits.low();
  out->layout.flow = true;
  out->layout.predicated = !i.guard.is_always();
  out->has_target = target;
  return Nv50Status::Ok;
}

Nv50Status bar(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (e.type() != Nv50ProgramType::Compute) [[unlikely]] return Nv50Status::BadOperand;
  if (i.barrier > 15 || i.thread_count > 0xfff) [[unlikely]] return Nv50Status::OutOfRange;
  if (!i.guard.is_always() || i.join || i.flags_write || i.carry_in || i.dst.file != Nv50File::None || i.target != 0) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  for (const Nv50Operand& s : i.src) {
    if (s.file != Nv50File::None) [[unlikely]] return Nv50Status::BadOperand;
  }
  Writer w(64);
  w.preset(kFlowBase | kBarOp | (i.arrive ? kBarInc : 0) | (i.wait ? kBarWait : 0) | (i.thread_count == 0 ? kBarAll : 0));
  w.field(21, 4, i.barrier);                          // BAR: 24:21
  if (i.thread_count != 0) w.field(9, 12, i.thread_count);   // BARMASK: 20:9
  const Nv50Status s = finish(w);
  if (s != Nv50Status::Ok) [[unlikely]] return s;
  out->long_word = w.bits.low();
  out->layout.flow = true;
  return Nv50Status::Ok;
}

Nv50Status no_operands(const Nv50Instr& i) {
  if (i.flags_write || i.carry_in || i.dst.file != Nv50File::None || i.target != 0) [[unlikely]] return Nv50Status::BadOperand;
  for (const Nv50Operand& s : i.src) {
    if (s.file != Nv50File::None) [[unlikely]] return Nv50Status::BadOperand;
  }
  return Nv50Status::Ok;
}

Nv50Status out_op(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (e.type() != Nv50ProgramType::Geometry) [[unlikely]] return Nv50Status::BadOperand;   // envydis: ptype GP
  const Nv50Status n = no_operands(i);
  if (n != Nv50Status::Ok) [[unlikely]] return n;
  // "(op == OP_EMIT) ? 0xf0000201 : 0xf0000401": the two differ in bits 9 and 10.
  const uint32_t emit = nv50_word("OUT", "always", "31:0", 0);
  const uint32_t w0 = i.op == Nv50Op::Emit ? emit : (emit & ~0x200u) | 0x400u;
  Writer w(64);
  w.preset(word64(w0, nv50_word("OUT", "always", "63:32", 1)));
  const Nv50Status s = Encoding::flags_rd(i, w);
  if (s != Nv50Status::Ok) [[unlikely]] return s;
  if (i.join) w.flag(kJoinBit, true);
  const Nv50Status f = finish(w);
  if (f != Nv50Status::Ok) [[unlikely]] return f;
  out->long_word = w.bits.low();
  out->layout.join = i.join;
  out->layout.predicated = !i.guard.is_always();
  return Nv50Status::Ok;
}

constexpr uint64_t kNopWord = word64(nv50_word("NOP", "always", "31:0", 0), nv50_word("NOP", "always", "63:32", 1));
static_assert((kNopWord & ~uint64_t{1}) == nv50_envydis_value("l", "`nop`"));   // [l] entries leave out the long bit (bit 0)

Nv50Status nop(const Nv50Instr& i, Nv50Encoded* out) {
  const Nv50Status n = no_operands(i);
  if (n != Nv50Status::Ok) [[unlikely]] return n;
  // Codegen writes NOP without FlagsRd (its condition field is 0, which never executes anything; a NOP has no effect either way).
  if (!i.guard.is_always()) [[unlikely]] return Nv50Status::BadOperand;
  uint64_t word = kNopWord;
  if (i.join) word |= uint64_t{1} << kJoinBit;
  out->long_word = word;
  out->layout.join = i.join;
  return Nv50Status::Ok;
}

Nv50Status exit_op(const Nv50Instr& i, Nv50Encoded* out) {
  // An explicit EXIT: a long NOP that executes (condition TR, or the guard) with the exit bit (6.1); nv50_layout folds it into the
  // instruction before it where it can.
  const Nv50Status n = no_operands(i);
  if (n != Nv50Status::Ok) [[unlikely]] return n;
  if (i.join) [[unlikely]] return Nv50Status::BadOperand;
  Writer w(64);
  w.preset(kNopWord | (uint64_t{1} << kExitBit));
  const Nv50Status s = Encoding::flags_rd(i, w);
  if (s != Nv50Status::Ok) [[unlikely]] return s;
  const Nv50Status f = finish(w);
  if (f != Nv50Status::Ok) [[unlikely]] return f;
  out->long_word = w.bits.low();
  out->layout.exit = true;
  out->layout.predicated = !i.guard.is_always();
  return Nv50Status::Ok;
}

}  // namespace

Nv50Status Nv50Encoder::encode_control(const Nv50Instr& i, Nv50Encoded* out) const {
  const Encoding e(*this, type_, generation_);
  switch (i.op) {
    case Nv50Op::Emit:
    case Nv50Op::Restart: return out_op(e, i, out);
    case Nv50Op::Nop: return nop(i, out);
    case Nv50Op::Exit: return exit_op(i, out);
    case Nv50Op::Bar: return bar(e, i, out);
    default: return flow(e, i, out);
  }
}

}  // namespace hardware::nv_isa

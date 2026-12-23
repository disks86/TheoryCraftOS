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

// The macro engine of NVC0Fermi.md section 11.7 (NvFermiMme): instruction words encoded by hand from the field table, decoder
// round trips over a sweep of words (the decoder is a parser of untrusted code: flips and garbage must be refused or decoded
// consistently), the upload and call method streams, and the simulator on small programs for every operation, assignment, the delay
// slots, the end bit, both variants of section 19 and every trap.
#include <vector>
#include "FakeNvFermiCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMme.hpp"

using namespace hardware::nv_fermi;
using Op = NvFermiMmeOp;
using As = NvFermiMmeAssign;
using Alu = NvFermiMmeAlu;

namespace {

uint32_t enc(const NvFermiMmeInst& in) {
  uint32_t w = 0;
  CHECK(nvf_mme_encode(in, &w) == NvFermiStatus::Ok);
  return w;
}
NvFermiMmeInst addi(As assign, uint8_t dst, uint8_t a, int32_t imm, bool end = false) {
  NvFermiMmeInst in;
  in.op = Op::AddImm;
  in.assign = assign;
  in.dst = dst;
  in.src_a = a;
  in.imm = imm;
  in.end = end;
  return in;
}
NvFermiMmeInst alu(Alu op, uint8_t dst, uint8_t a, uint8_t b) {
  NvFermiMmeInst in;
  in.op = Op::AluReg;
  in.alu = op;
  in.dst = dst;
  in.src_a = a;
  in.src_b = b;
  return in;
}
NvFermiMmeInst bits(Op op, uint8_t dst, uint8_t a, uint8_t b, uint8_t src_bit, uint8_t size, uint8_t dst_bit) {
  NvFermiMmeInst in;
  in.op = op;
  in.dst = dst;
  in.src_a = a;
  in.src_b = b;
  in.src_bit = src_bit;
  in.size = size;
  in.dst_bit = dst_bit;
  return in;
}
NvFermiMmeInst branch(uint8_t a, int32_t imm, bool not_zero, bool no_delay, bool end = false) {
  NvFermiMmeInst in;
  in.op = Op::Branch;
  in.src_a = a;
  in.imm = imm;
  in.branch_not_zero = not_zero;
  in.branch_no_delay = no_delay;
  in.end = end;
  return in;
}
NvFermiMmeInst nop(bool end = false) { return addi(As::Move, 0, 0, 0, end); }

struct Run {
  std::vector<uint32_t> code;
  std::vector<uint32_t> shadow = std::vector<uint32_t>(0x100, 0);
  std::vector<NvFermiMethodWrite> out = std::vector<NvFermiMethodWrite>(64);
  NvFermiMmeResult go(std::initializer_list<uint32_t> params, NvFermiMmeVariant v = NvFermiMmeVariant::Envytools, uint32_t start = 0,
                      uint32_t limit = 1000) {
    std::vector<uint32_t> p(params);
    return nvf_mme_run(ArrayView<const uint32_t>(code.data(), code.size()), start, ArrayView<const uint32_t>(p.data(), p.size()),
                       ArrayView<const uint32_t>(shadow.data(), shadow.size()), ArrayView<NvFermiMethodWrite>(out.data(), out.size()), v,
                       limit);
  }
};

void encoding() {
  CHECK(enc(addi(As::MoveEmit, 0, 1, 0, true)) == 0x000008c1u);
  CHECK(enc(branch(2, -2, true, false)) == 0xffff9017u);
  CHECK(enc(alu(Alu::AndNot, 3, 1, 2)) == (0u | 1u << 4 | 3u << 8 | 1u << 11 | 2u << 14 | 11u << 17));
  CHECK(enc(bits(Op::Merge, 3, 2, 1, 8, 8, 16)) == (2u | 1u << 4 | 3u << 8 | 2u << 11 | 1u << 14 | 8u << 17 | 8u << 22 | 16u << 27));
  NvFermiMmeInst in;
  CHECK(nvf_mme_decode(0xffff9017u, &in) && in.op == Op::Branch && in.imm == -2 && in.branch_not_zero && !in.branch_no_delay && in.src_a == 2);
  CHECK(nvf_mme_decode(enc(addi(As::Load, 5, 3, 0x1ffff)), &in) && in.imm == 0x1ffff && in.dst == 5 && in.assign == As::Load);
  CHECK(nvf_mme_decode(enc(addi(As::Load, 5, 3, -0x20000)), &in) && in.imm == -0x20000);
  // Refusals.
  uint32_t w = 0;
  CHECK(nvf_mme_encode(addi(As::Move, 8, 0, 0), &w) == NvFermiStatus::BadArgument);
  CHECK(nvf_mme_encode(addi(As::Move, 0, 0, 0x20000), &w) == NvFermiStatus::BadArgument);
  CHECK(nvf_mme_encode(addi(As::Move, 0, 0, -0x20001), &w) == NvFermiStatus::BadArgument);
  CHECK(nvf_mme_encode(alu(static_cast<Alu>(4), 1, 1, 1), &w) == NvFermiStatus::BadArgument);
  CHECK(nvf_mme_encode(bits(Op::Merge, 1, 1, 1, 32, 1, 1), &w) == NvFermiStatus::BadArgument);
  CHECK(!nvf_mme_decode(0x00000006u, &in));                         // operation 6 is unknown
  CHECK(!nvf_mme_decode(0x00000008u, &in) && !nvf_mme_decode(0x0000000fu, &in));
  CHECK(!nvf_mme_decode(4u << 17, &in) && !nvf_mme_decode(13u << 17, &in));   // reserved ALU operations
  // A sweep of words (and every flip of a valid one): what decodes re-encodes and decodes to the same fields.
  uint32_t x = 0x12345678u;
  uint32_t decoded = 0;
  for (uint32_t i = 0; i < 20000; ++i) {
    x = x * 1664525u + 1013904223u;
    const uint32_t word = i < 32 ? 0x000008c1u ^ (1u << i) : x;
    NvFermiMmeInst a;
    if (!nvf_mme_decode(word, &a)) continue;
    ++decoded;
    uint32_t again = 0;
    CHECK(nvf_mme_encode(a, &again) == NvFermiStatus::Ok);
    NvFermiMmeInst b;
    CHECK(nvf_mme_decode(again, &b));
    CHECK(a.op == b.op && a.assign == b.assign && a.end == b.end && a.dst == b.dst && a.src_a == b.src_a && a.src_b == b.src_b &&
          a.alu == b.alu && a.src_bit == b.src_bit && a.size == b.size && a.dst_bit == b.dst_bit && a.imm == b.imm &&
          a.branch_not_zero == b.branch_not_zero && a.branch_no_delay == b.branch_no_delay);
  }
  CHECK(decoded > 5000);
}

void streams() {
  const uint32_t code[] = {0x11, 0x22, 0x33};
  NvFermiMethodWrite out[8];
  uint32_t n = 0;
  CHECK(nvf_mme_upload_methods(0x10, 5, code, out, &n) == NvFermiStatus::Ok && n == 6);
  CHECK(out[0].method == 0x0114 && out[0].value == 0x10 && out[1].method == 0x0118 && out[3].value == 0x33);
  CHECK(out[4].method == 0x011c && out[4].value == 5 && out[5].method == 0x0120 && out[5].value == 0x10);
  CHECK(nvf_mme_upload_methods(0x7fe, 5, code, out, &n) == NvFermiStatus::BadArgument);   // past the 0x800 words
  CHECK(nvf_mme_upload_methods(0x7fd, 5, code, out, &n) == NvFermiStatus::Ok);
  CHECK(nvf_mme_upload_methods(0, 128, code, out, &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_mme_upload_methods(0, 0, ArrayView<const uint32_t>(), out, &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_mme_upload_methods(0, 0, code, ArrayView<NvFermiMethodWrite>(out, 5), &n) == NvFermiStatus::NoSpace);
  const uint32_t params[] = {7, 8, 9};
  CHECK(nvf_mme_call_methods(3, params, out, &n) == NvFermiStatus::Ok && n == 3);
  CHECK(out[0].method == 0x3818 && out[0].value == 7 && out[1].method == 0x381c && out[2].method == 0x381c && out[2].value == 9);
  CHECK(nvf_mme_call_methods(127, params, out, &n) == NvFermiStatus::Ok && out[0].method == 0x3bf8);
  CHECK(nvf_mme_call_methods(3, ArrayView<const uint32_t>(), out, &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_mme_call_methods(3, params, ArrayView<NvFermiMethodWrite>(out, 2), &n) == NvFermiStatus::NoSpace);
  CHECK(nvf_mme_trap_bit(NvFermiMmeTrap::TooFewParams) == 1 && nvf_mme_trap_bit(NvFermiMmeTrap::Watchdog) == 0x10);
  CHECK(nvf_mme_trap_bit(NvFermiMmeTrap::OutputFull) == 0 && nvf_mme_trap_bit(NvFermiMmeTrap::None) == 0);
}

void simple_programs() {
  // Emit the first parameter to method 0x1200; the end bit's delay slot loads the second into R2.
  Run r;
  r.code = {enc(addi(As::MoveSetMaddr, 0, 0, 0x1480)), enc(addi(As::MoveEmit, 0, 1, 0, true)), enc(addi(As::Load, 2, 0, 0)),
            enc(addi(As::MoveEmit, 0, 1, 0))};
  NvFermiMmeResult res = r.go({0xaaaa, 0xbbbb});
  CHECK(res.trap == NvFermiMmeTrap::None && res.emitted == 1 && res.instructions == 3 && res.params_used == 2);
  CHECK(r.out[0].method == 0x1200 && r.out[0].value == 0xaaaa && res.regs[2] == 0xbbbb);

  // A loop emitting R1 parameters to consecutive methods from 0x400, the emit in the branch's delay slot.
  Run loop;
  loop.code = {enc(addi(As::MoveSetMaddr, 0, 0, 0x1100)), enc(addi(As::Move, 1, 1, -1)), enc(addi(As::Load, 3, 0, 0)),
               enc(branch(1, -2, true, false)), enc(addi(As::MoveEmit, 0, 3, 0)), enc(nop(true)), enc(nop())};
  res = loop.go({3, 0xa, 0xb, 0xc});
  CHECK(res.trap == NvFermiMmeTrap::None && res.emitted == 3 && res.params_used == 4);
  CHECK(loop.out[0].method == 0x400 && loop.out[0].value == 0xa && loop.out[1].method == 0x404 && loop.out[2].method == 0x408 &&
        loop.out[2].value == 0xc);
  CHECK(res.instructions == 1 + 3 * 4 + 2);

  // A taken branch with the annul bit skips its slot; a not-taken one runs it.
  Run annul;
  annul.code = {enc(branch(0, 2, false, true)), enc(addi(As::MoveEmit, 0, 1, 0)), enc(addi(As::MoveEmit, 0, 1, 1, true)), enc(nop())};
  res = annul.go({5});
  CHECK(res.trap == NvFermiMmeTrap::None && res.emitted == 1 && annul.out[0].value == 6);
  Run not_taken;
  not_taken.code = {enc(branch(1, 2, false, true)), enc(addi(As::MoveEmit, 0, 1, 0)), enc(addi(As::MoveEmit, 0, 1, 1, true)), enc(nop())};
  res = not_taken.go({5});
  CHECK(res.emitted == 2 && not_taken.out[0].value == 5 && not_taken.out[1].value == 6);

  // The end bit on a branch ends the macro only when the branch is not taken (after the slot).
  Run end_branch;
  end_branch.code = {enc(branch(1, 3, true, false, true)), enc(addi(As::MoveEmit, 0, 1, 0)), enc(addi(As::MoveEmit, 0, 1, 100)),
                     enc(addi(As::MoveEmit, 0, 1, 200, true)), enc(nop())};
  res = end_branch.go({0});   // R1 == 0: not taken -> slot, end
  CHECK(res.trap == NvFermiMmeTrap::None && res.emitted == 1 && end_branch.out[0].value == 0);
  res = end_branch.go({1});   // taken -> slot, then 3, end
  CHECK(res.trap == NvFermiMmeTrap::None && res.emitted == 2 && end_branch.out[0].value == 1 && end_branch.out[1].value == 201);
}

void operations() {
  // ALU with carry and borrow.
  Run r;
  r.code = {enc(addi(As::Load, 2, 0, 0)),          // R2 = p1
            enc(alu(Alu::Add, 3, 1, 2)),           // R3 = R1 + R2 (carry out)
            enc(alu(Alu::Addc, 4, 0, 0)),          // R4 = carry
            enc(alu(Alu::Sub, 5, 0, 2)),           // R5 = 0 - R2 (borrow)
            enc(alu(Alu::Subb, 6, 0, 0)),          // R6 = 0 - 0 - borrow
            enc(alu(Alu::Nand, 7, 1, 2)),
            enc(nop(true)), enc(nop())};
  NvFermiMmeResult res = r.go({0xffffffffu, 2});
  CHECK(res.trap == NvFermiMmeTrap::None);
  CHECK(res.regs[3] == 1 && res.regs[4] == 1 && res.regs[5] == 0xfffffffeu && res.regs[6] == 0xffffffffu && res.regs[7] == 0xfffffffdu);
  res = r.go({1, 2});
  CHECK(res.regs[3] == 3 && res.regs[4] == 0);
  Run logic;
  logic.code = {enc(addi(As::Load, 2, 0, 0)), enc(alu(Alu::Xor, 3, 1, 2)), enc(alu(Alu::Or, 4, 1, 2)), enc(alu(Alu::And, 5, 1, 2)),
                enc(alu(Alu::AndNot, 6, 1, 2)), enc(alu(Alu::Add, 0, 1, 2)), enc(nop(true)), enc(nop())};
  res = logic.go({0xf0f0u, 0xff00u});
  CHECK(res.regs[3] == 0x0ff0u && res.regs[4] == 0xfff0u && res.regs[5] == 0xf000u && res.regs[6] == 0x00f0u && res.regs[0] == 0);

  // MERGE and the two BFE forms (with a register amount above 31 giving 0), and STATE.
  Run b;
  b.shadow[0x12] = 0x55aa;
  b.code = {enc(addi(As::Load, 2, 0, 0)),                        // R2 = 0xff
            enc(addi(As::Load, 5, 0, 0)),                        // R5 = 4
            enc(bits(Op::Merge, 3, 2, 1, 8, 8, 16)),             // R3
            enc(bits(Op::BfeLslImm, 4, 5, 1, 0, 4, 8)),          // R4 = ((R1 >> R5) & 0xf) << 8
            enc(bits(Op::BfeLslReg, 6, 5, 1, 12, 8, 0)),         // R6 = ((R1 >> 12) & 0xff) << R5
            enc(addi(As::Load, 7, 0, 0)),                        // R7 = 40
            enc(bits(Op::BfeLslImm, 2, 7, 1, 0, 4, 0)),          // A = 40 > 31: 0
            enc(addi(As::Move, 5, 0, 0x10)),
            enc(addi(As::Move, 0, 0, 0)),
            0,                                                   // STATE, below
            enc(nop(true)), enc(nop())};
  b.code[9] = enc([] { NvFermiMmeInst s; s.op = Op::State; s.assign = As::Move; s.dst = 7; s.src_a = 5; s.imm = 2; return s; }());
  res = b.go({0xabcd1234u, 0xff, 4, 40});
  CHECK(res.trap == NvFermiMmeTrap::None);
  CHECK(res.regs[3] == 0x001200ffu && res.regs[4] == 0x300u && res.regs[6] == (0xd1u << 4) && res.regs[2] == 0 && res.regs[7] == 0x55aa);

  // Assignments 6 and 7.
  Run asg;
  asg.code = {enc(addi(As::MoveSetMaddrLoadEmit, 2, 0, 0x2040)), enc(addi(As::MoveSetMaddrLoadEmitHigh, 3, 0, 0x1f080, true)), enc(nop())};
  res = asg.go({0, 0x77});
  CHECK(res.trap == NvFermiMmeTrap::None && res.emitted == 2 && res.regs[2] == 0x2040 && res.regs[3] == 0x1f080);
  CHECK(asg.out[0].method == 0x100 && asg.out[0].value == 0x77 && asg.out[1].method == 0x200 && asg.out[1].value == 0x1f);
}

void variants() {
  // Assignment 5 and a 0x10 increment: the case section 19 asks a hardware test for.
  Run r;
  r.code = {enc(addi(As::LoadSetMaddr, 2, 0, 0x10040)), enc(addi(As::MoveEmit, 0, 1, 0)), enc(addi(As::MoveEmit, 0, 1, 0, true)), enc(nop())};
  NvFermiMmeResult env = r.go({9, 0x33}, NvFermiMmeVariant::Envytools);
  CHECK(env.trap == NvFermiMmeTrap::None && env.regs[2] == 0x33 && env.params_used == 2);
  CHECK(r.out[0].method == 0x100 && r.out[1].method == 0x140);
  NvFermiMmeResult mesa = r.go({9, 0x33}, NvFermiMmeVariant::Mesa);
  CHECK(mesa.trap == NvFermiMmeTrap::TooManyParams && mesa.regs[2] == 0x10040 && mesa.params_used == 1);
  CHECK(r.out[0].method == 0x100 && r.out[1].method == 0x100);
  mesa = r.go({9}, NvFermiMmeVariant::Mesa);
  CHECK(mesa.trap == NvFermiMmeTrap::None);
  // The method index wraps inside its 12 bits.
  Run wrap;
  wrap.code = {enc(addi(As::MoveSetMaddr, 0, 0, 0x1fff)), enc(addi(As::MoveEmit, 0, 1, 0)), enc(addi(As::MoveEmit, 0, 1, 0, true)), enc(nop())};
  CHECK(wrap.go({1}).trap == NvFermiMmeTrap::None && wrap.out[0].method == 0x3ffc && wrap.out[1].method == 0);
}

void traps() {
  Run few;
  few.code = {enc(addi(As::Load, 2, 0, 0, true)), enc(nop())};
  NvFermiMmeResult res = few.go({1});
  CHECK(res.trap == NvFermiMmeTrap::TooFewParams && res.pc == 0);
  CHECK(few.go({}).trap == NvFermiMmeTrap::TooFewParams);
  Run many;
  many.code = {enc(nop(true)), enc(nop())};
  CHECK(many.go({1, 2}).trap == NvFermiMmeTrap::TooManyParams);
  CHECK(many.go({1}).trap == NvFermiMmeTrap::None);
  Run illegal;
  illegal.code = {enc(nop()), 0x00000006u};
  res = illegal.go({1});
  CHECK(res.trap == NvFermiMmeTrap::IllegalOpcode && res.pc == 1);
  Run dbl;
  dbl.code = {enc(branch(0, 2, false, false)), enc(branch(0, 2, false, false)), enc(nop(true)), enc(nop())};
  res = dbl.go({1});
  CHECK(res.trap == NvFermiMmeTrap::DoubleBranch && res.pc == 1);
  Run spin;
  spin.code = {enc(branch(0, 0, false, true))};
  res = spin.go({1}, NvFermiMmeVariant::Envytools, 0, 500);
  CHECK(res.trap == NvFermiMmeTrap::Watchdog && res.instructions == 500);
  Run off;
  off.code = {enc(nop())};
  CHECK(off.go({1}).trap == NvFermiMmeTrap::PcOutOfRange);
  CHECK(off.go({1}, NvFermiMmeVariant::Envytools, 0x900).trap == NvFermiMmeTrap::PcOutOfRange);
  Run back;
  back.code = {enc(branch(0, -5, false, true))};
  CHECK(back.go({1}).trap == NvFermiMmeTrap::PcOutOfRange);   // pc wraps below 0
  Run full;
  full.out.resize(2);
  full.code = {enc(addi(As::MoveEmit, 0, 1, 0)), enc(addi(As::MoveEmit, 0, 1, 0)), enc(addi(As::MoveEmit, 0, 1, 0, true)), enc(nop())};
  res = full.go({1});
  CHECK(res.trap == NvFermiMmeTrap::OutputFull && res.emitted == 2);
}

}  // namespace

int main() {
  encoding();
  streams();
  simple_programs();
  operations();
  variants();
  traps();
  return nvfermitest::report("NvFermiMmeTest");
}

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

// The Turing macro engine code against docs/Hardware/Nvidia/TuringAndLater.md 11.9: the field positions of the 96-bit encoding, every
// checker rule, and the interpreter (ALU operations, carry pairs, predicates, outputs and method increments, loops, branches, JAL,
// STATE, data RAM with the Blackwell immediate, the DMA FIFO barrier, parameters) with its run-time failures.
#include <map>
#include <utility>
#include <vector>
#include "FakeNvTuringCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMme.hpp"
#include "Utility/StringView.hpp"

using namespace hardware::nv_turing;
using Op = NvTuringMmeOp;
using Src = NvTuringMmeOutSource;

namespace {

struct Host final : INvTuringMmeHost {
  std::map<uint32_t, uint32_t> state;
  std::vector<std::pair<uint32_t, uint32_t>> emitted;
  bool ready = true;
  bool refuse = false;
  bool read_state(uint32_t method, uint32_t* value) override {
    const auto f = state.find(method);
    if (f == state.end()) return false;
    *value = f->second;
    return true;
  }
  bool emit(uint32_t method, uint32_t value) override {
    if (refuse) return false;
    emitted.push_back({method, value});
    return true;
  }
  bool fifo_ready() override { return ready; }
};

NvTuringMmeAlu alu(Op op, uint8_t dst, uint8_t a, uint8_t b, uint16_t imm = 0) {
  NvTuringMmeAlu r;
  r.op = op;
  r.dst = dst;
  r.src0 = a;
  r.src1 = b;
  r.imm = imm;
  return r;
}
NvTuringMmeInst inst(NvTuringMmeAlu a0, NvTuringMmeAlu a1 = alu(Op::Add, kMmeRegZero, kMmeRegZero, kMmeRegZero)) {
  NvTuringMmeInst i;
  i.alu[0] = a0;
  i.alu[1] = a1;
  return i;
}

struct Program {
  std::vector<uint32_t> words;
  void add(const NvTuringMmeInst& i) {
    uint32_t w[3];
    nv_turing_mme_encode(i, w);
    words.insert(words.end(), w, w + 3);
  }
  // The last instruction carries END_NEXT, then one empty instruction ends the macro.
  void end() {
    NvTuringMmeInst last = inst(alu(Op::Add, kMmeRegZero, kMmeRegZero, kMmeRegZero));
    last.end_next = true;
    add(last);
    add(inst(alu(Op::Add, kMmeRegZero, kMmeRegZero, kMmeRegZero)));
  }
  ArrayView<const uint32_t> view() const { return ArrayView<const uint32_t>(words.data(), words.size()); }
};

void encoding() {
  NvTuringMmeInst i;
  i.end_next = true;
  i.pred_mode = NvTuringMmePred::TFUU;
  i.pred = 3;
  i.alu[0] = alu(Op::Merge, 1, 2, 3, 0x1234);
  i.alu[1] = alu(Op::Sub, 4, 5, 31, 0xfedc);
  i.out[0].method = Src::Imm32;
  i.out[0].emit = Src::Alu1;
  i.out[1].method = Src::Load0;
  i.out[1].emit = Src::ImmHigh1;
  uint32_t w[3];
  nv_turing_mme_encode(i, w);
  const uint64_t lo = (uint64_t{w[1]} << 32) | w[2];
  // Field positions of 11.9.
  CHECK((lo & 1) == 1);
  CHECK(((lo >> 1) & 0xf) == 5);
  CHECK(((lo >> 5) & 0x1f) == 3);
  CHECK(((lo >> 10) & 0x1f) == 16);
  CHECK(((lo >> 15) & 0x1f) == 1);
  CHECK(((lo >> 20) & 0x1f) == 2);
  CHECK(((lo >> 25) & 0x1f) == 3);
  CHECK(((lo >> 30) & 0xffff) == 0x1234);
  CHECK(((lo >> 46) & 0x1f) == 2);
  CHECK(((lo >> 51) & 0x1f) == 4);
  CHECK(((lo >> 56) & 0x1f) == 5);
  CHECK((((lo >> 61) & 7) | ((w[0] & 3) << 3)) == 31);   // ALU1 SRC1 65:61 crosses the word boundary
  CHECK(((w[0] >> 2) & 0xffff) == 0xfedc);               // IMM1 81:66
  CHECK(((w[0] >> 18) & 7) == 10 % 8);                   // OUT0 METHOD 84:82 (3 bits)
  CHECK(((w[0] >> 21) & 0xf) == 2);                      // OUT0 EMIT 88:85
  CHECK(((w[0] >> 25) & 7) == 3);                        // OUT1 METHOD 91:89
  CHECK(((w[0] >> 28) & 0xf) == 9);                      // OUT1 EMIT 95:92
  const NvTuringMmeInst back = nv_turing_mme_decode(w);
  CHECK(back.end_next && back.pred_mode == NvTuringMmePred::TFUU && back.pred == 3);
  CHECK(back.alu[0].op == Op::Merge && back.alu[0].imm == 0x1234 && back.alu[1].src1 == 31 && back.alu[1].imm == 0xfedc);
  CHECK(back.out[0].emit == Src::Alu1 && back.out[1].emit == Src::ImmHigh1 && back.out[1].method == Src::Load0);
  // Random words decode and re-encode to themselves.
  uint32_t seed = 0x1234567u;
  for (int n = 0; n < 1000; ++n) {
    uint32_t r[3];
    for (uint32_t& x : r) {
      seed = seed * 1103515245u + 12345u;
      x = seed;
    }
    uint32_t again[3];
    nv_turing_mme_encode(nv_turing_mme_decode(r), again);
    CHECK(again[0] == r[0] && again[1] == r[1] && again[2] == r[2]);
  }
}

NvTuringMmeError check_one(const NvTuringMmeInst& i) {
  Program p;
  p.add(i);
  p.end();
  uint32_t index = 99;
  return nv_turing_mme_check(p.view(), &index);
}

void checker() {
  uint32_t index = 0;
  CHECK(nv_turing_mme_check(ArrayView<const uint32_t>(), &index) == NvTuringMmeError::BadLength);
  const uint32_t two[2] = {0, 0};
  CHECK(nv_turing_mme_check(ArrayView<const uint32_t>(two), &index) == NvTuringMmeError::BadLength);
  CHECK(check_one(inst(alu(Op::Add, 1, 2, 3))) == NvTuringMmeError::None);
  CHECK(check_one(inst(alu(Op::Add, 1, 30, 3))) == NvTuringMmeError::BadRegister);
  CHECK(check_one(inst(alu(Op::Add, kMmeRegImm, 2, 3))) == NvTuringMmeError::BadRegister);
  CHECK(check_one(inst(alu(Op::State, 1, 2, 3), alu(Op::State, 4, 5, 6))) == NvTuringMmeError::TwoStates);
  CHECK(check_one(inst(alu(Op::Add, 1, kMmeRegLoad1, 3))) == NvTuringMmeError::Load1WithoutLoad0);
  CHECK(check_one(inst(alu(Op::Add, 1, kMmeRegLoad0, kMmeRegLoad1))) == NvTuringMmeError::None);
  CHECK(check_one(inst(alu(Op::Addc, 1, 2, 3))) == NvTuringMmeError::BadPairing);
  CHECK(check_one(inst(alu(Op::Add, 1, 2, 3), alu(Op::Subb, 4, 5, 6))) == NvTuringMmeError::BadPairing);
  CHECK(check_one(inst(alu(Op::Sub, 1, 2, 3), alu(Op::Subb, 4, 5, 6))) == NvTuringMmeError::None);
  CHECK(check_one(inst(alu(Op::Mulh, 1, 2, kMmeRegZero))) == NvTuringMmeError::BadOperands);
  CHECK(check_one(inst(alu(Op::Loop, 1, 2, kMmeRegZero, 2))) == NvTuringMmeError::BadOperands);
  CHECK(check_one(inst(alu(Op::Loop, kMmeRegZero, 2, kMmeRegZero, 50))) == NvTuringMmeError::BadTarget);
  CHECK(check_one(inst(alu(Op::Loop, kMmeRegZero, 2, kMmeRegZero, 0))) == NvTuringMmeError::BadTarget);
  CHECK(check_one(inst(alu(Op::Jal, kMmeRegZero, kMmeRegZero, kMmeRegZero, 0x0001))) == NvTuringMmeError::JalBit15);
  CHECK(check_one(inst(alu(Op::Jal, kMmeRegZero, kMmeRegZero, kMmeRegZero, 0x8001))) == NvTuringMmeError::None);
  CHECK(check_one(inst(alu(Op::Jal, kMmeRegZero, kMmeRegZero, kMmeRegZero, 0x8010))) == NvTuringMmeError::BadTarget);
  CHECK(check_one(inst(alu(Op::Jal, 1, kMmeRegZero, kMmeRegZero, 0x8001))) == NvTuringMmeError::BadOperands);
  CHECK(check_one(inst(alu(Op::Beq, 1, 2, 3, 1))) == NvTuringMmeError::BadOperands);
  CHECK(check_one(inst(alu(Op::Beq, kMmeRegZero, 2, 3, 0x1000))) == NvTuringMmeError::None);   // -4096: end the macro
  CHECK(check_one(inst(alu(Op::Beq, kMmeRegZero, 2, 3, 0x1fff))) == NvTuringMmeError::BadTarget);   // -1 from instruction 0
  CHECK(check_one(inst(alu(Op::Beq, kMmeRegZero, 2, 3, 1), alu(Op::Jal, kMmeRegZero, kMmeRegZero, kMmeRegZero, 0x8001))) ==
        NvTuringMmeError::TwoControlFlows);
  NvTuringMmeInst out = inst(alu(Op::Add, 1, 2, 3));
  out.out[0].emit = Src::Reserved;
  CHECK(check_one(out) == NvTuringMmeError::BadOutput);
  out.out[0].emit = static_cast<Src>(12);
  CHECK(check_one(out) == NvTuringMmeError::BadOutput);
  NvTuringMmeInst pred = inst(alu(Op::Add, 1, 2, 3));
  pred.pred = 31;
  CHECK(check_one(pred) == NvTuringMmeError::BadRegister);
  // The failing instruction is named.
  Program p;
  p.add(inst(alu(Op::Add, 1, 2, 3)));
  p.add(inst(alu(Op::Add, 1, 2, 30)));
  p.end();
  CHECK(nv_turing_mme_check(p.view(), &index) == NvTuringMmeError::BadRegister && index == 1);
  CHECK(StringView(nv_turing_mme_error_name(NvTuringMmeError::StepLimit)).size() > 0);
}

void arithmetic() {
  // R1 = p0 + p1 (ADD) with R2 = carry pair; R3 = R1 * -2; R4 = MULH; R5 = CLZ; R6 = MERGE.
  Program p;
  p.add(inst(alu(Op::Add, 1, kMmeRegLoad0, kMmeRegLoad1), alu(Op::Addc, 2, kMmeRegZero, kMmeRegZero)));
  p.add(inst(alu(Op::Mul, 3, 1, kMmeRegImm, 0xfffe)));
  p.add(inst(alu(Op::Mulh, 4, kMmeRegZero, kMmeRegZero)));
  p.add(inst(alu(Op::Clz, 5, 2, kMmeRegZero)));
  // MERGE: dst bit 8, width 4, src bit 0 -> R6 = (R0 & ~0xf00) | ((p2 & 0xf) << 8).
  p.add(inst(alu(Op::Merge, 6, 7, kMmeRegLoad0, static_cast<uint16_t>((8 << 10) | (4 << 5) | 0))));
  p.add(inst(alu(Op::Sub, 8, kMmeRegZero, kMmeRegImm, 1), alu(Op::Subb, 9, kMmeRegZero, kMmeRegZero)));
  p.add(inst(alu(Op::Sra, 10, 8, kMmeRegImm, 4), alu(Op::Srl, 11, 8, kMmeRegImm, 28)));
  p.add(inst(alu(Op::Slt, 12, 8, kMmeRegZero), alu(Op::Sltu, 13, 8, kMmeRegZero)));
  p.add(inst(alu(Op::Nand, 14, 8, kMmeRegImm32, 0x00ff), alu(Op::Seq, 15, kMmeRegImmPair, kMmeRegImm, 0x00ff)));
  p.add(inst(alu(Op::Mulu, 16, 8, 8)));
  p.add(inst(alu(Op::Mulh, 17, kMmeRegZero, kMmeRegZero)));
  p.end();
  uint32_t index = 0;
  CHECK(nv_turing_mme_check(p.view(), &index) == NvTuringMmeError::None);
  NvTuringMmeMachine m(false);
  Host host;
  m.set_reg(7, 0xffffffffu);
  CHECK(m.push_parameter(0xffffffffu) && m.push_parameter(3) && m.push_parameter(0x5));
  CHECK(m.run(p.view(), 0, host) == NvTuringMmeError::None);
  CHECK(m.reg(1) == 2 && m.reg(2) == 1);              // 0xffffffff + 3 = 2, carry 1
  CHECK(m.reg(3) == static_cast<uint32_t>(-4));
  CHECK(m.reg(4) == 0xffffffffu);                     // high half of -4
  CHECK(m.reg(5) == 31);
  CHECK(m.reg(6) == 0xfffff5ffu);
  CHECK(m.reg(8) == 0xffffffffu && m.reg(9) == 0xffffffffu);   // 0 - 1 borrows
  CHECK(m.reg(10) == 0xffffffffu && m.reg(11) == 0xf);
  CHECK(m.reg(12) == 0xffffffffu && m.reg(13) == 0);
  CHECK(m.reg(14) == ~((0xffu << 16) | 0xffu));        // IMM32 = IMM0 << 16 | IMM1
  CHECK(m.reg(15) == 0xffffffffu);                    // IMMPAIR reads the other ALU's immediate
  CHECK(m.reg(16) == 1 && m.reg(17) == 0xfffffffeu);
  CHECK(m.pending_parameters() == 0);
}

void outputs_and_loops() {
  // Emit p0 words to method 0x1000 with increment 1 using a LOOP, then emit R1 to 0x2000.
  Program p;
  NvTuringMmeInst set = inst(alu(Op::Add, 1, kMmeRegLoad0, kMmeRegZero), alu(Op::Add, kMmeRegZero, kMmeRegZero, kMmeRegZero, 0x1000 >> 2 | (1 << 12)));
  set.out[0].method = Src::Imm1;
  p.add(set);
  p.add(inst(alu(Op::Loop, kMmeRegZero, 1, kMmeRegZero, 2)));
  NvTuringMmeInst body = inst(alu(Op::Add, 2, kMmeRegLoad0, kMmeRegZero));
  body.out[0].emit = Src::Load0;
  p.add(body);
  NvTuringMmeInst tail = inst(alu(Op::Add, 3, 1, kMmeRegImm, 0x10), alu(Op::Add, kMmeRegZero, kMmeRegZero, kMmeRegZero, 0x2000 >> 2));
  tail.out[0].method = Src::Imm1;
  tail.out[0].emit = Src::Alu0;
  p.add(tail);
  p.end();
  uint32_t index = 0;
  CHECK(nv_turing_mme_check(p.view(), &index) == NvTuringMmeError::None);
  NvTuringMmeMachine m(false);
  Host host;
  CHECK(m.push_parameter(3));
  for (uint32_t v : {10u, 11u, 12u}) CHECK(m.push_parameter(v));
  CHECK(m.run(p.view(), 0, host) == NvTuringMmeError::None);
  CHECK(host.emitted.size() == 4);
  if (host.emitted.size() == 4) {
    CHECK(host.emitted[0].first == 0x1000 && host.emitted[0].second == 10);
    CHECK(host.emitted[1].first == 0x1004 && host.emitted[1].second == 11);
    CHECK(host.emitted[2].first == 0x1008 && host.emitted[2].second == 12);
    CHECK(host.emitted[3].first == 0x2000 && host.emitted[3].second == 0x13);
  }
  // Not enough parameters.
  NvTuringMmeMachine short_machine(false);
  Host h2;
  CHECK(short_machine.push_parameter(3) && short_machine.push_parameter(10));
  CHECK(short_machine.run(p.view(), 0, h2) == NvTuringMmeError::NeedParameters);
  // A refused method.
  NvTuringMmeMachine m3(false);
  Host h3;
  h3.refuse = true;
  CHECK(m3.push_parameter(1) && m3.push_parameter(1));
  CHECK(m3.run(p.view(), 0, h3) == NvTuringMmeError::EmitRefused);
}

void predicates_and_branches() {
  // R1 = p0; if R1 != 0 (TTTT) R2 = 5 else (FFFF) R2 = 7; then count R3 down from 4 with BLT back-edge.
  Program p;
  p.add(inst(alu(Op::Add, 1, kMmeRegLoad0, kMmeRegZero)));
  NvTuringMmeInst t = inst(alu(Op::Add, 2, kMmeRegZero, kMmeRegImm, 5));
  t.pred_mode = NvTuringMmePred::TTTT;
  t.pred = 1;
  p.add(t);
  NvTuringMmeInst f = inst(alu(Op::Add, 2, kMmeRegZero, kMmeRegImm, 7));
  f.pred_mode = NvTuringMmePred::FFFF;
  f.pred = 1;
  p.add(f);
  p.add(inst(alu(Op::Add, 3, kMmeRegZero, kMmeRegImm, 4)));
  p.add(inst(alu(Op::Sub, 3, 3, kMmeRegImm, 1), alu(Op::Add, 4, 4, kMmeRegImm, 1)));                   // 4
  // BLT R0 < R3 taken when the result is 1 (imm bit 15 set): offset -1.
  p.add(inst(alu(Op::Blt, kMmeRegZero, kMmeRegZero, 3, static_cast<uint16_t>(0x8000 | (0x1fff & -1)))));   // 5
  // BEQ with offset -4096 ends the macro at once: R5 is never written.
  p.add(inst(alu(Op::Beq, kMmeRegZero, kMmeRegZero, kMmeRegZero, 0x8000 | 0x1000)));
  p.add(inst(alu(Op::Add, 5, kMmeRegZero, kMmeRegImm, 1)));
  p.end();
  uint32_t index = 0;
  CHECK(nv_turing_mme_check(p.view(), &index) == NvTuringMmeError::None);
  for (uint32_t param : {0u, 9u}) {
    NvTuringMmeMachine m(false);
    Host host;
    CHECK(m.push_parameter(param));
    CHECK(m.run(p.view(), 0, host) == NvTuringMmeError::None);
    CHECK(m.reg(2) == (param != 0 ? 5u : 7u));
    CHECK(m.reg(3) == 0 && m.reg(4) == 4 && m.reg(5) == 0);
  }
  // JAL: skip one instruction.
  Program j;
  j.add(inst(alu(Op::Jal, kMmeRegZero, kMmeRegZero, kMmeRegZero, 0x8002)));
  j.add(inst(alu(Op::Add, 1, kMmeRegZero, kMmeRegImm, 1)));
  j.add(inst(alu(Op::Add, 2, kMmeRegZero, kMmeRegImm, 2)));
  j.end();
  NvTuringMmeMachine mj(false);
  Host hj;
  CHECK(mj.run(j.view(), 0, hj) == NvTuringMmeError::None);
  CHECK(mj.reg(1) == 0 && mj.reg(2) == 2);
  // An endless loop hits the step limit.
  Program inf;
  inf.add(inst(alu(Op::Beq, kMmeRegZero, kMmeRegZero, kMmeRegZero, 0x8000)));
  NvTuringMmeMachine mi(false);
  Host hi;
  CHECK(mi.run(inf.view(), 0, hi, 1000) == NvTuringMmeError::StepLimit && mi.steps() == 1000);
}

void state_dram_fifo() {
  Program p;
  // R1 = STATE(0x100 + p0) ; DWRITE [R2] = R1 ; R3 = DREAD [R2] ; EXTENDED 0x1000, 1.
  p.add(inst(alu(Op::State, 1, kMmeRegLoad0, kMmeRegImm, 0x100), alu(Op::Add, 2, kMmeRegZero, kMmeRegImm, 0x10)));
  p.add(inst(alu(Op::Dwrite, kMmeRegZero, 2, 1, 2)));
  p.add(inst(alu(Op::Dread, 3, 2, kMmeRegZero, 2)));
  p.add(inst(alu(Op::Extended, kMmeRegZero, kMmeRegImm, kMmeRegImmPair, 0x1000), alu(Op::Add, kMmeRegZero, kMmeRegZero, kMmeRegZero, 1)));
  p.end();
  for (bool blackwell : {false, true}) {
    NvTuringMmeMachine m(blackwell);
    Host host;
    host.state[(0x100 + 4) * 4] = 0xabcd;
    CHECK(m.push_parameter(4));
    CHECK(m.run(p.view(), 0, host) == NvTuringMmeError::None);
    CHECK(m.reg(1) == 0xabcd && m.reg(3) == 0xabcd);
    CHECK(m.data_ram(blackwell ? 0x12 : 0x10) == 0xabcd);
    CHECK(m.data_ram(blackwell ? 0x10 : 0x12) == 0);
  }
  NvTuringMmeMachine m(false);
  Host host;
  CHECK(m.push_parameter(5));
  CHECK(m.run(p.view(), 0, host) == NvTuringMmeError::BadStateRead);
  NvTuringMmeMachine m2(false);
  Host h2;
  h2.state[(0x100 + 4) * 4] = 1;
  h2.ready = false;
  CHECK(m2.push_parameter(4));
  CHECK(m2.run(p.view(), 0, h2) == NvTuringMmeError::FifoNotReady);
  // Data RAM bounds.
  Program d;
  d.add(inst(alu(Op::Dread, 1, kMmeRegImm32, kMmeRegZero, 0), alu(Op::Add, kMmeRegZero, kMmeRegZero, kMmeRegZero, 0xc00)));
  d.end();
  NvTuringMmeMachine m3(false);
  CHECK(m3.run(d.view(), 0, host) == NvTuringMmeError::BadDataRam);
  // Unknown EXTENDED.
  Program e;
  e.add(inst(alu(Op::Extended, kMmeRegZero, kMmeRegImm, kMmeRegZero, 0x2000)));
  e.end();
  NvTuringMmeMachine m4(false);
  CHECK(m4.run(e.view(), 0, host) == NvTuringMmeError::UnknownExtended);
  // The parameter FIFO holds 1024 words.
  NvTuringMmeMachine m5(false);
  uint32_t pushed = 0;
  while (m5.push_parameter(pushed) && pushed < 5000) ++pushed;
  CHECK(pushed == 1024 && m5.pending_parameters() == 1024);
  m5.clear_parameters();
  CHECK(m5.pending_parameters() == 0);
  // A start past the end.
  NvTuringMmeMachine m6(false);
  CHECK(m6.run(e.view(), 100, host) == NvTuringMmeError::BadTarget);
}

}  // namespace

int main() {
  encoding();
  checker();
  arithmetic();
  outputs_and_loops();
  predicates_and_branches();
  state_dram_fifo();
  return nvturingtest::report("NvTuringMmeTest");
}

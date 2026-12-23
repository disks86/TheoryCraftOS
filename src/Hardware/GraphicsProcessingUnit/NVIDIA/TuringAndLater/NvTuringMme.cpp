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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMme.hpp"

namespace hardware::nv_turing {

namespace {

using Op = NvTuringMmeOp;
using Src = NvTuringMmeOutSource;

// The 96-bit instruction as bits 63:0 and 95:64.
struct Bits96 {
  uint64_t lo = 0;
  uint32_t hi = 0;

  uint32_t get(uint32_t pos, uint32_t bits) const {
    uint64_t value = 0;
    for (uint32_t i = 0; i < bits; ++i) {   // fields cross the 64-bit boundary (ALU1 SRC1 65:61, IMM1 81:66): bit by bit
      const uint32_t p = pos + i;
      const uint64_t bit = p < 64 ? (lo >> p) & 1u : (hi >> (p - 64)) & 1u;
      value |= bit << i;
    }
    return static_cast<uint32_t>(value);
  }
  void set(uint32_t pos, uint32_t bits, uint32_t value) {
    for (uint32_t i = 0; i < bits; ++i) {
      const uint32_t p = pos + i;
      const uint64_t bit = (value >> i) & 1u;
      if (p < 64) {
        lo = (lo & ~(uint64_t{1} << p)) | (bit << p);
      } else {
        hi = (hi & ~(uint32_t{1} << (p - 64))) | (static_cast<uint32_t>(bit) << (p - 64));
      }
    }
  }
};

// Field positions (11.9).
struct AluBits {
  uint32_t op, dst, src0, src1, imm;
};
constexpr AluBits kAluBits[2] = {{10, 15, 20, 25, 30}, {46, 51, 56, 61, 66}};
constexpr uint32_t kOutMethodBits[2] = {82, 89};
constexpr uint32_t kOutEmitBits[2] = {85, 92};

bool is_control(Op op) { return (op == Op::Loop) | (op == Op::Jal) | ((op >= Op::Blt) & (op <= Op::Beq)); }
bool is_branch(Op op) { return (op >= Op::Blt) & (op <= Op::Beq); }

int32_t sext16(uint32_t v) { return static_cast<int32_t>(static_cast<int16_t>(static_cast<uint16_t>(v))); }
int32_t sext13(uint32_t v) { return static_cast<int32_t>((v & 0x1fffu) ^ 0x1000u) - 0x1000; }

bool refs_operand(const NvTuringMmeInst& in, uint8_t code) {
  bool r = (in.pred_mode != NvTuringMmePred::UUUU) & (in.pred == code);
  for (const NvTuringMmeAlu& a : in.alu) r |= (a.src0 == code) | (a.src1 == code);
  const Src out_code = code == kMmeRegLoad0 ? Src::Load0 : Src::Load1;
  for (const NvTuringMmeOut& o : in.out) r |= (o.method == out_code) | (o.emit == out_code);
  return r;
}

// Letter `slot` (0 ALU0, 1 ALU1, 2 OUT0, 3 OUT1) of a predicate mode: 0 U, 1 T, 2 F.
uint8_t pred_letter(NvTuringMmePred mode, uint32_t slot) {
  static constexpr char kModes[16][5] = {"UUUU", "TTTT", "FFFF", "TTUU", "FFUU", "TFUU", "TUUU", "FUUU",
                                         "UUTT", "UUTF", "UUTU", "UUFT", "UUFF", "UUFU", "UUUT", "UUUF"};
  const char c = kModes[static_cast<uint8_t>(mode) & 15][slot & 3];
  return c == 'U' ? 0 : (c == 'T' ? 1 : 2);
}

bool branch_taken(Op op, uint32_t x, uint32_t y) {
  switch (op) {
    case Op::Blt: return static_cast<int32_t>(x) < static_cast<int32_t>(y);
    case Op::Bltu: return x < y;
    case Op::Ble: return static_cast<int32_t>(x) <= static_cast<int32_t>(y);
    case Op::Bleu: return x <= y;
    case Op::Beq: return x == y;
    default: return false;
  }
}

}  // namespace

void nv_turing_mme_encode(const NvTuringMmeInst& in, uint32_t words[kMmeWordsPerInst]) {
  Bits96 b;
  b.set(0, 1, in.end_next ? 1 : 0);
  b.set(1, 4, static_cast<uint32_t>(in.pred_mode));
  b.set(5, 5, in.pred);
  for (uint32_t i = 0; i < 2; ++i) {
    b.set(kAluBits[i].op, 5, static_cast<uint32_t>(in.alu[i].op));
    b.set(kAluBits[i].dst, 5, in.alu[i].dst);
    b.set(kAluBits[i].src0, 5, in.alu[i].src0);
    b.set(kAluBits[i].src1, 5, in.alu[i].src1);
    b.set(kAluBits[i].imm, 16, in.alu[i].imm);
    b.set(kOutMethodBits[i], 3, static_cast<uint32_t>(in.out[i].method));
    b.set(kOutEmitBits[i], 4, static_cast<uint32_t>(in.out[i].emit));
  }
  words[0] = b.hi;
  words[1] = static_cast<uint32_t>(b.lo >> 32);
  words[2] = static_cast<uint32_t>(b.lo);
}

NvTuringMmeInst nv_turing_mme_decode(const uint32_t words[kMmeWordsPerInst]) {
  Bits96 b;
  b.hi = words[0];
  b.lo = (uint64_t{words[1]} << 32) | words[2];
  NvTuringMmeInst in;
  in.end_next = b.get(0, 1) != 0;
  in.pred_mode = static_cast<NvTuringMmePred>(b.get(1, 4));
  in.pred = static_cast<uint8_t>(b.get(5, 5));
  for (uint32_t i = 0; i < 2; ++i) {
    in.alu[i].op = static_cast<Op>(b.get(kAluBits[i].op, 5));
    in.alu[i].dst = static_cast<uint8_t>(b.get(kAluBits[i].dst, 5));
    in.alu[i].src0 = static_cast<uint8_t>(b.get(kAluBits[i].src0, 5));
    in.alu[i].src1 = static_cast<uint8_t>(b.get(kAluBits[i].src1, 5));
    in.alu[i].imm = static_cast<uint16_t>(b.get(kAluBits[i].imm, 16));
    in.out[i].method = static_cast<Src>(b.get(kOutMethodBits[i], 3));
    in.out[i].emit = static_cast<Src>(b.get(kOutEmitBits[i], 4));
  }
  return in;
}

const char* nv_turing_mme_error_name(NvTuringMmeError error) {
  switch (error) {
    case NvTuringMmeError::None: return "none";
    case NvTuringMmeError::BadLength: return "program length";
    case NvTuringMmeError::BadRegister: return "bad register operand";
    case NvTuringMmeError::BadOutput: return "bad output source";
    case NvTuringMmeError::TwoStates: return "two STATE operations";
    case NvTuringMmeError::Load1WithoutLoad0: return "LOAD1 without LOAD0";
    case NvTuringMmeError::BadPairing: return "ADDC/SUBB pairing";
    case NvTuringMmeError::BadOperands: return "forbidden operands";
    case NvTuringMmeError::JalBit15: return "JAL immediate bit 15 clear";
    case NvTuringMmeError::TwoControlFlows: return "control flow in both ALUs";
    case NvTuringMmeError::BadTarget: return "target outside the program";
    case NvTuringMmeError::NeedParameters: return "parameter FIFO empty";
    case NvTuringMmeError::BadStateRead: return "STATE read refused";
    case NvTuringMmeError::BadDataRam: return "data RAM index";
    case NvTuringMmeError::UnknownExtended: return "unknown EXTENDED operation";
    case NvTuringMmeError::FifoNotReady: return "DMA FIFO data not ready";
    case NvTuringMmeError::EmitRefused: return "method refused";
    case NvTuringMmeError::LoopTooDeep: return "LOOP nesting too deep";
    case NvTuringMmeError::StepLimit: return "step limit";
  }
  return "unknown";
}

NvTuringMmeError nv_turing_mme_check(ArrayView<const uint32_t> program, uint32_t* index) {
  *index = 0;
  if (program.empty() || program.size() % kMmeWordsPerInst != 0) [[unlikely]] return NvTuringMmeError::BadLength;
  const uint64_t count = program.size() / kMmeWordsPerInst;
  for (uint64_t pc = 0; pc < count; ++pc) {
    *index = static_cast<uint32_t>(pc);
    const uint32_t words[3] = {program[pc * 3], program[pc * 3 + 1], program[pc * 3 + 2]};
    const NvTuringMmeInst in = nv_turing_mme_decode(words);
    if (in.pred > kMmeRegLoad1) [[unlikely]] return NvTuringMmeError::BadRegister;
    uint32_t states = 0, controls = 0;
    for (uint32_t i = 0; i < 2; ++i) {
      const NvTuringMmeAlu& a = in.alu[i];
      if ((a.src0 > kMmeRegLoad1) | (a.src1 > kMmeRegLoad1) | (a.dst > kMmeRegZero)) [[unlikely]] return NvTuringMmeError::BadRegister;
      states += a.op == Op::State;
      controls += is_control(a.op);
      if ((a.op == Op::Addc) | (a.op == Op::Subb)) {
        const Op want = a.op == Op::Addc ? Op::Add : Op::Sub;
        if ((i != 1) | (in.alu[0].op != want)) [[unlikely]] return NvTuringMmeError::BadPairing;
      }
      if (a.op == Op::Mulh && ((a.src0 != kMmeRegZero) | (a.src1 != kMmeRegZero))) [[unlikely]] return NvTuringMmeError::BadOperands;
      if (a.op == Op::Loop) {
        if ((a.dst != kMmeRegZero) | (a.src1 != kMmeRegZero)) [[unlikely]] return NvTuringMmeError::BadOperands;
        if (a.imm == 0 || pc + a.imm - 1 >= count) [[unlikely]] return NvTuringMmeError::BadTarget;
      }
      if (a.op == Op::Jal) {
        if ((a.dst != kMmeRegZero) | (a.src0 != kMmeRegZero) | (a.src1 != kMmeRegZero)) [[unlikely]] return NvTuringMmeError::BadOperands;
        if ((a.imm & 0x8000u) == 0) [[unlikely]] return NvTuringMmeError::JalBit15;
        if (pc + (a.imm & 0x7fffu) >= count) [[unlikely]] return NvTuringMmeError::BadTarget;
      }
      if (is_branch(a.op)) {
        if (a.dst != kMmeRegZero) [[unlikely]] return NvTuringMmeError::BadOperands;
        const int32_t offset = sext13(a.imm);
        const int64_t target = static_cast<int64_t>(pc) + offset;
        if (offset != -4096 && (target < 0 || target >= static_cast<int64_t>(count))) [[unlikely]] return NvTuringMmeError::BadTarget;
      }
    }
    if (states > 1) [[unlikely]] return NvTuringMmeError::TwoStates;
    if (controls > 1) [[unlikely]] return NvTuringMmeError::TwoControlFlows;
    for (const NvTuringMmeOut& o : in.out) {
      if ((o.method == Src::Reserved) | (o.emit == Src::Reserved) | (static_cast<uint8_t>(o.emit) > static_cast<uint8_t>(Src::Imm32)))
          [[unlikely]]
        return NvTuringMmeError::BadOutput;
    }
    if (refs_operand(in, kMmeRegLoad1) && !refs_operand(in, kMmeRegLoad0)) [[unlikely]] return NvTuringMmeError::Load1WithoutLoad0;
  }
  return NvTuringMmeError::None;
}

bool NvTuringMmeMachine::push_parameter(uint32_t value) {
  if (tail_ - head_ >= kFifoWords) [[unlikely]] return false;
  fifo_[tail_ % kFifoWords] = value;
  ++tail_;
  return true;
}

NvTuringMmeError NvTuringMmeMachine::run(ArrayView<const uint32_t> program, uint32_t start, INvTuringMmeHost& host, uint32_t max_steps) {
  if (program.empty() || program.size() % kMmeWordsPerInst != 0) [[unlikely]] return NvTuringMmeError::BadLength;
  const uint64_t count = program.size() / kMmeWordsPerInst;
  struct LoopFrame {
    uint64_t start, end;
    uint32_t remaining;
  };
  LoopFrame loops[kMmeLoopDepth] = {};
  uint32_t depth = 0;
  uint64_t pc = start;
  bool ending = false;
  steps_ = 0;
  method_ = 0;
  increment_ = 0;
  for (;;) {
    if (pc >= count) [[unlikely]] return NvTuringMmeError::BadTarget;
    if (steps_ >= max_steps) [[unlikely]] return NvTuringMmeError::StepLimit;
    ++steps_;
    const uint32_t words[3] = {program[pc * 3], program[pc * 3 + 1], program[pc * 3 + 2]};
    const NvTuringMmeInst in = nv_turing_mme_decode(words);

    // Parameters first.
    uint32_t load0 = 0, load1 = 0;
    if (refs_operand(in, kMmeRegLoad0)) {
      if (head_ == tail_) [[unlikely]] return NvTuringMmeError::NeedParameters;
      load0 = fifo_[head_ % kFifoWords];
      ++head_;
      if (refs_operand(in, kMmeRegLoad1)) {
        if (head_ == tail_) [[unlikely]] return NvTuringMmeError::NeedParameters;
        load1 = fifo_[head_ % kFifoWords];
        ++head_;
      }
    }
    auto operand = [&](uint8_t code, uint32_t self) -> uint32_t {
      if (code < kMmeGeneralRegisters) return regs_[code];
      switch (code) {
        case kMmeRegImm: return static_cast<uint32_t>(sext16(in.alu[self].imm));
        case kMmeRegImmPair: return static_cast<uint32_t>(sext16(in.alu[self ^ 1].imm));
        case kMmeRegImm32: return (uint32_t{in.alu[0].imm} << 16) | in.alu[1].imm;
        case kMmeRegLoad0: return load0;
        case kMmeRegLoad1: return load1;
        default: return 0;
      }
    };
    const uint32_t pred_value = operand(in.pred, 0);
    auto enabled = [&](uint32_t slot) {
      const uint8_t letter = pred_letter(in.pred_mode, slot);
      return letter == 0 || (letter == 1) == (pred_value != 0);
    };

    // ALU0, then ALU1 (11.9 "Execution"): ALU1 reads what ALU0 wrote.
    uint32_t result[2] = {0, 0};
    bool jumped = false, end_now = false;
    uint64_t next = pc + 1;
    for (uint32_t i = 0; i < 2; ++i) {
      if (!enabled(i)) continue;
      const NvTuringMmeAlu& a = in.alu[i];
      const uint32_t xv = operand(a.src0, i), yv = operand(a.src1, i);
      uint32_t r = 0;
      bool write = true;
      switch (a.op) {
        case Op::Add: {
          const uint64_t sum = uint64_t{xv} + yv;
          r = static_cast<uint32_t>(sum);
          carry_ = (sum >> 32) != 0;
          break;
        }
        case Op::Addc: {
          const uint64_t sum = uint64_t{xv} + yv + (carry_ ? 1 : 0);
          r = static_cast<uint32_t>(sum);
          carry_ = (sum >> 32) != 0;
          break;
        }
        case Op::Sub:
          r = xv - yv;
          carry_ = xv < yv;
          break;
        case Op::Subb: {
          const uint64_t sub = uint64_t{yv} + (carry_ ? 1 : 0);
          r = static_cast<uint32_t>(uint64_t{xv} - sub);
          carry_ = uint64_t{xv} < sub;
          break;
        }
        case Op::Mul: {
          const int64_t p = int64_t{static_cast<int32_t>(xv)} * int64_t{static_cast<int32_t>(yv)};
          r = static_cast<uint32_t>(static_cast<uint64_t>(p));
          mul_high_ = static_cast<uint32_t>(static_cast<uint64_t>(p) >> 32);
          break;
        }
        case Op::Mulh: r = mul_high_; break;
        case Op::Mulu: {
          const uint64_t p = uint64_t{xv} * yv;
          r = static_cast<uint32_t>(p);
          mul_high_ = static_cast<uint32_t>(p >> 32);
          break;
        }
        case Op::Extended:
          if ((xv != 0x1000) | (yv != 1)) [[unlikely]] return NvTuringMmeError::UnknownExtended;
          if (!host.fifo_ready()) [[unlikely]] return NvTuringMmeError::FifoNotReady;
          break;
        case Op::Clz: r = xv == 0 ? 32 : static_cast<uint32_t>(__builtin_clz(xv)); break;
        case Op::Sll: r = xv << (yv & 31); break;
        case Op::Srl: r = xv >> (yv & 31); break;
        case Op::Sra: r = static_cast<uint32_t>(static_cast<int32_t>(xv) >> (yv & 31)); break;
        case Op::And: r = xv & yv; break;
        case Op::Nand: r = ~(xv & yv); break;
        case Op::Or: r = xv | yv; break;
        case Op::Xor: r = xv ^ yv; break;
        case Op::Merge: {
          const uint32_t dst_bit = (a.imm >> 10) & 0x3f, width = (a.imm >> 5) & 0x1f, src_bit = a.imm & 0x1f;
          const uint32_t field_mask = width >= 32 ? ~0u : ((1u << width) - 1);
          const uint32_t field = (yv >> src_bit) & field_mask;
          if (dst_bit >= 32) {
            r = xv;
          } else {
            const uint32_t mask = field_mask << dst_bit;
            r = (xv & ~mask) | ((field << dst_bit) & mask);
          }
          break;
        }
        case Op::Slt: r = static_cast<int32_t>(xv) < static_cast<int32_t>(yv) ? ~0u : 0; break;
        case Op::Sltu: r = xv < yv ? ~0u : 0; break;
        case Op::Sle: r = static_cast<int32_t>(xv) <= static_cast<int32_t>(yv) ? ~0u : 0; break;
        case Op::Sleu: r = xv <= yv ? ~0u : 0; break;
        case Op::Seq: r = xv == yv ? ~0u : 0; break;
        case Op::State:
          if (!host.read_state((xv + yv) * 4u, &r)) [[unlikely]] return NvTuringMmeError::BadStateRead;
          break;
        case Op::Loop: {
          write = false;
          if (a.imm >= 2) {
            if (depth >= kMmeLoopDepth) [[unlikely]] return NvTuringMmeError::LoopTooDeep;
            loops[depth++] = LoopFrame{pc + 1, pc + a.imm - 1, xv > 1 ? xv : 1};
          }
          break;
        }
        case Op::Jal:
          write = false;
          next = pc + (a.imm & 0x7fffu);
          jumped = true;
          break;
        case Op::Blt:
        case Op::Bltu:
        case Op::Ble:
        case Op::Bleu:
        case Op::Beq:
          write = false;
          if (branch_taken(a.op, xv, yv) == (((a.imm >> 15) & 1u) != 0)) {
            const int32_t offset = sext13(a.imm);
            if (offset == -4096) {
              end_now = true;
            } else {
              next = static_cast<uint64_t>(static_cast<int64_t>(pc) + offset);
              jumped = true;
            }
          }
          break;
        case Op::Dread:
        case Op::Dwrite: {
          const uint32_t idx = blackwell_ ? xv + static_cast<uint32_t>(sext16(a.imm)) : xv;
          if (idx >= kMmeDataRamWords) [[unlikely]] return NvTuringMmeError::BadDataRam;
          if (a.op == Op::Dread) {
            r = data_[idx];
          } else {
            data_[idx] = yv;
            write = false;
          }
          break;
        }
      }
      result[i] = r;
      if (write && a.dst < kMmeGeneralRegisters) regs_[a.dst] = r;
    }

    // Outputs: method, then emit; OUT0 before OUT1.
    auto out_value = [&](Src s) -> uint32_t {
      switch (s) {
        case Src::Alu0: return enabled(0) ? result[0] : 0;
        case Src::Alu1: return enabled(1) ? result[1] : 0;
        case Src::Load0: return load0;
        case Src::Load1: return load1;
        case Src::Imm0: return in.alu[0].imm;
        case Src::Imm1: return in.alu[1].imm;
        case Src::ImmHigh0: return uint32_t{in.alu[0].imm} >> 12;
        case Src::ImmHigh1: return uint32_t{in.alu[1].imm} >> 12;
        case Src::Imm32: return (uint32_t{in.alu[0].imm} << 16) | in.alu[1].imm;
        default: return 0;
      }
    };
    for (uint32_t j = 0; j < 2; ++j) {
      if (!enabled(2 + j)) continue;
      if (in.out[j].method != Src::None) {
        const uint32_t v = out_value(in.out[j].method);
        method_ = v & 0xfffu;
        increment_ = (v >> 12) & 0xfu;
      }
      if (in.out[j].emit != Src::None) {
        if (!host.emit((method_ & 0xfffu) << 2, out_value(in.out[j].emit))) [[unlikely]] return NvTuringMmeError::EmitRefused;
        method_ += increment_;
      }
    }

    if (end_now || ending) return NvTuringMmeError::None;
    if (in.end_next) ending = true;
    if (jumped) {
      // Leave the loops whose body does not contain the target.
      while (depth > 0 && (next < loops[depth - 1].start || next > loops[depth - 1].end)) --depth;
    } else {
      while (depth > 0 && pc == loops[depth - 1].end) {
        if (loops[depth - 1].remaining > 1) {
          --loops[depth - 1].remaining;
          next = loops[depth - 1].start;
          break;
        }
        --depth;
      }
    }
    pc = next;
  }
}

}  // namespace hardware::nv_turing

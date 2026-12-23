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

// The Turing macro engine (MME64, docs/Hardware/Nvidia/TuringAndLater.md 11.9), used unchanged from Turing to Blackwell except that
// Blackwell's DREAD/DWRITE add the immediate to the address: the 96-bit instruction encoding (three 32-bit words, high word first), a
// checker for the encoding rules of 11.9 and 16, and an interpreter that runs a macro against a host (the class's shadow state, the
// method sink and the DMA FIFO), used to validate the driver's macros on the host and by the device model.
//
// Decisions where 11.9 is silent (listed in the status file): ALU0 executes completely before ALU1 (the "in that order" of 11.9), so
// ALU1 reads a register ALU0 just wrote; an ALU whose predicate letter is false produces 0 for an output slot that names it; output immediates are the
// 16-bit field zero-extended; LOOP bodies may nest up to kMmeLoopDepth; branches and JAL have no delay slot; a control-flow operation
// may sit in either ALU but not in both; the set operations (SLT ... SEQ) produce all ones for true, as 11.9 states for SLT.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::nv_turing {

// ALU operation codes (11.9).
enum class NvTuringMmeOp : uint8_t {
  Add = 0, Addc, Sub, Subb, Mul, Mulh, Mulu, Extended, Clz, Sll, Srl, Sra, And, Nand, Or, Xor,
  Merge, Slt, Sltu, Sle, Sleu, Seq, State, Loop, Jal, Blt, Bltu, Ble, Bleu, Beq, Dread, Dwrite,
};

// Register operand codes.
inline constexpr uint8_t kMmeRegZero = 24, kMmeRegImm = 25, kMmeRegImmPair = 26, kMmeRegImm32 = 27, kMmeRegLoad0 = 28, kMmeRegLoad1 = 29;
inline constexpr uint8_t kMmeGeneralRegisters = 24;

// Output sources (method field 3 bits, emit field 4 bits).
enum class NvTuringMmeOutSource : uint8_t { None = 0, Alu0, Alu1, Load0, Load1, Imm0, Imm1, Reserved, ImmHigh0, ImmHigh1, Imm32 };

// Predicate modes: letter i controls ALU0, ALU1, OUT0, OUT1 (U always, T if PRED != 0, F if PRED == 0).
enum class NvTuringMmePred : uint8_t { UUUU = 0, TTTT, FFFF, TTUU, FFUU, TFUU, TUUU, FUUU, UUTT, UUTF, UUTU, UUFT, UUFF, UUFU, UUUT, UUUF };

struct NvTuringMmeAlu {
  NvTuringMmeOp op = NvTuringMmeOp::Add;
  uint8_t dst = kMmeRegZero, src0 = kMmeRegZero, src1 = kMmeRegZero;
  uint16_t imm = 0;
};
struct NvTuringMmeOut {
  NvTuringMmeOutSource method = NvTuringMmeOutSource::None;
  NvTuringMmeOutSource emit = NvTuringMmeOutSource::None;
};
struct NvTuringMmeInst {
  bool end_next = false;
  NvTuringMmePred pred_mode = NvTuringMmePred::UUUU;
  uint8_t pred = kMmeRegZero;
  NvTuringMmeAlu alu[2];
  NvTuringMmeOut out[2];
};

inline constexpr uint32_t kMmeWordsPerInst = 3;
inline constexpr uint32_t kMmeDataRamWords = 0xc00;
inline constexpr uint32_t kMmeLoopDepth = 4;

// words[0] holds bits 95:64, words[1] bits 63:32, words[2] bits 31:0 (the stored order). Fields wider than their slot are cut.
void nv_turing_mme_encode(const NvTuringMmeInst& inst, uint32_t words[kMmeWordsPerInst]);
[[nodiscard]] NvTuringMmeInst nv_turing_mme_decode(const uint32_t words[kMmeWordsPerInst]);

enum class NvTuringMmeError : uint8_t {
  None,
  BadLength,          // the program is not a whole number of instructions, or empty
  BadRegister,        // operand codes 30 and 31, or a destination that is not R0..R23 or ZERO
  BadOutput,          // a reserved or undefined output source (7, 11..15; IMM32 as a method source)
  TwoStates,          // two STATE operations in one instruction
  Load1WithoutLoad0,
  BadPairing,         // ADDC / SUBB not in ALU1 after ADD / SUB in ALU0
  BadOperands,        // MULH, LOOP, JAL or a branch with operands the encoding forbids
  JalBit15,           // JAL with immediate bit 15 clear
  TwoControlFlows,    // control flow in both ALUs
  BadTarget,          // a jump, branch or loop body outside the program
  // Run-time errors of the interpreter:
  NeedParameters,     // the macro wants a parameter the method stream has not delivered
  BadStateRead,       // the host refused a STATE read
  BadDataRam,         // DREAD / DWRITE outside the 0xc00 words
  UnknownExtended,    // an EXTENDED operation other than the DMA FIFO barrier
  FifoNotReady,       // the host says the DMA FIFO data has not arrived
  EmitRefused,        // the host refused a method
  LoopTooDeep,
  StepLimit,          // the macro ran more instructions than allowed
};
[[nodiscard]] const char* nv_turing_mme_error_name(NvTuringMmeError error);

// Checks the encoding rules of every instruction of a program (11.9, 16), stopping at the first error; *index names the instruction.
[[nodiscard]] NvTuringMmeError nv_turing_mme_check(ArrayView<const uint32_t> program, uint32_t* index);

// What the interpreter needs from the class around it.
class INvTuringMmeHost {
 public:
  // STATE: the shadow value of the class method at byte offset `method`.
  [[nodiscard]] virtual bool read_state(uint32_t method, uint32_t* value) = 0;
  // An emitted method (byte offset, data). The host applies it to its class (and may queue DMA FIFO parameters through the machine).
  [[nodiscard]] virtual bool emit(uint32_t method, uint32_t value) = 0;
  // EXTENDED 0x1000, 1: whether the data of earlier MME_DMA_READ_FIFOED requests has arrived as parameters.
  [[nodiscard]] virtual bool fifo_ready() = 0;

 protected:
  ~INvTuringMmeHost() = default;
};

// One macro engine: registers, carry, data RAM and the parameter FIFO.
class NvTuringMmeMachine {
 public:
  explicit NvTuringMmeMachine(bool blackwell) : blackwell_(blackwell) {}

  // Parameters of the call: the CALL_MME_MACRO word, then the CALL_MME_DATA words (and DMA FIFO data). False when the FIFO is full.
  [[nodiscard]] bool push_parameter(uint32_t value);
  void clear_parameters() { head_ = tail_ = 0; }
  uint32_t pending_parameters() const { return tail_ - head_; }

  // Runs the macro that starts at instruction `start` of `program` until it ends or fails. The program must have passed
  // nv_turing_mme_check. `max_steps` bounds the instructions executed.
  [[nodiscard]] NvTuringMmeError run(ArrayView<const uint32_t> program, uint32_t start, INvTuringMmeHost& host, uint32_t max_steps = 1u << 20);

  uint32_t reg(uint32_t index) const { return index < kMmeGeneralRegisters ? regs_[index] : 0; }
  void set_reg(uint32_t index, uint32_t value) {
    if (index < kMmeGeneralRegisters) regs_[index] = value;
  }
  uint32_t data_ram(uint32_t index) const { return index < kMmeDataRamWords ? data_[index] : 0; }
  void set_data_ram(uint32_t index, uint32_t value) {
    if (index < kMmeDataRamWords) data_[index] = value;
  }
  uint32_t steps() const { return steps_; }

 private:
  static constexpr uint32_t kFifoWords = 1024;
  bool blackwell_;
  uint32_t regs_[kMmeGeneralRegisters] = {};
  bool carry_ = false;
  uint32_t mul_high_ = 0;
  uint32_t data_[kMmeDataRamWords] = {};
  uint32_t fifo_[kFifoWords] = {};
  uint32_t head_ = 0, tail_ = 0;
  uint32_t steps_ = 0;
  uint32_t method_ = 0, increment_ = 0;
};

}  // namespace hardware::nv_turing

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

// The Fermi macro engine (MME) of FERMI_A/B/C (docs/Hardware/Nvidia/NVC0Fermi.md section 11.7, trap bits of 14.4): the instruction
// encoder and decoder, the method stream that uploads a macro and calls it, and a simulator that runs a macro on a parameter list and
// records what it emits, for the driver's own macros and the host tests.
//
// Where envytools and Mesa's simulator disagree (assignment 5 and the width of the method increment, section 19) the simulator takes the
// variant as an argument; the driver's macros avoid both constructs, so they behave the same under either.
//
// Pure functions over caller-owned views; safe from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

inline constexpr uint32_t kNvfMmeCodeWords = 0x800;   // instruction RAM
// CALL_MME_MACRO(j) at 0x3800 + j * 8. The document gives no range for j; 128 entries (0x3800-0x3bff) is the decision recorded in the
// status file (the method space would allow 256).
inline constexpr uint32_t kNvfMmeMacros = 128;
inline constexpr uint32_t kNvfMmeShadowWords = 0x4000;

// Class methods of the macro interface (11.7).
inline constexpr uint32_t kNvfMthdMmeCodePointer = 0x0114;
inline constexpr uint32_t kNvfMthdMmeCode = 0x0118;
inline constexpr uint32_t kNvfMthdMmeStartPointer = 0x011c;
inline constexpr uint32_t kNvfMthdMmeStart = 0x0120;
constexpr uint32_t nvf_mthd_mme_call(uint32_t macro) { return 0x3800u + macro * 8u; }
constexpr uint32_t nvf_mthd_mme_data(uint32_t macro) { return 0x3804u + macro * 8u; }

enum class NvFermiMmeOp : uint8_t { AluReg = 0, AddImm = 1, Merge = 2, BfeLslImm = 3, BfeLslReg = 4, State = 5, Branch = 7 };
enum class NvFermiMmeAssign : uint8_t {
  Load = 0,
  Move = 1,
  MoveSetMaddr = 2,
  LoadEmit = 3,
  MoveEmit = 4,
  LoadSetMaddr = 5,
  MoveSetMaddrLoadEmit = 6,
  MoveSetMaddrLoadEmitHigh = 7,
};
enum class NvFermiMmeAlu : uint8_t { Add = 0, Addc = 1, Sub = 2, Subb = 3, Xor = 8, Or = 9, And = 10, AndNot = 11, Nand = 12 };

struct NvFermiMmeInst {
  NvFermiMmeOp op = NvFermiMmeOp::AluReg;
  NvFermiMmeAssign assign = NvFermiMmeAssign::Move;   // not for Branch
  bool end = false;
  bool branch_not_zero = false;   // Branch: taken if A != 0 (else if A == 0)
  bool branch_no_delay = false;   // Branch: the delay slot is skipped when taken
  uint8_t dst = 0;                // R0-R7
  uint8_t src_a = 0;
  uint8_t src_b = 0;              // AluReg, Merge, Bfe*
  NvFermiMmeAlu alu = NvFermiMmeAlu::Add;
  uint8_t src_bit = 0;            // Merge, Bfe*: bits 21:17
  uint8_t size = 0;               // Merge, Bfe*: bits 26:22
  uint8_t dst_bit = 0;            // Merge, Bfe*: bits 31:27
  int32_t imm = 0;                // AddImm, State, Branch: 18-bit signed
};

// Encodes an instruction. BadArgument for a register above 7, a bit field above 31, an immediate outside -0x20000..0x1ffff, or a
// reserved ALU operation.
[[nodiscard]] NvFermiStatus nvf_mme_encode(const NvFermiMmeInst& inst, uint32_t* word);
// Decodes a word. False for operation 6 (unknown) and opcodes 8-15, or a reserved ALU operation in an ALU_REG.
[[nodiscard]] bool nvf_mme_decode(uint32_t word, NvFermiMmeInst* out);

// One method of a stream: a class method byte address and its data.
struct NvFermiMethodWrite {
  uint32_t method = 0;
  uint32_t value = 0;
};

// The methods that upload `code` at `start_word` and point macro `macro` at it (11.7). BadArgument for code that does not fit the
// instruction RAM there, an empty program or a macro index of 128 or more; NoSpace when `out` cannot take code.size() + 3 methods.
[[nodiscard]] NvFermiStatus nvf_mme_upload_methods(uint32_t start_word, uint32_t macro, ArrayView<const uint32_t> code,
                                                   ArrayView<NvFermiMethodWrite> out, uint32_t* count);
// The methods that call macro `macro` with `params` (at least one). BadArgument / NoSpace as above.
[[nodiscard]] NvFermiStatus nvf_mme_call_methods(uint32_t macro, ArrayView<const uint32_t> params, ArrayView<NvFermiMethodWrite> out,
                                                 uint32_t* count);

// The MACRO trap bits of 14.4, and two the simulator adds (a program that runs off the instruction RAM, and an output buffer that is
// full: neither is a hardware trap).
enum class NvFermiMmeTrap : uint8_t {
  None = 0,
  TooFewParams = 1,      // bit 0
  TooManyParams = 2,     // bit 1
  IllegalOpcode = 3,     // bit 2
  DoubleBranch = 4,      // bit 3
  Watchdog = 5,          // bit 4
  PcOutOfRange = 6,
  OutputFull = 7,
};
// The 0x404490 bit of a hardware trap (0 for None and the simulator's own).
constexpr uint32_t nvf_mme_trap_bit(NvFermiMmeTrap trap) {
  return trap >= NvFermiMmeTrap::TooFewParams && trap <= NvFermiMmeTrap::Watchdog ? 1u << (static_cast<uint32_t>(trap) - 1u) : 0u;
}

enum class NvFermiMmeVariant : uint8_t {
  Envytools,   // assignment 5 fetches a parameter into dst; 6-bit increment
  Mesa,        // assignment 5 keeps the result in dst and fetches nothing; 4-bit increment
};

struct NvFermiMmeResult {
  NvFermiMmeTrap trap = NvFermiMmeTrap::None;
  uint32_t emitted = 0;          // methods written to the output
  uint32_t pc = 0;               // the instruction that ended the run or trapped
  uint32_t instructions = 0;     // instructions executed
  uint32_t params_used = 0;
  uint32_t regs[8] = {};
  bool carry = false;
};

// Runs the macro at `start` (a word index into `code`) with `params` (the first goes to R1). `shadow` is the method shadow the STATE
// operation reads, indexed by method >> 2 (a word past its end reads 0). Emitted methods go to `out`. The run stops at the end bit's delay
// slot, at a trap, or after `max_instructions` (Watchdog).
NvFermiMmeResult nvf_mme_run(ArrayView<const uint32_t> code, uint32_t start, ArrayView<const uint32_t> params,
                             ArrayView<const uint32_t> shadow, ArrayView<NvFermiMethodWrite> out, NvFermiMmeVariant variant,
                             uint32_t max_instructions);

}  // namespace hardware::nv_fermi

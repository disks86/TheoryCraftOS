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

// The VideoCore IV QPU instruction word (docs/Hardware/Broadcom/VideoCoreIV.md section 11.8, VideoCoreIV.Qpu.md): the three forms an instruction
// takes - ALU (with an optional small immediate), load immediate and branch - as plain structures, an encoder that checks every field against its
// width and the values the tables define, and a decoder that splits any 64-bit word back into the same structure. The encoder is what the unit's
// built-in shaders are written with; the decoder is what the shader validator (Vc4V3dShaderValidator) and the register-access checker read with.
//
// Pure functions on values; every field comes from the generated tables (Vc4V3dQpuDefs.hpp).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dQpuDefs.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_v3d::qpu {

enum class Form : uint8_t { Alu, SmallImmediate, LoadImmediate, Branch };

struct AluOp {
  uint32_t op = 0;               // ADD: op_add values, MUL: op_mul values; 0 is NOP on both
  uint32_t waddr = waddr::kNop;
  uint32_t cond = cond::kNever;  // the write's condition (NEVER: no write)
  uint32_t a = mux::kR0, b = mux::kR0;
};

// An ALU instruction. With sig == kSmallImm, raddr_b holds the small-immediate encoding (0..63) and mux B selects it.
struct Alu {
  uint32_t sig = sig::kNone;
  AluOp add, mul;
  uint32_t raddr_a = raddr::kNop, raddr_b = raddr::kNop;
  bool sf = false, ws = false, pm = false;
  uint32_t pack = 0, unpack = 0;
};

struct LoadImmediate {
  uint32_t value = 0;
  uint32_t mode = 0;   // 0 U32, 1 I2, 3 U2
  uint32_t waddr_add = waddr::kNop, waddr_mul = waddr::kNop;
  uint32_t cond_add = cond::kAlways, cond_mul = cond::kNever;
  bool ws = false, pm = false;
  uint32_t pack = 0;
};

struct Branch {
  uint32_t cond = branch_cond::kAlways;
  bool relative = true;
  bool reg = false;          // add the value of regfile A register raddr_a
  uint32_t raddr_a = 0;      // 5 bits
  uint32_t waddr_add = waddr::kNop, waddr_mul = waddr::kNop;   // the link
  uint32_t target = 0;       // bytes; relative: from PC + 4 instructions
};

struct Instruction {
  Form form = Form::Alu;
  Alu alu;              // Form::Alu and Form::SmallImmediate
  LoadImmediate load;   // Form::LoadImmediate
  Branch branch;        // Form::Branch
};

// The NOP of section 11.8 is qpu::kNop (generated): sig 1, both write addresses 39, both read addresses 39, every op and mux 0.

// Encoders. Empty when a field does not fit its width or names a value the tables do not define (an unknown ADD op, branch condition 12..14, a
// MUL pack with PM = 1 that is not one of the six MUL packs, a load-immediate mode other than 0, 1, 3, a small-immediate encoding with the wrong
// signal).
[[nodiscard]] Optional<uint64_t> encode(const Alu& alu);
[[nodiscard]] Optional<uint64_t> encode(const LoadImmediate& load);
[[nodiscard]] Optional<uint64_t> encode(const Branch& branch);
[[nodiscard]] Optional<uint64_t> encode(const Instruction& instruction);

// Splits any word (every bit pattern decodes; nothing is checked: use the validator for that).
Instruction decode(uint64_t word);

// The immediate of a relative branch at instruction index `ip` that reaches index `dest`: (dest - (ip + 4)) * 8 (as the 32-bit field).
constexpr uint32_t relative_branch_target(int64_t ip, int64_t dest) { return static_cast<uint32_t>(static_cast<int64_t>((dest - (ip + 4)) * 8)); }
// The instruction index a relative branch at `ip` reaches: ip + 4 + imm / 8 (imm read as signed).
constexpr int64_t relative_branch_destination(int64_t ip, uint32_t target) { return ip + 4 + static_cast<int32_t>(target) / 8; }

// The value a small-immediate encoding gives (0..47), or empty for the rotate encodings 48..63 and above.
[[nodiscard]] Optional<uint32_t> small_immediate_value(uint32_t encoding);
// The encoding of an integer -16..15 or of one of the powers-of-two floats of the table (by bit pattern); empty if none.
[[nodiscard]] Optional<uint32_t> small_immediate_encoding(uint32_t value);

// Convenience for writing programs: an ALU instruction with only the ADD (or only the MUL) half doing something.
Alu add_only(uint32_t op, uint32_t waddr, uint32_t a, uint32_t b, uint32_t raddr_a = raddr::kNop, uint32_t raddr_b = raddr::kNop);
Alu mul_only(uint32_t op, uint32_t waddr, uint32_t a, uint32_t b, uint32_t raddr_a = raddr::kNop, uint32_t raddr_b = raddr::kNop);
// A NOP carrying a signal.
Alu signal_nop(uint32_t sig);

}  // namespace hardware::vc4_v3d::qpu

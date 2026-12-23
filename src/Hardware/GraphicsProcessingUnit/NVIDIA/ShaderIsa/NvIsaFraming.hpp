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

// How scheduling information and branch targets are laid into NVIDIA shader code (docs/Hardware/Nvidia/ShaderIsa.md 6.1-6.5, 16):
//
//   Kepler (SM 3.x)        a 64-bit scheduling word before every 7 instructions (64-byte groups), one byte per instruction
//   Maxwell, Pascal        a 64-bit control word before every 3 instructions (32-byte bundles), one 21-bit field per instruction
//   Volta and later        the same control fields inside every 128-bit instruction, bits 125:105
//
// and the branch-offset fields of each generation. What the values should be (stalls, scoreboards) is the scheduler's business; this file
// only encodes them and rejects what the hardware cannot express.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_isa {

// --- 6.3 Kepler scheduling words ------------------------------------------------------------------------------------------------------------

inline constexpr uint64_t kKeplerSm30SchedBase = 0x2000000000000007ull;   // bits 3:0 = 0b0111, bits 63:60 = 0b0010
inline constexpr uint64_t kKeplerSm32SchedBase = 0x0800000000000000ull;   // bits 1:0 = 0, bits 63:58 = 0b000010
inline constexpr uint32_t kKeplerGroupInstructions = 7;

inline constexpr uint8_t kKeplerLongWait = 0x00;    // SYNC and codegen's join points (16 or 32 cycles, document 6.3)
inline constexpr uint8_t kKeplerDualIssue = 0x04;   // issue together with the next instruction
inline constexpr uint8_t kKeplerTexBar = 0xc2;      // the byte of a TEXBAR / TEXDEPBAR instruction
inline constexpr uint8_t kKeplerMaxStall = 32;

// The byte "stall `cycles` (1-32) before the next instruction": 0x20 | (cycles - 1), or 0x40 | (cycles - 1) after an attribute store (AST).
[[nodiscard]] bool kepler_stall_byte(uint32_t cycles, bool after_attribute_store, uint8_t* out);
// The cost codegen reads back from a byte: (s & 0x0f) * 2 + 1 if bit 7 is set, (s & 0x1f) + 1 if bit 6 or 5 is, 0 for dual issue, 32 otherwise.
uint32_t kepler_byte_cost(uint8_t byte);
// The scheduling word of one group of up to 7 bytes (missing bytes: stall 1, which is what padding NOPs carry). False for a framing other
// than Kepler or more than 7 bytes.
[[nodiscard]] bool kepler_sched_word(Framing framing, ArrayView<const uint8_t> bytes, uint64_t* out);
// Byte offset of instruction n (counting only real instructions) from the start of the code: (n + n / 7 + 1) * 8.
inline constexpr uint64_t kepler_instruction_offset(uint64_t n) { return (n + n / 7 + 1) * 8; }
// The number of 64-bit words `instructions` instructions take with their scheduling words (whole groups, padded).
inline constexpr uint64_t kepler_framed_words(uint64_t instructions) { return (instructions + 6) / 7 * 8; }
// Lays `instructions` with their scheduling `bytes` (one per instruction) into `out` as groups: word, 7 instructions; the last group is
// padded with `nop` at stall 1. False when the sizes do not match, `out` is too small, or the framing is not Kepler; `*written` words.
[[nodiscard]] bool kepler_frame(Framing framing, ArrayView<const uint64_t> instructions, ArrayView<const uint8_t> bytes, uint64_t nop,
                                ArrayView<uint64_t> out, uint64_t* written);

// --- 6.4, 6.5 control fields (Maxwell and later) ----------------------------------------------------------------------------------------------

inline constexpr uint8_t kNoBarrier = 7;
inline constexpr uint32_t kScoreboards = 6;
inline constexpr uint32_t kMaxwellBundleInstructions = 3;

struct ControlFields {
  uint8_t stall = 0;                  // 0-15 cycles before the next instruction
  bool yield = false;                 // the raw bit (document 6.4 on its sense); absent on SM 12.x
  uint8_t write_barrier = kNoBarrier;   // scoreboard 0-5 released when the results are written; 7 none
  uint8_t read_barrier = kNoBarrier;    // scoreboard 0-5 released when the sources have been read; 7 none
  uint8_t wait_mask = 0;              // bit n: wait for scoreboard n before issuing
  uint8_t reuse = 0;                  // bit n: keep source operand slot n in the reuse cache; absent on SM 12.x
};

// The 21-bit field: stall 3:0, yield 4, write barrier 7:5, read barrier 10:8, wait mask 16:11, reuse 20:17. False for a value out of range
// (stall > 15, a barrier 6, a wait mask or reuse wider than its field).
[[nodiscard]] bool encode_control(const ControlFields& fields, uint32_t* out);
ControlFields decode_control(uint32_t field);
// One Maxwell/Pascal control word from up to three fields (missing ones: all defaults, the padding NOPs'); bit 63 is zero.
[[nodiscard]] bool maxwell_control_word(ArrayView<const ControlFields> fields, uint64_t* out);
inline constexpr uint64_t maxwell_framed_words(uint64_t instructions) { return (instructions + 2) / 3 * 4; }
// Byte offset of instruction n in densely packed bundles: (n / 3) * 32 + 8 + (n % 3) * 8.
inline constexpr uint64_t maxwell_instruction_offset(uint64_t n) { return (n / 3) * 32 + 8 + (n % 3) * 8; }
// Lays instructions into bundles: control word, three instructions; the last bundle padded with `nop` (default fields).
[[nodiscard]] bool maxwell_frame(ArrayView<const uint64_t> instructions, ArrayView<const ControlFields> fields, uint64_t nop, ArrayView<uint64_t> out,
                                 uint64_t* written);
// Codegen's rule for densely packed code (16): a branch whose target falls on a control word (a multiple of 0x20) points 8 bytes further, at
// the first instruction of that bundle.
inline constexpr uint64_t maxwell_branch_target(uint64_t target) { return (target & 0x1f) == 0 ? target + 8 : target; }

// Writes the control fields into a 128-bit Volta-or-later instruction: stall 108:105, yield 109, write barrier 112:110, read barrier
// 115:113, wait mask 121:116, reuse 125:122. On SM 12.x the yield and reuse bits do not exist and stay zero (both are hints: dropping them
// is correct). False for a 64-bit instruction, a generation before Volta, or a field out of range.
[[nodiscard]] bool volta_set_control(InstructionBits& instruction, const Generation& generation, const ControlFields& fields);
ControlFields volta_control(const InstructionBits& instruction);

// --- branch offsets (6.1-6.5) ----------------------------------------------------------------------------------------------------------------

// NV50 flow control: absolute target in 4-byte units from the start of the code segment, low 16 bits at 26:11 and high 6 bits at 51:46.
// The driver relocates it when the program is placed (7). False for a target not a multiple of 4 or beyond 22 bits of units.
[[nodiscard]] bool nv50_set_branch_target(InstructionBits& instruction, uint64_t target);
// Relative branches: the offset is target - (branch + 8) for Fermi (24 bits at 49:26), SM 3.2 (46:23, a multiple of 8; addresses include
// the scheduling words) and SM 5.x (43:20); on Volta and later (target - (branch + 16)) / 4 for BRA (81:34, 48 bits; SM 10.0 and later 56
// bits, bits 7:0 at 23:16 and 55:8 at 81:34) and for BSSY (63:34, 30 bits).
enum class BranchKind : uint8_t { Bra, Bssy };
[[nodiscard]] bool set_branch_offset(InstructionBits& instruction, const Generation& generation, BranchKind kind, uint64_t branch_address,
                                     uint64_t target);

}  // namespace hardware::nv_isa

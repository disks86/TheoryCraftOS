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

// Instruction length and format/opcode identification for every AMD shader encoding, GFX6 to GFX13 and CDNA (GcnShaderIsa.md 5.2, 5.8,
// 5.9). The decoder reads the format from the encoding prefix of the level, the opcode from that format's field, finds the instruction
// in the generated tables, and works out the instruction's length: literals (32-bit, and the 64-bit ones of GFX12.5/13), the DPP16,
// DPP8 and SDWA dwords, the GFX7 SMRD literal offset, the K constants of madmk/fmaak and VOPD, NSA address dwords, the three-dword
// GFX12 memory formats and the two-instruction scaled matrix forms. It checks the source operand numbers of the scalar and vector ALU
// formats against the level's operand space.
//
// `validate_code` walks a whole program with it: the check in front of code upload, so that a corrupt or mis-targeted program is
// refused before the GPU runs it. Every read is bounds-checked; truncated or corrupt input is reported, never read past.
#pragma once

#include <stdint.h>

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaAssembler.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_isa {

enum class DecodeStatus : uint8_t {
  Ok,
  Empty,             // no words at all
  Truncated,         // the instruction is longer than the words that are left
  UnknownEncoding,   // no format of the level has this prefix
  UnknownOpcode,     // the format is known but the level has no instruction with this opcode
  BadOperand,        // an operand number that does not exist on the level, a literal where none may be, or two different literals
  BadField,          // a reserved value in a field that selects the layout (DPP control, segment, NSA count, matrix format)
};
const char* decode_status_name(DecodeStatus status);

// The extra dword (or dwords) after the instruction's own words, before any literal.
enum class DecodedExtension : uint8_t { None, Dpp16, Dpp8, Sdwa };

struct DecodedInstruction {
  Format format = Format::Sop2;   // the opcode table: for a VOP3 encoding of a VOP1/VOP2/VOPC/VINTRP instruction, that table
  uint16_t index = 0;             // the row in `format`'s table (the X half for VOPD/VOPD3); the matrix opcode when `cdna_matrix`
  uint16_t index_y = 0;           // the Y half of VOPD/VOPD3
  uint16_t opcode = 0;            // the opcode field as encoded (the X half for VOPD/VOPD3)
  uint8_t dwords = 0;             // the instruction's whole length, literals and extension dwords included
  uint8_t literal_dwords = 0;     // 0, 1 or 2 (a 64-bit literal or the f64 K)
  uint8_t nsa_dwords = 0;         // MIMG NSA address dwords (GFX10/11)
  DecodedExtension extension = DecodedExtension::None;
  bool vop3 = false;              // VOP3-encoded (native, promoted or VOP3b)
  bool cdna_matrix = false;       // a CDNA VOP3P-MAI instruction (MFMA, SMFMAC, v_accvgpr_*, the packed f32 ops): `index` is its opcode
  bool scaled = false;            // a scaled matrix instruction: gfx950 VOP3PX (scale load + MFMA) or GFX12.5 VOP3PX2 (scaled WMMA)
  const char* name = "?";         // the mnemonic (the X half for VOPD/VOPD3; static storage)
};

// Decodes the instruction at the start of `code` for `target`. On success `out` describes it and `code.subview(out->dwords)` is the
// next instruction.
[[nodiscard]] DecodeStatus decode_instruction(const IsaTarget& target, ArrayView<const uint32_t> code, DecodedInstruction* out);

struct CodeCheck {
  DecodeStatus status = DecodeStatus::Ok;
  uint32_t error_at = 0;       // the dword index of the first instruction that failed
  uint32_t instructions = 0;   // instructions decoded before it (all of them on success)
};

// Decodes every instruction of `code` in order: the validator in front of code upload. An empty program is refused (Empty).
[[nodiscard]] CodeCheck validate_code(const IsaTarget& target, ArrayView<const uint32_t> code);

}  // namespace hardware::amd_isa

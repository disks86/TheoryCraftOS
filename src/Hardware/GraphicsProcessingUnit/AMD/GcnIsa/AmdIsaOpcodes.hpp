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

// The opcode of every AMD GCN/RDNA shader instruction in every generation, GFX6 to GFX13 (docs/Hardware/AMD/GcnShaderIsa.md section 1 and
// its opcode companions). The tables are generated (AmdIsaOpcodes.inc, by generate_opcodes.py) from the four companion tables, so the
// two cannot drift:
//
//   - one enumeration per instruction format (Sop2, Vop1, Mimg, ...), named as ACO names the instruction; instructions only LLVM knows
//     (GcnShaderIsa.LlvmOpcodes.md, and the ones new in GFX12.5/GFX13) carry LLVM's name and kOpLlvmOnly;
//   - one OpcodeRow per instruction: its opcode in each of the ten opcode columns (OpcodeColumn), kNo where the generation lacks it.
//
// Conventions the generator applies (and the encoder relies on):
//   - Vop1, Vop2 and Vopc hold the numbers of the 32-bit encodings; the VOP3 number of a promoted instruction is computed
//     (AmdIsaEncoder: vop3_promoted_opcode). Vop3 holds the VOP3-only instructions with their VOP3 numbers.
//   - Mtbuf: GFX12 and later cells are the full 8-bit VBUFFER opcode (0x80 | the 4-bit typed opcode on GFX12, 0xe0-0xef on GFX13).
//   - Mimg: on GFX12 and later an instruction with kOpSample is a VSAMPLE opcode, the others VIMAGE opcodes.
//   - Flat, Global and Scratch are the three segments of the one FLAT/VFLAT opcode space.
//   - VopdX / VopdY are the X and Y halves of the two-dword VOPD (GFX11+), Vopd3X / Vopd3Y those of the three-dword VOPD3 (GFX12.5+).
//   - The LLVM values win where LLVM and ACO disagree (GcnShaderIsa.LlvmOpcodes.md, "Disagreements"); empty ACO cells that LLVM fills are
//     filled (s_cbranch_cdbg* and s_setkill on GFX6).
#pragma once

#include <stdint.h>

namespace hardware::amd_isa {

// The opcode columns (GcnShaderIsa.md section 1, "ACO uses one opcode table per group", plus the two LLVM columns of GFX12.5 and GFX13).
enum class OpcodeColumn : uint8_t { Gfx6, Gfx7, Gfx8, Gfx9, Gfx10, Gfx11, Gfx11_7, Gfx12, Gfx12_5, Gfx13 };
inline constexpr uint32_t kOpcodeColumns = 10;

inline constexpr uint16_t kNo = 0xFFFF;   // the generation does not have the instruction

inline constexpr uint8_t kOpAtomic = 1u << 0;     // an atomic memory instruction ("A" in the companion's Class column)
inline constexpr uint8_t kOpSample = 1u << 1;     // MIMG: a VSAMPLE opcode on GFX12 and later
inline constexpr uint8_t kOpLlvmOnly = 1u << 2;   // not in ACO's table: taken from LLVM (LlvmOpcodes.md, Gfx125Gfx13.md)
inline constexpr uint8_t kOpGfx1251 = 1u << 3;    // exists only on gfx1251 (no GFX12.5 cell): its opcode is in kGfx1251Opcodes

struct OpcodeRow {
  uint16_t opcode[kOpcodeColumns];
  uint8_t flags;
};

struct FormatTable {
  const char* name;
  const char* const* names;
  const OpcodeRow* rows;
  uint16_t count;
};

// The CDNA matrix instructions (GcnShaderIsa.md 5.8, GcnShaderIsa.CdnaMatrix.md).
enum class MatrixKind : uint8_t { None, SGEMM, XDL, DGEMM, SMFMAC };
inline constexpr uint8_t kCdnaGfx908 = 1u << 0, kCdnaGfx90a = 1u << 1, kCdnaGfx942 = 1u << 2, kCdnaGfx950 = 1u << 3;
struct CdnaMatrixRow {
  uint8_t opcode;          // the 7-bit VOP3P-MAI opcode (w0 [22:16])
  const char* name;        // the gfx908/gfx90a spelling
  const char* other;       // a second spelling LLVM accepts ("" when none)
  uint8_t targets;         // kCdna* bits of the targets that define it
  MatrixKind kind;         // LLVM's scheduling variant
  uint8_t passes;          // its pass count (0: none given)
  bool double_rate;        // a gfx950 "2x" form
  bool scaled;             // a gfx950 v_mfma_scale_* form: the same opcode in the 128-bit VOP3PX encoding
};

// An instruction gfx1251 adds to gfx1250 (a separate list, so that a gfx1250 target never encodes it).
struct Gfx1251Opcode {
  uint8_t format;          // index of Format
  uint16_t index;          // row in that format's table
  uint16_t opcode;
};

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaOpcodes.inc"

// The formats in the order of kFormatTables.
enum class Format : uint8_t {
  Sop2, Sopk, Sop1, Sopc, Sopp, Smem, Vop2, Vop1, Vopc, Vop3, Vop3p, VopdX, VopdY, Vopd3X, Vopd3Y,
  Vintrp, Vinterp, Ldsdir, Ds, Mubuf, Mtbuf, Mimg, Flat, Global, Scratch, Exp,
};
inline constexpr uint32_t kFormatCount = 26;
static_assert(sizeof(kFormatTables) / sizeof(kFormatTables[0]) == kFormatCount);

inline constexpr const FormatTable& format_table(Format format) { return kFormatTables[static_cast<uint8_t>(format)]; }

// The opcode of instruction `index` of `format` in `column`, kNo when that generation lacks it or the index is out of range.
inline constexpr uint16_t table_opcode(Format format, uint32_t index, OpcodeColumn column) {
  const FormatTable& table = format_table(format);
  return index < table.count ? table.rows[index].opcode[static_cast<uint8_t>(column)] : kNo;
}

// The typed accessors: one per format enumeration.
#define AMD_ISA_OPCODE_OF(Type)                                                                                        \
  inline constexpr uint16_t opcode_of(Type op, OpcodeColumn column) {                                                \
    return table_opcode(Format::Type, static_cast<uint32_t>(op), column);                                            \
  }                                                                                                                  \
  inline constexpr const char* name_of(Type op) {                                                                    \
    return static_cast<uint32_t>(op) < k##Type##Count ? k##Type##Names[static_cast<uint32_t>(op)] : "?";            \
  }                                                                                                                  \
  inline constexpr uint8_t flags_of(Type op) {                                                                       \
    return static_cast<uint32_t>(op) < k##Type##Count ? k##Type##Opcodes[static_cast<uint32_t>(op)].flags : 0;       \
  }
AMD_ISA_OPCODE_OF(Sop2)
AMD_ISA_OPCODE_OF(Sopk)
AMD_ISA_OPCODE_OF(Sop1)
AMD_ISA_OPCODE_OF(Sopc)
AMD_ISA_OPCODE_OF(Sopp)
AMD_ISA_OPCODE_OF(Smem)
AMD_ISA_OPCODE_OF(Vop2)
AMD_ISA_OPCODE_OF(Vop1)
AMD_ISA_OPCODE_OF(Vopc)
AMD_ISA_OPCODE_OF(Vop3)
AMD_ISA_OPCODE_OF(Vop3p)
AMD_ISA_OPCODE_OF(VopdX)
AMD_ISA_OPCODE_OF(VopdY)
AMD_ISA_OPCODE_OF(Vopd3X)
AMD_ISA_OPCODE_OF(Vopd3Y)
AMD_ISA_OPCODE_OF(Vintrp)
AMD_ISA_OPCODE_OF(Vinterp)
AMD_ISA_OPCODE_OF(Ldsdir)
AMD_ISA_OPCODE_OF(Ds)
AMD_ISA_OPCODE_OF(Mubuf)
AMD_ISA_OPCODE_OF(Mtbuf)
AMD_ISA_OPCODE_OF(Mimg)
AMD_ISA_OPCODE_OF(Flat)
AMD_ISA_OPCODE_OF(Global)
AMD_ISA_OPCODE_OF(Scratch)
AMD_ISA_OPCODE_OF(Exp)
#undef AMD_ISA_OPCODE_OF

// The instruction of `format` whose opcode in `column` is `opcode`; false when none is. Several rows can carry one number only where the
// companions list two spellings of one instruction for different generations; the first in table order is returned.
[[nodiscard]] bool find_opcode(Format format, OpcodeColumn column, uint16_t opcode, uint32_t* index);

// The row of `kCdnaMatrix` for `opcode` on the CDNA target `target_bit` (one kCdna* bit), the scaled VOP3PX form or the plain one; null
// when that target has no such opcode.
const CdnaMatrixRow* find_cdna_matrix(uint8_t opcode, uint8_t target_bit, bool scaled = false);

// The gfx1251 opcode of row `index` of `format`; kNo when the row is not a gfx1251 addition.
uint16_t gfx1251_opcode(Format format, uint32_t index);

}  // namespace hardware::amd_isa

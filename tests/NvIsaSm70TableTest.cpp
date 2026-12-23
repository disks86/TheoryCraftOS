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

// Host test of the SM 7.0+ encoding rows generated from docs/Hardware/Nvidia/ShaderIsa.Sm70Volta.md (NvIsaSm70Rows.inc) and of the compile-time
// lookups the encoder uses (NvIsaSm70Table.hpp): the table's shape (a change means the document changed), spot values read off the document,
// and the opcodes of 6.5 (BSSY 0x945, BSYNC 0x941, the SM 10.0 uniform LDC 0x7ac).
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Table.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// Compile-time: a wrong name or a moved field stops the build of this test.
static_assert(sm70_opcode("FAdd", "otherwise") == 0x021);
static_assert(sm70_opcode("FAdd", "if is_uniform()") == 0x054);
static_assert(sm70_opcode("FFma", "otherwise") == 0x023);
static_assert(sm70_opcode("Bra", "otherwise") == 0x947);
static_assert(sm70_opcode("BSSy", "always") == 0x945);
static_assert(sm70_opcode("BSync", "always") == 0x941);
static_assert(sm70_opcode("Exit", "always") == 0x94d);
static_assert(sm70_opcode("Nop", "always") == 0x918);
static_assert(sm70_opcode("S2R", "otherwise") == 0x919);
static_assert(sm70_opcode("CS2R", "always") == 0x805);
static_assert(sm70_opcode("Ipa", "always") == 0x326);
static_assert(sm70_opcode("ALd", "always") == 0x321);
static_assert(sm70_opcode("ASt", "always") == 0x322);
static_assert(sm70_opcode("Kill", "always") == 0x95b);
static_assert(sm70_opcode("Ldc", "cb.buf is Binding(idx); if is_uniform(); if e.sm >= 100") == 0x7ac);
static_assert(sm70_opcode("Ldc", "cb.buf is Binding(idx); otherwise") == 0xb82);
static_assert(sm70_field("FAdd", "always", "saturate").lo == 77 && sm70_field("FAdd", "always", "saturate").width == 1);
static_assert(sm70_field("FAdd", "always", "rounding rnd_mode").lo == 78 && sm70_field("FAdd", "always", "rounding rnd_mode").width == 2);
static_assert(sm70_field("FSetP", "always", "set_float_cmp_op").lo == 76 && sm70_field("FSetP", "always", "set_float_cmp_op").width == 4);
static_assert(sm70_field("Ipa", "always", "loc").lo == 76 && sm70_field("Ipa", "always", "freq").lo == 78);
static_assert(sm70_field("BSSy", "always", "set_rel_offset").lo == 34 && sm70_field("BSSy", "always", "set_rel_offset").width == 30);
static_assert(sm70_field("Bra", "otherwise", "relative offset").lo == 34 && sm70_field("Bra", "otherwise", "relative offset").width == 48);
static_assert(sm70_field("Bra", "if e.sm >= 100", "relative offset").lo == 16 && sm70_field2("Bra", "if e.sm >= 100", "relative offset").lo == 34);
static_assert(sm70_field("MuFu", "always", "op").lo == 74 && sm70_field("MuFu", "always", "op").width == 6);
// The codegen rows (wide conversion opcodes), the helper rows and the enumeration values read from the field text.
static_assert(sm70_codegen_opcode("F2F", "otherwise") == 0x110);
static_assert(sm70_codegen_opcode("FRND", "if typeSizeof(sType) != 8 && typeSizeof(dType) != 8") == 0x107);
static_assert(sm70_codegen_opcode("S2R", "always") == 0x919);   // "opcode word 1 = 0x00000919"
static_assert(sm70_codegen_field("BAR", "otherwise", "imm->reg.data.u32").lo == 54);
static_assert(sm70_field("set_mem_order (SM70Encoder)", "sm >= 80", "combined").lo == 77);
static_assert(sm70_value("set_mem_order (SM70Encoder)", "sm >= 80", "combined", "Strong System") == 0xa);
static_assert(sm70_value("set_atom_type (SM70Encoder)", "if sm >= 90 && !su", "atom_type", "F64") == 15);
static_assert(sm70_value("Ipa", "always", "freq", "State") == 2);
static_assert(sm70_field_at("IAdd3", "always", "79:77", "false: predicate").lo == 77);

int main() {
  constexpr uint64_t kRows = sizeof(kSm70Rows) / sizeof(kSm70Rows[0]);
  CHECK(kRows == 891);   // 862 instruction rows and 29 rows of the helper field encodings
  uint32_t instructions = 0;
  for (uint64_t i = 0; i < kRows; ++i)
    if (i == 0 || strcmp(kSm70Rows[i].instruction, kSm70Rows[i - 1].instruction) != 0) ++instructions;
  CHECK(instructions == 121);   // 98 instructions and 23 helpers with condition tables
  constexpr uint64_t kCodegenRows = sizeof(kSm70CodegenRows) / sizeof(kSm70CodegenRows[0]);
  CHECK(kCodegenRows == 676);
  // Every row's ranges lie inside the 128-bit instruction, high bit not below low bit.
  for (const Sm70Row& row : kSm70Rows) {
    CHECK(row.hi == 255 || (row.hi < 128 && row.lo <= row.hi));
    CHECK(row.hi2 == 255 || (row.hi2 < 128 && row.lo2 <= row.hi2 && row.hi != 255));
    CHECK(row.instruction[0] != 0 && row.condition[0] != 0 && row.field != nullptr);
  }
  // A row from the middle of the tables, read at run time.
  const Sm70Row& ld = sm70_row("Ld", "always", "offset");
  CHECK(ld.hi == 63 && ld.lo == 40 && strcmp(ld.bits, "63:40") == 0);
  if (g_failed) {
    printf("NvIsaSm70TableTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvIsaSm70TableTest: all passed\n");
  return 0;
}

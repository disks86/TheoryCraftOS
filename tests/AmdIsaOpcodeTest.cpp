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

// The generated opcode tables (AmdIsaOpcodes.inc from the GcnShaderIsa companions) and the generation model (AmdIsaGeneration): table
// shape, spot values from the documents, lookups by number, targets from chips and GC IP versions, and the limits of section 3.2.
#include <string.h>
#include "FakeAmdIsaHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaOpcodes.hpp"

using namespace hardware::amd_isa;
using amdisatest::level;

static void test_table_shape() {
  // The counts the generator reported from the companions; a change here means the documents changed.
  CHECK(kFormatTables[static_cast<uint8_t>(Format::Sop2)].count == kSop2Count);
  CHECK(kSop2Count == 76 && kSopkCount == 29 && kSop1Count == 99 && kSopcCount == 48 && kSoppCount == 59 && kSmemCount == 101);
  CHECK(kVop2Count == 97 && kVop1Count == 123 && kVopcCount == 262 && kVop3Count == 347 && kVop3pCount == 137);
  CHECK(kDsCount == 177 && kMubufCount == 87 && kMtbufCount == 16 && kMimgCount == 114);
  CHECK(kFlatCount == 66 && kGlobalCount == 97 && kScratchCount == 24 && kExpCount == 1);
  CHECK(kCdnaMatrixCount == 87);
  uint32_t total = 0;
  for (const FormatTable& t : kFormatTables) {
    total += t.count;
    CHECK(t.name != nullptr && t.names != nullptr && t.rows != nullptr && t.count > 0);
    for (uint32_t i = 0; i < t.count; ++i) {
      CHECK(t.names[i] != nullptr && t.names[i][0] != '\0');
      // Every row exists on at least one generation.
      // Every row exists on at least one generation: in a column, or (gfx1251 additions) in kGfx1251Opcodes.
      bool any = false;
      for (uint32_t c = 0; c < kOpcodeColumns; ++c) any |= t.rows[i].opcode[c] != kNo;
      const bool gfx1251 = (t.rows[i].flags & kOpGfx1251) != 0;
      CHECK(any != gfx1251);
      CHECK(gfx1251 == (gfx1251_opcode(static_cast<Format>(&t - kFormatTables), i) != kNo));
    }
  }
  CHECK(total == kOpcodeRowCount);
  CHECK(total == 2047);
}

static void test_spot_values() {
  // s_nop is SOPP 0 on every generation; s_endpgm moved from 1 to 0x30 on GFX11.
  for (uint32_t c = 0; c < kOpcodeColumns; ++c) CHECK(opcode_of(Sopp::s_nop, static_cast<OpcodeColumn>(c)) == 0);
  CHECK(opcode_of(Sopp::s_endpgm, OpcodeColumn::Gfx10) == 0x01);
  CHECK(opcode_of(Sopp::s_endpgm, OpcodeColumn::Gfx11) == 0x30);
  // s_setreg_imm32_b32 (SOPK): 0x15 GFX6/7, 0x14 GFX8/9, 0x15 GFX10, 0x13 GFX11-12.5, 0x15 GFX13.
  CHECK(opcode_of(Sopk::s_setreg_imm32_b32, OpcodeColumn::Gfx6) == 0x15);
  CHECK(opcode_of(Sopk::s_setreg_imm32_b32, OpcodeColumn::Gfx8) == 0x14);
  CHECK(opcode_of(Sopk::s_setreg_imm32_b32, OpcodeColumn::Gfx11) == 0x13);
  CHECK(opcode_of(Sopk::s_setreg_imm32_b32, OpcodeColumn::Gfx13) == 0x15);
  // v_madmk_f32: VOP2 0x20 GFX6/7, 0x17 GFX8/9, 0x20 GFX10, gone on GFX11; v_fmamk_f32 0x2c from GFX10.
  CHECK(opcode_of(Vop2::v_madmk_f32, OpcodeColumn::Gfx7) == 0x20);
  CHECK(opcode_of(Vop2::v_madmk_f32, OpcodeColumn::Gfx8) == 0x17);
  CHECK(opcode_of(Vop2::v_madmk_f32, OpcodeColumn::Gfx11) == kNo);
  CHECK(opcode_of(Vop2::v_fmamk_f32, OpcodeColumn::Gfx9) == kNo);
  CHECK(opcode_of(Vop2::v_fmamk_f32, OpcodeColumn::Gfx12) == 0x2c);
  // s_set_vgpr_msb: GFX12.5 only, from LLVM.
  CHECK(opcode_of(Sopp::s_set_vgpr_msb, OpcodeColumn::Gfx12_5) == 0x06);
  CHECK(opcode_of(Sopp::s_set_vgpr_msb, OpcodeColumn::Gfx12) == kNo);
  CHECK((flags_of(Sopp::s_set_vgpr_msb) & kOpLlvmOnly) != 0);
  CHECK(strcmp(name_of(Sopp::s_set_vgpr_msb), "s_set_vgpr_msb") == 0);
  CHECK(strcmp(name_of(static_cast<Sopp>(0xFFFF)), "?") == 0);
  // ds_nop does not exist on GFX6 (empty cell) and is 0x14 from GFX7 on.
  CHECK(opcode_of(Ds::ds_nop, OpcodeColumn::Gfx6) == kNo);
  CHECK(opcode_of(Ds::ds_nop, OpcodeColumn::Gfx13) == 0x14);
  // Out-of-range indices give kNo rather than reading past the table.
  CHECK(table_opcode(Format::Exp, 1000, OpcodeColumn::Gfx9) == kNo);
}

static void test_find_opcode() {
  // Every opcode found by number gives back a row with that number (the first of equal numbers).
  for (uint32_t f = 0; f < kFormatCount; ++f) {
    const Format format = static_cast<Format>(f);
    const FormatTable& t = format_table(format);
    for (uint32_t c = 0; c < kOpcodeColumns; ++c) {
      for (uint32_t i = 0; i < t.count; ++i) {
        const uint16_t opc = t.rows[i].opcode[c];
        if (opc == kNo) continue;
        uint32_t found = 0xFFFFFFFFu;
        CHECK(find_opcode(format, static_cast<OpcodeColumn>(c), opc, &found));
        CHECK(found <= i && t.rows[found].opcode[c] == opc);
      }
    }
  }
  uint32_t index = 0;
  CHECK(!find_opcode(Format::Sopp, OpcodeColumn::Gfx9, kNo, &index));
  CHECK(!find_opcode(Format::Sopp, OpcodeColumn::Gfx9, 0x7F, &index));   // no SOPP 0x7F on GFX9
  CHECK(find_opcode(Format::Sopp, OpcodeColumn::Gfx11, 0x30, &index) && index == static_cast<uint32_t>(Sopp::s_endpgm));
}

static void test_cdna() {
  uint32_t on908 = 0, on950 = 0;
  for (const CdnaMatrixRow& r : kCdnaMatrix) {
    CHECK(r.opcode < 0x80);
    CHECK(r.targets != 0 && (r.targets & ~0xFu) == 0);
    on908 += (r.targets & kCdnaGfx908) != 0;
    on950 += (r.targets & kCdnaGfx950) != 0;
    // Each (opcode, target, scaled) has one row.
    for (uint8_t bit = 1; bit <= 8; bit <<= 1) {
      if ((r.targets & bit) == 0) continue;
      CHECK(find_cdna_matrix(r.opcode, bit, r.scaled) == &r);
    }
    CHECK(!r.scaled || (r.targets == kCdnaGfx950 && (r.opcode == 0x2d || r.opcode == 0x2e)));
  }
  CHECK(on908 > 0 && on950 > on908);
  const CdnaMatrixRow* plain = find_cdna_matrix(0x2d, kCdnaGfx950);
  const CdnaMatrixRow* scaled = find_cdna_matrix(0x2d, kCdnaGfx950, true);
  CHECK(plain != nullptr && scaled != nullptr && plain != scaled && !plain->scaled && scaled->scaled);
  CHECK(find_cdna_matrix(0x2d, kCdnaGfx908) == nullptr);
  // gfx1251 additions (Gfx125Gfx13.md): v_pk_add_f64 is VOP3P 0x4b there and absent on gfx1250.
  CHECK(opcode_of(Vop3p::v_pk_add_f64, OpcodeColumn::Gfx12_5) == kNo);
  CHECK(gfx1251_opcode(Format::Vop3p, static_cast<uint32_t>(Vop3p::v_pk_add_f64)) == 0x4b);
  CHECK(gfx1251_opcode(Format::Vop3p, static_cast<uint32_t>(Vop3p::v_wmma_f64_16x16x4_f64)) == 0x5b);
  CHECK(gfx1251_opcode(Format::Vop3p, static_cast<uint32_t>(Vop3p::v_pk_add_f16)) == kNo);
  CHECK(find_cdna_matrix(0x7F, kCdnaGfx908) == nullptr || (find_cdna_matrix(0x7F, kCdnaGfx908)->targets & kCdnaGfx908) != 0);
}

static void test_generation() {
  CHECK(opcode_column(GfxLevel::Gfx10_3) == OpcodeColumn::Gfx10);
  CHECK(opcode_column(GfxLevel::Gfx11_5) == OpcodeColumn::Gfx11);
  CHECK(opcode_column(GfxLevel::Gfx11_7) == OpcodeColumn::Gfx11_7);
  CHECK(opcode_column(GfxLevel::Gfx13) == OpcodeColumn::Gfx13);
  CHECK(smem_family(GfxLevel::Gfx7) == SmemFamily::Smrd && smem_family(GfxLevel::Gfx9) == SmemFamily::Gfx8);
  CHECK(smem_family(GfxLevel::Gfx11_7) == SmemFamily::Gfx10 && smem_family(GfxLevel::Gfx12) == SmemFamily::Gfx12);
  CHECK(vop3_family(GfxLevel::Gfx7) == Vop3Family::Gfx6 && vop3_family(GfxLevel::Gfx9) == Vop3Family::Gfx8);
  CHECK(strcmp(level_name(GfxLevel::Gfx10_3), "GFX10.3") == 0 && strcmp(level_name(GfxLevel::Gfx12_5), "GFX12.5") == 0);
  CHECK(strcmp(level_name(static_cast<GfxLevel>(200)), "GFX6") == 0);   // out of range: clamped, never read past the table

  Optional<IsaTarget> t = target_for_chip(Chip::Polaris10);
  CHECK(t.has_value() && t.value().level == GfxLevel::Gfx8 && (t.value().quirks & kQuirkEightWavesPerSimd) != 0);
  CHECK(!target_for_chip(Chip::Unknown).has_value());
  t = target_for_gc_ip(10, 3, 0);
  CHECK(t.has_value() && t.value().level == GfxLevel::Gfx10_3);
  t = target_for_gc_ip(12, 1, 0);
  CHECK(t.has_value() && t.value().level == GfxLevel::Gfx12_5 && (t.value().quirks & kQuirkXnack) != 0);
  t = target_for_gc_ip(13, 0, 0);
  CHECK(t.has_value() && t.value().level == GfxLevel::Gfx13);
  CHECK(!target_for_gc_ip(10, 2, 0).has_value());
  CHECK(!target_for_gc_ip(8, 0, 0).has_value());
  CHECK(cdna_target(Cdna::Gfx942).level == GfxLevel::Gfx9 && cdna_target(Cdna::Gfx942).cdna == Cdna::Gfx942);

  // 3.2 limits.
  IsaLimits l = limits(level(GfxLevel::Gfx6));
  CHECK(l.max_waves_per_simd == 10 && l.max_sgprs_per_wave == 104 && l.lds_bytes == 32 * 1024 && !l.wave32 && l.wave64);
  l = limits(target_for_chip(Chip::Tonga).value());
  CHECK(l.max_sgprs_per_wave == 96);
  l = limits(level(GfxLevel::Gfx10));
  CHECK(l.max_waves_per_simd == 20 && l.vgprs_per_simd == 512 && l.wave32 && l.wave64 && l.physical_sgprs == 0);
  l = limits(target_for_chip(Chip::Navi31).value());
  CHECK(l.vgprs_per_simd == 768);
  l = limits(level(GfxLevel::Gfx12_5));
  CHECK(l.max_vgprs == 1024 && !l.wave64 && l.lds_bytes == 320 * 1024 && l.lds_size_unit == 2048);
  l = limits(cdna_target(Cdna::Gfx90a));
  CHECK(l.max_vgprs == 512);
  for (const GfxLevel lv : amdisatest::kAllLevels) {
    const IsaLimits x = limits(level(lv));
    CHECK(x.max_waves_per_simd >= 8 && x.lds_bytes >= 32 * 1024 && (x.wave32 || x.wave64));
    CHECK(x.scratch_wave_granule == 256 || x.scratch_wave_granule == 1024);
  }
}

int main() {
  test_table_shape();
  test_spot_values();
  test_find_opcode();
  test_cdna();
  test_generation();
  if (amdisatest::g_failed != 0) {
    printf("AmdIsaOpcodeTest: %d failed\n", amdisatest::g_failed);
    return 1;
  }
  printf("AmdIsaOpcodeTest: all passed\n");
  return 0;
}

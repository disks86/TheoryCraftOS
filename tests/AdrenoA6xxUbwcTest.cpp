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

// UBWC programming of the Adreno A6xx (AdrenoA6xxUbwc; docs/Hardware/Qualcomm/AdrenoA6xx.md 7.5 and 17, Tables.md section 4): the SoC row by
// machine compatible (order, SMEM override, no row), the five register values computed by hand from the formulas for every UBWC version, the
// level-2 swizzle flag, "none", every highest bank bit from 13 to 20 and the refusals outside, and the write order of hw_init step 19.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxUbwc.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const ChipEntry& chip(uint32_t id) { return *find_entry(id, {}); }

Optional<UbwcConfig> for_soc(const char* soc, uint8_t smem = 0) {
  StringView machine[2] = {StringView("vendor,board"), StringView(soc)};
  return ubwc_for_machine(ArrayView<const StringView>(machine, 2), smem);
}

bool program_is(const char* soc, uint32_t chip_id, uint32_t rb, uint32_t tpl1, uint32_t sp, uint32_t uche, uint32_t rbbm, uint8_t hbb, uint8_t swizzle,
                uint8_t macrotile) {
  const Optional<UbwcConfig> config = for_soc(soc);
  if (!config) return false;
  const Optional<UbwcProgram> p = ubwc_program(*config, chip(chip_id));
  if (!p) return false;
  const bool ok = p->rb_nc_mode_cntl == rb && p->tpl1_nc_mode_cntl == tpl1 && p->sp_nc_mode_cntl == sp && p->uche_mode_cntl == uche &&
                  p->rbbm_nc_mode_cntl == rbbm && p->highest_bank_bit == hbb && p->swizzle == swizzle && p->macrotile_mode == macrotile;
  if (!ok) printf("  %s: rb %x tpl1 %x sp %x uche %x rbbm %x hbb %u swz %u mt %u\n", soc, p->rb_nc_mode_cntl, p->tpl1_nc_mode_cntl, p->sp_nc_mode_cntl,
                  p->uche_mode_cntl, p->rbbm_nc_mode_cntl, p->highest_bank_bit, p->swizzle, p->macrotile_mode);
  return ok;
}

void test_lookup() {
  const Optional<UbwcConfig> sm8250 = for_soc("qcom,sm8250");
  CHECK(sm8250 && sm8250->version == kUbwc40 && sm8250->highest_bank_bit == 16 && sm8250->flags == 0);
  const Optional<UbwcConfig> sa8775p = for_soc("qcom,sa8775p");
  CHECK(sa8775p && sa8775p->highest_bank_bit == 13 && sa8775p->flags == tables::kUbwcFlagDisableSwizzleLevel2);
  const Optional<UbwcConfig> qcm2290 = for_soc("qcom,qcm2290");
  CHECK(qcm2290 && qcm2290->version == kUbwcNone && qcm2290->highest_bank_bit == 15);
  CHECK(!for_soc("qcom,sm8550") && !for_soc("") && !ubwc_for_machine({}));
  // The SMEM value replaces the table's.
  const Optional<UbwcConfig> smem = for_soc("qcom,sm8250", 15);
  CHECK(smem && smem->highest_bank_bit == 15);
  // The first listed machine compatible wins.
  StringView both[2] = {StringView("qcom,sdm845"), StringView("qcom,sm8250")};
  const Optional<UbwcConfig> first = ubwc_for_machine(ArrayView<const StringView>(both, 2));
  CHECK(first && first->version == kUbwc20 && first->highest_bank_bit == 15);
  // Every row of the table has a program.
  for (const tables::UbwcSocRow& row : tables::kUbwcSocs) {
    const UbwcConfig config{row.version, row.highest_bank_bit, row.flags};
    CHECK(ubwc_program(config, chip(0x06050002)));
  }
}

void test_values() {
  // Computed by hand from 7.5. UBWC 4.0, HBB 16, a650 family: hbb 3 (lo 3, hi 0), AMSBC, RGB565 predicator, levels 2+3, UAVFLAGPRD_INV 2, macrotile.
  CHECK(program_is("qcom,sm8250", 0x06050002, 0x816, 0x6, 0x26, 0x600000, 1, 16, 0x6, 1));
  // UBWC 1.0, HBB 14 (A610): mode 1, 64-byte access, levels 1-3, no AMSBC.
  CHECK(program_is("qcom,sm6115", 0x06010000, 0xb, 0xb, 0xb, 0xa00000, 0, 14, 0x7, 0));
  // UBWC 4.0, HBB 13, level 2 disabled (A663).
  CHECK(program_is("qcom,sa8775p", 0x06060300, 0x1810, 0x40, 0x1020, 0, 1, 13, 0x4, 1));
  // No UBWC (A702): only the bank bit, level 2 disabled.
  CHECK(program_is("qcom,qcm2290", 0x07000200, 0x1004, 0x44, 0x1004, 0x400000, 0, 15, 0, 0));
  // UBWC 3.1 on a Gen2 part (A680): AMSBC and macrotile, no predicator, no UAVFLAGPRD_INV.
  CHECK(program_is("qcom,sc8180x", 0x06080001, 0x16, 0x6, 0x6, 0x600000, 1, 16, 0x6, 1));
  // UBWC 3.0 (A640, HBB 15): AMSBC, no macrotile.
  CHECK(program_is("qcom,sm8150", 0x06040001, 0x14, 0x4, 0x4, 0x400000, 0, 15, 0x6, 0));
  // UBWC 2.0 (A630, HBB 15): neither.
  CHECK(program_is("qcom,sdm845", 0x06030001, 0x4, 0x4, 0x4, 0x400000, 0, 15, 0x6, 0));

  // Every bank bit: hbb_lo in bits 2:1, hbb_hi in RB bit 10 / TPL1 bit 4 / SP bit 10.
  for (uint32_t hbb = kMinHighestBankBit; hbb <= kMaxHighestBankBit; ++hbb) {
    const UbwcConfig c{kUbwc20, static_cast<uint8_t>(hbb), 0};
    const Optional<UbwcProgram> p = ubwc_program(c, chip(0x06030001));
    CHECK(p);
    if (!p) continue;
    const uint32_t h = hbb - 13;
    CHECK(p->rb_nc_mode_cntl == (((h >> 2) << 10) | ((h & 3) << 1)));
    CHECK(p->tpl1_nc_mode_cntl == (((h >> 2) << 4) | ((h & 3) << 1)));
    CHECK(p->sp_nc_mode_cntl == (((h >> 2) << 10) | ((h & 3) << 1)));
    CHECK(p->uche_mode_cntl == ((h & 3) << 21));
  }
  // Refused: a bank bit outside [13, 20], a version that is not one of the five.
  for (const uint8_t bad : {uint8_t{0}, uint8_t{12}, uint8_t{21}, uint8_t{255}}) CHECK(!ubwc_program(UbwcConfig{kUbwc40, bad, 0}, chip(0x06050002)));
  for (const uint32_t bad : {0x50000000u, 0x30020000u, 0x10000001u, 1u}) CHECK(!ubwc_program(UbwcConfig{bad, 15, 0}, chip(0x06050002)));
  // Every single-bit flip of a valid version is refused unless it lands on another valid version.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    const uint32_t v = kUbwc31 ^ (1u << bit);
    const bool valid = v == kUbwc30 || v == kUbwc10 || v == kUbwc20 || v == kUbwc40 || v == kUbwcNone;
    CHECK(static_cast<bool>(ubwc_program(UbwcConfig{v, 15, 0}, chip(0x06050002))) == valid);
  }
}

void test_write_order() {
  using namespace reg::gpu;
  drivertest::RegisterModel gpu("gpu", 0x40000);
  UbwcProgram p;
  p.rb_nc_mode_cntl = 1;
  p.tpl1_nc_mode_cntl = 2;
  p.sp_nc_mode_cntl = 3;
  p.uche_mode_cntl = 4;
  p.rbbm_nc_mode_cntl = 5;
  write_ubwc(gpu, p);
  CHECK(gpu.wrote_exactly({{kRbNcModeCntl * 4ull, 1}, {kTpl1NcModeCntl * 4ull, 2}, {kSpNcModeCntl * 4ull, 3}, {kUcheModeCntl * 4ull, 4},
                           {kRbbmNcModeCntl * 4ull, 5}}));
  CHECK(gpu.violations().empty());
}

}  // namespace

int main() {
  test_lookup();
  test_values();
  test_write_order();
  if (g_failed) {
    printf("AdrenoA6xxUbwcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxUbwcTest: all passed\n");
  return 0;
}

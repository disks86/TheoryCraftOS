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

// UBWC parameters and pipe-banked writes of the Adreno A7xx unit (docs/Hardware/Qualcomm/AdrenoA7xx.md sections 5.1 and 9.4): the golden
// values the document gives for UBWC 4.0/HBB 16 and UBWC 5.0/HBB 15, the A702 (A6xx rules, no UBWC), the other encoder versions, refused bank
// bits, and the exact register writes of step 17 with GRAS_NC_MODE_CNTL written once per pipe through CP_APERTURE_CNTL_HOST.
#include <stdint.h>
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxAperture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxUbwc.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

const ChipConfig& chip_of(uint32_t id) { return *identify_chip_id(id).chip; }

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  adreno_gmu::AdrenoGmuRegisterMap map;
  explicit World(uint32_t id) {
    const Identity identity = identify_chip_id(id);
    adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, nullptr};
    if (map.bind(*identity.gmu, identity.gmu->power, spaces) != adreno_gmu::AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
  }
};

void test_golden() {
  UbwcValues v;
  // UBWC 4.0, HBB 16: every A7xx but the A702 and A722 (section 9.4).
  for (const uint32_t id : {0x07030001u, 0x43050a01u, 0x43050c01u, 0x43030c00u, 0x43051401u}) {
    CHECK(ubwc_values(chip_of(id), chip_of(id).ubwc, &v));
    CHECK(v.rb_nc_mode_cntl == 0x0816 && v.tpl1_nc_mode_cntl == 0x0006 && v.sp_nc_mode_cntl == 0x0026 && v.gras_nc_mode_cntl == 0x0060 &&
          v.uche_mode_cntl == 0x00600000 && v.rbbm_nc_mode_cntl == 1 && v.write_gras);
    CHECK(v.highest_bank_bit == 16 && v.swizzle == 6 && v.macrotile == 1);
  }
  // UBWC 5.0, HBB 15: the A722.
  CHECK(ubwc_values(chip_of(0x43020100), chip_of(0x43020100).ubwc, &v));
  CHECK(v.rb_nc_mode_cntl == 0x0814 && v.tpl1_nc_mode_cntl == 0x0004 && v.sp_nc_mode_cntl == 0x0024 && v.gras_nc_mode_cntl == 0x0040 &&
        v.uche_mode_cntl == 0x00400000 && v.rbbm_nc_mode_cntl == 1);
  // The A702: no UBWC, HBB 15, A6xx rules (no swizzle levels: level 2 disabled; uavflagprd_inv 0; no GRAS write).
  CHECK(ubwc_values(chip_of(0x07000200), chip_of(0x07000200).ubwc, &v));
  CHECK(v.swizzle == 0 && v.l2dis == 1 && v.amsbc == 0 && v.rgb565_pred == 0 && v.macrotile == 0 && !v.write_gras);
  CHECK(v.rb_nc_mode_cntl == ((1u << 12) | (2u << 1)) && v.tpl1_nc_mode_cntl == ((1u << 6) | (2u << 1)) &&
        v.sp_nc_mode_cntl == ((1u << 12) | (2u << 1)) && v.uche_mode_cntl == (2u << 21) && v.rbbm_nc_mode_cntl == 0);
}

void test_versions_and_limits() {
  const ChipConfig& a740 = chip_of(0x43050a01);
  UbwcValues v;
  // UBWC 1.0: mode and 64-byte minimum access, all three swizzle levels, no AMSBC.
  CHECK(ubwc_values(a740, UbwcSoc{kUbwc10, 14, false}, &v));
  CHECK(v.ubwc_mode == 1 && v.min_acc_len_64b == 1 && v.amsbc == 0 && v.swizzle == 7 && v.l2dis == 0 && v.macrotile == 0);
  CHECK(v.uche_mode_cntl == ((1u << 23) | (1u << 21)) && v.tpl1_nc_mode_cntl == ((1u << 3) | (1u << 1) | 1));
  // UBWC 3.0: AMSBC, no macrotile; 3.1 macrotile.
  CHECK(ubwc_values(a740, UbwcSoc{kUbwc30, 16, false}, &v) && v.amsbc == 1 && v.rgb565_pred == 0 && v.macrotile == 0);
  CHECK(ubwc_values(a740, UbwcSoc{kUbwc31, 16, false}, &v) && v.macrotile == 1);
  // Level 2 disabled by the SoC.
  CHECK(ubwc_values(a740, UbwcSoc{kUbwc40, 16, true}, &v) && v.l2dis == 1 && v.swizzle == 4 && (v.rb_nc_mode_cntl & (1u << 12)) &&
        (v.tpl1_nc_mode_cntl & (1u << 6)));
  // HBB 17: hbb 4, hbb_hi 1, hbb_lo 0.
  CHECK(ubwc_values(a740, UbwcSoc{kUbwc40, 17, false}, &v) && v.hbb_hi == 1 && v.hbb_lo == 0 && (v.rb_nc_mode_cntl & (1u << 10)) &&
        (v.tpl1_nc_mode_cntl & (1u << 4)) && v.gras_nc_mode_cntl == 0);
  // Refused bank bits and a null output.
  CHECK(!ubwc_values(a740, UbwcSoc{kUbwc40, 12, false}, &v));
  CHECK(!ubwc_values(a740, UbwcSoc{kUbwc40, 0, false}, &v));
  CHECK(!ubwc_values(a740, UbwcSoc{kUbwc40, 21, false}, &v));
  CHECK(!ubwc_values(a740, a740.ubwc, nullptr));
}

void test_program() {
  using namespace reg::gpu;
  {
    World w(0x43050a01);
    UbwcValues v;
    CHECK(ubwc_values(chip_of(0x43050a01), chip_of(0x43050a01).ubwc, &v));
    program_ubwc(w.map, chip_of(0x43050a01), v);
    CHECK(w.gpu.wrote_exactly({{W(kRbNcModeCntl), 0x816},
                               {W(kTpl1NcModeCntl), 0x6},
                               {W(kSpNcModeCntl), 0x26},
                               {W(kCpApertureCntlHost), 1u << 12},
                               {W(kGrasNcModeCntl), 0x60},
                               {W(kCpApertureCntlHost), 2u << 12},
                               {W(kGrasNcModeCntl), 0x60},
                               {W(kCpApertureCntlHost), 0},
                               {W(kUcheModeCntl), 0x600000},
                               {W(kRbbmNcModeCntl), 1}}));
    CHECK(w.gpu.violations().empty());
  }
  {
    World w(0x07000200);
    UbwcValues v;
    CHECK(ubwc_values(chip_of(0x07000200), chip_of(0x07000200).ubwc, &v));
    program_ubwc(w.map, chip_of(0x07000200), v);
    CHECK(w.gpu.write_count() == 5 && w.gpu.writes_to(W(kCpApertureCntlHost)).empty() && w.gpu.writes_to(W(kGrasNcModeCntl)).empty());
  }
}

void test_aperture() {
  using namespace reg::gpu;
  CHECK(aperture_value(Pipe::Br) == 0x1000 && aperture_value(Pipe::Bv) == 0x2000 && aperture_value(Pipe::None) == 0);
  CHECK(aperture_value(Pipe::Bv, 5) == (0x2000 | (5u << 8)) && aperture_value(Pipe::Br, 9) == (0x1000 | (1u << 8)));   // cluster is 3 bits
  {
    World w(0x43051401);
    w.gpu.define(W(0x8d0)).script({0x1234});
    write_pipe(w.map, chip_of(0x43051401), Pipe::Bv, 0x8d0, 7);
    CHECK(w.gpu.wrote_exactly({{W(kCpApertureCntlHost), 0x2000}, {W(0x8d0), 7}, {W(kCpApertureCntlHost), 0}}));
    const uint64_t before = w.gpu.write_count();
    CHECK(read_pipe(w.map, chip_of(0x43051401), Pipe::Br, 0x8d0) == 0x1234);
    CHECK(w.gpu.wrote_exactly({{W(kCpApertureCntlHost), 0x1000}, {W(kCpApertureCntlHost), 0}}, before));
  }
  {
    World w(0x07000400);
    write_pipe(w.map, chip_of(0x07000400), Pipe::Bv, 0x8d0, 7);
    write_both_pipes(w.map, chip_of(0x07000400), 0x8d1, 8);
    CHECK(w.gpu.wrote_exactly({{W(0x8d0), 7}, {W(0x8d1), 8}}));
  }
}

}  // namespace

int main() {
  test_golden();
  test_versions_and_limits();
  test_program();
  test_aperture();
  if (g_failed) {
    printf("AdrenoA7xxUbwcTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxUbwcTest: all passed\n");
  return 0;
}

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

// Host test of the ir3 chip identification (src/Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip) against the tables of
// docs/Hardware/Qualcomm/Ir3ShaderIsa.md sections 1.1, 1.2 and 16, value by value.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"

using namespace hardware::adreno_ir3;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

ChipInfo chip(uint64_t id) {
  const Optional<ChipInfo> c = identify_chip(id);
  if (!c.has_value()) {
    printf("FAILED: chip 0x%llx not identified\n", (unsigned long long)id);
    ++g_failed;
    return ChipInfo{};
  }
  return c.value();
}

void test_gpu_id_formula() {
  CHECK_EQ(gpu_id_of_chip(0x06030001), 630);   // the document's example
  CHECK_EQ(gpu_id_of_chip(0x03000500), 305);
  CHECK_EQ(gpu_id_of_chip(0x05040000), 540);
  CHECK_EQ(gpu_id_of_chip(0x07000200), 702);
}

void test_generations() {
  // Section 1.1, one chip of every group.
  CHECK(chip(0x03020000).sub == SubGeneration::A3xx);
  CHECK(chip(0x04020000).sub == SubGeneration::A4xx);
  CHECK(chip(0x05030000).sub == SubGeneration::A5xx);
  CHECK(chip(0x06010000).sub == SubGeneration::A6xxGen1Low);   // A610
  CHECK(chip(0x06030001).sub == SubGeneration::A6xxGen1);      // A630
  CHECK(chip(0x06040001).sub == SubGeneration::A6xxGen2);      // A640
  CHECK(chip(0x06050002).sub == SubGeneration::A6xxGen3);      // A650
  CHECK(chip(0x06020100).sub == SubGeneration::A6xxGen3);      // FD621 (by chip id: the formula gives 621 too)
  CHECK(chip(0x06060001).sub == SubGeneration::A6xxGen4);      // A660
  CHECK(chip(0x06090000).sub == SubGeneration::A6xxGen4);      // A690
  CHECK(chip(0x07030001).sub == SubGeneration::A7xxGen1);      // A730
  CHECK(chip(0x43050a01).sub == SubGeneration::A7xxGen2);      // A740
  CHECK(chip(0x43051401).sub == SubGeneration::A7xxGen3);      // A750
  CHECK(chip(0x44050001).sub == SubGeneration::A8xxGen1);      // A830
  CHECK(chip(0x44050a31).sub == SubGeneration::A8xxGen2);      // A840, 3 slices
  CHECK(chip(0x44050a21).sub == SubGeneration::A8xxGen2);      // A840, 2 slices
  CHECK(chip(0x43050a01).gen() == 7);
  CHECK(chip(0x44050a31).generation == Generation::A8xx);
  CHECK_EQ(chip(0x43050a01).gpu_id, 740);
  CHECK_EQ(chip(0x43050c01).gpu_id, 0);                          // X1-85 has no model number
  CHECK(strcmp(chip(0x43050c01).name, "X1-85") == 0);
  // The A702/A704 are A6xx designs (gen1 low) despite the 7 in the core byte.
  CHECK(chip(0x07000200).generation == Generation::A6xx);
  CHECK(chip(0x07000400).generation == Generation::A6xx);
  CHECK(strcmp(chip(0x07000400).name, "A704") == 0);
  // A725 has its own chip id, not the A730's.
  CHECK(strcmp(chip(0x07030002).name, "A725") == 0);
  CHECK(chip(0x07030002).sub == SubGeneration::A7xxGen1);
}

void test_speed_bins() {
  // 48-bit ids: exact bin first, then the any-bin row, and 0xffff in the bin means any.
  CHECK(strcmp(chip(0x00be06030500ull).name, "Adreno 8c Gen 3") == 0);
  CHECK(strcmp(chip(0x00ac06030500ull).name, "FD643") == 0);
  CHECK(strcmp(chip(0x0012'06030500ull).name, "Adreno 7c+ Gen 3") == 0);   // an unknown bin: the any row
  CHECK(strcmp(chip(0xffff06030500ull).name, "Adreno 7c+ Gen 3") == 0);
  CHECK(strcmp(chip(0x000006060201ull).name, "FD644") == 0);
  CHECK(strcmp(chip(0xffff43050a01ull).name, "A740") == 0);
  CHECK(!identify_chip(0xffff06060201ull).has_value());   // FD644 is only known with bin 0; the formula gives 662, which is no chip
  CHECK(!identify_chip(0x1'0000'0000'0000ull).has_value());   // more than 48 bits
}

void test_unknown_chips() {
  CHECK(!identify_chip(0x02000000).has_value());       // A2xx: another instruction set
  CHECK(!identify_chip(0x06070000).has_value());       // 670: not a known chip
  CHECK(!identify_chip(0x43090000).has_value());       // product code not in the table
  CHECK(!identify_chip(0x44041400).has_value());       // A845: not in the compiler's device table
  CHECK(!identify_chip(0x06AB0000).has_value());       // not decimal
  CHECK(!identify_chip(0).has_value());
  CHECK(!identify_gpu_id(999).has_value());
  CHECK(identify_gpu_id(630).has_value());
}

void test_parameters() {
  // Section 1.2, per generation.
  const ChipInfo a330 = chip(0x03030000);
  CHECK_EQ(a330.wave_size, 8);
  CHECK_EQ(a330.instruction_align, 4);
  CHECK_EQ(a330.const_upload_unit, 8);
  CHECK_EQ(a330.branch_immediate_bits, 16);
  CHECK_EQ(a330.boolean_bits, 32);
  CHECK_EQ(a330.private_unit_bytes, 128);
  CHECK_EQ(a330.predicate_count, 1);
  CHECK_EQ(a330.reg_size_vec4, 96);
  CHECK_EQ(a330.fibers_per_sp, 512);
  CHECK_EQ(a330.sp_count, 4);
  CHECK_EQ(a330.instruction_cache_units, 0);
  CHECK_EQ(a330.max_const_vec4, 512);
  CHECK_EQ(a330.safe_constlen, 256);
  CHECK(!a330.has(kFeatureSharedRegisters));
  CHECK(a330.quirk(kQuirkBitfieldMaskBroken));
  CHECK_EQ(chip(0x03000500).sp_count, 1);

  const ChipInfo a420 = chip(0x04020000);
  CHECK_EQ(a420.wave_size, 32);
  CHECK_EQ(a420.branch_immediate_bits, 20);
  CHECK_EQ(a420.boolean_bits, 32);
  CHECK_EQ(a420.reg_size_vec4, 48);
  CHECK_EQ(a420.sp_count, 16);
  CHECK_EQ(a420.fibers_per_sp, 256);

  const ChipInfo a530 = chip(0x05030000);
  CHECK_EQ(a530.boolean_bits, 16);
  CHECK_EQ(a530.branch_immediate_bits, 32);
  CHECK_EQ(a530.max_const_vec4, 448);
  CHECK_EQ(a530.max_const_compute_vec4, 192);
  CHECK_EQ(a530.reg_size_vec4, 64);
  CHECK_EQ(a530.wave_granularity, 2);
  CHECK_EQ(a530.sp_count, 4);
  CHECK(a530.has(kFeatureSharedRegisters));
  CHECK(!a530.has(kFeatureMergedRegisters));
  CHECK(a530.quirk(kQuirkNoJpOnEnd));
  CHECK_EQ(chip(0x05000900).reg_size_vec4, 96);   // A509
  CHECK_EQ(chip(0x05000900).wave_granularity, 1);

  const ChipInfo a610 = chip(0x06010000);
  CHECK_EQ(a610.wave_size, 64);
  CHECK(!a610.has(kFeatureDoubleWave));
  CHECK_EQ(a610.cs_shared_mem_size, 16 * 1024);
  CHECK_EQ(a610.reg_size_vec4, 48);
  CHECK_EQ(a610.instruction_cache_units, 64);
  CHECK_EQ(chip(0x06010200).reg_size_vec4, 32);   // A612

  const ChipInfo a702 = chip(0x07000200);
  CHECK_EQ(a702.wave_size, 16);
  CHECK(a702.has(kFeatureDoubleWave));
  CHECK_EQ(a702.max_const_vec4, 128);
  CHECK_EQ(a702.max_const_compute_vec4, 128);
  CHECK_EQ(a702.safe_constlen, 128);
  CHECK_EQ(a702.cs_shared_mem_size, 16 * 1024);
  CHECK_EQ(a702.reg_size_vec4, 64);
  CHECK_EQ(a702.compute_lb_size, 128 * 16 * 1 + 16 * 1024);

  const ChipInfo a630 = chip(0x06030001);
  CHECK(a630.has(kFeatureDoubleWave));
  CHECK(a630.has(kFeatureA6xxBase));
  CHECK(!a630.has(kFeatureDp2acc));
  CHECK(!a630.has(kFeatureEarlyPreamble));
  CHECK(!a630.has(kFeatureScalarAlu));
  CHECK_EQ(a630.predicate_count, 4);
  CHECK_EQ(a630.max_const_compute_vec4, 256);
  CHECK_EQ(a630.safe_constlen, 100);
  CHECK_EQ(a630.compute_lb_size, 256 * 16 * 2 + 32 * 1024);
  CHECK_EQ(a630.sp_count, 2);
  CHECK_EQ(a630.alu_delay, 3);
  CHECK_EQ(a630.other_delay, 6);
  CHECK(a630.quirk(kQuirkNoSatOnCat4));
  CHECK(a630.quirk(kQuirkMovsHalfToFull));
  CHECK(!a630.quirk(kQuirkPredeNop));

  const ChipInfo a650 = chip(0x06050002);
  CHECK(a650.has(kFeatureDp2acc));
  CHECK(a650.has(kFeatureEarlyPreamble));
  CHECK(a650.has(kFeatureScalarAlu));
  CHECK(!a650.has(kFeatureA6xxGen4));
  CHECK_EQ(a650.instruction_cache_units, 127);
  CHECK(a650.quirk(kQuirkPredeNop));
  CHECK(!a650.quirk(kQuirkPredtfNop));
  CHECK(a650.quirk(kQuirkRoundRobin));

  const ChipInfo a660 = chip(0x06060001);
  CHECK(a660.has(kFeatureA6xxGen4));
  CHECK(!a660.has(kFeatureEarlyPreamble));   // gen4: off
  CHECK(a660.quirk(kQuirkPredtfNop));
  CHECK_EQ(chip(0x06060300).fibers_per_sp, 8192);   // FD663

  const ChipInfo a730 = chip(0x07030001);
  CHECK_EQ(a730.alu_delay, 2);
  CHECK_EQ(a730.other_delay, 5);
  CHECK_EQ(a730.compute_lb_size, 40 * 1024);
  CHECK_EQ(a730.max_const_compute_vec4, 512);
  CHECK(a730.has(kFeatureA7xx));
  CHECK(a730.has(kFeatureDp2acc));
  CHECK(!a730.has(kFeatureA7xxGen2));
  CHECK(a730.quirk(kQuirkComputeLockUnlock));
  CHECK(a730.quirk(kQuirkFsMinConstlen));
  CHECK(a730.quirk(kQuirkAliasHalfFullClash));
  CHECK(!a730.quirk(kQuirkStscRepeat));

  const ChipInfo a740 = chip(0x43050a01);
  CHECK(a740.has(kFeatureA7xxGen2));
  CHECK(!a740.has(kFeatureA7xxGen3));
  CHECK(!a740.has(kFeatureDp4accSigned));
  CHECK(a740.quirk(kQuirkStscRepeat));
  CHECK(a740.quirk(kQuirkLdckHighConst));
  CHECK(!a740.quirk(kQuirkComputeLockUnlock));
  CHECK_EQ(a740.sp_count, 6);

  const ChipInfo a750 = chip(0x43051401);
  CHECK(a750.has(kFeatureA7xxGen3));
  CHECK(a750.has(kFeatureDp4accSigned));
  CHECK(a750.quirk(kQuirkNoA0InEarlyPreamble));
  CHECK(a750.quirk(kQuirkSingleAluConst));
  CHECK(!a750.quirk(kQuirkFsMinConstlen));
  CHECK(a750.quirk(kQuirkRoundRobin));

  const ChipInfo a830 = chip(0x44050001);
  CHECK_EQ(a830.alu_delay, 3);
  CHECK_EQ(a830.other_delay, 6);
  CHECK(!a830.has(kFeatureDoubleWave));
  CHECK(a830.has(kFeatureDualWaveDispatch));
  CHECK(!a830.has(kFeatureDp2acc));          // removed on A8xx
  CHECK(a830.has(kFeatureA8xx));
  CHECK(a830.has(kFeatureA7xxGen3));          // A8xx carries the A7xx gen3 settings
  CHECK(a830.has(kFeatureTexturePrefetch));
  CHECK(!a830.quirk(kQuirkRoundRobin));
  CHECK(a830.quirk(kQuirkPerWavePvtDouble));
  CHECK(a830.quirk(kQuirkSaluIntNarrowing));
  CHECK(!a830.quirk(kQuirkFlatLastNeedsDummy));
  CHECK_EQ(a830.max_waves, 16);
  CHECK(!chip(0x44010000).has(kFeatureTexturePrefetch));   // A810

  const ChipInfo a840 = chip(0x44050a31);
  CHECK_EQ(a840.reg_size_vec4, 128);
  CHECK_EQ(a840.max_waves, 32);
  CHECK(!a840.has(kFeatureTexturePrefetch));
  CHECK(!a840.quirk(kQuirkPerWavePvtDouble));
  CHECK_EQ(chip(0x44070041).sp_count, 8);   // X2-90
  CHECK_EQ(chip(0x44070031).max_waves, 16);
}

void test_whole_table() {
  // Every row identifies as itself and carries consistent derived values.
  CHECK(chip_table_size() > 60);
  for (uint32_t i = 0; i < chip_table_size(); ++i) {
    const Optional<ChipInfo> row = chip_table_entry(i);
    CHECK(row.has_value());
    if (!row.has_value()) continue;
    const ChipInfo& c = row.value();
    CHECK(c.generation == generation_of(c.sub));
    CHECK(c.wave_size != 0 && c.reg_size_vec4 != 0 && c.wave_granularity != 0 && c.fibers_per_sp != 0 && c.sp_count != 0);
    CHECK(c.max_const_vec4 <= c.const_file_vec4 && c.max_const_compute_vec4 <= c.const_file_vec4);
    if (c.chip_id != 0) {
      const Optional<ChipInfo> again = identify_chip(c.chip_id);
      CHECK(again.has_value() && strcmp(again.value().name, c.name) == 0);
    } else {
      const Optional<ChipInfo> again = identify_gpu_id(c.gpu_id);
      CHECK(again.has_value() && again.value().sub == c.sub);
    }
  }
  CHECK(!chip_table_entry(chip_table_size()).has_value());
}

}  // namespace

int main() {
  test_gpu_id_formula();
  test_generations();
  test_speed_bins();
  test_unknown_chips();
  test_parameters();
  test_whole_table();
  if (g_failed) {
    printf("AdrenoIr3ChipTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoIr3ChipTest: all passed\n");
  return 0;
}

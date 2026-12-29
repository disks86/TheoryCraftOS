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

// The tables generate_tables.py makes from the MediaCommands, Video and PerfCounters companions of
// docs/Hardware/Intel/Gen7IvyBridgeHaswell.md, checked against values worked out by hand from the companions' text: the MFX command
// headers and field positions, the VEBOX state defaults (each default dword rebuilt from its fields), the IECP block offsets, and the
// six Haswell OA metric sets.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7MediaLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7OaMetrics.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7VideoTables.hpp"

using namespace hardware::intel_gen7;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t put(const vebox::TableField& f) { return (f.value & ((f.bits >= 32 ? 0u : (1u << f.bits)) - 1u)) << f.shift; }

void test_media() {
  // MFX_PIPE_MODE_SELECT: pipeline 2, opcode 0, sub-opcode 0 (0x7000), five dwords, the standard in DW1 3:0, the codec in bit 4.
  CHECK(media::gen7::mfx_pipe_mode_select::kHeader == 0x70000000u && media::gen7::mfx_pipe_mode_select::kDwords == 5);
  CHECK(media::gen7::mfx_pipe_mode_select::kStandardSelect.dword == 1 && media::gen7::mfx_pipe_mode_select::kStandardSelect.bits == 4);
  CHECK(media::gen7::mfx_pipe_mode_select::kStandardSelect_Avc == 2 && media::gen7::mfx_pipe_mode_select::kStandardSelect_Jpeg == 3);
  CHECK(media::gen7::mfx_pipe_mode_select::kCodecSelect.dword == 1 && media::gen7::mfx_pipe_mode_select::kCodecSelect.shift == 4);
  CHECK(media::gen75::mfx_pipe_mode_select::kHeader == 0x70000000u);
  // MFD_AVC_BSD_OBJECT is the same on both chips (one definition).
  CHECK(&media::gen7::mfd_avc_bsd_object::kHeader == &media::gen75::mfd_avc_bsd_object::kHeader);
  CHECK((media::common::mfd_avc_bsd_object::kHeader >> 16) == 0x7128u);
  // MFC_MPEG2_PAK_OBJECT's inline data is a group of dwords after the header.
  CHECK(media::common::mfc_mpeg2_pak_object::kHeader == 0x73490000u && media::common::mfc_mpeg2_pak_object::kGroup0.first_dword == 1);
  // The command headers' length fields: (dwords - 2) is what the driver ORs into DW0.
  CHECK(media::gen7::mfx_pipe_mode_select::kBias == 2);
}

void test_video() {
  using namespace vebox;
  // The VEBOX command headers: pipeline 2, opcode 4, sub-opcodes 0, 2 and 3, with the length (dwords - 2).
  CHECK(kVebSurfaceStateHeader == (0x74000000u | (kVebSurfaceStateDwords - 2)));
  CHECK(kVebStateHeader == (0x74020000u | (kVebStateDwords - 2)));
  CHECK(kVebDndiIecpStateHeader == (0x74030000u | (kVebDndiIecpStateDwords - 2)));
  CHECK(kFormatPlanar4208 == 4 && kFormatY8 == 11 && kFormatR16g16b16a16 == 13);
  // DW1 and DW2 of the DN/DI defaults rebuilt from their fields (hand check of the generator's coverage rule).
  CHECK((put(kDnDiDenoiseStadThreshold) | put(kDnDiDnmhHistoryMax) | put(kDnDiDnmhDelta) | put(kDnDiDenoiseAsdThreshold)) == kDnDiDefaults[1]);
  CHECK(kDnDiDefaults[1] == 0x8CC00726u);
  CHECK((put(kDnDiTemporalDiffTh) | put(kDnDiLowTemporalDiffTh) | put(kDnDiStmmC2) | put(kDnDiDenoiseMovingPixelTh) |
         put(kDnDiDenoiseThForSumOfComplexityMeasure)) == kDnDiDefaults[2]);
  CHECK((put(kDnDiGoodNeighborTh) | put(kDnDiCatSlopeMinus1) | put(kDnDiSadTightIn) | put(kDnDiSmoothMvTh) | put(kDnDiBneEdgeTh) |
         put(kDnDiBlockNoiseEstimateNoiseTh)) == kDnDiDefaults[3]);
  // IECP: the blocks in byte order, inside the state, none overlapping.
  const IecpBlock blocks[] = {kIecpStdSte, kIecpAce, kIecpTcc, kIecpProcamp, kIecpCsc, kIecpAoi};
  uint32_t end = 0;
  for (const IecpBlock& b : blocks) {
    CHECK(b.byte_offset % 4 == 0 && b.byte_offset >= end);
    end = b.byte_offset + 4u * b.dwords;
  }
  CHECK(end / 4 <= kIecpDwords);
  CHECK(kIecpAce.dwords == sizeof(kIecpAceValues) / 4 && kIecpAceValues[0] == 0x68u);
  CHECK(kIecpAoi.dwords == sizeof(kIecpAoiValues) / 4 && kIecpTcc.dwords == sizeof(kIecpTccValues) / 4);
  // The STE curve: four factors of 14 dwords; the first field of the first curve.
  CHECK(kSteFactors[3] == 9 && (kSteCurveDwords[0][0] & 0x7fe00000u) == put(kSteCurve0Satb1));
}

void test_oa() {
  using namespace oa;
  CHECK(kMetricSetCount == 6 && sizeof(kMetricSets) / sizeof(kMetricSets[0]) == 6);
  const char* expected[6] = {"RenderBasic", "ComputeBasic", "ComputeExtended", "MemoryReads", "MemoryWrites", "SamplerBalance"};
  for (uint32_t s = 0; s < kMetricSetCount; ++s) {
    const OaMetricSet& set = kMetricSets[s];
    CHECK(strcmp(set.symbol, expected[s]) == 0);
    CHECK(strlen(set.guid) == 36 && set.guid[8] == '-' && set.guid[13] == '-');
    for (uint32_t t = 0; t < s; ++t) CHECK(strcmp(set.guid, kMetricSets[t].guid) != 0);
    CHECK(set.noa_count > 0 && set.oa_count > 0 && set.counter_count >= 2);
    for (uint32_t i = 0; i < set.noa_count; ++i) CHECK(set.noa[i].address % 4 == 0 && set.noa[i].address < 0x200000u);
    // The OA unit's own configuration registers (0x2710 to 0x27ff).
    for (uint32_t i = 0; i < set.oa_count; ++i) CHECK(set.oa[i].address >= 0x2710u && set.oa[i].address < 0x2800u);
    // Every set starts with the GPU time and the GPU clocks (ComputeExtended names the second "GpuClocks", the others "GpuCoreClocks").
    CHECK(strcmp(set.counters[0].symbol, "GpuTime") == 0);
    CHECK(strcmp(set.counters[1].symbol, s == 2 ? "GpuClocks" : "GpuCoreClocks") == 0);
    for (uint32_t i = 0; i < set.counter_count; ++i) CHECK(set.counters[i].equation[0] != 0 && set.counters[i].units[0] != 0);
  }
  CHECK(kMetricSets[0].noa[0].address == 0x9840u && kMetricSets[0].noa[0].value == 0x80u);
  CHECK(kMetricSets[0].oa[0].address == 0x2724u && kMetricSets[0].oa[0].value == 0x00800000u);
}

}  // namespace

int main() {
  test_media();
  test_video();
  test_oa();
  if (g_failed) {
    printf("IntelGen7TablesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7TablesTest: all passed\n");
  return 0;
}

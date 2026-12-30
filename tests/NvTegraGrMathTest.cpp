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

// Host test of the Tegra GPU's GR arithmetic (NvTegraGrMath; docs/Hardware/Nvidia/Tegra.md 11.4, MaxwellPascal.md 7.8, 7.9, 11.2,
// NVE0Kepler.md 11.2, 11.6). The expected words are worked out by hand from the documents' formulas for small topologies (one GPC with one or two
// TPCs as on the real chips, and two GPCs for the multi-GPC paths), so that a wrong rule shows up as a different number.
//
// Run: tests/run_host_tests.sh NvTegraGrMathTest
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGrMath.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware::nv_tegra;
namespace E = uapi_err;
using Chip = NvTegraGpuChip;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

NvTegraGrChip chip_of(Chip chip) {
  NvTegraGrChip c;
  if (!nv_tegra_gr_chip(chip, &c)) printf("no parameters for chip %u\n", static_cast<unsigned>(chip));
  return c;
}

NvTegraGrCounts counts(uint32_t gpcs, uint32_t t0, uint32_t t1 = 0, uint32_t rops = 1) {
  NvTegraGrCounts c;
  c.gpc_count = gpcs;
  c.rop_count = rops;
  c.tpc_count[0] = t0;
  c.tpc_count[1] = t1;
  c.ppc_mask[0][0] = (1u << t0) - 1;
  c.ppc_mask[1][0] = t1 ? (1u << t1) - 1 : 0;
  return c;
}

void test_chips() {
  NvTegraGrChip c;
  CHECK(nv_tegra_gr_chip(Chip::Gk20a, &c) && c.page_pool_bytes == 0x8000 && c.bundle_bytes == 0x1800 && c.bundle_min_gpm_fifo_depth == 0x62);
  CHECK(c.bundle_token_limit == 0x100 && c.attrib_nr == 0x240 && c.attrib_nr_max == 0x360 && c.alpha_nr == 0x648 && c.alpha_nr_max == 0x96c);
  CHECK(c.tpc_per_gpc == 0 && !c.gm200_tiles && c.gpc_max == 0);
  CHECK(nv_tegra_gr_chip(Chip::Gm20b, &c) && c.tpc_per_gpc == 4 && c.gm200_tiles && c.bundle_min_gpm_fifo_depth == 0x182 && c.bundle_token_limit == 0x1c0);
  CHECK(c.attrib_nr == 0x400 && c.attrib_nr_max == 0x600 && c.alpha_nr == 0x800 && c.alpha_nr_max == 0xc00);
  CHECK(nv_tegra_gr_chip(Chip::Gp10b, &c) && c.gpc_max == 1 && c.tpc_max == 2 && c.tpc_per_gpc == 2 && c.page_pool_bytes == 0x20000);
  CHECK(c.bundle_bytes == 0x3000 && c.bundle_min_gpm_fifo_depth == 0x180 && c.bundle_token_limit == 0x1080 && c.attrib_nr_max == 0x660);
  CHECK(!nv_tegra_gr_chip(Chip::Gv11b, &c) && !nv_tegra_gr_chip(Chip::Ga10b, &c) && !nv_tegra_gr_chip(Chip::Gk20a, nullptr));
  CHECK(nv_tegra_gr_bundle_state_limit(chip_of(Chip::Gk20a)) == 0x62);
  CHECK(nv_tegra_gr_bundle_state_limit(chip_of(Chip::Gm20b)) == 0xc0);
  CHECK(nv_tegra_gr_bundle_state_limit(chip_of(Chip::Gp10b)) == 0x180);
}

void test_row_offset() {
  const uint32_t expected[][2] = {{1, 1}, {2, 1}, {3, 2}, {4, 3}, {5, 1}, {6, 5}, {7, 1}, {8, 3}, {9, 5}, {10, 6}, {11, 7}, {12, 5},
                                  {13, 2}, {14, 5}, {15, 6}, {16, 3}, {30, 7}};
  for (const auto& e : expected) CHECK(nv_tegra_gr_row_offset(e[0]) == e[1]);
}

void test_topology() {
  NvTegraGrTopology t;
  // GK20A: one GPC with one TPC.
  CHECK(nv_tegra_gr_topology(chip_of(Chip::Gk20a), counts(1, 1), &t) == 0);
  CHECK(t.gpc_count == 1 && t.tpc_total == 1 && t.tpc_max == 1 && t.sm_count == 1 && t.sm[0].gpc == 0 && t.sm[0].tpc == 0);
  CHECK(t.tile[0] == 0 && t.row_offset == 1 && t.ppc_tpc_min == 1 && t.ppc_tpc_max == 1 && t.ppc_tpcs[0][0] == 1);
  // GM20B, one GPC with two TPCs: err/frac gives both tiles to GPC 0.
  CHECK(nv_tegra_gr_topology(chip_of(Chip::Gm20b), counts(1, 2), &t) == 0);
  CHECK(t.tpc_total == 2 && t.tile[0] == 0 && t.tile[1] == 0 && t.row_offset == 1 && t.sm_count == 2 && t.sm[1].tpc == 1);
  // Two GPCs {2, 1}: tiles 0, 1, 0 (denominator 4, frac 4 and 2, error 2 and 2), SMs TPC-major.
  CHECK(nv_tegra_gr_topology(chip_of(Chip::Gm20b), counts(2, 2, 1), &t) == 0);
  CHECK(t.tpc_total == 3 && t.tile[0] == 0 && t.tile[1] == 1 && t.tile[2] == 0 && t.tile[3] == 0 && t.row_offset == 2);
  CHECK(t.sm_count == 3 && t.sm[0].gpc == 0 && t.sm[0].tpc == 0 && t.sm[1].gpc == 1 && t.sm[1].tpc == 0 && t.sm[2].gpc == 0 && t.sm[2].tpc == 1);
  CHECK(t.ppc_tpc_min == 1 && t.ppc_tpc_max == 2);
  // {1, 2}: the GPC with more TPCs is sorted first.
  CHECK(nv_tegra_gr_topology(chip_of(Chip::Gm20b), counts(2, 1, 2), &t) == 0);
  CHECK(t.tile[0] == 1 && t.tile[1] == 0 && t.tile[2] == 1);
  // The GM200 fixed table for 2 GPCs x 4 TPCs; GK20A has none and computes.
  CHECK(nv_tegra_gr_topology(chip_of(Chip::Gm20b), counts(2, 4, 4), &t) == 0);
  const uint8_t fixed[8] = {0, 1, 1, 0, 0, 1, 1, 0};
  for (uint32_t i = 0; i < 8; ++i) CHECK(t.tile[i] == fixed[i]);
  CHECK(t.row_offset == 1);
  CHECK(nv_tegra_gr_topology(chip_of(Chip::Gk20a), counts(2, 4, 4), &t) == 0);
  CHECK(t.row_offset == 3 && t.tile[0] == 0 && t.tile[1] == 1 && t.tile[2] == 0 && t.tile[3] == 1);
  // GP10B: one GPC, two TPCs at most.
  CHECK(nv_tegra_gr_topology(chip_of(Chip::Gp10b), counts(1, 2), &t) == 0 && t.tpc_total == 2);

  // Refused counts.
  const NvTegraGrChip gm20b = chip_of(Chip::Gm20b);
  CHECK(nv_tegra_gr_topology(gm20b, counts(0, 1), &t) == E::kEio);
  CHECK(nv_tegra_gr_topology(gm20b, counts(5, 1), &t) == E::kEio);
  CHECK(nv_tegra_gr_topology(chip_of(Chip::Gp10b), counts(2, 1, 1), &t) == E::kEio);
  CHECK(nv_tegra_gr_topology(chip_of(Chip::Gp10b), counts(1, 3), &t) == E::kEio);
  CHECK(nv_tegra_gr_topology(gm20b, counts(1, 5), &t) == E::kEio);              // above tpc_per_gpc
  CHECK(nv_tegra_gr_topology(chip_of(Chip::Gk20a), counts(1, 7), &t) == 0);     // GK20A: the generic maximum
  CHECK(nv_tegra_gr_topology(chip_of(Chip::Gk20a), counts(1, 8), &t) == E::kEio);
  CHECK(nv_tegra_gr_topology(gm20b, counts(2, 1, 0), &t) == E::kEio);           // a GPC without TPCs
  CHECK(nv_tegra_gr_topology(gm20b, counts(1, 1, 0, 9), &t) == E::kEio);        // ROPs
  NvTegraGrCounts c = counts(1, 2);
  c.ppc_mask[0][0] = 0x1;   // TPC 1 not covered
  CHECK(nv_tegra_gr_topology(gm20b, c, &t) == E::kEio);
  c.ppc_mask[0][0] = 0x7;   // a TPC that does not exist
  CHECK(nv_tegra_gr_topology(gm20b, c, &t) == E::kEio);
  CHECK(nv_tegra_gr_topology(gm20b, counts(1, 1), nullptr) == E::kEinval);
  // A chip set-up with two PPCs: masks must not overlap.
  NvTegraGrChip two = gm20b;
  two.ppcs_per_gpc = 2;
  c = counts(1, 2);
  c.ppc_mask[0][0] = 1, c.ppc_mask[0][1] = 2;
  CHECK(nv_tegra_gr_topology(two, c, &t) == 0 && t.ppc_tpc_min == 1 && t.ppc_tpc_max == 1);
  c.ppc_mask[0][1] = 3;
  CHECK(nv_tegra_gr_topology(two, c, &t) == E::kEio);
  two.ppcs_per_gpc = 3;
  CHECK(nv_tegra_gr_topology(two, counts(1, 1), &t) == E::kEinval);
}

void test_words() {
  NvTegraGrTopology t;
  const NvTegraGrChip gm20b = chip_of(Chip::Gm20b);
  CHECK(nv_tegra_gr_topology(gm20b, counts(2, 2, 1), &t) == 0);
  // Zcull map: tiles 0, 1, 0 -> banks 0, 0, 1 at nibbles 0..2.
  uint32_t words[4] = {9, 9, 9, 9};
  CHECK(nv_tegra_gr_zcull_tiles(gm20b, t) == 32);
  CHECK(nv_tegra_gr_zcull_map(t, 32, words) == 4 && words[0] == 0x100 && words[1] == 0 && words[2] == 0 && words[3] == 0);
  CHECK(nv_tegra_gr_zcull_map(t, 7, words) == 0 && nv_tegra_gr_zcull_map(t, 40, words) == 0 && nv_tegra_gr_zcull_map(t, 8, nullptr) == 0);
  CHECK(nv_tegra_gr_zcull_ratio(t) == 0x2aaaab);
  // ROP mapping: tile GPCs in 5-bit fields, six per word; ntpcv 3 -> 24 (shift 3).
  const NvTegraGrRopMapping m = nv_tegra_gr_rop_mapping(t);
  CHECK(m.data[0] == 0x20 && m.data[1] == 0 && m.config == 0x302 && m.ntpcv == 24 && m.shift == 3);
  CHECK(m.d0 == 0x08780000 && m.d1 == 0x11044110);
  // Skip table: GPC 0's PPC has two TPCs against a minimum of one: TPC 0 is skipped.
  uint32_t skip[kGrSkipWords] = {};
  nv_tegra_gr_skip_table(t, skip);
  CHECK(skip[0] == 1 && skip[1] == 0 && skip[7] == 0);
  CHECK(nv_tegra_gr_tpc_mask(gm20b, t) == 0x13);
  CHECK(nv_tegra_gr_tpc_mask(chip_of(Chip::Gk20a), t) == 0);
  // SM configuration: sm0 (0,0), sm1 (1,0), sm2 (0,1).
  const NvTegraGrSmConfig s = nv_tegra_gr_sm_config(gm20b, t);
  CHECK(s.dist[0] == 0x011000 && s.dist_count == 1 && s.gpcs[0] == 0x200 && s.gpcs[1] == 1 && s.gpc_count == 2);
  // Alpha/beta with one PPC per GPC: every TPC goes to beta (the alpha target is met by the other GPC's PPC first only with two PPCs).
  const NvTegraGrAlphaBeta ab = nv_tegra_gr_alpha_beta(t);
  CHECK(ab.alpha[0] == 0x000 || ab.beta[0] != 0);
  for (uint32_t row = 0; row < kGrAlphaBetaRows; ++row) CHECK(((ab.alpha[row] | ab.beta[row]) & 0xffff) == 0x0103 && (ab.alpha[row] & ab.beta[row]) == 0);

  // One GPC, two TPCs, one PPC: row 0: alpha target 1, beta target 1, beta first -> beta takes both.
  NvTegraGrTopology one;
  CHECK(nv_tegra_gr_topology(gm20b, counts(1, 2), &one) == 0);
  const NvTegraGrAlphaBeta ab1 = nv_tegra_gr_alpha_beta(one);
  for (uint32_t row = 0; row < kGrAlphaBetaRows; ++row) CHECK(ab1.alpha[row] == 0 && ab1.beta[row] == 3);
  // Two PPCs of one TPC each: row 16 (alpha target 1, beta target 1) gives PPC 0 to beta and PPC 1 to alpha.
  NvTegraGrChip two = gm20b;
  two.ppcs_per_gpc = 2;
  NvTegraGrCounts c = counts(1, 2);
  c.ppc_mask[0][0] = 1, c.ppc_mask[0][1] = 2;
  NvTegraGrTopology split;
  CHECK(nv_tegra_gr_topology(two, c, &split) == 0);
  const NvTegraGrAlphaBeta ab2 = nv_tegra_gr_alpha_beta(split);
  CHECK(ab2.beta[16] == 1 && ab2.alpha[16] == 2);
  uint32_t skip2[kGrSkipWords] = {};
  nv_tegra_gr_skip_table(split, skip2);
  CHECK(skip2[0] == 0);

  // GP10B: SM configuration in 16 words, TPC mask over two bits.
  const NvTegraGrChip gp10b = chip_of(Chip::Gp10b);
  NvTegraGrTopology p;
  CHECK(nv_tegra_gr_topology(gp10b, counts(1, 2), &p) == 0);
  const NvTegraGrSmConfig ps = nv_tegra_gr_sm_config(gp10b, p);
  CHECK(ps.dist[0] == 0x100 && ps.gpcs[0] == 0x100 && ps.gpc_count == kGrSmGpcWordsPascal && ps.dist_count == 1);
  CHECK(nv_tegra_gr_tpc_mask(gp10b, p) == 0x3);
  CHECK(nv_tegra_gr_zcull_tiles(gp10b, p) == 8);
  // Attribute buffer sizes: Kepler/Maxwell 0x20 * (attrib max + alpha max) * TPCs; GP10B the GP100 formula, 128-byte aligned.
  NvTegraGrTopology k;
  CHECK(nv_tegra_gr_topology(chip_of(Chip::Gk20a), counts(1, 1), &k) == 0);
  CHECK(nv_tegra_gr_attrib_bytes(chip_of(Chip::Gk20a), k) == 0x19980);
  CHECK(nv_tegra_gr_attrib_bytes(gm20b, one) == 0x20 * (0x600 + 0xc00) * 2);
  CHECK(nv_tegra_gr_attrib_bytes(gp10b, p) == 0x49880);
  // An empty topology is harmless.
  const NvTegraGrTopology empty;
  CHECK(nv_tegra_gr_zcull_ratio(empty) == 0 && nv_tegra_gr_rop_mapping(empty).ntpcv == 0);
}

}  // namespace

int main() {
  test_chips();
  test_row_offset();
  test_topology();
  test_words();
  if (g_failed) {
    printf("NvTegraGrMathTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("NvTegraGrMathTest: all passed\n");
  return 0;
}

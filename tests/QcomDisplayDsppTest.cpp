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

// The DSPP (DisplayMdpDpu.md 5.15) against a register model: the S31.32 to 18-bit coefficient conversion (sign, saturation), the
// CTM placement (term = input, +4 per output), the PCC write order and enable, the second-order terms only on PCC v4, the gamma
// packing (two 10-bit entries per word, C0 green, C1 blue, C2 red) and the GC write sequence with the swap and the rounding bit.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDspp.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kMdpLength = 0x200000;
static constexpr uint64_t kOne = uint64_t{1} << 32, kSign = uint64_t{1} << 63;

static void test_coefficients() {
  CHECK(pcc_coefficient_from_s31_32(kOne) == 0x8000);
  CHECK(pcc_coefficient_from_s31_32(kSign | (kOne / 2)) == 0x3c000);         // -0.5, two's complement in 18 bits
  CHECK(pcc_coefficient_from_s31_32(5 * kOne) == 0x1ffff);                   // saturates below 4.0
  CHECK(pcc_coefficient_from_s31_32(kSign | (5 * kOne)) == 0x20001);         // -(4 - 2^-15)
  CHECK(pcc_coefficient_from_s31_32(kSign) == 0);                            // -0
  const uint64_t ctm[9] = {kOne, kOne / 4, 0, 0, kOne, 0, 0, 0, kSign | kOne};
  const PccConfig c = pcc_from_ctm(ctm);
  CHECK(c.present == (1u << 1 | 1u << 2 | 1u << 3));
  CHECK(c.value[1][0] == 0x8000 && c.value[2][1] == 0x8000 && c.value[3][2] == 0x38000);
  CHECK(c.value[2][0] == 0x2000 && c.value[1][2] == 0);   // ctm[1]: output R, input G -> the G term of output R
}

static void test_pcc() {
  const Catalog& c = *find_catalog(4, 0);   // SDM845: PCC v4
  const DsppConfig& d = c.dspp[0];
  const uint32_t p = d.base + d.pcc_base;
  RegisterModel mdp("mdp", kMdpLength);
  Dspp dspp(mdp, d);
  const uint64_t ctm[9] = {kOne, kOne / 4, 0, 0, kOne, 0, 0, 0, kOne};
  CHECK(dspp.set_pcc(pcc_from_ctm(ctm)) == BlockError::None);
  CHECK(mdp.wrote_exactly({{p + 0x10, 0x8000}, {p + 0x14, 0}, {p + 0x18, 0}, {p + 0x1c, 0x2000}, {p + 0x20, 0x8000}, {p + 0x24, 0},
                           {p + 0x28, 0}, {p + 0x2c, 0}, {p + 0x30, 0x8000}, {p + 0x00, 1}}));
  // Constant and second-order terms (v4), masked to their fields.
  PccConfig full{};
  full.present = 1u << 0 | 1u << 8 | 1u << 10;
  full.value[0][1] = 0x12345;
  full.value[8][0] = 0xfffff;
  full.value[10][2] = 7;
  RegisterModel m2("mdp", kMdpLength);
  Dspp d2(m2, d);
  CHECK(d2.set_pcc(full) == BlockError::None);
  CHECK(m2.peek(p + 0x08) == 0x2345 && m2.peek(p + 0x64) == 0x3ffff && m2.peek(p + 0x7c + 8) == 7 && m2.writes().size() == 10);
  CHECK(d2.disable_pcc() == BlockError::None && m2.peek(p) == 0);
  // PCC before v4 has no RR/GG/BB; nothing to write is refused; a DSPP without a PCC.
  const Catalog& old = *find_catalog(3, 0);
  RegisterModel m3("mdp", kMdpLength);
  Dspp d3(m3, old.dspp[0]);
  CHECK(d3.set_pcc(full) == BlockError::BadArgument && d3.set_pcc(PccConfig{}) == BlockError::BadArgument && m3.writes().empty());
  full.present = 1u << 7;   // RGB exists on v1.7
  CHECK(d3.set_pcc(full) == BlockError::None);
  DsppConfig bare{};
  bare.base = 0x54000;
  Dspp none(m3, bare);
  CHECK(none.set_pcc(pcc_from_ctm(ctm)) == BlockError::NoSuchBlock && none.disable_pcc() == BlockError::NoSuchBlock);
  CHECK(none.disable_gc() == BlockError::NoSuchBlock);
}

static void test_gc() {
  std::vector<uint16_t> red(1024), green(1024), blue(1024);
  for (uint32_t i = 0; i < 1024; ++i) {
    red[i] = static_cast<uint16_t>(i * 64);
    green[i] = static_cast<uint16_t>(0xffff - i * 64);
    blue[i] = 0xffff;
  }
  std::vector<uint32_t> c0(512), c1(512), c2(512);
  using CV = ArrayView<const uint16_t>;
  using WV = ArrayView<uint32_t>;
  CHECK(gc_pack(CV(red.data(), 1024), CV(green.data(), 1024), CV(blue.data(), 1024), WV(c0.data(), 512), WV(c1.data(), 512), WV(c2.data(), 512)));
  CHECK(c2[0] == (0u | 1u << 16) && c2[511] == (1022u | 1023u << 16));
  CHECK(c0[0] == (0x3ffu | 0x3ffu << 16) && c0[1] == (1022u | 1021u << 16) && c1[3] == (0x3ffu | 0x3ffu << 16));   // 0xffff rounds and clamps to 0x3ff
  CHECK(!gc_pack(CV(red.data(), 1023), CV(green.data(), 1024), CV(blue.data(), 1024), WV(c0.data(), 512), WV(c1.data(), 512), WV(c2.data(), 512)));
  CHECK(!gc_pack(CV(red.data(), 1024), CV(green.data(), 1024), CV(blue.data(), 1024), WV(c0.data(), 511), WV(c1.data(), 512), WV(c2.data(), 512)));

  const Catalog& c = *find_catalog(4, 0);
  const DsppConfig& d = c.dspp[0];
  const uint32_t g = d.base + d.gc_base;
  RegisterModel mdp("mdp", kMdpLength);
  Dspp dspp(mdp, d);
  using RV = ArrayView<const uint32_t>;
  GcTables tables{RV(c0.data(), 512), RV(c1.data(), 512), RV(c2.data(), 512), false};
  CHECK(dspp.set_gc(tables) == BlockError::None);
  const auto w = mdp.writes();
  CHECK(w.size() == 3 + 1536 + 2);
  CHECK(w[0].offset == g + 0x08 && w[1].offset == g + 0x10 && w[2].offset == g + 0x18 && w[0].value == 0);
  CHECK(w[3].offset == g + 0x04 && w[3].value == c0[0] && w[4].offset == g + 0x0c && w[4].value == c1[0] && w[5].offset == g + 0x14 &&
        w[5].value == c2[0]);
  CHECK(w[3 + 1535].offset == g + 0x14 && w[3 + 1535].value == c2[511]);
  CHECK(w[w.size() - 2].offset == g + 0x1c && w[w.size() - 2].value == 1 && w.back().offset == g && w.back().value == 1);
  tables.round_8bit = true;
  CHECK(dspp.set_gc(tables) == BlockError::None && mdp.peek(g) == 3);
  CHECK(dspp.disable_gc() == BlockError::None && mdp.peek(g) == 0);
  RegisterModel bad("mdp", kMdpLength);
  Dspp refuse(bad, d);
  tables.c1 = RV(c1.data(), 511);
  CHECK(refuse.set_gc(tables) == BlockError::BadArgument && bad.writes().empty());
}

int main() {
  test_coefficients();
  test_pcc();
  test_gc();
  if (g_failed != 0) {
    printf("QcomDisplayDsppTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDsppTest: all passed\n");
  return 0;
}

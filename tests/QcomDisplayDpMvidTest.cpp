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

// The DP MVID / NVID computation (DisplayMdpDpu.Algorithms.md section 5): the companion's worked example, the expected values of
// an independent evaluation of the section-5 steps for every link rate and 4:2:0, the best rational approximation (convergent and
// semi-convergent cases, limits) and the rejected rates.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpMvid.hpp"

using namespace hardware::qcom_display;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static void test_best_rational() {
  uint64_t p = 0, q = 0;
  dp_best_rational(1350000, 148500, 65535, 65535, &p, &q);
  CHECK(p == 100 && q == 11);
  dp_best_rational(314159265, 100000000, 65535, 65535, &p, &q);   // pi: the limit stops the expansion
  CHECK(p == 65298 && q == 20785);
  dp_best_rational(3, 1, 65535, 65535, &p, &q);
  CHECK(p == 3 && q == 1);
  dp_best_rational(7, 0, 65535, 65535, &p, &q);   // no denominator: 1 / 0 (the loop never runs)
  CHECK(p == 1 && q == 0);
  dp_best_rational(100000, 1, 65535, 65535, &p, &q);   // above maxP: the semi-convergent clamps to 65535 / 1
  CHECK(p == 65535 && q == 1);
  dp_best_rational(1, 100000, 65535, 65535, &p, &q);   // below 1 / maxQ
  CHECK(p == 1 && q == 65535);
}

static void test_mvid() {
  DpMvid m{};
  // The companion's example: HBR, 148.5 MHz.
  CHECK(compute_dp_mvid(270'000, 148'500, false, &m) && m.mvid == 17985 && m.nvid == 32700);
  // HBR2 (NVID doubled), HBR3 (tripled), RBR (no scaling, nvid already 32400), HBR2 4:2:0 (MVID halved).
  CHECK(compute_dp_mvid(540'000, 533'250, false, &m) && m.mvid == 64385 && m.nvid == 65200);
  CHECK(compute_dp_mvid(810'000, 594'000, false, &m) && m.mvid == 72050 && m.nvid == 98250);
  CHECK(compute_dp_mvid(162'000, 25'175, false, &m) && m.mvid == 5035 && m.nvid == 32400);
  CHECK(compute_dp_mvid(540'000, 297'000, true, &m) && m.mvid == 18012 && m.nvid == 65500);
  // Other rates and bad input: nothing.
  m = {7, 9};
  CHECK(!compute_dp_mvid(324'000, 148'500, false, &m) && m.mvid == 7 && m.nvid == 9);
  CHECK(!compute_dp_mvid(270'000, 0, false, &m) && !compute_dp_mvid(270'000, 148'500, false, nullptr));
}

int main() {
  test_best_rational();
  test_mvid();
  if (g_failed) {
    printf("QcomDisplayDpMvidTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDpMvidTest: all passed\n");
  return 0;
}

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

// RC6 and power gating of docs/Hardware/Intel/Gen12XeLP.md section 15.2 (M2), against the GT model: every value of steps 1 to 4, DG1's
// power gating without the video-box gates, the GuC form, the disable order, failures.
#include <stdio.h>
#include "FakeIntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPower.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::Platform;

static int g_failed = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

static XeLpTopology topology(uint8_t video) {
  XeLpTopology t;
  t.slice_mask = 1, t.dss_mask = 0x3f, t.eus_per_dss = 16, t.eu_mask = 0xFFFF, t.video = video, t.video_enhance = 1;
  return t;
}

static void test_enable(Platform platform, uint8_t video, uint32_t pg_expected) {
  drivertest::FakeIntelXeLpGt gt(platform);
  hardware::intel_mem::IntelMemRc6 rc6(gt.rig.uncore, nullptr, rc6_config(topology(video), false));
  CHECK(enable_rc6(gt.rig.uncore, rc6, false) == MemStatus::Ok);
  // Step 1 (time values in 1.28 us units).
  CHECK(gt.regs.peek(0xa09c) == ((54u << 16) | 85) && gt.regs.peek(0xa0a0) == 150 && gt.regs.peek(0xa0a8) == 125000);
  CHECK(gt.regs.peek(0xa0ac) == 25 && gt.regs.peek(0xa0b0) == 0 && gt.regs.peek(0xa0b8) == 50000 && gt.regs.peek(0xc3e4) == 10);
  const uint32_t bases[] = {0x2000, 0x22000, 0x1c8000};
  for (uint32_t b : bases) CHECK(gt.regs.peek(b + 0x54) == 10);
  if (video & 1) CHECK(gt.regs.peek(0x1c0000 + 0x54) == 10);
  if (video & 4) CHECK(gt.regs.peek(0x1d0000 + 0x54) == 10);
  // Step 2.
  CHECK(gt.regs.peek(0xa0c4) == 60 && gt.regs.peek(0xa0c8) == 60);
  // Step 3: hardware enable, RC6 enable, evaluation mode 1 (timeout) in the field at bit 27.
  CHECK(gt.regs.peek(0xa090) == ((1u << 31) | (1u << 18) | (1u << 27)));
  // Step 4.
  if (gt.regs.peek(0xa210) != pg_expected) fprintf(stderr, "  PG_ENABLE 0x%x, expected 0x%x\n", (uint32_t)gt.regs.peek(0xa210), pg_expected);
  CHECK(gt.regs.peek(0xa210) == pg_expected);
  // RC_CONTROL written 0 before the values, the enable after them.
  const auto rc = gt.regs.writes_to(0xa090);
  CHECK(rc.size() >= 2 && rc.front() == 0);
  CHECK(gt.regs.wrote_in_order({{0xc3e4, 10}, {0xa090, 0}, {0xa09c, (54u << 16) | 85}, {0xa0b8, 50000}, {0xa090, rc.back()}}));
  CHECK(gt.regs.violations().empty());
}

static void test_guc_and_disable() {
  // The GuC controls RC6: RC_CONTROL = bit 18 only, no GuC max idle write.
  drivertest::FakeIntelXeLpGt gt(Platform::AlderLake);
  hardware::intel_mem::IntelMemRc6 rc6(gt.rig.uncore, nullptr, rc6_config(topology(5), true));
  CHECK(enable_rc6(gt.rig.uncore, rc6, true) == MemStatus::Ok);
  CHECK(gt.regs.peek(0xa090) == (1u << 18) && gt.regs.writes_to(0xc3e4).empty());
  // Disable: PG_ENABLE, RC_CONTROL, RC_STATE in that order.
  gt.regs.clear_log();
  CHECK(disable_rc6(gt.rig.uncore) == MemStatus::Ok);
  CHECK(gt.regs.wrote_exactly({{0xa210, 0}, {0xa090, 0}, {0xa094, 0}}));
  // Dead device.
  drivertest::FakeIntelXeLpGt dead(Platform::TigerLake);
  hardware::intel_mem::IntelMemRc6 rd(dead.rig.uncore, nullptr, rc6_config(topology(5), false));
  dead.regs.set_dead(true);
  CHECK(enable_rc6(dead.rig.uncore, rd, false) != MemStatus::Ok);
  CHECK(disable_rc6(dead.rig.uncore) != MemStatus::Ok);
  // A well that never wakes: nothing written.
  drivertest::FakeIntelXeLpGt nw(Platform::TigerLake);
  hardware::intel_mem::IntelMemRc6 rn(nw.rig.uncore, nullptr, rc6_config(topology(5), false));
  nw.rig.gt.well(0xa188).mode = drivertest::FakeIntelMemGt::Mode::Never;
  CHECK(enable_rc6(nw.rig.uncore, rn, false) == MemStatus::NoWake && nw.regs.writes_to(0xa090).empty());
  // The configuration follows the fuses.
  const hardware::intel_mem::Rc6Config c = rc6_config(topology(1), false);
  CHECK(c.engines.video == 1 && c.engines.video_enhance == 1 && c.engines.render == 1 && c.engines.copy == 1 && !c.guc_controls && !c.xe_flavour);
}

int main() {
  // TGL with VCS0 and VCS2: render, media, media sampler, HCP/MFX of box 0 (bits 3, 4) and box 2 (bits 7, 8).
  test_enable(Platform::TigerLake, 0x5, 0x7u | (3u << 3) | (3u << 7));
  // VCS2 fused off.
  test_enable(Platform::TigerLake, 0x1, 0x7u | (3u << 3));
  // DG1: no video-box gates (15.2 step 4, 16.5).
  test_enable(Platform::Dg1, 0x5, 0x7u);
  test_guc_and_disable();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpPowerTest: all passed\n");
  return 0;
}

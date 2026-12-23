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

// The DG2 Synopsys PHY's PSR lane power state (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.6.4) against a register model:
// SNPS_PHY_TX_REQ of each lane gets 2 or 3 in [31:30] and keeps its other bits; ports without a Synopsys PHY are refused.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklSnpsPhy.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_for(uint16_t id, uint8_t version) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, 0, Stepping{}, &info);
  CHECK(ok);
  return info;
}

void test_psr_lane_power() {
  const DisplayInfo dg2 = info_for(0x56A0, 13);
  RegisterModel r("snps", 0x200000);
  for (uint32_t lane = 0; lane < 4; ++lane) {
    CHECK(snps_phy_tx_req(lane, 1) == phy::SnpsPhyTxReq(1) + 0x10 * lane);
    r.poke(snps_phy_tx_req(lane, 1), 0x1234u | 1u << 30);
  }
  CHECK(snps_set_psr_lane_power(r, dg2, kPortB, true));
  for (uint32_t lane = 0; lane < 4; ++lane) CHECK(r.peek(snps_phy_tx_req(lane, 1)) == (0x1234u | 2u << 30));
  CHECK(snps_set_psr_lane_power(r, dg2, kPortB, false));
  for (uint32_t lane = 0; lane < 4; ++lane) CHECK(r.peek(snps_phy_tx_req(lane, 1)) == (0x1234u | 3u << 30));
  CHECK(snps_set_psr_lane_power(r, dg2, kPortA, true));
  CHECK(r.peek(0x168200) == 2u << 30 && r.peek(0x168230) == 2u << 30);
  // Not a Synopsys port: nothing written.
  r.clear_log();
  CHECK(!snps_set_psr_lane_power(r, info_for(0x9A49, 12), kPortA, true));
  CHECK(!snps_set_psr_lane_power(r, info_for(0x7D41, 14), kPortA, true));
  CHECK(!snps_set_psr_lane_power(r, dg2, kPortI, true));
  CHECK(r.write_count() == 0);
}

}  // namespace

int main() {
  test_psr_lane_power();
  if (g_failed) {
    printf("IntelDisplaySklSnpsPhyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklSnpsPhyTest: all passed\n");
  return 0;
}

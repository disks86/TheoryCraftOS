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

// The R600/R700 PCIe link (R600R700/AmdR600Pcie, docs/Hardware/AMD/R600R700.md 15.4) against a register model with a PCIe port
// behind PCIE_PORT_INDEX/DATA: every skip condition, the R6xx switch on RV670-class and other chips (renegotiation, de-emphasis stop,
// speed-control bits, the 16-bit Link Control 2 write through the configuration mirror, training or override bit, the strap), the
// R7xx switch (upconfigure support, the failed-count pulse), an upstream port without gen 2, and the lane-count change.
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Pcie.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kWidth = 0xA2, kSpeed = 0xA4, kTraining = 0xA1;
constexpr uint32_t kEverSent = 1u << 23, kSupports = 1u << 24;

struct Board {
  FakeDriverTime time;
  RegisterModel bar{"bar2", 0x10000};
  AmdR600Chip chip;
  AmdR600Mmio mmio;
  std::map<uint32_t, uint32_t> port;
  std::map<uint32_t, std::vector<uint32_t>> port_writes;
  uint32_t index = 0;
  explicit Board(const AmdR600Chip& c) : chip(c), mmio(bar, chip, time) {
    bar.define(0x38).on_write([this](uint64_t v) { index = static_cast<uint32_t>(v); });
    bar.define(0x3C).on_read([this](uint64_t) { return uint64_t{port[index]}; }).on_write([this](uint64_t v) {
      port[index] = static_cast<uint32_t>(v);
      port_writes[index].push_back(static_cast<uint32_t>(v));
    });
    bar.define(kLinkCntl2Mirror).width(2);
  }
};

void test_skips() {
  const AmdR600PcieBus fast{true}, slow{false};
  Board igp(AmdR600Chip::for_tests(Family::RS780, 0x9610, true, false, false));
  CHECK(enable_pcie_gen2(igp.mmio, fast) == AmdR600Gen2Result::Skipped && igp.port_writes.empty());
  Board agp(AmdR600Chip::for_tests(Family::RV670, 0x9501, false, true, false));
  CHECK(enable_pcie_gen2(agp.mmio, fast) == AmdR600Gen2Result::Skipped);
  Board r600(AmdR600Chip::for_tests(Family::R600, 0x9400));
  CHECK(enable_pcie_gen2(r600.mmio, fast) == AmdR600Gen2Result::Skipped && r600.port_writes.empty());
  Board noslot(AmdR600Chip::for_tests(Family::RV770, 0x9440));
  CHECK(enable_pcie_gen2(noslot.mmio, slow) == AmdR600Gen2Result::Skipped && noslot.port_writes.empty());
  Board x2(AmdR600Chip::for_tests(Family::RV770, 0x9441));   // HD 4870 X2
  if (x2.chip.dual_gpu_board()) CHECK(enable_pcie_gen2(x2.mmio, fast) == AmdR600Gen2Result::Skipped);
  Board already(AmdR600Chip::for_tests(Family::RV610, 0x94C1));
  already.port[kSpeed] = 1u << 11;
  CHECK(enable_pcie_gen2(already.mmio, fast) == AmdR600Gen2Result::AlreadyGen2 && already.port_writes.empty());
  CHECK(gen2_result_name(AmdR600Gen2Result::Deemphasis)[0] != 0);
}

void test_r6xx_rv670_class() {
  const AmdR600PcieBus fast{true};
  // Renegotiation supported, current width x8 (read-back code 4): the request repeats the width.
  Board b(AmdR600Chip::for_tests(Family::RV670, 0x9501));
  b.port[kWidth] = (1u << 13) | (1u << 9) | (4u << 4) | (1u << 7) | 0x6;
  b.port[kSpeed] = kEverSent | kSupports | (1u << 6) | (3u << 14) | (1u << 1);
  b.port[kTraining] = (1u << 6) | 1u;
  b.bar.poke(kLinkCntl2Mirror, 0x0001);
  b.bar.poke(kGen2ExtraRegister, 0x1);
  CHECK(enable_pcie_gen2(b.mmio, fast) == AmdR600Gen2Result::Switched);
  CHECK(b.port_writes[kWidth].front() == ((1u << 9) | (4u << 4) | 0x4 | (1u << 8) | (1u << 10)));
  const uint32_t speed4 = kEverSent | kSupports | (1u << 1) | (3u << 8) | (1u << 5);
  CHECK(b.port_writes[kSpeed].front() == speed4);
  CHECK(b.bar.peek(kGen2ExtraRegister) == 0x9);
  CHECK(b.bar.writes_to(r6::kMmCfgregsCntl) == std::vector<uint64_t>({0x8, 0, 0x8, 0}));
  CHECK(b.bar.writes_to(kLinkCntl2Mirror) == std::vector<uint64_t>({0x0002}));
  CHECK(b.port[kTraining] == 1u);                      // LC_POINT_7_PLUS_EN cleared
  CHECK(b.port[kSpeed] == (speed4 | 1u));              // override left alone on this class, strap set
  // De-emphasis: stop before the speed bits.
  Board d(AmdR600Chip::for_tests(Family::RV635, 0x9598));
  d.port[kSpeed] = kEverSent | kSupports;
  d.bar.poke(kLinkCntl2Mirror, 1u << 6);
  CHECK(enable_pcie_gen2(d.mmio, fast) == AmdR600Gen2Result::Deemphasis && d.port_writes[kSpeed].empty());
  // Without renegotiation support: up-configuration forbidden in step 1.
  Board n(AmdR600Chip::for_tests(Family::RV620, 0x95C0));
  n.port[kWidth] = 0x3;
  n.port[kSpeed] = kEverSent | kSupports;
  CHECK(enable_pcie_gen2(n.mmio, fast) == AmdR600Gen2Result::Switched && n.port_writes[kWidth].front() == (0x3u | (1u << 13)));
  // The other side does not support gen 2.
  Board o(AmdR600Chip::for_tests(Family::RV670, 0x9501));
  o.port[kSpeed] = kEverSent;
  CHECK(enable_pcie_gen2(o.mmio, fast) == AmdR600Gen2Result::OtherSideNoGen2 && (o.port[kWidth] & (1u << 13)) != 0);
}

void test_r6xx_other() {
  Board b(AmdR600Chip::for_tests(Family::RV630, 0x9589));
  b.port[kWidth] = 1u << 9;
  b.port[kSpeed] = kEverSent | kSupports | (1u << 1);
  b.port[kTraining] = 1u << 6;
  CHECK(enable_pcie_gen2(b.mmio, AmdR600PcieBus{true}) == AmdR600Gen2Result::Switched);
  CHECK(b.port_writes[kWidth].empty());                              // step 1 only on RV670/RV620/RV635
  CHECK(b.bar.writes_to(r6::kMmCfgregsCntl) == std::vector<uint64_t>({0x8, 0}));   // no de-emphasis read
  CHECK(b.port[kTraining] == (1u << 6) && (b.port[kSpeed] & (1u << 1)) == 0 && (b.port[kSpeed] & 1u) == 1u);
}

void test_r7xx() {
  Board b(AmdR600Chip::for_tests(Family::RV730, 0x9490));
  b.port[kWidth] = (1u << 9) | (6u << 4) | (1u << 7);
  b.port[kSpeed] = kEverSent | kSupports | (1u << 1);
  b.bar.poke(kLinkCntl2Mirror, 0xFFF1);
  CHECK(enable_pcie_gen2(b.mmio, AmdR600PcieBus{true}) == AmdR600Gen2Result::Switched);
  CHECK(b.port_writes[kWidth].front() == ((1u << 9) | (6u << 4) | 0x6 | (1u << 8) | (1u << 10) | (1u << 12)));
  CHECK(b.bar.writes_to(kLinkCntl2Mirror) == std::vector<uint64_t>({0xFFF2}));
  const uint32_t base = kEverSent | kSupports;
  CHECK(b.port_writes[kSpeed] == std::vector<uint32_t>({base, base | (1u << 21), base, base | 1u}));
  CHECK(b.bar.peek(kGen2ExtraRegister) == 0x8);
  Board o(AmdR600Chip::for_tests(Family::RV770, 0x9440));
  o.port[kSpeed] = kSupports;
  CHECK(enable_pcie_gen2(o.mmio, AmdR600PcieBus{true}) == AmdR600Gen2Result::OtherSideNoGen2);
  CHECK((o.port[kWidth] & (1u << 13)) != 0 && o.bar.writes_to(kLinkCntl2Mirror).empty());
}

void test_lanes() {
  uint32_t code = 0;
  const uint32_t lanes[] = {0, 1, 2, 4, 8, 12, 16};
  for (uint32_t i = 0; i < 7; ++i) CHECK(lane_code(lanes[i], &code) && code == i);
  CHECK(!lane_code(3, &code) && !lane_code(32, &code));
  Board b(AmdR600Chip::for_tests(Family::RV770, 0x9440));
  b.port[kWidth] = (6u << 4) | (1u << 13) | (1u << 10) | 0x6;
  CHECK(pcie_lanes(b.mmio) == 16);
  CHECK(set_pcie_lanes(b.mmio, 8) == AmdR600LaneResult::Changed);
  CHECK(b.port[kWidth] == ((6u << 4) | 0x4 | (1u << 8) | (1u << 7)));
  CHECK(set_pcie_lanes(b.mmio, 5) == AmdR600LaneResult::BadCount);
  b.port[kWidth] = 7u << 4;
  CHECK(pcie_lanes(b.mmio) == 0);
  Board igp(AmdR600Chip::for_tests(Family::RS880, 0x9710, true, false, false));
  CHECK(set_pcie_lanes(igp.mmio, 4) == AmdR600LaneResult::Skipped && igp.port_writes.empty());
}

}  // namespace

int main() {
  test_skips();
  test_r6xx_rv670_class();
  test_r6xx_other();
  test_r7xx();
  test_lanes();
  if (g_failed) {
    printf("AmdR600PcieTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600PcieTest: all passed\n");
  return 0;
}

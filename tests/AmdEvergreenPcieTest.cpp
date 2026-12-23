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

// PCIe gen 2 (docs/Hardware/AMD/EvergreenNorthernIslands.md 15.4), ASPM (15.5) and the temperature read-out (15.6) against the register
// model with the PCIE port, PIF PHY and Trinity SMC index pairs modelled as separate stores.
#include <stdint.h>
#include <stdio.h>
#include "FakeAmdEvergreenGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPcie.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenGpu;
using drivertest::FakeIndexPair;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kCypress = 0x6898, kHemlock = 0x689C, kJuniper = 0x68B8, kBarts = 0x6738, kSumo = 0x9640, kAruba = 0x9900,
                   kCayman = 0x6718;
constexpr uint32_t kSpeed = 0xA4, kWidth = 0xA2, kLcCntl = 0xA0;

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

struct Board {
  explicit Board(uint16_t device) : gpu(chip(device)), port(gpu.mmio, 0x38, 0x3C), phy0(gpu.mmio, 0x8, 0xC), phy1(gpu.mmio, 0x10, 0x14),
                                    smc(gpu.mmio, 0x200, 0x204) {}
  FakeAmdEvergreenGpu gpu;
  FakeIndexPair port, phy0, phy1, smc;
};

PcieLinkFacts gen2_bridge() {
  PcieLinkFacts f;
  f.bridge_5gt = true;
  return f;
}

void gen2() {
  {
    Board b(kSumo);
    CHECK(enable_pcie_gen2(b.gpu.hw, gen2_bridge()) == PcieGen2Result::Skipped && b.gpu.mmio.write_count() == 0);
  }
  for (int variant = 0; variant < 4; ++variant) {
    Board b(variant == 0 ? kHemlock : kCypress);
    PcieLinkFacts f = gen2_bridge();
    if (variant == 1) f.pcie = false;
    if (variant == 2) f.gen2_disabled = true;
    if (variant == 3) f.bridge_5gt = false;
    CHECK(enable_pcie_gen2(b.gpu.hw, f) == PcieGen2Result::Skipped && b.gpu.mmio.write_count() == 0);
  }
  {
    Board b(kCypress);
    PcieLinkFacts f;
    f.bridge_8gt = true;
    b.port.set(kSpeed, 1u << 11);
    CHECK(enable_pcie_gen2(b.gpu.hw, f) == PcieGen2Result::AlreadyGen2 && b.port.writes(kSpeed) == 0 && b.port.writes(kWidth) == 0);
  }
  {
    Board b(kCypress);
    b.port.set(kSpeed, (1u << 23) | (1u << 1) | (1u << 8));
    b.port.set(kWidth, (1u << 13) | 6);
    CHECK(enable_pcie_gen2(b.gpu.hw, gen2_bridge()) == PcieGen2Result::Enabled);
    CHECK(b.port.get(kWidth) == 6);
    CHECK(b.port.get(kSpeed) == ((1u << 23) | (1u << 8) | 1u) && b.port.writes(kSpeed) == 4);
  }
  {
    Board b(kBarts);
    b.port.set(kSpeed, 1u << 24);
    CHECK(enable_pcie_gen2(b.gpu.hw, gen2_bridge()) == PcieGen2Result::Enabled && (b.port.get(kSpeed) & 1));
  }
  {
    Board b(kCypress);
    b.port.set(kWidth, 6);
    CHECK(enable_pcie_gen2(b.gpu.hw, gen2_bridge()) == PcieGen2Result::UpconfigureDisabled);
    CHECK(b.port.get(kWidth) == ((1u << 13) | 6) && b.port.writes(kSpeed) == 0);
  }
  CHECK(pcie_gen2_result_name(PcieGen2Result::Enabled)[0] != 0);
}

void aspm() {
  {
    Board b(kCypress);
    PcieLinkFacts f;
    f.aspm_disabled = true;
    CHECK(!program_aspm(b.gpu.hw, f) && b.gpu.mmio.write_count() == 0);
    f.aspm_disabled = false;
    f.pcie = false;
    CHECK(!program_aspm(b.gpu.hw, f) && b.gpu.mmio.write_count() == 0);
  }
  {
    // Cypress: no L0s, L1 inactivity 8 and PMI_TO_L1_DIS; PLL power states 7, no ramp-up time, no LS2 exit time.
    Board b(kCypress);
    b.port.set(kLcCntl, (0xFu << 8) | (0xFu << 12) | 1);
    b.phy0.set(0x12, 0xFFFFFFFF);
    CHECK(program_aspm(b.gpu.hw, PcieLinkFacts{}));
    CHECK(b.phy0.get(0x11) == (1u << 25) && b.phy1.get(0x11) == (1u << 25));
    CHECK(b.port.get(kLcCntl) == ((8u << 12) | (1u << 16) | 1));
    const uint32_t states = (7u << 10) | (7u << 7);
    CHECK(b.phy0.get(0x12) == 0xFFFFFFFFu);   // other bits kept, ramp-up untouched
    CHECK(b.phy0.get(0x13) == states && b.phy1.get(0x12) == states && b.phy1.get(0x13) == states);
    CHECK(b.phy0.writes(0x10) == 0 && b.phy1.writes(0x10) == 0);
    CHECK(b.port.get(kWidth) == (3u << 21));
    // A second run changes nothing and writes nothing.
    b.gpu.mmio.clear_log();
    const uint32_t lc_writes = b.port.writes(kLcCntl);
    CHECK(program_aspm(b.gpu.hw, PcieLinkFacts{}));
    // (0x12 of PHY0 already had every bit set, so it was never written; 0x13 once, by the first run.)
    CHECK(b.port.writes(kLcCntl) == lc_writes && b.phy0.writes(0x12) == 0 && b.phy0.writes(0x13) == 1);
  }
  for (uint16_t device : {kBarts, kCayman}) {
    // Barts and later: L0s 7, L1 7, no PMI bit; ramp-up time 4 and LS2 exit time 1.
    Board b(device);
    CHECK(program_aspm(b.gpu.hw, PcieLinkFacts{}));
    CHECK(b.port.get(kLcCntl) == ((7u << 8) | (7u << 12)));
    const uint32_t states = (7u << 10) | (7u << 7) | (4u << 24);
    CHECK(b.phy0.get(0x12) == states && b.phy0.get(0x13) == states && b.phy1.get(0x12) == states && b.phy1.get(0x13) == states);
    CHECK(b.phy0.get(0x10) == (1u << 17) && b.phy1.get(0x10) == (1u << 17));
  }
  {
    // An IGP: MULTI_PIF cleared; Sumo has no L0s.
    Board b(kSumo);
    b.phy0.set(0x11, 0xFFFFFFFF);
    b.phy1.set(0x11, 1u << 25);
    CHECK(program_aspm(b.gpu.hw, PcieLinkFacts{}));
    CHECK(b.phy0.get(0x11) == (0xFFFFFFFFu & ~(1u << 25)) && b.phy1.get(0x11) == 0);
    CHECK(((b.port.get(kLcCntl) >> 8) & 0xF) == 0);
  }
}

void temperature() {
  {
    Board b(kJuniper);
    b.gpu.mmio.poke(0x72C, (0x1F0u << 5) | 0xC01F);   // TOFFSET -16 (bit 8 set), other bits set too
    b.gpu.mmio.poke(0x760, 100 | 0xFC00);
    CHECK(read_temperature_millicelsius(b.gpu.hw) == 34000);
    b.gpu.mmio.poke(0x72C, 5u << 5);
    b.gpu.mmio.poke(0x760, 101);
    CHECK(read_temperature_millicelsius(b.gpu.hw) == 55000);
  }
  for (uint16_t device : {kCypress, kBarts, kCayman, kHemlock}) {
    Board b(device);
    b.gpu.mmio.poke(0x740, (0x400u << 16) | 0x1234);
    CHECK(read_temperature_millicelsius(b.gpu.hw) == -128000);
    b.gpu.mmio.poke(0x740, 0x200u << 16);
    CHECK(read_temperature_millicelsius(b.gpu.hw) == 127500);
    b.gpu.mmio.poke(0x740, 0x1F0u << 16);   // bit 8 set: -16 half degrees
    CHECK(read_temperature_millicelsius(b.gpu.hw) == -8000);
    b.gpu.mmio.poke(0x740, (0x5Bu << 16) | (1u << 27));
    CHECK(read_temperature_millicelsius(b.gpu.hw) == 45500);
  }
  {
    Board b(kSumo);
    b.gpu.mmio.poke(0x678, 0x175);
    CHECK(read_temperature_millicelsius(b.gpu.hw) == 68000);
    b.gpu.mmio.poke(0x678, 0x10);
    CHECK(read_temperature_millicelsius(b.gpu.hw) == -33000);
  }
  {
    Board b(kAruba);
    b.smc.set(0x1F390, 0xF800 | 680);
    CHECK(read_temperature_millicelsius(b.gpu.hw) == 36000);
    b.smc.set(0x1F390, 687);   // 85.875: the read-out keeps whole degrees
    CHECK(read_temperature_millicelsius(b.gpu.hw) == 36000);
  }
}

}  // namespace

int main() {
  gen2();
  aspm();
  temperature();
  if (g_failed) {
    printf("AmdEvergreenPcieTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenPcieTest: all passed\n");
  return 0;
}

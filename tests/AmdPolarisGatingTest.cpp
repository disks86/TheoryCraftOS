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

// Host test of the direct system clock gating of docs/Hardware/AMD/VolcanicIslandsPolaris.md 15.4 with the 15.1 defaults: every register
// and bit for Fiji, Carrizo and Stoney, gating and ungating, the "write only if the value changes" rule, other bits kept, and the chips
// that gate through the SMC or not at all.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <vector>
#include "FakeAmdPolarisGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisClockGating.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSdma.hpp"

using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisGpu;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMc[] = {reg::kMcHubMiscHubCg, reg::kMcHubMiscSipCg, reg::kMcHubMiscVmCg,  reg::kMcXpbClkGat, reg::kAtcMiscCg,
                            reg::kMcCitfMiscWrCg, reg::kMcCitfMiscRdCg, reg::kMcCitfMiscVmCg, reg::kVmL2Cg};
constexpr uint32_t kBifBits = (1u << 16) | (1u << 18) | (1u << 19);

// The data registers the sequences write (the indirect pairs' data registers included).
std::vector<uint32_t> targets() {
  std::vector<uint32_t> t = {reg::kHdpHostPathCntl, reg::kHdpMemPowerLs, kDrmLightSleep, reg::kPcieData, reg::kSmcIndData11,
                             reg::kMp0pubIndData, reg::kSdma0ClkCtrl, reg::kSdma0ClkCtrl + 0x200, reg::kSdma0PowerCntl,
                             reg::kSdma0PowerCntl + 0x200};
  for (const uint32_t r : kMc) t.push_back(r);
  return t;
}
uint64_t target_writes(FakeAmdPolarisGpu& gpu) {
  uint64_t n = 0;
  for (const uint32_t r : targets()) n += gpu.writes_to(r).size();
  return n;
}

void test_tables() {
  CHECK_EQ(direct_system_gates(Chip::Fiji), 0x1EF);   // all but DRM LS
  CHECK_EQ(default_system_gates(Chip::Fiji), 0x1EF);
  CHECK_EQ(direct_system_gates(Chip::Carrizo), 0x197);
  CHECK_EQ(default_system_gates(Chip::Carrizo), 0x187);   // DRM LS has a sequence, but is not a default
  CHECK_EQ(direct_system_gates(Chip::Stoney), direct_system_gates(Chip::Carrizo));
  for (const Chip chip : {Chip::Topaz, Chip::Tonga, Chip::Polaris10, Chip::Polaris11, Chip::Polaris12, Chip::VegaM}) {
    CHECK_EQ(direct_system_gates(chip), 0);
    CHECK_EQ(default_system_gates(chip), 0);
  }
  CHECK(strcmp(system_gate_name(SystemGate::SdmaLs), "SDMA LS") == 0);
}

void test_fiji() {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Fiji));
  // Bits outside the sequences are kept.
  gpu.set_space(reg::kPcieIndex, reg::kPcieCntl2, 0x1);
  gpu.poke(reg::kHdpHostPathCntl, (1u << 23) | 0x5);
  gpu.poke(reg::kHdpMemPowerLs, 0x10);
  gpu.set_smc(reg::kCgttRomClkCtrl0, 0xC0000100);
  for (const uint32_t r : kMc) gpu.poke(r, 0x3F);
  gpu.poke(reg::kSdma0ClkCtrl, 0xFF000100);
  gpu.poke(reg::kSdma0ClkCtrl + 0x200, 0xFF000100);
  CHECK_EQ(set_system_gating(access, default_system_gates(Chip::Fiji), true), 0x1EF);
  CHECK_EQ(gpu.space(reg::kPcieIndex, reg::kPcieCntl2), 0x1 | kBifBits);
  CHECK_EQ(gpu.peek(reg::kHdpHostPathCntl), 0x5);
  CHECK_EQ(gpu.peek(reg::kHdpMemPowerLs), 0x11);
  CHECK_EQ(gpu.smc(reg::kCgttRomClkCtrl0), 0x100);
  for (const uint32_t r : kMc) CHECK_EQ(gpu.peek(r), 0x3Fu | (1u << 18) | (1u << 19));
  for (uint32_t e = 0; e < 2; ++e) {
    CHECK_EQ(gpu.peek(reg::kSdma0ClkCtrl + e * 0x200), 0x100);
    CHECK_EQ(gpu.peek(reg::kSdma0PowerCntl + e * 0x200), 1u << 8);
  }
  CHECK(gpu.writes_to(kDrmLightSleep).empty());
  // Again: nothing changes, nothing is written.
  gpu.clear_log();
  CHECK_EQ(set_system_gating(access, default_system_gates(Chip::Fiji), true), 0x1EF);
  CHECK_EQ(target_writes(gpu), 0);
  // Ungate: every bit back.
  CHECK_EQ(set_system_gating(access, default_system_gates(Chip::Fiji), false), 0x1EF);
  CHECK_EQ(gpu.space(reg::kPcieIndex, reg::kPcieCntl2), 0x1);
  CHECK_EQ(gpu.peek(reg::kHdpHostPathCntl), (1u << 23) | 0x5);
  CHECK_EQ(gpu.peek(reg::kHdpMemPowerLs), 0x10);
  CHECK_EQ(gpu.smc(reg::kCgttRomClkCtrl0), 0xC0000100);
  for (const uint32_t r : kMc) CHECK_EQ(gpu.peek(r), 0x3F);
  for (uint32_t e = 0; e < 2; ++e) {
    CHECK_EQ(gpu.peek(reg::kSdma0ClkCtrl + e * 0x200), 0xFF000100);
    CHECK_EQ(gpu.peek(reg::kSdma0PowerCntl + e * 0x200), 0);
  }
  // MC light sleep alone touches only MEM_LS_ENABLE; DRM LS is not a Fiji sequence.
  CHECK_EQ(set_system_gating(access, system_gate_bit(SystemGate::McLs) | system_gate_bit(SystemGate::DrmLs), true),
           system_gate_bit(SystemGate::McLs));
  for (const uint32_t r : kMc) CHECK_EQ(gpu.peek(r), 0x3Fu | (1u << 19));
  CHECK(gpu.writes_to(kDrmLightSleep).empty());
}

void test_apus() {
  for (const Chip chip : {Chip::Carrizo, Chip::Stoney}) {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu(true);
    AmdPolarisAccess access(gpu, time, chip_info(chip));
    gpu.poke(reg::kSdma0ClkCtrl + 0x200, 0xFF000000);
    gpu.poke(kDrmLightSleep, 0x40);
    CHECK_EQ(set_system_gating(access, direct_system_gates(chip), true), 0x197);
    CHECK_EQ(gpu.space(reg::kPcieIndex, reg::kPcieCntl2), kBifBits);
    CHECK_EQ(gpu.peek(kDrmLightSleep), 0x41);
    CHECK_EQ(gpu.peek(reg::kSdma0PowerCntl), 1u << 8);
    for (const uint32_t r : kMc) CHECK(gpu.writes_to(r).empty());   // no MC sequence on the APUs
    CHECK(gpu.writes_to(reg::kMp0pubIndData).empty());             // no ROM sequence
    // Stoney has one SDMA engine: the second engine's registers are not touched.
    if (chip == Chip::Stoney) {
      CHECK(gpu.writes_to(reg::kSdma0ClkCtrl + 0x200).empty());
      CHECK(gpu.writes_to(reg::kSdma0PowerCntl + 0x200).empty());
    } else {
      CHECK_EQ(gpu.peek(reg::kSdma0ClkCtrl + 0x200), 0);
      CHECK_EQ(gpu.peek(reg::kSdma0PowerCntl + 0x200), 1u << 8);
    }
    CHECK_EQ(set_system_gating(access, direct_system_gates(chip), false), 0x197);
    CHECK_EQ(gpu.peek(kDrmLightSleep), 0x40);
    CHECK_EQ(gpu.peek(reg::kSdma0ClkCtrl), 0xFF000000);
  }
}

void test_other_chips() {
  for (const Chip chip : {Chip::Topaz, Chip::Tonga, Chip::Polaris10, Chip::VegaM}) {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    AmdPolarisAccess access(gpu, time, chip_info(chip));
    CHECK_EQ(set_system_gating(access, 0x1FF, true), 0);
    CHECK(gpu.writes().empty());
  }
}

}  // namespace

int main() {
  test_tables();
  test_fiji();
  test_apus();
  test_other_chips();
  if (g_failed) {
    printf("AmdPolarisGatingTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisGatingTest: all passed\n");
  return 0;
}

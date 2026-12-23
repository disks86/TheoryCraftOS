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

// Host test of the GFX8 steps before the engines (docs/Hardware/AMD/VolcanicIslandsPolaris.md 7.0, 7.1, 7.2 steps 1 and 2, 7.8, 16.1)
// against tests/FakeAmdPolarisGpu.hpp: the disabled-ROM read with its save and restore, the reset decision, the board quirks, the common
// block and the memory-controller address map with its idle-wait failures.
#include <stdio.h>
#include <string.h>
#include "FakeAmdPolarisGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisEarly.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGmc.hpp"

using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

Identity id_of(uint16_t device, uint8_t revision, uint16_t sub_vendor, uint16_t sub_device) {
  Identity id;
  if (!identify(kAmdVendorId, device, revision, sub_vendor, sub_device, &id)) return Identity{};
  return id;
}

// The value a register had at the moment of a later write to another register: the last write to `index` before position `until`.
uint32_t value_before(const std::vector<FakeAmdPolarisGpu::Write>& writes, uint64_t until, uint32_t index, uint32_t initial) {
  uint32_t value = initial;
  for (uint64_t i = 0; i < until && i < writes.size(); ++i) {
    if (writes[i].index == index) value = writes[i].value;
  }
  return value;
}

void test_disabled_rom() {
  FakeAmdPolarisGpu gpu;
  drivertest::FakeDriverTime time;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
  gpu.poke(reg::kBusCntl, 0x2 | 0x40);
  gpu.poke(reg::kD1vgaControl, 0x101 | 0x10000);
  gpu.poke(reg::kD2vgaControl, 0x101);
  gpu.poke(reg::kVgaRenderControl, 0x30000 | 0x5);
  gpu.set_smc(reg::kRomCntl, 0x10000000);
  gpu.set_rom({0x0000AA55, 0x01020304});
  uint8_t rom[8] = {};
  CHECK(read_disabled_rom(access, ByteView(rom, sizeof(rom))));
  CHECK_EQ(rom[0], 0x55);
  CHECK_EQ(rom[1], 0xAA);
  CHECK_EQ(rom[4], 0x04);
  // While the ROM was read the enables were as 7.0 step 2 asks; afterwards everything is back.
  const std::vector<FakeAmdPolarisGpu::Write> writes = gpu.writes();
  uint64_t rom_index_at = 0;
  for (uint64_t i = 0; i < writes.size(); ++i) {
    if (writes[i].index == reg::kSmcIndIndex11 && writes[i].value == reg::kRomData) rom_index_at = i;
  }
  CHECK(rom_index_at != 0);
  CHECK_EQ(value_before(writes, rom_index_at, reg::kBusCntl, 0), 0x40);
  CHECK_EQ(value_before(writes, rom_index_at, reg::kD1vgaControl, 0), 0x10000);
  CHECK_EQ(value_before(writes, rom_index_at, reg::kD2vgaControl, 0), 0);
  CHECK_EQ(value_before(writes, rom_index_at, reg::kVgaRenderControl, 0), 0x5);
  CHECK_EQ(gpu.peek(reg::kBusCntl), 0x42);
  CHECK_EQ(gpu.peek(reg::kD1vgaControl), 0x10101);
  CHECK_EQ(gpu.peek(reg::kD2vgaControl), 0x101);
  CHECK_EQ(gpu.peek(reg::kVgaRenderControl), 0x30005);
  CHECK_EQ(gpu.smc(reg::kRomCntl), 0x10000000);
  // Failures: an APU, a size that is not whole dwords; nothing touched.
  gpu.clear_log();
  CHECK(!read_disabled_rom(access, ByteView(rom, 7)));
  CHECK(gpu.writes().empty());
  FakeAmdPolarisGpu apu_gpu(true);
  AmdPolarisAccess apu(apu_gpu, time, chip_info(Chip::Carrizo));
  CHECK(!read_disabled_rom(apu, ByteView(rom, sizeof(rom))));
  CHECK(apu_gpu.writes().empty());
}

void test_reset_decision() {
  FakeAmdPolarisGpu gpu;
  drivertest::FakeDriverTime time;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris11));
  gpu.poke(reg::kMcVmFbLocation, 0x00FF00F4);
  gpu.set_smc(reg::kSmcSysconClockCntl0, 1);   // clock disabled: the SMC does not run
  gpu.set_smc(reg::kSmcPcC, 0x30000);
  CHECK(needs_reset_on_init(access, id_of(0x67EF, 0xC0, 0x1002, 0x0B04)) == ResetReason::None);
  // Apple without a frame buffer.
  CHECK(needs_reset_on_init(access, id_of(0x67EF, 0xC0, kAppleVendorId, 0x0001)) == ResetReason::None);
  gpu.poke(reg::kMcVmFbLocation, 0x00FF0000);
  CHECK(needs_reset_on_init(access, id_of(0x67EF, 0xC0, kAppleVendorId, 0x0001)) == ResetReason::AppleNoFramebuffer);
  CHECK(needs_reset_on_init(access, id_of(0x67EF, 0xC0, 0x1002, 0x0001)) == ResetReason::None);
  gpu.poke(reg::kMcVmFbLocation, 0x00FF00F4);
  // The quirk table.
  CHECK(reset_quirk(id_of(0x67EF, 0xE3, kAppleVendorId, 0x0190)));
  CHECK(reset_quirk(id_of(0x67EF, 0xC2, kAppleVendorId, 0x018F)));
  CHECK(reset_quirk(id_of(0x67EF, 0xC7, kAppleVendorId, 0x017A)));
  CHECK(!reset_quirk(id_of(0x67EF, 0xC7, kAppleVendorId, 0x0190)));
  CHECK(!reset_quirk(id_of(0x67EF, 0xE3, 0x1002, 0x0190)));
  CHECK(!reset_quirk(id_of(0x67E0, 0xE3, kAppleVendorId, 0x0190)));
  CHECK(needs_reset_on_init(access, id_of(0x67EF, 0xE3, kAppleVendorId, 0x0190)) == ResetReason::QuirkTable);
  // The SMC runs: clock enabled and PC at or above 0x20100.
  gpu.set_smc(reg::kSmcSysconClockCntl0, 0);
  CHECK(needs_reset_on_init(access, id_of(0x67EF, 0xC0, 0x1002, 0x0B04)) == ResetReason::SmcRunning);
  gpu.set_smc(reg::kSmcPcC, 0x200FF);
  CHECK(needs_reset_on_init(access, id_of(0x67EF, 0xC0, 0x1002, 0x0B04)) == ResetReason::None);
  gpu.set_smc(reg::kSmcPcC, 0x20100);
  CHECK(needs_reset_on_init(access, id_of(0x67EF, 0xC0, 0x1002, 0x0B04)) == ResetReason::SmcRunning);
  // An APU never takes the SMC rule.
  FakeAmdPolarisGpu apu_gpu(true);
  AmdPolarisAccess apu(apu_gpu, time, chip_info(Chip::Stoney));
  apu_gpu.poke(reg::kMcVmFbLocation, 0x00FF00F4);
  apu_gpu.set_smc(reg::kSmcPcC, 0x30000);
  CHECK(needs_reset_on_init(apu, id_of(0x98E4, 0xC0, 0x1002, 0)) == ResetReason::None);
  CHECK(strcmp(reset_reason_name(ResetReason::SmcRunning), "SMC already running") == 0);
}

void test_quirks() {
  Variants bristol;
  bristol.bristol_ridge = true;
  CHECK(!power_gating_allowed(Chip::Carrizo, 0, Variants{}));
  CHECK(power_gating_allowed(Chip::Carrizo, 0, bristol));
  CHECK(power_gating_allowed(Chip::Carrizo, 1, Variants{}));
  CHECK(power_gating_allowed(Chip::Stoney, 0, Variants{}));
  CHECK(polaris10_regulator_quirk(id_of(0x67DF, 0xC7, 0x1002, 0x0B37)));
  CHECK(polaris10_regulator_quirk(id_of(0x67DF, 0xC7, 0x1043, 0x04A8)));
  CHECK(polaris10_regulator_quirk(id_of(0x67DF, 0xC7, 0x1680, 0x9480)));
  CHECK(!polaris10_regulator_quirk(id_of(0x67DF, 0xC6, 0x1002, 0x0B37)));
  CHECK(!polaris10_regulator_quirk(id_of(0x67DF, 0xC7, 0x1002, 0x0B38)));
  CHECK(!polaris10_regulator_quirk(id_of(0x6FDF, 0xC7, 0x1002, 0x0B37)));
  CHECK_EQ(kPolaris10RegulatorWrites[0].reg, 0x1E);
  CHECK_EQ(kPolaris10RegulatorWrites[1].value, 0xD0);
}

void test_common() {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess tonga(gpu, time, chip_info(Chip::Tonga));
  common_init(tonga);
  const ArrayView<const tables::GoldenEntry> table(tables::vi::kTongaMgcgCgcgInit);
  for (uint64_t i = 0; i < table.size(); ++i) {
    bool last = true;
    for (uint64_t j = i + 1; j < table.size(); ++j) last &= table[j].reg != table[i].reg;
    if (last && table[i].mask == 0xFFFFFFFF) CHECK_EQ(gpu.peek(table[i].reg), table[i].value);
  }
  CHECK_EQ(gpu.peek(reg::kBifDoorbellAperEn) & 1, 1);
  common_fini(tonga);
  CHECK_EQ(gpu.peek(reg::kBifDoorbellAperEn) & 1, 0);
  // Polaris: no table; APU: no doorbell aperture.
  FakeAmdPolarisGpu p10;
  AmdPolarisAccess polaris(p10, time, chip_info(Chip::Polaris10));
  common_init(polaris);
  CHECK(p10.writes().size() == 1);   // BIF_DOORBELL_APER_EN only
  FakeAmdPolarisGpu cz;
  AmdPolarisAccess carrizo(cz, time, chip_info(Chip::Carrizo));
  common_init(carrizo);
  CHECK(cz.writes_to(reg::kBifDoorbellAperEn).empty());
  CHECK(!cz.writes().empty());
}

void test_mc_program() {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
  for (uint32_t i = 0; i < 32 * 6; ++i) gpu.poke(0xB05 + i, 0xFFFFFFFF);
  gpu.poke(reg::kHdpMiscCntl, 0xFF);
  gpu.poke(reg::kHdpHostPathCntl, 0x1234);
  gpu.poke(reg::kVgaRenderControl, 0x30000);
  McAddressMap map;
  map.vram_start = 0xF400000000ull;
  map.vram_end = 0xF5FFFFFFFFull;
  map.scratch_page = 0xF400100000ull;
  CHECK(mc_program(access, map) == McProgramResult::Ok);
  for (uint32_t g = 0; g < 32; ++g) {
    for (uint32_t w = 0; w < 5; ++w) CHECK_EQ(gpu.peek(0xB05 + 6 * g + w), 0);
    if (g < 31) CHECK_EQ(gpu.peek(0xB05 + 6 * g + 5), 0xFFFFFFFFu);   // the sixth word of a group is not part of it
  }
  CHECK_EQ(gpu.peek(reg::kMcVmSystemApertureLowAddr), 0xF400000);
  CHECK_EQ(gpu.peek(reg::kMcVmSystemApertureHighAddr), 0xF5FFFFF);
  CHECK_EQ(gpu.peek(reg::kMcVmSystemApertureDefaultAddr), 0xF400100);
  CHECK_EQ(gpu.peek(reg::kMcVmAgpBase), 0);
  CHECK_EQ(gpu.peek(reg::kMcVmAgpTop), 0);
  CHECK_EQ(gpu.peek(reg::kMcVmAgpBot), 0x3FFFF);
  CHECK_EQ(gpu.peek(reg::kBifFbEn), 3);
  CHECK_EQ(gpu.peek(reg::kHdpMiscCntl), 0xFE);
  CHECK(gpu.writes_to(reg::kHdpHostPathCntl).size() == 1 && gpu.writes_to(reg::kHdpHostPathCntl)[0] == 0x1234);
  CHECK_EQ(gpu.peek(reg::kVgaHdpControl) & 0x10, 0x10);
  CHECK_EQ(gpu.peek(reg::kVgaRenderControl), 0);
  CHECK(gpu.writes_to(reg::kMcVmFbLocation).empty());   // left as the BIOS set it outside SR-IOV
  // SR-IOV: the frame-buffer location and the HDP non-surface range.
  gpu.clear_log();
  map.sriov = true;
  CHECK(mc_program(access, map) == McProgramResult::Ok);
  CHECK_EQ(gpu.peek(reg::kMcVmFbLocation), (0xF5FFu << 16) | 0xF400u);
  CHECK_EQ(gpu.peek(reg::kHdpNonsurfaceBase), 0xF4000000u);
  CHECK_EQ(gpu.peek(reg::kHdpNonsurfaceInfo), (2u << 7) | (1u << 30));
  CHECK_EQ(gpu.peek(reg::kHdpNonsurfaceSize), 0x3FFFFFFF);
  // Topaz: no display controllers, so VGA is not touched.
  FakeAmdPolarisGpu topaz_gpu;
  AmdPolarisAccess topaz(topaz_gpu, time, chip_info(Chip::Topaz));
  map.sriov = false;
  CHECK(mc_program(topaz, map) == McProgramResult::Ok);
  CHECK(topaz_gpu.writes_to(reg::kVgaHdpControl).empty());
  // The idle waits: busy before stops before the aperture; each busy bit counts.
  for (const uint32_t bit : {8u, 9u, 10u, 11u, 12u, 13u}) {
    FakeAmdPolarisGpu busy;
    AmdPolarisAccess a(busy, time, chip_info(Chip::Tonga));
    busy.poke(reg::kSrbmStatus, 1u << bit);
    CHECK(mc_program(a, map) == McProgramResult::NotIdleBefore);
    CHECK(busy.writes_to(reg::kMcVmSystemApertureLowAddr).empty());
  }
  FakeAmdPolarisGpu other;
  AmdPolarisAccess a(other, time, chip_info(Chip::Tonga));
  other.poke(reg::kSrbmStatus, 1u << 14);   // SEM_BUSY: not a memory-controller bit
  CHECK(mc_program(a, map) == McProgramResult::Ok);
  CHECK(strcmp(mc_program_result_name(McProgramResult::NotIdleAfter), "memory controller busy after programming") == 0);
  // GMC golden (7.2 step 1, 7.8 step 1).
  FakeAmdPolarisGpu tz;
  AmdPolarisAccess t(tz, time, chip_info(Chip::Topaz));
  gmc_golden_init(t);
  CHECK_EQ(tz.peek(0x82A), 0x104);
  CHECK_EQ(tz.peek(reg::kVmPrtAperture3LowAddr), 0x0FFFFFFF);
}

}  // namespace

int main() {
  test_disabled_rom();
  test_reset_decision();
  test_quirks();
  test_common();
  test_mc_program();
  if (g_failed) {
    printf("AmdPolarisEarlyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdPolarisEarlyTest: all passed\n");
  return 0;
}

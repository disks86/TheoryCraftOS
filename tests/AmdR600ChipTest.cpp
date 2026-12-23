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

// R600/R700 chip description (R600R700/AmdR600Chip) and the generated tables: the 132-id device table against the RadeonKmsCore
// table, identification with the bus of the probe, capacities (3.4), wavefront and stack rows, display and UVD versions, DMA mask,
// firmware names and sizes (8.1), and spot values of the generated register header.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

using namespace hardware;
using namespace hardware::amd_r600;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdR600Chip identify(uint16_t device, bool agp = false, bool pcie = true) {
  AmdR600ProbeFacts facts;
  facts.device_id = device;
  facts.agp_capability = agp;
  facts.pcie_capability = pcie;
  AmdR600Chip chip;
  CHECK(AmdR600Chip::identify(facts, &chip));
  return chip;
}

void test_table() {
  CHECK(AmdR600Chip::row_count() == 132);
  uint32_t previous = 0;
  uint32_t per_family[amd_radeon::kFamilyCount] = {};
  for (uint32_t i = 0; i < AmdR600Chip::row_count(); ++i) {
    AmdR600DeviceRow row{};
    CHECK(AmdR600Chip::row_at(i, &row));
    CHECK(i == 0 || row.device > previous);   // sorted, no duplicates
    previous = row.device;
    CHECK(row.family >= Family::R600 && row.family <= Family::RV740);
    ++per_family[static_cast<uint32_t>(row.family)];
    // The same id in the RadeonKmsCore table carries the same family and the same mobility and IGP flags.
    amd_radeon::DeviceEntry entry{};
    CHECK(amd_radeon::find_device(row.device, &entry));
    CHECK(entry.family == static_cast<uint8_t>(row.family));
    CHECK(((entry.flags & amd_radeon::flag::kMobility) != 0) == row.mobility);
    CHECK(((entry.flags & amd_radeon::flag::kIgp) != 0) == row.igp);
    CHECK(row.product != nullptr && row.product[0] != '\0');
  }
  AmdR600DeviceRow row{};
  CHECK(!AmdR600Chip::row_at(132, &row));
  // Every R600..RV740 id of the RadeonKmsCore table is in this table too.
  uint32_t radeon_count = 0;
  for (uint32_t i = 0;; ++i) {
    amd_radeon::DeviceEntry entry{};
    if (!amd_radeon::device_at(i, &entry)) break;
    if (entry.family < static_cast<uint8_t>(Family::R600) || entry.family > static_cast<uint8_t>(Family::RV740)) continue;
    ++radeon_count;
    CHECK(AmdR600Chip::find_row(entry.device, &row));
  }
  CHECK(radeon_count == 132);
  CHECK(per_family[static_cast<uint32_t>(Family::R600)] > 0 && per_family[static_cast<uint32_t>(Family::RV740)] > 0);
  // Ids outside the table.
  CHECK(!AmdR600Chip::find_row(0x0000, &row));
  CHECK(!AmdR600Chip::find_row(0x994E, &row));   // rv770ce: in no list (R600R700.md 19)
  CHECK(!AmdR600Chip::find_row(0x6898, &row));   // Cypress (Evergreen)
  CHECK(!AmdR600Chip::find_row(0xFFFF, &row));
  AmdR600ProbeFacts facts;
  facts.device_id = 0x6898;
  AmdR600Chip untouched = AmdR600Chip::for_tests(Family::RV710, 0x1234);
  CHECK(!AmdR600Chip::identify(facts, &untouched));
  CHECK(untouched.device_id() == 0x1234 && untouched.is(Family::RV710));
}

void test_identify() {
  const AmdR600Chip r600 = identify(0x9400);
  CHECK(r600.is(Family::R600) && !r600.r7xx() && r600.generation() == AmdR600Generation::R6xx);
  CHECK(strcmp(r600.product(), "ATI Radeon HD 2900 XT") == 0);
  CHECK(r600.uvd() == AmdR600Uvd::None);
  CHECK(r600.display() == AmdR600Display::Dce2);
  CHECK(r600.has_vertex_cache());
  CHECK(r600.wavefront_size() == 64 && r600.stack_row_elements() == 4);
  CHECK(r600.dma_address_bits() == 40 && r600.pcie() && !r600.agp());
  CHECK(r600.radeon().family() == Family::R600 && r600.radeon().pcie());
  CHECK(r600.radeon().has(amd_radeon::flag::kNewMemoryMap));

  // AGP and plain-PCI boards: a 32-bit DMA mask (section 4).
  const AmdR600Chip agp = identify(0x94C1, true, false);
  CHECK(agp.agp() && !agp.pcie() && agp.dma_address_bits() == 32 && agp.radeon().agp());
  const AmdR600Chip pci = identify(0x94C1, false, false);
  CHECK(!pci.agp() && !pci.pcie() && pci.dma_address_bits() == 32 && pci.radeon().has(amd_radeon::flag::kPci));
  CHECK(pci.is(Family::RV610) && pci.wavefront_size() == 16 && pci.stack_row_elements() == 8 && !pci.has_vertex_cache());
  CHECK(pci.uvd() == AmdR600Uvd::V1_0);

  // IGPs: 40 bits whatever the bus capability says; the five without UVD.
  const AmdR600Chip rs780 = identify(0x9616, false, false);
  CHECK(rs780.igp() && rs780.is(Family::RS780) && rs780.dma_address_bits() == 40 && rs780.uvd() == AmdR600Uvd::None);
  CHECK(rs780.display() == AmdR600Display::Dce3);
  for (uint16_t id : {uint16_t{0x9616}, uint16_t{0x9611}, uint16_t{0x9613}, uint16_t{0x9711}, uint16_t{0x9713}}) {
    CHECK(identify(id).uvd() == AmdR600Uvd::None);
  }
  CHECK(identify(0x9710).uvd() == AmdR600Uvd::V1_0);   // RS880 HD 4200

  // R7xx.
  const AmdR600Chip rv770 = identify(0x9440);
  CHECK(rv770.r7xx() && rv770.generation() == AmdR600Generation::R7xx && rv770.uvd() == AmdR600Uvd::V1_0);
  CHECK(rv770.display() == AmdR600Display::Dce3);
  CHECK(identify(0x9441).dual_gpu_board() && !rv770.dual_gpu_board());
  CHECK(!identify(0x944E).rv770ce());
  CHECK(AmdR600Chip::for_tests(Family::RV770, 0x994E).rv770ce());
  const AmdR600Chip rv730 = AmdR600Chip::for_tests(Family::RV730, 0x9490);
  CHECK(rv730.uvd() == AmdR600Uvd::V2_2 && rv730.display() == AmdR600Display::Dce32 && rv730.wavefront_size() == 32);
  const AmdR600Chip rv710 = AmdR600Chip::for_tests(Family::RV710, 0x9540);
  CHECK(rv710.uvd() == AmdR600Uvd::V2_2 && !rv710.has_vertex_cache() && rv710.stack_row_elements() == 8);
}

void test_capacity() {
  struct Row {
    Family family;
    AmdR600Capacity capacity;
  };
  // Section 3.4, row by row.
  const Row rows[] = {
      {Family::R600, {4, 8, 4, 4, 256, 192, 256, 8, 16, 2}},   {Family::RV630, {2, 2, 3, 1, 128, 192, 128, 8, 4, 2}},
      {Family::RV635, {2, 2, 3, 1, 128, 192, 128, 8, 4, 2}},  {Family::RV610, {1, 1, 2, 1, 128, 192, 128, 4, 4, 1}},
      {Family::RV620, {1, 1, 2, 1, 128, 192, 128, 4, 4, 1}},  {Family::RS780, {1, 1, 2, 1, 128, 192, 128, 4, 4, 1}},
      {Family::RS880, {1, 1, 2, 1, 128, 192, 128, 4, 4, 1}},  {Family::RV670, {4, 4, 4, 4, 192, 192, 256, 8, 16, 2}},
      {Family::RV770, {4, 8, 10, 4, 256, 248, 512, 8, 32, 2}}, {Family::RV730, {2, 4, 8, 2, 128, 248, 256, 8, 32, 2}},
      {Family::RV710, {2, 2, 2, 1, 256, 192, 256, 4, 16, 1}},  {Family::RV740, {4, 4, 8, 4, 256, 248, 512, 8, 32, 2}},
  };
  for (const Row& row : rows) {
    const AmdR600Capacity c = AmdR600Chip::for_tests(row.family, 0).capacity();
    CHECK(c.quad_pipes == row.capacity.quad_pipes && c.tile_pipes == row.capacity.tile_pipes && c.simds == row.capacity.simds);
    CHECK(c.backends == row.capacity.backends && c.gprs == row.capacity.gprs && c.threads == row.capacity.threads);
    CHECK(c.stack_entries == row.capacity.stack_entries && c.hw_contexts == row.capacity.hw_contexts);
    CHECK(c.gs_threads == row.capacity.gs_threads && c.cf_fetch_units == row.capacity.cf_fetch_units);
  }
  // Wavefront sizes of 3.4.
  for (Family f : {Family::RV610, Family::RV620, Family::RS780, Family::RS880}) CHECK(AmdR600Chip::for_tests(f, 0).wavefront_size() == 16);
  for (Family f : {Family::RV630, Family::RV635, Family::RV730, Family::RV710}) CHECK(AmdR600Chip::for_tests(f, 0).wavefront_size() == 32);
  for (Family f : {Family::R600, Family::RV670, Family::RV770, Family::RV740}) CHECK(AmdR600Chip::for_tests(f, 0).wavefront_size() == 64);
  // Export sizes of 7.6; zero on R6xx.
  const AmdR600ExportSizes rv770 = AmdR600Chip::for_tests(Family::RV770, 0).export_sizes();
  CHECK(rv770.colour == 128 && rv770.position == 16 && rv770.smx == 112 && rv770.sc_prim_fifo == 0xF9);
  const AmdR600ExportSizes rv740 = AmdR600Chip::for_tests(Family::RV740, 0).export_sizes();
  CHECK(rv740.colour == 256 && rv740.smx == 240 && rv740.sc_prim_fifo == 0x100);
  const AmdR600ExportSizes r600 = AmdR600Chip::for_tests(Family::R600, 0).export_sizes();
  CHECK(r600.colour == 0 && r600.position == 0 && r600.smx == 0);
}

void test_firmware() {
  const AmdR600FirmwareNames r600 = AmdR600Chip::for_tests(Family::R600, 0).firmware_names();
  CHECK(strcmp(r600.pfp, "radeon/R600_pfp.bin") == 0 && strcmp(r600.me, "radeon/R600_me.bin") == 0);
  CHECK(strcmp(r600.rlc, "radeon/R600_rlc.bin") == 0 && r600.smc == nullptr);
  const AmdR600FirmwareNames rs880 = AmdR600Chip::for_tests(Family::RS880, 0, true).firmware_names();
  CHECK(strcmp(rs880.pfp, "radeon/RS780_pfp.bin") == 0 && strcmp(rs880.me, "radeon/RS780_me.bin") == 0);
  const AmdR600FirmwareNames rv740 = AmdR600Chip::for_tests(Family::RV740, 0).firmware_names();
  CHECK(strcmp(rv740.pfp, "radeon/RV730_pfp.bin") == 0 && strcmp(rv740.me, "radeon/RV730_me.bin") == 0);
  CHECK(strcmp(rv740.smc, "radeon/RV740_smc.bin") == 0 && strcmp(rv740.uvd, "radeon/RV710_uvd.bin") == 0);
  CHECK(strcmp(rv740.rlc, "radeon/R700_rlc.bin") == 0);
  const AmdR600FirmwareSizes r6 = AmdR600Chip::for_tests(Family::RV670, 0).firmware_sizes();
  CHECK(r6.pfp_bytes == 2304 && r6.me_bytes == 21504 && r6.rlc_bytes == 3072 && r6.smc_bytes == 0);
  const AmdR600FirmwareSizes r7 = AmdR600Chip::for_tests(Family::RV770, 0).firmware_sizes();
  CHECK(r7.pfp_bytes == 3392 && r7.me_bytes == 5440 && r7.rlc_bytes == 4096 && r7.smc_bytes == 0x410D);
  CHECK(AmdR600Chip::for_tests(Family::RV730, 0).firmware_sizes().smc_bytes == 0x412C);
  CHECK(AmdR600Chip::for_tests(Family::RV710, 0).firmware_sizes().smc_bytes == 0x3F1F);
  CHECK(AmdR600Chip::for_tests(Family::RV740, 0).firmware_sizes().smc_bytes == 0x41C5);
}

void test_generated_registers() {
  CHECK(r6::kGrbmStatus == 0x8010 && r6::kGrbmStatus_GuiActive.shift == 31);
  CHECK(r6::kSrbmStatus == 0xE50);
  CHECK(r6::kConfigMemsize == 0x5428);
  CHECK(r6::kVmL2Cntl_EffectiveL2QueueSize.shift == 13 && r7::kVmL2Cntl_EffectiveL2QueueSize.shift == 14);
  CHECK(r6::kMcIndex == 0x28F8 && r6::kMcData == 0x28FC && r6::kMcIndex_McIndWrEn.shift == 9);
  CHECK(r7::kMcArbRamcfg_ChansizeOverride.shift == 11 && r6::kRamcfg_ChansizeOverride.shift == 10);
  CHECK(avivo::kD1crtcControl == 0x6080);
  const AmdR600GenerationRegisters& g6 = generation_registers(AmdR600Generation::R6xx);
  const AmdR600GenerationRegisters& g7 = generation_registers(AmdR600Generation::R7xx);
  CHECK(g6.mc_fb_location == 0x2180 && g7.mc_fb_location == 0x2024);
  CHECK(g6.mc_aperture_low == 0x2190 && g7.mc_aperture_low == 0x2034);
  CHECK(g6.citf_cntl == 0x200C && g7.citf_cntl == 0x25C0);
  CHECK(g6.vm_context0_table_base != g7.vm_context0_table_base);
}

}  // namespace

int main() {
  test_table();
  test_identify();
  test_capacity();
  test_firmware();
  test_generated_registers();
  if (g_failed) {
    printf("AmdR600ChipTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600ChipTest: all passed\n");
  return 0;
}
